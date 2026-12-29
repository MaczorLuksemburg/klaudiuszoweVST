#pragma once

#include "Renderer.h"

namespace hs
{
    // The rendered view of one layer (or of the sum) shown behind the envelope.
    struct Preview
    {
        std::vector<float> left, right;
        Peaks peaks;
        double sampleRate = 48000.0;
        int layer = -1;
        bool complete = false;   // false: still being drawn from the left, or a draft
        Traces traces;           // of this layer's (or the sum's) blocks
    };

    using PreviewPtr = std::shared_ptr<const Preview>;

    struct PreviewJob
    {
        PatchPtr patch;
        int layer = -1;
        HitInput input;                      // without the length of the note
        double visibleMs = 1.0e9, gateMs = -1.0;
    };

    // Makes the picture in small slices, so it moves on with every frame however long the sound is. While knobs are turned it
    // draws drafts of what is on screen: no oversampling, simple interpolation. The real thing follows when they rest.
    // Zoomed out far enough, drafts of long sounds take only every second or fourth sample (`strideFor`); how far that is from the
    // exact picture is checked each time one follows, and where it shows (bright sounds through filters) it isn't done again.
    // What comes into the block that is being turned is kept, so everything before it is worked out only once.
    // One thread at a time.
    class PreviewMaker
    {
    public:
        void begin (const PreviewJob&, double sampleRate, bool draft);
        bool step (double milliseconds);         // true: this pass is over
        PreviewPtr picture();                    // as it is now: new from the left, what was there before behind it

        bool isRunning() const { return run != nullptr; }
        bool isDraft() const { return drafting; }
        void giveUp();                           // something newer has come; it will be drafted
        double expectedMs (const PreviewJob&, double sampleRate, bool draft);
        int stride() const { return every; }     // of the last draft
        int maxStride = 4;                       // tests

    private:
        struct Front                             // what comes into a block, and for which sound that holds
        {
            Layer layer;                         // with the blocks that are on
            std::vector<Layer> others;           // the rest, when a block listens to them
            HitInput input;
            double rate = 0.0;
            int ahead = 0;
            size_t covers = 0;                   // samples of the sound
            Prefix prefix;
        };

        struct Run
        {
            std::unique_ptr<HitRenderer> renderer;
            Traces traces;
            Front next;
            bool recording = false;
            size_t position = 0, end = 0;
            int from = -1;                       // the block it starts at, -1 = at the sample
            double spent = 0.0;
        };

        int strideFor (const PreviewJob&, double sampleRate);
        std::vector<float> outline (double samples) const;
        static int sameBlocks (const Front&, const Front&);
        static Front describe (const PreviewJob&, double sampleRate);
        bool holds (const Front& kept, const Front& wanted, size_t samples) const;
        double costFrom (int block, size_t blocks, bool draft) const;

        std::unique_ptr<Run> run;
        bool drafting = false;
        int every = 1;                           // a draft's samples stand for this many
        int trusted = 4;                         // the most that has looked right with these blocks
        std::vector<float> sketch;               // the shape of the last draft, of `sketched`
        PatchPtr sketched, running;
        double sketchedSamples = 0.0;
        int sketchedEvery = 1;
        Preview canvas;
        std::array<std::shared_ptr<Preview>, 4> copies;
        Front fronts[2];                         // of exact passes, of drafts
        Front last;                              // `layer` and `others` of the last pass
        int turned = -1;                         // the block where the last change was
        std::map<int, double> costs[2];          // ms per pass, by the block it started at
    };
}
