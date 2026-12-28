#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

// Time stretching for one-shots. The whole sample is there from the start, so unlike a streaming stretcher this one
// reads it wherever it likes: no latency, and the attack comes out as it went in. It only changes time. Pitch is done
// afterwards by the resampler, which is why pitch envelopes stay exact to the sample.
namespace hs
{
    // Complex FFT with the two parts in separate arrays, sizes 2^n. Stateless apart from its tables: any thread, no locks.
    class Fft
    {
    public:
        static const Fft& get (int order);
        void run (float* re, float* im, float* workRe, float* workIm) const;   // forward, in place
        int size() const { return n; }

    private:
        explicit Fft (int order);
        int n;
        std::vector<float> cosines, sines;
    };

    // Where new sounds start in a sample (peaks of the rise in level, over all frequencies). In samples, ascending.
    std::vector<int> findOnsets (const float* left, const float* right, int length, double sampleRate);

    class Stretcher
    {
    public:
        // clean: attacks kept as they are, bass, middle and highs each with a window that suits them. smooth: longer
        // windows and no attacks, for pads and tails. grains: overlapping pieces, audible on purpose.
        enum Kind { clean, smooth, grainShort, grainLong };

        Stretcher (Kind, double sourceRate);

        // Plays `length` samples from left/right, backwards if `reverse` (from the last one). `onsets` stays with the
        // caller; its times count from `firstOnset` samples before `left`.
        void start (const float* left, const float* right, int length, bool reverse, const std::vector<int>& onsets, int firstOnset);

        // Makes the output ready up to `until`. At output time `now` the sound should be at `source`, moving on by
        // `rate` source samples per output sample.
        void produce (double until, double now, double source, double rate);

        // The output, by time & mask(). Times from -reach() to the last `until` + reach() are there.
        const float* output (int channel) const { return ring[channel].data(); }
        int mask() const { return ringSize - 1; }
        static constexpr int margin = 2048;

    private:
        struct Band
        {
            int size = 0, hop = 0, order = 0;
            struct Tables;
            std::shared_ptr<const Tables> tables;       // window and the band's share of each bin, the same for everyone
            std::vector<float> lastRe[2], lastIm[2];    // the frame before, as it was put out
            int64_t next = 0;                           // frame number
            double lockSource = 0.0, lockTime = 0.0, offset = 0.0, lastSource = 0.0;
            bool locked = false;
            size_t onset = 0;
        };

        void prepareBand (Band&, int size, float low, float high, double rate);
        void frame (Band&, double now, double source, double rate);
        void grain (double now, double source, double rate);
        void makeRoom (int64_t until);
        void fetch (const Band&, double centre, std::vector<float>* re, std::vector<float>* im);
        float at (int channel, int64_t i) const
        {
            if (i < 0 || i >= length)
                return 0.0f;
            return data[channel][reverse ? length - 1 - i : i];
        }

        Kind kind;
        const float* data[2] {};
        int64_t length = 0;
        bool reverse = false;
        const std::vector<int>* starts = nullptr;       // attacks to keep; null when there are none
        int startOffset = 0;
        std::vector<Band> bands;
        int grainSize = 0;
        int64_t nextGrain = 0;
        std::vector<float> ring[2];
        int ringSize = 0;
        int64_t cleared = 0;
        std::vector<float> re, im, workRe, workIm, nowRe[2], nowIm[2], thenRe[2], thenIm[2], energy;
    };
}
