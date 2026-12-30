#pragma once

#include "Chaos.h"
#include "Waves.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <vector>

// Exact comparisons are meant here: "untouched" values take exact paths, and edits are compared bit for bit.
#if defined (__GNUC__) || defined (__clang__)
 #pragma GCC diagnostic ignored "-Wfloat-equal"
#endif

// The sound itself, as plain values: layers, their effect blocks, envelopes and modulation.
// A patch is never changed once it is shared: every edit makes a copy, so undo is a list of
// pointers and the render threads can keep reading an old one safely.
namespace hs
{
    constexpr int maxLayers  = 8;
    constexpr int maxModules = 24;   // effects per layer
    constexpr int maxParams  = 22;
    constexpr int numMacros  = 4;

    // Modulation sources, read once per hit. Macros and velocity run 0..1, key (two octaves around the root) and chaos -1..1.
    enum Source { sourceMacro1 = 0, sourceVelocity = numMacros, sourceKey, sourceChaos1, sourceChaos2, numSources };
    juce::String sourceName (int source);
    using SourceValues = std::array<float, numSources>;

    enum class Scale { linear, log, cubic };
    enum class Unit { plain, count, repeats, semitones, dB, percent, ms, seconds, hz, ratio, pan, degrees };

    struct ParamDef
    {
        const char* id;       // saved in projects: never rename
        const char* name;
        float min, max, def;
        Scale scale;
        Unit unit;
        bool envelope;        // can be drawn over time (the others are fixed for the whole hit)
        const char* tip;

        float toNorm (float value) const;
        float fromNorm (float norm) const;
        void fromNorm (float* norms, int count) const;   // many at once, for envelopes
        juce::String text (float value) const;
        float parse (const juce::String&) const;

        // An envelope's range in the unit you think in: semitones, dB, octaves (Hz), otherwise % of the travel.
        juce::String rangeText (float range) const;
        float rangeToUnits (float range) const;
        float unitsToRange (float units) const;
        float defaultRange() const;
        std::vector<float> rangePresets() const;   // in units
    };

    struct ChoiceDef
    {
        const char* id;
        const char* name;
        juce::StringArray options;
        int def;
    };

    enum class ModuleType { sample, control, distortion, compressor, filter, eq, transient, reverb, ringMod, allpass, erode, fm, am, numTypes };

    struct ModuleDef
    {
        const char* id;
        const char* name;
        const char* tip;
        std::vector<ParamDef> params;
        std::vector<ChoiceDef> choices;

        // The block's layout: a menu under the title, two or three knobs for what is set by ear, and value boxes for
        // what is set by number. Every block has the same size.
        struct Field { bool isChoice; int index; };
        int menu;                    // choice shown as the menu, -1 = none
        std::vector<int> knobs;
        std::vector<Field> fields;   // up to four
    };

    const ModuleDef& defOf (ModuleType);

    // Parameter and choice positions inside each module.
    namespace sampleP { enum { pitch, gain, delay, start, end, fadeIn, fadeOut, fadeInCurve, fadeOutCurve,
                                     length, attack, decay, sustain, release, attackCurve, decayCurve, releaseCurve, phase, loopStart, loopLength, loopFade, loopRepeats };
                              enum { reverse, keytrack, sync, amp, stretch, loop, loopSync }; }
    namespace ctrlP   { enum { volume, pan, width };                              enum { polarity }; }
    namespace distP   { enum { drive, bias, lowKeep, tone, out, mix };            enum { mode }; }
    namespace compP   { enum { threshold, ratio, attack, release, makeup, mix };  enum { lookahead }; }
    namespace filtP   { enum { cutoff, resonance, spread, mix };                  enum { shape }; }   // shape = type * 2 + (24 dB/oct ? 1 : 0)
    namespace eqP     { enum { lowFreq, lowGain, midFreq, midGain, midQ, highFreq, highGain }; }
    namespace transP  { enum { attack, sustain, speed, mix }; }
    namespace revP    { enum { size, decay, preDelay, damp, lowCut, mix }; }
    namespace ringP   { enum { freq, mix, spread, carrier, phase };               enum { shape, notes }; }
    namespace apP     { enum { freq, stages, pinch, spread, mix }; }
    namespace erodeP  { enum { amount, freq, width, follow, take, mix };          enum { mode }; }

