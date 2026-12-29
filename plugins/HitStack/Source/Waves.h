#pragma once

#include <array>
#include <vector>

// Generated layers: the shapes that FM and AM like to be fed with, and noise.
// They are worked out while they play instead of being resampled from a file, so they are free of aliasing and as bright as they
// can be at any pitch, and their length has nothing to do with their pitch.
namespace hs
{
    enum class Wave { none, sine, triangle, square, saw, white, pink, brown };   // saved in projects: only ever add at the end
    constexpr int numWaves = 8;
    const char* waveName (Wave);
    inline bool isNoise (Wave w) { return w >= Wave::white; }

    // One cycle of a shape. Every shape starts at 0 and goes up. Peaks reach about 1.
    class Tone
    {
    public:
        explicit Tone (Wave);   // tables are made once per process: not on the audio thread

        // How bright it may be: `harmonics` = how many fit below half the sample rate. In between two tables it blends, so a
        // moving pitch doesn't step, and what reaches the top fades out.
        struct Level { int table = -1; float part = 0.0f; };
        static Level levelFor (float harmonics);
        float at (double turns, Level) const;

    private:
        const struct ToneTables* tables = nullptr;   // null for the sine
    };

    // Noise that repeats after `size` samples (2.7 s at 48 kHz) without a seam. The same on every machine and for every hit.
    struct Noise
    {
        static constexpr int size = 1 << 17;
        std::vector<float> left, right;
        static const Noise& get (Wave);   // made once per process: not on the audio thread
    };
}
