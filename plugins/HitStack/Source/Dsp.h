#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>
#include <complex>
#include <vector>

#if defined (__GNUC__) || defined (__clang__)
 #pragma GCC diagnostic ignored "-Wfloat-equal"
#endif

// Small building blocks shared by the effects and by the editor's response curves.
#if JUCE_INTEL
 #include <emmintrin.h>
#endif

namespace hs::dsp
{
    inline float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }
    inline float gainToDb (float g)  { return 20.0f * std::log10 (std::max (g, 1.0e-7f)); }

    // Dot product in eight lanes, so compilers vectorise it without -ffast-math (same result on every thread).
    inline float dot (const float* a, const float* b, int n)
    {
        std::array<float, 8> sums {};
        int i = 0;
        for (; i + 8 <= n; i += 8)
            for (int k = 0; k < 8; ++k)
                sums[(size_t) k] += a[i + k] * b[i + k];
        float total = 0.0f;
        for (float s : sums)
            total += s;
        for (; i < n; ++i)
            total += a[i] * b[i];
        return total;
    }

    inline double besselI0 (double x)
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            term *= (x * 0.5 / k) * (x * 0.5 / k);
            sum += term;
        }
        return sum;
    }

    // Trapezoidal state-variable filter (Simper). Coefficients may change every sample.
    struct SvfCoefs
    {
        float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f, m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;

        enum Type { lowPass, highPass, bandPass, notch, lowShelf, bell, highShelf };

        void set (Type type, float hz, float q, float gainDb, float sampleRate)
        {
            float g = std::tan (juce::MathConstants<float>::pi * juce::jlimit (5.0f, sampleRate * 0.49f, hz) / sampleRate);
            float k = 1.0f / q;
            const float A = type >= lowShelf ? std::pow (10.0f, gainDb * 0.025f) : 1.0f;
            if (type == lowShelf)  g /= std::sqrt (A);
            if (type == highShelf) g *= std::sqrt (A);
            if (type == bell)      k /= A;

            a1 = 1.0f / (1.0f + g * (g + k));
            a2 = g * a1;
            a3 = g * a2;
            switch (type)
            {
                case lowPass:   m0 = 0.0f;  m1 = 0.0f;               m2 = 1.0f;             break;
                case highPass:  m0 = 1.0f;  m1 = -k;                 m2 = -1.0f;            break;
                case bandPass:  m0 = 0.0f;  m1 = k;                  m2 = 0.0f;             break;
                case notch:     m0 = 1.0f;  m1 = -k;                 m2 = 0.0f;             break;
                case lowShelf:  m0 = 1.0f;  m1 = k * (A - 1.0f);     m2 = A * A - 1.0f;     break;
                case bell:      m0 = 1.0f;  m1 = k * (A * A - 1.0f); m2 = 0.0f;             break;
                case highShelf: m0 = A * A; m1 = k * (1.0f - A) * A; m2 = 1.0f - A * A;     break;
            }
        }

        // Magnitude at a frequency, for the editor (bilinear, like the filter itself).
        static float magnitude (Type type, float hz, float q, float gainDb, float sampleRate, float at)
        {
            using C = std::complex<double>;
            const auto warp = [sampleRate] (float f)
            { return std::tan (juce::MathConstants<double>::pi * juce::jlimit (5.0, sampleRate * 0.49, (double) f) / sampleRate); };
            const double A = type >= lowShelf ? std::pow (10.0, gainDb / 40.0) : 1.0;
            double g = warp (hz), k = 1.0 / q;
            if (type == lowShelf)  g /= std::sqrt (A);
            if (type == highShelf) g *= std::sqrt (A);
            if (type == bell)      k /= A;
            const C s = C (0.0, warp (at)) / g;
            const C den = s * s + k * s + 1.0;
            C num;
            switch (type)
            {
                case lowPass:   num = 1.0;                                    break;
                case highPass:  num = s * s;                                  break;
                case bandPass:  num = k * s;                                  break;
                case notch:     num = s * s + 1.0;                            break;
                case lowShelf:  num = s * s + k * A * s + A * A;              break;
                case bell:      num = s * s + k * A * A * s + 1.0;            break;
                case highShelf: num = A * A * s * s + k * A * s + 1.0;        break;
            }
            return (float) std::abs (num / den);
        }
    };

    struct Svf
    {
        float ic1 = 0.0f, ic2 = 0.0f;
        void reset() { ic1 = ic2 = 0.0f; }

        float process (float x, const SvfCoefs& c)
        {
            const float v3 = x - ic2;
            const float v1 = c.a1 * ic1 + c.a2 * v3;
            const float v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
            ic1 = 2.0f * v1 - ic1;
            ic2 = 2.0f * v2 - ic2;
            return c.m0 * x + c.m1 * v1 + c.m2 * v2;
        }
    };

    // Whole-sample delay with a fixed length.
    struct FixedDelay
    {
        std::vector<float> data;
        size_t pos = 0;
        void prepare (int length) { data.assign ((size_t) juce::jmax (0, length), 0.0f); pos = 0; }
        void reset() { std::fill (data.begin(), data.end(), 0.0f); pos = 0; }
        float process (float x)
        {
            if (data.empty())
                return x;
            const float y = data[pos];
            data[pos] = x;
            if (++pos == data.size())
                pos = 0;
            return y;
        }
    };

    // Stands in for the oversampler while a knob is turned and only the picture counts: same delay, no filtering.
    struct Undersampler
    {
        FixedDelay before, after;
        void prepare (int latency) { before.prepare (latency / 2); after.prepare (latency - latency / 2); }
        void reset() { before.reset(); after.reset(); }
        template <typename Shape>
        float process (float x, Shape&& shape) { return after.process (shape (before.process (x))); }
    };

    // 4x linear-phase oversampling: 193-tap Kaiser FIR up and down, 48 samples of latency in total (which the
    // renderer runs through before the hit starts, so it is never heard).
    class Oversampler
    {
    public:
        static constexpr int factor = 4, taps = 193, latency = (taps - 1) / factor, phaseTaps = 49;

        void reset()
        {
            in.fill (0.0f);
            out.fill (0.0f);
            inPos = outPos = 0;
        }

        template <typename Shape>
        float process (float x, Shape&& shape)
        {
            const auto& k = kernel();

            if (--inPos < 0) inPos = phaseTaps - 1;
            in[(size_t) inPos] = in[(size_t) (inPos + phaseTaps)] = x;

            for (int phase = 0; phase < factor; ++phase)
            {
                const float up = dot (k.phases[(size_t) phase].data(), in.data() + inPos, phaseTaps);
                if (--outPos < 0) outPos = taps - 1;
                out[(size_t) outPos] = out[(size_t) (outPos + taps)] = shape (up);

                // The sample that completes the output sits at the first phase: total delay is exactly 48.
                if (phase == 0)
                    result = dot (k.full.data(), out.data() + outPos, taps);
            }
            return result;
        }

    private:
        struct Kernel
        {
            std::array<std::array<float, phaseTaps>, factor> phases {};
            std::array<float, taps> full {};

            Kernel()
            {
                std::array<double, taps> h {};
                double sum = 0.0;
                constexpr double beta = 7.5, cutoff = 0.485 / factor;   // of the oversampled rate
                for (int i = 0; i < taps; ++i)
                {
                    const double t = i - (taps - 1) / 2;
                    const double r = t / ((taps - 1) / 2.0);
                    const double sinc = t == 0.0 ? 2.0 * cutoff
                                                 : std::sin (2.0 * juce::MathConstants<double>::pi * cutoff * t)
                                                       / (juce::MathConstants<double>::pi * t);
                    h[(size_t) i] = sinc * besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / besselI0 (beta);
                    sum += h[(size_t) i];
                }
                for (int i = 0; i < taps; ++i)
                {
                    full[(size_t) i] = (float) (h[(size_t) i] / sum);
                    phases[(size_t) (i % factor)][(size_t) (i / factor)] = (float) (h[(size_t) i] / sum * factor);
                }
            }
        };

        static const Kernel& kernel()
        {
            static const Kernel k;
            return k;
        }

        std::array<float, phaseTaps * 2> in {};
        std::array<float, taps * 2> out {};
        int inPos = 0, outPos = 0;
        float result = 0.0f;
    };

    // Windowed-sinc table for reading a sample at any position and speed. Playing faster than 1x widens the
    // kernel, so nothing folds back above Nyquist.
    class SincTable
    {
    public:
        static constexpr int halfWidth = 24, resolution = 512;

        static float at (float x)   // x in zero crossings, |x| <= halfWidth
        {
            const float p = std::abs (x) * (float) resolution;
            const int i = (int) p;
            const auto& t = table();
            if (i >= halfWidth * resolution)
                return 0.0f;
            return t[(size_t) i] + (t[(size_t) i + 1] - t[(size_t) i]) * (p - (float) i);
        }

        static void touch() { table(); rows(); }

        // The value between samples: `x` points at the first of 2 * halfWidth neighbours in a row, the place looked for lies
        // `fraction` after the middle one (number halfWidth - 1). Same kernel as at(), arranged so that it vectorises.
        static float read (const float* x, float fraction)
        {
            const float p = fraction * (float) resolution;
            const int i = std::min ((int) p, resolution - 1);
            const float* r = rows().data() + (size_t) i * taps;
            const float a = dot (x, r, taps), b = dot (x, r + taps, taps);
            return a + (b - a) * (p - (float) i);
        }

    private:
        static constexpr int taps = 2 * halfWidth;
        static const std::vector<float>& rows()   // one row of weights per fraction
        {
            static const std::vector<float> t = []
            {
                std::vector<float> v;
                for (int i = 0; i <= resolution; ++i)
                    for (int k = 1 - halfWidth; k <= halfWidth; ++k)
                        v.push_back (at ((float) k - (float) i / (float) resolution));
                return v;
            }();
            return t;
        }

        static const std::vector<float>& table()
        {
            static const std::vector<float> t = []
            {
                std::vector<float> v ((size_t) (halfWidth * resolution + 2), 0.0f);
                for (int i = 0; i <= halfWidth * resolution; ++i)
                {
                    const double x = (double) i / resolution, r = x / halfWidth;
                    const double sinc = i == 0 ? 1.0 : std::sin (juce::MathConstants<double>::pi * x) / (juce::MathConstants<double>::pi * x);
                    v[(size_t) i] = (float) (sinc * besselI0 (8.0 * std::sqrt (std::max (0.0, 1.0 - r * r))) / besselI0 (8.0));
                }
                return v;
            }();
            return t;
        }
    };

    // The kernel samples are pitched with: 128 points, closing just below half the sample rate. Mirror images and
    // aliasing stay under -100 dB (48 points closing right at half the rate let -20 dB through near the top).
    class PitchKernel
    {
    public:
        static constexpr int halfWidth = 64, resolution = 1024;
        static const float* table()
        {
            static const std::vector<float> t = []
            {
                std::vector<float> v ((size_t) ((halfWidth + 4) * resolution), 0.0f);   // zeros at the end, so nobody has to check
                constexpr double cutoff = 0.955, beta = 9.5;
                double sum = 0.0;
                for (int i = 0; i <= halfWidth * resolution; ++i)
                {
                    const double x = (double) i / resolution, r = x / halfWidth, y = juce::MathConstants<double>::pi * cutoff * x;
                    v[(size_t) i] = (float) (cutoff * (i == 0 ? 1.0 : std::sin (y) / y) * besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / besselI0 (beta));
                }
                for (int k = -halfWidth; k <= halfWidth; ++k)
                    sum += v[(size_t) (std::abs (k) * resolution)];
                for (auto& x : v)
                    x = (float) (x / sum);
                return v;
            }();
            return t.data();
        }

        // Up to 2 * maxReach neighbours. left/right point at the first of them, `x` is its place from the wanted moment (so
        // negative), `squeeze` below 1 lowers the cutoff when going up in pitch.
        static constexpr int maxReach = 1024;
        static void read (const float* left, const float* right, int count, float x, float squeeze, float& outLeft, float& outRight)
        {
            const float* t = table();
            const float scale = squeeze * (float) resolution;
            int k = 0;
            float l = 0.0f, r = 0.0f;
           #if JUCE_INTEL
            const __m128 step = _mm_set1_ps (4.0f), scale4 = _mm_set1_ps (scale), sign = _mm_set1_ps (-0.0f);
            __m128 at = _mm_add_ps (_mm_set1_ps (x), _mm_setr_ps (0.0f, 1.0f, 2.0f, 3.0f)), sumL = _mm_setzero_ps(), sumR = _mm_setzero_ps();
            for (; k + 4 <= count; k += 4)
            {
                const __m128 p = _mm_mul_ps (_mm_andnot_ps (sign, at), scale4);
                const __m128i i = _mm_cvttps_epi32 (p);
                alignas (16) int index[4];
                _mm_store_si128 (reinterpret_cast<__m128i*> (index), i);
                const __m128 ab = _mm_loadh_pi (_mm_loadl_pi (_mm_setzero_ps(), reinterpret_cast<const __m64*> (t + index[0])), reinterpret_cast<const __m64*> (t + index[1]));
                const __m128 cd = _mm_loadh_pi (_mm_loadl_pi (_mm_setzero_ps(), reinterpret_cast<const __m64*> (t + index[2])), reinterpret_cast<const __m64*> (t + index[3]));
                const __m128 here = _mm_shuffle_ps (ab, cd, _MM_SHUFFLE (2, 0, 2, 0)), next = _mm_shuffle_ps (ab, cd, _MM_SHUFFLE (3, 1, 3, 1));
                const __m128 w = _mm_add_ps (here, _mm_mul_ps (_mm_sub_ps (next, here), _mm_sub_ps (p, _mm_cvtepi32_ps (i))));
                sumL = _mm_add_ps (sumL, _mm_mul_ps (w, _mm_loadu_ps (left + k)));
                sumR = _mm_add_ps (sumR, _mm_mul_ps (w, _mm_loadu_ps (right + k)));
                at = _mm_add_ps (at, step);
            }
            alignas (16) float parts[8];
            _mm_store_ps (parts, sumL);
            _mm_store_ps (parts + 4, sumR);
            l = parts[0] + parts[1] + parts[2] + parts[3];
            r = parts[4] + parts[5] + parts[6] + parts[7];
           #endif
            for (; k < count; ++k)
            {
                const float p = std::abs (x + (float) k) * scale;
                const int i = (int) p;
                const float w = t[i] + (t[i + 1] - t[i]) * (p - (float) i);
                l += w * left[k];
                r += w * right[k];
            }
            outLeft = l * squeeze;
            outRight = r * squeeze;
        }
    };

    enum ShapeMode { softShape, hardShape, foldShape, drawShape };

    // `curve` is only used by the drawn shape: 1025 values for |x| = 0..1.
    inline float waveshape (int mode, float x, const float* curve)
    {
        switch (mode)
        {
            case softShape: return std::tanh (x);
            case hardShape: return juce::jlimit (-1.0f, 1.0f, x);
            case foldShape: return std::sin (juce::MathConstants<float>::halfPi * x);
            default: break;
        }
        const float a = std::min (std::abs (x), 1.0f) * 1024.0f;
        const int i = std::min ((int) a, 1023);
        const float y = curve[i] + (curve[i + 1] - curve[i]) * (a - (float) i);
        return x < 0.0f ? -y : y;
    }

    // Static gain (dB, <= 0) of the compressor with its 6 dB soft knee.
    inline float compressorGain (float levelDb, float threshold, float ratio)
    {
        constexpr float knee = 6.0f;
        const float slope = 1.0f / ratio - 1.0f, over = levelDb - threshold;
        if (over <= -knee * 0.5f) return 0.0f;
        if (over >= knee * 0.5f)  return slope * over;
        return slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
    }

    inline float filterQ (float resonance) { return 0.5f * std::pow (40.0f, resonance * 0.01f); }
}