    namespace fmP     { enum { depth, tone, mix, spread }; }
    namespace amP     { enum { level, carrier, tone, mix }; }
    namespace modP    { enum { taken, uses }; }   // the choices of both

    enum LoopMode { loopOff, loopSustain, loopFull };   // sustain: only the sample goes round. full: the layer's envelopes start over with it

    // Straight at 0, bent either way towards -1 and 1.
    float bend (float x, float curve);

    // The level of a note: attack, decay and sustain while the key is held, release from the level it was let go at.
    // Times in any unit.
    struct Adsr
    {
        float attack = 0.0f, decay = 0.0f, sustain = 1.0f, release = 1.0f, attackCurve = 0.0f, decayCurve = 0.0f, releaseCurve = 0.0f;
        float held (float time) const;
        float releasing (float from, float time) const { return time < release ? from * bend (1.0f - time / release, releaseCurve) : 0.0f; }
    };

    // An envelope is an offset from the knob, in the knob's own travel (so semitones, dB or octaves): turning the
    // knob never touches these points, and the drawing on screen stays where it is. A point at 1 adds `range`, one
    // at 0 is the knob itself. Values that leave the parameter's limits are only clamped when they are played.
    struct EnvPoint
    {
        float ms = 0.0f, offset = 0.0f;
        float curve = 0.0f;   // bend of the segment that starts here, -1..1
        bool operator== (const EnvPoint&) const = default;
    };

    struct Envelope
    {
        std::vector<EnvPoint> points;
        float range = 1.0f;   // 0..1 of the knob's travel
        bool on = true;
        bool active() const { return on && ! points.empty() && range != 0.0f; }
        float offsetAt (float ms) const;   // before the range
        bool operator== (const Envelope&) const = default;
    };

    struct Param
    {
        float value = 0.0f;   // in the parameter's own unit
        Envelope env;
        std::array<float, numSources> mod {};   // amount per source, in knob travel (-1..1)
        bool operator== (const Param&) const = default;
    };

    // The knob's position (0..1, not clamped) with the hit's modulation, before the envelope.
    float modulatedNorm (const ParamDef&, const Param&, const SourceValues&);

    struct ShapePoint
    {
        float x = 0.0f, y = 0.0f;
        bool operator== (const ShapePoint&) const = default;
    };

    struct Module
    {
        ModuleType type = ModuleType::sample;
        juce::uint32 id = 0;      // unique in a patch, so the editor can follow a block when it moves
        bool on = true;
        std::array<Param, maxParams> params;
        std::array<int, 7> choices {};
        juce::uint32 listensTo = 0;      // FM and AM: whose sound moves this one, as the id of that layer's Sample block; 0 = its own
        std::vector<ShapePoint> shape;   // distortion "Draw" curve, 0..1 both ways, mirrored for negative input

        static Module create (ModuleType, juce::uint32 id);
        const ModuleDef& def() const { return defOf (type); }
        bool canListen() const { return type == ModuleType::fm || type == ModuleType::am; }
        bool operator== (const Module&) const = default;
    };

    // Lowest and highest value of every 32 samples (both channels), so long sounds are drawn without reading all of them.
    struct Peaks
    {
        static constexpr int size = 32;
        std::vector<float> low, high;
        void update (const float* left, const float* right, size_t from, size_t to);   // `to` = where the sound ends so far
        void resize (size_t samples) { low.resize ((samples + size - 1) / size, 0.0f); high.resize (low.size(), 0.0f); }
    };

