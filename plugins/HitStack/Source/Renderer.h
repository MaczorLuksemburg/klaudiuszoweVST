#pragma once

#include "Dsp.h"
#include "Patch.h"
#include "Stretch.h"

#include <map>

// Turns a patch into sound for one hit. The audio thread (first time a sound is heard) and the background
// threads (which store the result) run this same code in the same fixed steps, so both give identical samples.
namespace hs
{
    // Everything a hit depends on besides the patch.
    struct HitInput
    {
        int note = 60;
        float semitones = 0.0f;   // from the root
        SourceValues sources {};
        double bpm = 120.0;
        int gate = -1;            // the key is let go after this many blocks of 64 samples; -1 = it is held
    };

    // The envelopes' own time in a layer that loops: with every round it goes back to where the loop began. Blocks further down
    // the chain still ask for moments before the last turn, so the turns are kept.
    struct TimeMap
    {
        struct Turn { juce::int64 at = 0, back = 0; int fade = 0; };   // from `at` on, envelopes are `back` samples behind the clock
        static constexpr size_t most = 4096;
        std::vector<Turn> turns;

        void prepare() { turns.reserve (most); }
        void add (Turn t)
        {
            if (turns.size() == turns.capacity())
                turns.erase (turns.begin(), turns.begin() + (std::ptrdiff_t) (turns.size() / 2));   // never allocates
            turns.push_back (t);
        }
        int before (juce::int64 time) const   // the turn that rules at a time, -1 = none yet
        {
            const auto next = std::upper_bound (turns.begin(), turns.end(), time, [] (juce::int64 t, const Turn& u) { return t < u.at; });
            return (int) (next - turns.begin()) - 1;
        }
    };

    // One parameter during a hit: a constant, or a value per sample when an envelope is drawn or a macro is moving.
    class ParamPlayer
    {
    public:
        void prepare (const ParamDef&, const Param&, double sampleRate);
        void start (const SourceValues&);
        void moveTo (const SourceValues&);      // during a hit: glides there in 10 ms
        bool isConstant() const { return ! hasEnvelope && rampLeft == 0; }
        float value() const     { return constant; }                    // constant parameters only
        void fill (float* dest, juce::int64 time, int count);           // time in samples since the layer started
        void setMap (const TimeMap* m) { map = m; }

        // To fill the rest of a block again after a turn in the middle of it.
        struct Ramp { float base, constant; int left; };
        Ramp ramp() const { return { base, constant, rampLeft }; }
        void backTo (const Ramp&, int samplesOn);

    private:
        struct Segment { double start; float from, to, curve, scale; double inverseLength; };

        float offsetAt (double time) const;
        static float offsetIn (const Segment&, double time);

        const ParamDef* def = nullptr;
        const TimeMap* map = nullptr;
        Param param;
        std::vector<Segment> segments;
        float firstOffset = 0.0f, constant = 0.0f, base = 0.0f;
        bool hasEnvelope = false;
        size_t cursor = 0;
        int rampLength = 480, rampLeft = 0;
        float rampStep = 0.0f, rampTarget = 0.0f;
    };

    class LayerRenderer;

    // What a chain may listen to: the patch around it. FM and AM blocks run a renderer of their own for the layer that moves
    // them, so it doesn't matter whether that layer is muted, or worked out before or after.
    struct Around
    {
        const Patch* patch = nullptr;
        std::vector<juce::uint32> path;   // layers that are being built, by their Sample's id: one that is in here again is taken without effects
        int* left = nullptr;              // how many more of these renderers a hit may have
        bool draft = false;
    };

    // One running effect block.
    class Effect
    {
    public:
        static constexpr int maxBlock = 64;

        virtual ~Effect() = default;
        static std::unique_ptr<Effect> create (const Module&, double sampleRate, const Around&);

        void start (const HitInput&, juce::int64 startsAt);   // of its layer in the hit
        virtual void moveTo (const SourceValues&);
        virtual void letGo() {}
        virtual void takeRelease (const Patch&) {}
        void setMap (const TimeMap* m) { for (auto& p : players) p.setMap (m); }   // of its layer, when that loops
        bool draft = false;   // for a picture in motion: the same course of events, without what only the ear notices
        virtual int latency() const { return 0; }
        virtual int tailSamples() const { return 0; }                    // longest silent gap inside its tail
        virtual bool ringing (float /*above*/) const { return false; }                   // still has sound inside, though none comes out
        juce::uint32 id() const { return module.id; }
        float meter() const { return meterValue; }                       // what the block's picture shows, see Traces
        virtual void process (float* left, float* right, int count, juce::int64 time) = 0;

