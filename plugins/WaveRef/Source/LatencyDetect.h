#pragma once

#include "TrackData.h"

#include <juce_dsp/juce_dsp.h>

namespace waveref::latency
{
    // How far the reference has to move to line up with what the plugin hears.
    //
    // A DAW delays the tracks that have less plugin latency than the slowest one (plugin delay compensation) but
    // tells the master bus plugins nothing about it: the position they are given is ahead of the audio they receive.
    // WaveRef plays the reference at that position, so with a big project the reference runs ahead of the mix. The
    // way out is to measure: record a few seconds of the incoming mix, correlate it with the reference around the
    // place where it was playing and read the offset off the peak.
    struct Result
    {
        bool ok = false;
        double shiftSamples = 0.0;   // later (positive) or earlier (negative) than where the reference was playing
        float strength = 0.0f;       // best correlation peak / the rms of the rest, a few units for chance
        float ambiguity = 0.0f;      // second best peak / best (near 1: the section repeats itself)
        juce::String problem;        // what went wrong when !ok
    };

    namespace detail
    {
        // 4th order Butterworth low-pass as two biquads, in double precision.
        struct LowPass4
        {
            double b0[2] {}, b1[2] {}, b2[2] {}, a1[2] {}, a2[2] {}, z1[2] {}, z2[2] {};

            void setup (double cutoff, double rate)
            {
                constexpr double q[2] { 0.5411961, 1.3065630 };

                for (int i = 0; i < 2; ++i)
                {
                    const double w0 = juce::MathConstants<double>::twoPi * cutoff / rate;
                    const double alpha = std::sin (w0) / (2.0 * q[i]), c = std::cos (w0), a0 = 1.0 + alpha;
                    b0[i] = (1.0 - c) * 0.5 / a0;
                    b1[i] = (1.0 - c) / a0;
                    b2[i] = b0[i];
                    a1[i] = -2.0 * c / a0;
                    a2[i] = (1.0 - alpha) / a0;
                }
            }

            double process (double x)
            {
                for (int i = 0; i < 2; ++i)
                {
                    const double y = b0[i] * x + z1[i];
                    z1[i] = b1[i] * x - a1[i] * y + z2[i];
                    z2[i] = b2[i] * x - a2[i] * y;
                    x = y;
                }

                return x;
            }
        };

        // `count` samples of `fetch(start + i)`, low-passed and thinned by `factor`.
        template <typename Fetch>
        std::vector<float> decimated (Fetch&& fetch, int64_t start, int64_t count, int factor, double rate)
        {
            LowPass4 filter;
            filter.setup (0.4 * rate / (double) factor, rate);

            std::vector<float> out ((size_t) (count / factor));
            constexpr int64_t warmUp = 2048;

            for (int64_t i = -warmUp; i < count; ++i)
            {
                const double y = filter.process ((double) fetch (start + i));

                if (i >= 0 && i % factor == 0 && (size_t) (i / factor) < out.size())
                    out[(size_t) (i / factor)] = (float) y;
            }

            return out;
        }

        struct Peak
        {
            bool valid = false;
            int lag = 0;                // r[n + lag] ~ m[n]
            double fraction = 0.0;      // parabolic refinement, -0.5 .. 0.5
            float strength = 0.0f, ambiguity = 0.0f;
        };

        // Cross-correlation of `mix` against `ref` (r[n + lag] ~ m[n]) between lowHz and highHz, with the spectrum
        // whitened (PHAT, a bit short of fully) so that broadband attacks decide the peak, not the bass cycles.
        inline Peak correlate (const std::vector<float>& ref, const std::vector<float>& mix, double rate,
                               double lowHz, double highHz, int exclusion)
        {
            Peak peak;
            const int lengthR = (int) ref.size(), lengthM = (int) mix.size();

            if (lengthM < 16 || lengthR <= lengthM)
                return peak;

            int order = 1;
            while ((1 << order) < lengthR)
                ++order;

            const size_t size = (size_t) 1 << order;
            juce::dsp::FFT fft (order);
            using Complex = juce::dsp::Complex<float>;
            std::vector<Complex> inA (size), inB (size), spectrumA (size), spectrumB (size), cross (size), out (size);

            for (int i = 0; i < lengthR; ++i)
                inA[(size_t) i] = Complex (ref[(size_t) i], 0.0f);

            for (int i = 0; i < lengthM; ++i)
                inB[(size_t) i] = Complex (mix[(size_t) i], 0.0f);

            fft.perform (inA.data(), spectrumA.data(), false);
            fft.perform (inB.data(), spectrumB.data(), false);

            constexpr float gamma = 0.8f;
            double meanMagnitude = 0.0;
            int bins = 0;

            for (size_t k = 0; k < size; ++k)
            {
                const double f = (double) std::min (k, size - k) * rate / (double) size;

                if (f < lowHz || f > highHz)
                {
                    cross[k] = Complex();
                    continue;
                }

                cross[k] = spectrumA[k] * std::conj (spectrumB[k]);
                meanMagnitude += std::pow (std::abs (cross[k]), gamma);
                ++bins;
            }

            if (bins == 0 || meanMagnitude <= 0.0)
                return peak;

            const float floorValue = (float) (0.01 * meanMagnitude / bins);

            for (size_t k = 0; k < size; ++k)
                if (cross[k] != Complex())
                    cross[k] /= std::pow (std::abs (cross[k]), gamma) + floorValue;

            fft.perform (cross.data(), out.data(), true);

            const int lags = lengthR - lengthM + 1;
            int best = 0;
            float bestValue = -1.0e30f;

            for (int k = 0; k < lags; ++k)
                if (out[(size_t) k].real() > bestValue)
                {
                    bestValue = out[(size_t) k].real();
                    best = k;
                }

            if (bestValue <= 0.0f)
                return peak;

            double sumSquares = 0.0;
            int counted = 0;
            float second = 0.0f;

            for (int k = 0; k < lags; ++k)
            {
                const int distance = std::abs (k - best);

                if (distance > exclusion)
                {
                    const float v = out[(size_t) k].real();
                    sumSquares += (double) v * v;
                    ++counted;

                    if (distance > 2 * exclusion)
                        second = std::max (second, v);
                }
            }

            if (counted == 0)
                return peak;

            const double rms = std::sqrt (sumSquares / counted);
            peak.valid = true;
            peak.lag = best;
            peak.strength = rms > 0.0 ? (float) (bestValue / rms) : 0.0f;
            peak.ambiguity = second / bestValue;

            if (best > 0 && best + 1 < lags)
            {
                const double y0 = out[(size_t) best - 1].real(), y1 = bestValue, y2 = out[(size_t) best + 1].real();
                const double denominator = y0 - 2.0 * y1 + y2;

                if (denominator < 0.0)
                    peak.fraction = juce::jlimit (-0.5, 0.5, 0.5 * (y0 - y2) / denominator);
            }

            return peak;
        }
    }