    // A decoded file, shared between patches.
    struct SampleData
    {
        juce::AudioBuffer<float> audio;       // always two channels, the same memory twice when both are equal
        double sampleRate = 44100.0;
        juce::String name, path;
        juce::MemoryBlock fileBytes;          // the original file, saved inside the project when it is small enough
        int length() const { return audio.getNumSamples(); }
        Wave wave = Wave::none;               // generated: `audio` is only for the eye, the renderer works the wave out itself
        double frequency = 0.0;               // of that wave at the root note
        double lengthMs() const { return length() * 1000.0 / sampleRate; }
        std::vector<int> onsets;              // where sounds start in it, for stretching
        Peaks peaks;
        void analyse();                       // both of these
        void shareChannels();                 // of a mono sound

        SampleData() = default;
        SampleData (const SampleData&) = delete;
        SampleData& operator= (const SampleData&) = delete;

        static constexpr double maxSeconds = 60.0;
        static constexpr size_t maxEmbeddedBytes = 12 * 1024 * 1024;

        // The same file is kept once, however many layers and instances play it.
        static std::shared_ptr<const SampleData> fromFile (const juce::File&, juce::String& error);
        static std::shared_ptr<const SampleData> fromMemory (const juce::MemoryBlock&, const juce::String& name,
                                                             const juce::String& path);
        static std::shared_ptr<const SampleData> generate (Wave, double ms, int rootNote);

    private:
        juce::AudioBuffer<float> once;
    };

    using SamplePtr = std::shared_ptr<const SampleData>;

    struct Layer
    {
        SamplePtr sample;
        juce::String missingFile;   // set when a project's file could not be found
        bool mute = false, solo = false;
        float volume = 0.0f;        // dB, -60 = silent
        Module source;
        std::vector<Module> effects;
        bool operator== (const Layer&) const = default;
        bool loops() const { return source.choices[sampleP::loop] != loopOff; }
        bool loopsByKey() const;   // it may go round until the key is let go
        bool usesKey() const { return source.choices[sampleP::amp] == 1 || loopsByKey(); }
        // From Off the first time: a region that suits the mode. Sustain takes a part of the middle, Loop all of it.
        void setLoop (LoopMode, double bpm);
        // Moves the end of the loop (with Loop sync: its start) a little, to where both sides of the turn look most alike.
        void findSeam (double bpm);
        double playedMs() const;               // of the file, between start and end
        double loopLengthMs (double bpm) const;   // of the file, as the knobs are
    };

    struct Patch
    {
        std::vector<Layer> layers;
        std::vector<Module> sumEffects;
        int rootNote = 60;
        std::array<juce::String, numMacros> macroNames;
        juce::uint32 nextId = 1;
        Chaos chaos;
        juce::uint64 sound = 0;     // changes with everything but the order of the variants, which needs no new renders

        Patch();
        Layer& addLayer (SamplePtr);
        // A generated wave, in a new layer (-1) or instead of what a layer plays. It gets as long as the longest of the others.
        Layer& addWave (Wave, int layer = -1);
        double longestMs (int except = -1) const;                  // of all layers, trimmed and stretched as they are; 0 = there are none
        void setRoot (int note);                                   // waves stay in tune with their key
        Module& addEffect (int layer, int position, ModuleType);   // layer -1 = the sum
        std::vector<Module>& effectsOf (int layer);
        const std::vector<Module>& effectsOf (int layer) const;
        Module* find (juce::uint32 moduleId);
        const Module* find (juce::uint32 moduleId) const;
        bool audible (int layer) const;
        const Layer* layerOf (juce::uint32 sourceId) const;        // null when it has been removed or has no sample

        juce::ValueTree toTree() const;
        static Patch fromTree (const juce::ValueTree&);
    };

    using PatchPtr = std::shared_ptr<const Patch>;

    // Start delay in ms: the knob, plus the note value when one is chosen.
    double noteValueMs (int syncChoice, double bpm);
}
