#pragma once

#include "Dsp.h"
#include "Patch.h"

// Turns a patch into sound for one hit. The audio thread (first time a sound is heard) and the background
// threads (which store the result) run this same code in the same fixed steps, so both give identical samples.
namespace hs
{
    // Everything a hit depends on besides the patch.
    struct HitInput
    {
        int note = 60;
        SourceValues sources {};
        double bpm = 120.0;
    };

    // One parameter during a hit: a constant, or a value per sample when an envelope is drawn.
    class ParamPlayer
    {
    public:
        void prepare (const ParamDef&, const Param&, double sampleRate);
        void start (const SourceValues&);
        bool isConstant() const { return ! hasEnvelope; }
        float value() const     { return constant; }                    // constant parameters only
        void fill (float* dest, juce::int64 time, int count);           // time in samples since the layer started

    private:
        struct Segment { double start; float from, to, curve, scale; double inverseLength; };

        const ParamDef* def = nullptr;
        Param param;
        std::vector<Segment> segments;
        float firstOffset = 0.0f, constant = 0.0f, base = 0.0f;
        bool hasEnvelope = false;
        size_t cursor = 0;
    };

    // One running effect block.
    class Effect
    {
    public:
        static constexpr int maxBlock = 64;

        virtual ~Effect() = default;
        static std::unique_ptr<Effect> create (const Module&, double sampleRate);

        void start (const SourceValues&);
        virtual int latency() const { return 0; }
        virtual int tailSamples() const { return 0; }                    // longest silent gap inside its tail
        virtual void process (float* left, float* right, int count, juce::int64 time) = 0;

        Effect (const Module&, double sampleRate);

    protected:
        virtual void reset() = 0;

        // Values of parameter i for this block, `delay` samples behind the input.
        const float* values (int i, juce::int64 time, int count, int delay = 0);
        bool constant (int i) const { return players[(size_t) i].isConstant(); }

        Module module;
        float sampleRate;
        std::array<ParamPlayer, maxParams> players;
        std::array<std::array<float, maxBlock>, maxParams> buffers {};
    };

    // Level, width and pan at the end of a layer or of the sum.
    class OutputStage
    {
    public:
        void prepare (const Module&, double sampleRate);
        void start (const SourceValues&);
        void process (float* left, float* right, int count, juce::int64 time);

    private:
        std::array<ParamPlayer, 3> players;
        std::array<std::array<float, Effect::maxBlock>, 3> buffers {};
        float polarity = 1.0f;
        bool neutral = true;
    };

    class LayerRenderer
    {
    public:
        LayerRenderer (const Layer&, int rootNote, double sampleRate);
        void start (const HitInput&, bool withDelay);
        bool add (float* left, float* right, int count, juce::int64 time);   // mixes in; false once it has ended
        bool ended() const { return done; }

    private:
        void read (float* left, float* right, int count);
        void run (float* left, float* right, int count);

        Layer layer;
        int root;
        double sampleRate;
        ParamPlayer pitch, gain;
        std::vector<std::unique_ptr<Effect>> effects;
        OutputStage output;
        int latency = 0, silenceNeeded = 0;

        juce::int64 startTime = 0, clock = 0;
        double position = 0.0, first = 0.0, last = 0.0, baseRatio = 1.0;
        float fadeIn = 0.0f, fadeOut = 0.0f;
        bool reverse = false, sourceEnded = false, done = false;
        int silent = 0;
        std::array<float, Effect::maxBlock> pitchBuffer {}, gainBuffer {}, tempL {}, tempR {};
    };

    class HitRenderer
    {
    public:
        static constexpr int block = Effect::maxBlock;
        static constexpr double maxSeconds = 20.0;

        // soloLayer >= 0 renders only that layer, without its start delay and without the sum effects (the editor's view).
        HitRenderer (const Patch&, double sampleRate, int soloLayer = -1);

        void start (const HitInput&);
        void render (float* left, float* right, int count);   // overwrites
        bool finished() const { return ended && fifoRead >= fifoSize; }

    private:
        void nextBlock();

        double sampleRate;
        bool solo;
        std::vector<std::unique_ptr<LayerRenderer>> layers;
        std::vector<std::unique_ptr<Effect>> sumEffects;
        OutputStage sumOutput;
        int latency = 0, silenceNeeded = 0, silent = 0;
        juce::int64 clock = 0, maxLength;
        bool ended = true;
        int fifoRead = 0, fifoSize = 0;
        std::array<float, block> bufferL {}, bufferR {};
    };
}