    // `mix` is the mono input recorded while the reference was following the host, `expectedStart` the sample of
    // the reference that was meant to line up with mix[0] (it may lie outside the file). `searchSeconds` is how
    // far either way the true position may be.
    inline Result measureShift (const float* mix, int numMix, const waveref::TrackData& track, double expectedStart, double searchSeconds)
    {
        Result result;
        const double rate = track.sampleRate;

        if (numMix < (int) rate * 2 || track.isEmpty())
        {
            result.problem = "Not enough sound recorded";
            return result;
        }

        double energy = 0.0;
        for (int i = 0; i < numMix; ++i)
            energy += (double) mix[i] * mix[i];

        if (std::sqrt (energy / numMix) < 1.0e-4)
        {
            result.problem = "The mix is silent";
            return result;
        }

        const int64_t length = track.getLength();
        const float* refL = track.audio.getReadPointer (0);
        const float* refR = track.audio.getReadPointer (1);
        auto refAt = [&] (int64_t i) { return i < 0 || i >= length ? 0.0f : 0.5f * (refL[i] + refR[i]); };
        auto mixAt = [&] (int64_t i) { return i < 0 || i >= numMix ? 0.0f : mix[i]; };

        const int64_t e0 = (int64_t) std::llround (expectedStart);
        const int64_t window = (int64_t) std::llround (searchSeconds * rate);

        double refEnergy = 0.0;
        for (int64_t i = e0 - window; i < e0 + numMix + window; i += 16)
            refEnergy += (double) refAt (i) * refAt (i);

        if (refEnergy <= 0.0)
        {
            result.problem = "The reference has no sound there";
            return result;
        }

        // Coarse: both thinned to about 3 kHz, correlated over the whole search window.
        const int factor = juce::jmax (1, (int) std::lround (rate / 3000.0));
        const int64_t refStart = e0 - window;
        const int64_t refLength = numMix + 2 * window;
        const auto mixCoarse = detail::decimated (mixAt, 0, numMix, factor, rate);
        const auto refCoarse = detail::decimated (refAt, refStart, refLength, factor, rate);

        const double coarseRate = rate / factor;
        const auto coarse = detail::correlate (refCoarse, mixCoarse, coarseRate, 30.0, 1000.0, juce::jmax (4, (int) (0.02 * coarseRate)));

        if (! coarse.valid)
        {
            result.problem = "Could not compare them";
            return result;
        }

        result.strength = coarse.strength;
        result.ambiguity = coarse.ambiguity;

        if (coarse.strength < 20.0f)
        {
            result.problem = "No clear match: use a busier part";
            return result;
        }

        if (coarse.ambiguity > 0.6f)
        {
            result.problem = "Ambiguous: that part repeats. Try another";
            return result;
        }

        // Fine: full rate, a few samples either side of the coarse answer.
        const int64_t coarseShift = (int64_t) coarse.lag * factor - window;
        const int margin = 2 * factor + 16;
        std::vector<float> mixFine ((size_t) numMix), refFine ((size_t) (numMix + 2 * margin));

        for (int i = 0; i < numMix; ++i)
            mixFine[(size_t) i] = mix[i];

        for (size_t i = 0; i < refFine.size(); ++i)
            refFine[i] = refAt (e0 + coarseShift - margin + (int64_t) i);

        const auto fine = detail::correlate (refFine, mixFine, rate, 40.0, juce::jmin (8000.0, 0.45 * rate), 4);

        if (! fine.valid || fine.lag <= 0 || fine.lag >= 2 * margin)
        {
            result.problem = "Could not refine the match";
            return result;
        }

        result.shiftSamples = (double) e0 - expectedStart + (double) coarseShift + (double) (fine.lag - margin) + fine.fraction;
        result.ok = true;
        return result;
    }
}
