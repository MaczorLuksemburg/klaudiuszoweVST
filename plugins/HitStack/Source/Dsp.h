#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstring>
#include <vector>

#if defined (__GNUC__) || defined (__clang__)
 #pragma GCC diagnostic ignored "-Wfloat-equal"
#endif

// Small building blocks shared by the effects and by the editor's response curves.
#if JUCE_INTEL
 #include <immintrin.h>
 // Functions marked with this may use AVX2 and FMA, and are only called where the processor has both (`hasAvx2`). The
 // rest of the code needs nothing newer than SSE2. One machine always takes the same way, so a hit always comes out the same.
 #if defined (__GNUC__) || defined (__clang__)
  #define HS_AVX2 __attribute__ ((target ("avx2,fma")))
 #else
  #define HS_AVX2
 #endif
#elif JUCE_ARM && defined (__ARM_NEON)
 #include <arm_neon.h>
#endif

namespace hs::dsp
{
    inline float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }
    inline float gainToDb (float g)  { return 20.0f * std::log10 (std::max (g, 1.0e-7f)); }

   #if JUCE_INTEL
   #if HITSTACK_NO_AVX2   // tests of the other way
    inline constexpr bool hasAvx2 = false;
   #else
    inline const bool hasAvx2 = juce::SystemStats::hasAVX2() && juce::SystemStats::hasFMA3();
   #endif

    HS_AVX2 inline float dotAvx2 (const float* a, const float* b, int n)
    {
        __m256 s0 = _mm256_setzero_ps(), s1 = s0;
        int i = 0;
        for (; i + 16 <= n; i += 16)
        {
            s0 = _mm256_fmadd_ps (_mm256_loadu_ps (a + i), _mm256_loadu_ps (b + i), s0);
            s1 = _mm256_fmadd_ps (_mm256_loadu_ps (a + i + 8), _mm256_loadu_ps (b + i + 8), s1);
        }
        s0 = _mm256_add_ps (s0, s1);
        __m128 s = _mm_add_ps (_mm256_castps256_ps128 (s0), _mm256_extractf128_ps (s0, 1));
        s = _mm_add_ps (s, _mm_movehl_ps (s, s));
        s = _mm_add_ss (s, _mm_shuffle_ps (s, s, 1));
        const float total = _mm_cvtss_f32 (s);
        _mm256_zeroupper();
        return total;
    }
   #endif

    // Dot product in eight lanes, so compilers vectorise it without -ffast-math (same result on every thread).
    inline float dot (const float* a, const float* b, int n)
    {
       #if JUCE_INTEL
        if (hasAvx2 && (n & 15) == 0)
            return dotAvx2 (a, b, n);
       #endif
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

    // Four floats at once, by hand where compilers don't manage it themselves.
    struct F4
    {
       #if JUCE_INTEL
        __m128 v;
        static F4 all (float x)                                  { return { _mm_set1_ps (x) }; }
        static F4 load (const float* p)                          { return { _mm_loadu_ps (p) }; }
        static F4 mask (const juce::uint32* p)                   { return { _mm_loadu_ps (reinterpret_cast<const float*> (p)) }; }
        void store (float* p) const                              { _mm_storeu_ps (p, v); }
        friend F4 operator+ (F4 a, F4 b)                         { return { _mm_add_ps (a.v, b.v) }; }
        friend F4 operator- (F4 a, F4 b)                         { return { _mm_sub_ps (a.v, b.v) }; }
        friend F4 operator* (F4 a, F4 b)                         { return { _mm_mul_ps (a.v, b.v) }; }
        static F4 choose (F4 mask, F4 yes, F4 no)                { return { _mm_or_ps (_mm_and_ps (mask.v, yes.v), _mm_andnot_ps (mask.v, no.v)) }; }
        // Everything one place further, the last value of `before` comes in at the front.
        static F4 follow (F4 before, F4 now)
        {
            const __m128 t = _mm_shuffle_ps (before.v, now.v, _MM_SHUFFLE (0, 0, 3, 3));
            return { _mm_shuffle_ps (t, now.v, _MM_SHUFFLE (2, 1, 2, 0)) };
        }
        static F4 follow (float first, F4 now)
        {
            return { _mm_move_ss (_mm_shuffle_ps (now.v, now.v, _MM_SHUFFLE (2, 1, 0, 0)), _mm_set_ss (first)) };
        }
        float last() const                                       { return _mm_cvtss_f32 (_mm_shuffle_ps (v, v, _MM_SHUFFLE (3, 3, 3, 3))); }
float sum() const
        {
            const __m128 t = _mm_add_ps (v, _mm_movehl_ps (v, v));
            return _mm_cvtss_f32 (_mm_add_ss (t, _mm_shuffle_ps (t, t, 1)));
        }
       #elif JUCE_ARM && defined (__ARM_NEON)
        float32x4_t v;
        static F4 all (float x)                                  { return { vdupq_n_f32 (x) }; }
        static F4 load (const float* p)                          { return { vld1q_f32 (p) }; }
        static F4 mask (const juce::uint32* p)                   { return { vreinterpretq_f32_u32 (vld1q_u32 (p)) }; }
        void store (float* p) const                              { vst1q_f32 (p, v); }
        friend F4 operator+ (F4 a, F4 b)                         { return { vaddq_f32 (a.v, b.v) }; }
        friend F4 operator- (F4 a, F4 b)                         { return { vsubq_f32 (a.v, b.v) }; }
        friend F4 operator* (F4 a, F4 b)                         { return { vmulq_f32 (a.v, b.v) }; }
        static F4 choose (F4 mask, F4 yes, F4 no)                { return { vbslq_f32 (vreinterpretq_u32_f32 (mask.v), yes.v, no.v) }; }
        static F4 follow (F4 before, F4 now)                     { return { vextq_f32 (before.v, now.v, 3) }; }
        static F4 follow (float first, F4 now)                   { return { vextq_f32 (vdupq_n_f32 (first), now.v, 3) }; }
        float last() const                                       { return vgetq_lane_f32 (v, 3); }
        float sum() const                                        { float p[4]; store (p); return p[0] + p[1] + p[2] + p[3]; }
       #else
        float v[4];
        static F4 all (float x)                                  { return { { x, x, x, x } }; }
        static F4 load (const float* p)                          { return { { p[0], p[1], p[2], p[3] } }; }
        static F4 mask (const juce::uint32* p)                   { return { { p[0] ? 1.0f : 0.0f, p[1] ? 1.0f : 0.0f, p[2] ? 1.0f : 0.0f, p[3] ? 1.0f : 0.0f } }; }
        void store (float* p) const                              { for (int i = 0; i < 4; ++i) p[i] = v[i]; }
        friend F4 operator+ (F4 a, F4 b)                         { for (int i = 0; i < 4; ++i) a.v[i] += b.v[i]; return a; }
        friend F4 operator- (F4 a, F4 b)                         { for (int i = 0; i < 4; ++i) a.v[i] -= b.v[i]; return a; }
        friend F4 operator* (F4 a, F4 b)                         { for (int i = 0; i < 4; ++i) a.v[i] *= b.v[i]; return a; }
        static F4 choose (F4 m, F4 yes, F4 no)                   { for (int i = 0; i < 4; ++i) no.v[i] = m.v[i] != 0.0f ? yes.v[i] : no.v[i]; return no; }
        static F4 follow (F4 before, F4 now)                     { return { { before.v[3], now.v[0], now.v[1], now.v[2] } }; }
        static F4 follow (float first, F4 now)                   { return { { first, now.v[0], now.v[1], now.v[2] } }; }
        float last() const                                       { return v[3]; }
        float sum() const                                        { float p[4]; store (p); return p[0] + p[1] + p[2] + p[3]; }
       #endif
    };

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

    // Powers and logarithms, tanh and sine without branches, so that loops over them vectorise. Right to a few 1e-7.
    inline float quickExp2 (float x)
    {
        x = std::max (-126.0f, std::min (126.0f, x));
        const int whole = (int) (x + (x < 0.0f ? -0.5f : 0.5f));
        const float f = (x - (float) whole) * 0.693147181f;
        const float y = 1.0f + f * (1.0f + f * (0.5f + f * (1.0f / 6.0f + f * (1.0f / 24.0f + f * (1.0f / 120.0f + f * (1.0f / 720.0f))))));
        return y * std::bit_cast<float> ((whole + 127) << 23);
    }

    inline float quickLog2 (float x)   // x > 0, not denormal
    {
        const int bits = std::bit_cast<int> (x), above = bits - 0x3f3504f3;   // so that the rest lies around 1
        const int exponent = above >> 23;
        const float m = std::bit_cast<float> ((above & 0x7fffff) + 0x3f3504f3), t = (m - 1.0f) / (m + 1.0f), y = t * t;
        return (float) exponent + 2.88539008f * t * (1.0f + y * (1.0f / 3.0f + y * (0.2f + y * (1.0f / 7.0f + y * (1.0f / 9.0f)))));
    }

    inline float quickGainToDb (float g) { return 6.02059991f * quickLog2 (std::max (g, 1.0e-7f)); }
    inline float quickDbToGain (float db) { return quickExp2 (db * 0.166096405f); }

    inline float softClip (float x)   // tanh
    {
        x = std::max (-7.9f, std::min (7.9f, x));
        const float y = x * x;
        const float p = ((((((-2.76076847742355e-16f * y + 2.00018790482477e-13f) * y - 8.60467152213735e-11f) * y + 5.12229709037114e-08f) * y
                            + 1.48572235717979e-05f) * y + 6.37261928875436e-04f) * y + 4.89352455891786e-03f) * x;
        const float q = ((1.19825839466702e-06f * y + 1.18534705686654e-04f) * y + 2.26843463243900e-03f) * y + 4.89352518554385e-03f;
        return p / q;
    }

    inline float sineOfTurns (float t)   // sin (2 pi t), |t| < 1e6
    {
        t -= (float) (int) t;                                       // -1 .. 1
        t = t > 0.5f ? t - 1.0f : t < -0.5f ? t + 1.0f : t;         // -0.5 .. 0.5
        t = t > 0.25f ? 0.5f - t : t < -0.25f ? -0.5f - t : t;      // the same sine in -0.25 .. 0.25
        const float x = juce::MathConstants<float>::twoPi * t, y = x * x;
        return x * (1.0f + y * (-1.0f / 6.0f + y * (1.0f / 120.0f + y * (-1.0f / 5040.0f + y * (1.0f / 362880.0f - y * (1.0f / 39916800.0f))))));
    }

    // tan (pi * share), what filters need: share = frequency / sample rate, below a half.
    inline float warp (float share) { return sineOfTurns (0.5f * share) / sineOfTurns (0.5f * share + 0.25f); }

    // Trapezoidal state-variable filter (Simper). Coefficients may change every sample.
    struct SvfCoefs
    {
        float a1 = 1.0f, a2 = 0.0f, a3 = 0.0f, m0 = 1.0f, m1 = 0.0f, m2 = 0.0f;

        enum Type { lowPass, highPass, bandPass, notch, lowShelf, bell, highShelf };

        void set (Type type, float hz, float q, float gainDb, float sampleRate)
        {
            float g = dsp::warp (juce::jlimit (5.0f, sampleRate * 0.49f, hz) / sampleRate);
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
        void process (const float* in, float* out, int count)
        {
            const auto length = data.size();
            if (length == 0)
            {
                std::memmove (out, in, (size_t) count * sizeof (float));
                return;
            }
            for (size_t left = (size_t) count; left > 0;)
            {
                const size_t n = std::min (left, length - pos);
                for (size_t i = 0; i < n; ++i)
                {
                    const float x = in[i];
                    out[i] = data[pos + i];
                    data[pos + i] = x;
                }
                if ((pos += n) == length)
                    pos = 0;
                in += n;
                out += n;
                left -= n;
            }
        }
    };

    // out[n] = the sum of w[k] * (x[n - k] + x[n - (2 * pairs - 1) + k]): a symmetric filter, many outputs at a time.
    // Reads 2 * pairs - 1 values before x.
   #if JUCE_INTEL
    HS_AVX2 inline void filterAvx2 (const float* x, float* out, int count, const float* w, int pairs)
    {
        const int far = 2 * pairs - 1;
        for (int n = 0; n < count; n += 16)   // may write past the end, see symmetricFilter
        {
            __m256 a = _mm256_setzero_ps(), b = a;
            for (int k = 0; k < pairs; ++k)
            {
                const __m256 weight = _mm256_broadcast_ss (w + k);
                const float* near = x + n - k;
                const float* other = x + n - far + k;
                a = _mm256_fmadd_ps (weight, _mm256_add_ps (_mm256_loadu_ps (near), _mm256_loadu_ps (other)), a);
                b = _mm256_fmadd_ps (weight, _mm256_add_ps (_mm256_loadu_ps (near + 8), _mm256_loadu_ps (other + 8)), b);
            }
            _mm256_storeu_ps (out + n, a);
            _mm256_storeu_ps (out + n + 8, b);
        }
        _mm256_zeroupper();
    }
   #endif

    // Both x and out need room up to the next multiple of 16.
    inline void symmetricFilter (const float* x, float* out, int count, const float* w, int pairs)
    {
       #if JUCE_INTEL
        if (hasAvx2)
        {
            filterAvx2 (x, out, count, w, pairs);
            return;
        }
       #endif
        const int far = 2 * pairs - 1;
        for (int n = 0; n < count; n += 8)
        {
            F4 a = F4::all (0.0f), b = a;
            for (int k = 0; k < pairs; ++k)
            {
                const F4 weight = F4::all (w[k]);
                const float* near = x + n - k;
                const float* other = x + n - far + k;
                a = a + weight * (F4::load (near) + F4::load (other));
                b = b + weight * (F4::load (near + 4) + F4::load (other + 4));
            }
            a.store (out + n);
            b.store (out + n + 4);
        }
    }

    // 4x oversampling in two linear-phase half-band steps each way: flat to 20.7 kHz (at 48 kHz), images and aliases from
    // 27.3 kHz on under -100 dB. Every second weight of a half-band filter is zero and the second step can be short, and
    // whole blocks are filtered at once. The renderer runs through the latency before the hit starts, so it is never heard.
    // For everything that bends a signal or multiplies it by another: up, do it on the four values per sample, down.
    class Oversampler
    {
    public:
        static constexpr int factor = 4, half = 28, latency = 2 * half, maxCount = 64;
        using Fast = std::array<float, (size_t) (factor * maxCount)>;

        // While a knob is turned and only the picture counts: one value per sample, the same delay, no filtering.
        void setRough() { perSample = 1; }
        int valuesPerSample() const { return perSample; }

        void reset()
        {
            up1.reset();
            up2.reset();
            down1.reset();
            down2.reset();
            padIn.fill (0.0f);
            padOut.fill (0.0f);
            roughIn.reset();
            roughOut.reset();
        }

        // `out`: valuesPerSample() * count values, `half` samples late.
        void up (const float* in, int count, float* out)
        {
            if (perSample == 1)
            {
                roughIn.process (in, out, count);
                return;
            }
            alignas (32) std::array<float, 2 * maxCount> two;
            up1.process (in, count, two.data());
            up2.process (two.data(), 2 * count, out);
            pad (padIn, out, 4 * count);
        }

        // Back again, another `half` samples late. Overwrites `in`.
        void down (float* in, int count, float* out)
        {
            if (perSample == 1)
            {
                roughOut.process (in, out, count);
                return;
            }
            alignas (32) std::array<float, 2 * maxCount> two;
            pad (padOut, in, 4 * count);   // makes the way through a whole number of samples
            down2.process (in, 2 * count, two.data());
            down1.process (two.data(), count, out);
        }

        static void touch() { weights<48>(); weights<16>(); }

    private:
        using Three = std::array<float, 3>;
        static void pad (Three& kept, float* x, int count)   // three values later, count >= 4
        {
            const Three next { x[count - 3], x[count - 2], x[count - 1] };
            std::memmove (x + 3, x, (size_t) (count - 3) * sizeof (float));
            std::copy (kept.begin(), kept.end(), x);
            kept = next;
        }

        struct Late : FixedDelay { explicit Late (int samples) { prepare (samples); } };

        // The weights that aren't zero, without the middle one (a half) and only one side: Kaiser, 100 dB.
        template <int n>
        static const std::array<float, (size_t) (n / 2)>& weights()
        {
            static const auto w = []
            {
                std::array<double, (size_t) n> v {};
                double sum = 0.0;
                const double beta = 10.06, reach = (double) n;   // the filter is 2n - 1 long, distances are odd
                for (int i = 0; i < n; ++i)
                {
                    const double d = 2.0 * i - (n - 1), x = juce::MathConstants<double>::pi * d * 0.5, r = d / reach;
                    v[(size_t) i] = std::sin (x) / x * besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / besselI0 (beta);
                    sum += v[(size_t) i];
                }
                std::array<float, (size_t) (n / 2)> oneSide {};
                for (size_t i = 0; i < oneSide.size(); ++i)
                    oneSide[i] = (float) (v[i] / sum);
                return oneSide;
            }();
            return w;
        }

        // A block behind the values before it.
        template <int before, int most>
        struct Line
        {
            alignas (32) std::array<float, (size_t) (before + most + 16)> data {};
            void reset() { data.fill (0.0f); }
            float* now() { return data.data() + before; }
            void next (int count) { std::memmove (data.data(), data.data() + count, (size_t) before * sizeof (float)); }
        };

        template <int n, int most>
        struct Up
        {
            Line<n, most> line;
            void reset() { line.reset(); }
            void process (const float* in, int count, float* out)
            {
                std::copy_n (in, count, line.now());
                std::array<float, (size_t) (most + 16)> between;
                symmetricFilter (line.now(), between.data(), count, weights<n>().data(), n / 2);
                const float* same = line.now() - (n / 2 - 1);
                for (int i = 0; i < count; ++i)
                {
                    out[2 * i] = between[(size_t) i];
                    out[2 * i + 1] = same[i];
                }
                line.next (count);
            }
        };

        template <int n, int most>
        struct Down
        {
            Line<n, most> odd, even;
            void reset() { odd.reset(); even.reset(); }
            void process (const float* in, int count, float* out)
            {
                float* a = odd.now();
                float* b = even.now();
                for (int i = 0; i < count; ++i)
                {
                    a[i] = in[2 * i];
                    b[i] = in[2 * i + 1];
                }
                std::array<float, (size_t) (most + 16)> sum;
                symmetricFilter (a, sum.data(), count, weights<n>().data(), n / 2);
                const float* middle = b - n / 2;
                for (int i = 0; i < count; ++i)
                    out[i] = 0.5f * (sum[(size_t) i] + middle[i]);
                odd.next (count);
                even.next (count);
            }
        };

        int perSample = factor;
        Up<48, maxCount> up1;
        Up<16, 2 * maxCount> up2;
        Down<16, 2 * maxCount> down2;
        Down<48, maxCount> down1;
        Three padIn {}, padOut {};
        Late roughIn { half }, roughOut { half };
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
        static void touch() { rows(); }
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

        // All 128 neighbours, at a pitch that isn't higher than the original: a row of weights per 1/512 of a sample, so it
        // vectorises completely. left/right point at the first one, `fraction` is the way from number 63 to number 64.
        static void readAll (const float* left, const float* right, float fraction, float& outLeft, float& outRight)
        {
            const float p = fraction * (float) rowsPerSample;
            const int i = std::min ((int) p, rowsPerSample - 1);
            const float f = p - (float) i;
            const float* r = rows().data() + (size_t) i * taps;
           #if JUCE_INTEL
            if (hasAvx2)
            {
                readAvx2 (left, right, r, f, outLeft, outRight);
                return;
            }
           #endif
            const F4 part = F4::all (f);
            F4 l1 = F4::all (0.0f), l2 = l1, r1 = l1, r2 = l1;
            for (int k = 0; k < taps; k += 8)
            {
                const F4 w1 = F4::load (r + k), w2 = F4::load (r + k + 4);
                const F4 a = w1 + (F4::load (r + taps + k) - w1) * part, b = w2 + (F4::load (r + taps + k + 4) - w2) * part;
                l1 = l1 + a * F4::load (left + k);   l2 = l2 + b * F4::load (left + k + 4);
                r1 = r1 + a * F4::load (right + k);  r2 = r2 + b * F4::load (right + k + 4);
            }
            outLeft = (l1 + l2).sum();
            outRight = (r1 + r2).sum();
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

    private:
        static constexpr int taps = 2 * halfWidth, rowsPerSample = 512;

       #if JUCE_INTEL
        HS_AVX2 static void readAvx2 (const float* left, const float* right, const float* row, float f, float& outLeft, float& outRight)
        {
            const __m256 part = _mm256_set1_ps (f);
            __m256 l1 = _mm256_setzero_ps(), l2 = l1, r1 = l1, r2 = l1;
            for (int k = 0; k < taps; k += 16)
            {
                const __m256 w1 = _mm256_loadu_ps (row + k), w2 = _mm256_loadu_ps (row + k + 8);
                const __m256 a = _mm256_fmadd_ps (_mm256_sub_ps (_mm256_loadu_ps (row + taps + k), w1), part, w1);
                const __m256 b = _mm256_fmadd_ps (_mm256_sub_ps (_mm256_loadu_ps (row + taps + k + 8), w2), part, w2);
                l1 = _mm256_fmadd_ps (a, _mm256_loadu_ps (left + k), l1);
                l2 = _mm256_fmadd_ps (b, _mm256_loadu_ps (left + k + 8), l2);
                r1 = _mm256_fmadd_ps (a, _mm256_loadu_ps (right + k), r1);
                r2 = _mm256_fmadd_ps (b, _mm256_loadu_ps (right + k + 8), r2);
            }
            // l l r r side by side, then summed up.
            const __m256 both = _mm256_hadd_ps (_mm256_add_ps (l1, l2), _mm256_add_ps (r1, r2));
            const __m128 half = _mm_add_ps (_mm256_castps256_ps128 (both), _mm256_extractf128_ps (both, 1));
            const __m128 sums = _mm_hadd_ps (half, half);
            outLeft = _mm_cvtss_f32 (sums);
            outRight = _mm_cvtss_f32 (_mm_shuffle_ps (sums, sums, 1));
            _mm256_zeroupper();
        }
       #endif

        static const std::vector<float>& rows()
        {
            static const std::vector<float> all = []
            {
                std::vector<float> v;
                const float* t = table();
                for (int i = 0; i <= rowsPerSample; ++i)
                    for (int k = 1 - halfWidth; k <= halfWidth; ++k)
                        v.push_back (t[std::abs (k * resolution - i * (resolution / rowsPerSample))]);
                return v;
            }();
            return all;
        }
    };

    enum ShapeMode { softShape, hardShape, foldShape, drawShape };

    // `curve` is only used by the drawn shape: 1025 values for |x| = 0..1.
    inline float waveshape (int mode, float x, const float* curve)
    {
        switch (mode)
        {
            case softShape: return softClip (x);
            case hardShape: return juce::jlimit (-1.0f, 1.0f, x);
            case foldShape: return sineOfTurns (0.25f * x);
            default: break;
        }
        const float a = std::min (std::abs (x), 1.0f) * 1024.0f;
        const int i = std::min ((int) a, 1023);
        const float y = curve[i] + (curve[i + 1] - curve[i]) * (a - (float) i);
        return x < 0.0f ? -y : y;
    }

    inline void waveshape (int mode, float* values, int count, const float* curve)
    {
        const auto all = [&] (auto shape) { for (int i = 0; i < count; ++i) values[i] = shape (values[i]); };
        switch (mode)
        {
            case softShape: all ([] (float x) { return softClip (x); }); break;
            case hardShape: all ([] (float x) { return std::max (-1.0f, std::min (1.0f, x)); }); break;
            case foldShape: all ([] (float x) { return sineOfTurns (0.25f * x); }); break;
            default:        all ([curve] (float x) { return waveshape (drawShape, x, curve); }); break;
        }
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
