#include "Waves.h"
#include "Dsp.h"

#include <cmath>

namespace hs
{
    const char* waveName (Wave w)
    {
        static const char* const names[] { "File", "Sine", "Triangle", "Square", "Saw", "White noise", "Pink noise", "Brown noise" };
        return names[(size_t) w];
    }

    //==============================================================================
    // A table for every quarter of an octave: number k holds the harmonics up to 2^(k / 4), in a cycle that is long enough to be
    // read with four points.
    struct ToneTables
    {
        static constexpr int perOctave = 4, count = 10 * perOctave + 1, longest = 1 << 14;
        struct Table { std::vector<float> cycle; int size = 0; };   // with one value before the cycle and two after it
        std::array<Table, (size_t) count> tables;

        explicit ToneTables (Wave w)
        {
            std::vector<float> sine ((size_t) longest);
            for (int i = 0; i < longest; ++i)
                sine[(size_t) i] = (float) std::sin (juce::MathConstants<double>::twoPi * i / longest);

            std::vector<double> sum ((size_t) longest, 0.0);
            int done = 0;
            for (int k = 0; k < count; ++k)
            {
                const int most = (int) std::floor (std::exp2 ((double) k / perOctave) + 1.0e-9);
                for (int h = done + 1; h <= most; ++h)
                    if (const double level = harmonic (w, h); level != 0.0)
                        for (int i = 0; i < longest; ++i)
                            sum[(size_t) i] += level * sine[(size_t) ((h * i) & (longest - 1))];
                done = most;

                auto& t = tables[(size_t) k];
                t.size = juce::jlimit (512, longest, juce::nextPowerOfTwo (16 * most));
                t.cycle.resize ((size_t) t.size + 3);
                const int step = longest / t.size;
                for (int i = -1; i <= t.size + 1; ++i)
                    t.cycle[(size_t) (i + 1)] = (float) sum[(size_t) ((i * step) & (longest - 1))];
            }
        }

        static double harmonic (Wave w, int h)
        {
            constexpr double pi = juce::MathConstants<double>::pi;
            const bool odd = h % 2 == 1;
            switch (w)
            {
                case Wave::saw:      return (odd ? 2.0 : -2.0) / (pi * h);
                case Wave::square:   return odd ? 4.0 / (pi * h) : 0.0;
                case Wave::triangle: return odd ? (h % 4 == 1 ? 8.0 : -8.0) / (pi * pi * h * h) : 0.0;
                case Wave::none: case Wave::sine: case Wave::white: case Wave::pink: case Wave::brown: break;
            }
            return h == 1 ? 1.0 : 0.0;
        }

        float read (int k, double cycle) const   // cycle in 0..1
        {
            const auto& t = tables[(size_t) k];
            const double p = cycle * t.size;
            const int i = std::min ((int) p, t.size - 1);
            const float f = (float) (p - i);
            const float* d = t.cycle.data() + i;
            return d[1] + 0.5f * f * (d[2] - d[0] + f * (2.0f * d[0] - 5.0f * d[1] + 4.0f * d[2] - d[3] + f * (3.0f * (d[1] - d[2]) + d[3] - d[0])));
        }
    };

    Tone::Tone (Wave w)
    {
        if (w == Wave::triangle)    { static const ToneTables t (w); tables = &t; }
        else if (w == Wave::square) { static const ToneTables t (w); tables = &t; }
        else if (w == Wave::saw)    { static const ToneTables t (w); tables = &t; }
    }

    Tone::Level Tone::levelFor (float harmonics)
    {
        if (harmonics <= 1.0f)
            return {};
        const float k = (float) ToneTables::perOctave * dsp::quickLog2 (harmonics);
        const int table = std::min ((int) k, ToneTables::count - 1);
        return { table, std::min (1.0f, k - (float) table) };
    }

    float Tone::at (double turns, Level level) const
    {
        if (level.table < 0)
            return 0.0f;
        const double cycle = turns - std::floor (turns);
        if (tables == nullptr)
            return (level.table == 0 ? level.part : 1.0f) * dsp::sineOfTurns ((float) cycle);
        const float full = tables->read (level.table, cycle);
        if (level.part >= 1.0f)
            return full;
        const float below = level.table == 0 ? 0.0f : tables->read (level.table - 1, cycle);
        return below + (full - below) * level.part;
    }

    //==============================================================================
    namespace
    {
        Noise makeNoise (Wave w)
        {
            Noise n;
            juce::uint64 state = 0x5eed0f0157ac4ull;
            const auto random = [&state]   // splitmix64: -1..1
            {
                juce::uint64 z = (state += 0x9e3779b97f4a7c15ull);
                z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
                z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
                return (double) (juce::int64) (z ^ (z >> 31)) / 9223372036854775808.0;
            };
            for (auto* side : { &n.left, &n.right })
            {
                std::vector<double> white ((size_t) Noise::size), out (white.size());
                for (auto& x : white)
                    x = random();
                if (w == Wave::white)
                    out = white;
                else
                {
                    // The filter goes round the loop twice: by the second time it has forgotten how it started, so the end meets the start.
                    double b[7] {}, brown = 0.0;
                    for (int round = 0; round < 2; ++round)
                        for (size_t i = 0; i < white.size(); ++i)
                        {
                            const double x = white[i];
                            if (w == Wave::brown)
                                out[i] = brown = 0.9975 * brown + x;   // -6 dB per octave from about 20 Hz on
                            else                                       // -3 dB per octave (Paul Kellet's filter)
                            {
                                b[0] = 0.99886 * b[0] + x * 0.0555179;
                                b[1] = 0.99332 * b[1] + x * 0.0750759;
                                b[2] = 0.96900 * b[2] + x * 0.1538520;
                                b[3] = 0.86650 * b[3] + x * 0.3104856;
                                b[4] = 0.55000 * b[4] + x * 0.5329522;
                                b[5] = -0.7616 * b[5] - x * 0.0168980;
                                out[i] = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + x * 0.5362;
                                b[6] = x * 0.115926;
                            }
                        }
                }
                double mean = 0.0, peak = 0.0;
                for (double x : out)
                    mean += x / (double) Noise::size;
                for (double x : out)
                    peak = std::max (peak, std::abs (x - mean));
                side->reserve (out.size());
                for (double x : out)
                    side->push_back ((float) ((x - mean) / peak));
            }
            return n;
        }
    }

    const Noise& Noise::get (Wave w)
    {
        if (w == Wave::pink)  { static const Noise n = makeNoise (w); return n; }
        if (w == Wave::brown) { static const Noise n = makeNoise (w); return n; }
        static const Noise n = makeNoise (Wave::white);
        return n;
    }
}