        Effect (const Module&, double sampleRate);

    protected:
        virtual void reset() = 0;
        virtual void startSource (const HitInput&, juce::int64 /*startsAt*/) {}

        // Values of parameter i for this block, `delay` samples behind the input.
        const float* values (int i, juce::int64 time, int count, int delay = 0);
        bool constant (int i) const { return players[(size_t) i].isConstant(); }

        Module module;
        float meterValue = 0.0f;
        float sampleRate;
        std::array<ParamPlayer, maxParams> players;
        std::array<std::array<float, maxBlock>, maxParams> buffers {};
        std::array<bool, maxParams> filled {};                            // buffer holds more than the constant
        float semitones = 0.0f;
    };

    // How many blocks at the front of a chain are over. Once nothing comes in any more they fall silent one after the
    // other, and from then on they are skipped: in the long tail of a last block only that one still costs anything.
    class ChainEnd
    {
    public:
        void prepare (const std::vector<std::unique_ptr<Effect>>&, double sampleRate);
        void start();
        bool isOver (size_t i) const { return i < over; }
        void skipTo (size_t i) { if (over < i) { over = i; quiet = 0; } }
        // After block i ran on a chain whose input has ended.
        void check (const Effect&, size_t i, float* left, float* right, int count);

    private:
        std::vector<int> needed;
        size_t over = 0;
        int quiet = 0;
    };

    // What blocks really did to a hit, one value per 64 samples, for the pictures behind their knobs: gain in dB for
    // the compressor and the transient shaper, level of the reverb. Collecting it never changes the sound.
    struct Traces
    {
        std::map<juce::uint32, std::vector<float>> values;
        std::vector<TimeMap::Turn> turns;   // of the layer's loop
    };

    // What comes into one block of a layer's chain, kept while a knob of that block (or one after it) is turned: all that lies
    // before it doesn't have to be worked out again for every picture.
    struct Prefix
    {
        size_t index = 0;                // the block, counting those that are on
        std::vector<float> left, right;  // up to the moment where nothing more comes in
        bool complete = false;
        Traces traces;                   // of the blocks before it
    };

    class LayerRenderer
    {
    public:
        LayerRenderer (const Layer&, int rootNote, double sampleRate, const Around&);
        void start (const HitInput&, bool withDelay);
        bool add (float* left, float* right, int count, juce::int64 time);   // mixes in; false once it has ended
        bool ended() const { return done; }
        void moveTo (const SourceValues&);
        void letGo (juce::int64 time);   // the key: a layer with an ADSR goes into its release, or never starts
        void takeRelease (const Patch&);   // of the same layer in a newer patch
        void collect (Traces* t) { traces = t; }
        void record (Prefix* p) { recording = p; }              // before start
        void playFrom (const Prefix* p) { prefix = p; }         // before start; made by a chain with the same latency
        int ahead() const { return latency; }
        bool waitsForKey() const { return loop != loopOff && repeats == 0; }   // after start
        void finishRecording();                                 // also called when a picture ends before the sound does

    private:
        void keep (size_t index, const float* left, const float* right, int count);
        void read (float* left, float* right, int count);
        void run (float* left, float* right, int count);

        Layer layer;
        int root;
        double sampleRate;
        bool draft;
        ParamPlayer pitch, gain, length;
        std::unique_ptr<Stretcher> stretcher, stretcher2;   // null with Tape; the second one only with a loop
        std::vector<std::unique_ptr<Effect>> effects;
        ChainEnd chainEnd;
        Traces* traces = nullptr;
        Prefix* recording = nullptr;
        const Prefix* prefix = nullptr;
        size_t prefixPosition = 0;
        int waitFor = 0;             // silence before the sound counts as over
        float volume = 1.0f;
        int latency = 0, silenceNeeded = 0;

        juce::int64 startTime = 0, clock = 0;
        // Where the sample is read. After a turn the old place fades out while the new one comes in.
        struct Head
        {
            double position = 0.0;                // in the file, from the start point on
            double stretched = 0.0, origin = 0.0; // in the stretcher's output, and where that began
            Stretcher* stretcher = nullptr;
            bool direct = false;                  // too short a round for the stretcher to do anything: straight from the file
            juce::int64 back = 0;                 // see TimeMap
        };
        void prepareHead (Head&, int from, int count);
        double loopFrom (float percent) const;
        bool armed() const { return repeats > 0 ? rounds < repeats - 1 : usesKey || keyDown; }
        float seam (const Head& older, const Head& newer, int length) const;

        LoopMode loop = loopOff;
        TimeMap map;
        ParamPlayer loopStart, loopLength;
        Head head, older;
        bool blocky = false;                      // Clean and Smooth, which work in long windows
        bool inside = false, keyDown = true;
        int repeats = 0, rounds = 0;              // 0 = as long as the key is held
        double loopStarts = 0.0, syncSamples = 0.0, syncCarry = 0.0;
        juce::int64 roundBegan = 0, envelopeBegan = 0;
        float crossfade = 0.0f, exitLevel = -1.0f, likeness = 0.0f;
        int crossLeft = 0, crossTotal = 0;

        double first = 0.0, last = 0.0, baseRatio = 1.0;
        float fadeIn = 0.0f, fadeOut = 0.0f, fadeInCurve = 0.0f, fadeOutCurve = 0.0f;
        // Level: the fades, or an ADSR that follows the key.
        bool usesKey = false;
        SourceValues hitSources {};
        Adsr adsr;                                // in samples
        juce::int64 releasedAt = -1;
        float releasedFrom = 0.0f;

        // A generated wave: worked out here, at its own pitch for as long as it lasts.
        Wave wave = Wave::none;
        Tone tone { Wave::none };
        const Noise* noise = nullptr;
        double turns = 0.0, turnStep = 0.0;       // cycles, or samples of the noise; per sample at the root's pitch
        Tone::Level brightness;

        bool stretching = false;
        bool reverse = false, sourceEnded = false, done = false;
        int silent = 0;
        std::array<float, Effect::maxBlock> pitchBuffer {}, gainBuffer {}, lengthBuffer {}, loopStartBuffer {}, loopLengthBuffer {}, tempL {}, tempR {};
    };

    class HitRenderer
    {
    public:
        static constexpr int block = Effect::maxBlock;
        static constexpr double maxSeconds = 20.0, maxHeldSeconds = 120.0;   // the second one: loops that wait for the key

        // soloLayer >= 0 renders only that layer, without its start delay and without the sum effects (the editor's view).
        HitRenderer (const Patch&, double sampleRate, int soloLayer = -1, bool draft = false);

        void start (const HitInput&);
        void moveTo (const SourceValues&);   // macros turned while the hit sounds; such a hit can't be stored
        void render (float* left, float* right, int count);   // overwrites
        void takeRelease (const Patch& newer) { for (auto& l : layers) l->takeRelease (newer); for (auto& e : sumEffects) e->takeRelease (newer); }
        int letGo();   // the key, now. Returns the gate that gives the same sound from the start, to the bit
        // Gates count blocks as they are worked out, which is `ahead()` samples before they are heard.
        int ahead() const { return latency; }
        LayerRenderer* soloLayer() { return solo && ! layers.empty() ? layers.front().get() : nullptr; }
        static int gateFor (juce::int64 samples, int ahead) { return (int) ((samples + ahead + block - 1) / block); }
        bool finished() const { return ended && fifoRead >= fifoSize; }
        void collect (Traces*);   // of the solo layer, or of the sum effects

    private:
        void nextBlock();

        double sampleRate;
        bool solo;
        std::vector<std::unique_ptr<LayerRenderer>> layers;
        std::vector<std::unique_ptr<Effect>> sumEffects;
        ChainEnd chainEnd;
        Traces* traces = nullptr;
        int latency = 0, silenceNeeded = 0, silent = 0;
        juce::int64 clock = 0, maxLength = 0;
        int gate = -1, blocks = 0;
        bool released = false;
        bool ended = true;
        int fifoRead = 0, fifoSize = 0;
        std::array<float, block> bufferL {}, bufferR {};
    };
}
