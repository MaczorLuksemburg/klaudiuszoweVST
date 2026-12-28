#include "Stretch.h"

#include <functional>
#include <mutex>

namespace hs
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;
        float hann (int i, int size) { return (float) (0.5 - 0.5 * std::cos (2.0 * pi * i / size)); }
    }

    //==============================================================================
    Fft::Fft (int order) : n (1 << order)
    {
        for (int i = 0; i < n; ++i)
        {
            cosines.push_back ((float) std::cos (-2.0 * pi * i / n));
            sines.push_back ((float) std::sin (-2.0 * pi * i / n));
        }
    }

    const Fft& Fft::get (int order)
    {
        static const auto all = []
        {
            std::array<std::unique_ptr<Fft>, 16> a;
            for (int i = 1; i < 16; ++i)
                a[(size_t) i] = std::unique_ptr<Fft> (new Fft (i));
            return a;
        }();
        return *all[(size_t) order];
    }

    // Stockham's algorithm, radix 4 with one radix-2 pass where needed: no bit reversal, and the inner loops run over
    // neighbouring values, so compilers vectorise them.
    void Fft::run (float* xr, float* xi, float* yr, float* yi) const
    {
        float *ar = xr, *ai = xi, *br = yr, *bi = yi;
        int length = n, stride = 1;
        while (length >= 4)
        {
            const int quarter = length / 4;
            for (int p = 0; p < quarter; ++p)
            {
                const int k = p * stride;
                const float c1 = cosines[(size_t) k], s1 = sines[(size_t) k], c2 = cosines[(size_t) (2 * k)], s2 = sines[(size_t) (2 * k)],
                            c3 = cosines[(size_t) (3 * k)], s3 = sines[(size_t) (3 * k)];
                const float* __restrict r0 = ar + stride * p;
                const float* __restrict i0 = ai + stride * p;
                const float* __restrict r1 = r0 + stride * quarter;
                const float* __restrict i1 = i0 + stride * quarter;
                const float* __restrict r2 = r1 + stride * quarter;
                const float* __restrict i2 = i1 + stride * quarter;
                const float* __restrict r3 = r2 + stride * quarter;
                const float* __restrict i3 = i2 + stride * quarter;
                float* __restrict o0r = br + stride * 4 * p;
                float* __restrict o0i = bi + stride * 4 * p;
                float* __restrict o1r = o0r + stride;
                float* __restrict o1i = o0i + stride;
                float* __restrict o2r = o1r + stride;
                float* __restrict o2i = o1i + stride;
                float* __restrict o3r = o2r + stride;
                float* __restrict o3i = o2i + stride;
                for (int q = 0; q < stride; ++q)
                {
                    const float apr = r0[q] + r2[q], api = i0[q] + i2[q], amr = r0[q] - r2[q], ami = i0[q] - i2[q];
                    const float bpr = r1[q] + r3[q], bpi = i1[q] + i3[q], bmr = r1[q] - r3[q], bmi = i1[q] - i3[q];
                    o0r[q] = apr + bpr;
                    o0i[q] = api + bpi;
                    const float ur = amr + bmi, ui = ami - bmr, vr = apr - bpr, vi = api - bpi, wr = amr - bmi, wi = ami + bmr;
                    o1r[q] = ur * c1 - ui * s1;
                    o1i[q] = ur * s1 + ui * c1;
                    o2r[q] = vr * c2 - vi * s2;
                    o2i[q] = vr * s2 + vi * c2;
                    o3r[q] = wr * c3 - wi * s3;
                    o3i[q] = wr * s3 + wi * c3;
                }
            }
            std::swap (ar, br);
            std::swap (ai, bi);
            length = quarter;
            stride *= 4;
        }
        if (length == 2)
        {
            for (int q = 0; q < stride; ++q)
            {
                const float r0 = ar[q], i0 = ai[q], r1 = ar[q + stride], i1 = ai[q + stride];
                br[q] = r0 + r1;
                bi[q] = i0 + i1;
                br[q + stride] = r0 - r1;
                bi[q + stride] = i0 - i1;
            }
            std::swap (ar, br);
            std::swap (ai, bi);
        }
        if (ar != xr)
        {
            std::copy (ar, ar + n, xr);
            std::copy (ai, ai + n, xi);
        }
    }

    //==============================================================================
    std::vector<int> findOnsets (const float* left, const float* right, int length, double sampleRate)
    {
        const int order = sampleRate > 64000.0 ? 10 : 9, size = 1 << order, hop = size / 4;
        const auto& fft = Fft::get (order);
        std::vector<float> re ((size_t) size), im ((size_t) size), wr ((size_t) size), wi ((size_t) size), before ((size_t) size / 2), rise;
        for (int centre = 0; centre < length; centre += hop)
        {
            for (int i = 0; i < size; ++i)
            {
                const int at = centre + i - size / 2;
                const float w = hann (i, size);
                re[(size_t) i] = at >= 0 && at < length ? left[at] * w : 0.0f;
                im[(size_t) i] = at >= 0 && at < length ? right[at] * w : 0.0f;
            }
            fft.run (re.data(), im.data(), wr.data(), wi.data());
            float sum = 0.0f;
            for (int k = 1; k < size / 2; ++k)   // rise in level, dB above -70, all frequencies alike
            {
                const size_t a = (size_t) k, b = (size_t) (size - k);
                const float power = (re[a] * re[a] + im[a] * im[a] + re[b] * re[b] + im[b] * im[b]) / (float) (size * size) * 8.0f;
                const float db = std::max (0.0f, 10.0f * std::log10 (power + 1.0e-12f) + 70.0f);
                sum += std::max (0.0f, db - before[a]);
                before[a] = db;
            }
            rise.push_back (sum / (float) (size / 2));
        }

        std::vector<int> onsets;
        const int reach = std::max (2, (int) (0.05 * sampleRate / hop));
        for (int i = 1; i + 1 < (int) rise.size(); ++i)
        {
            float mean = 0.0f;
            int count = 0;
            bool top = true;
            for (int k = std::max (0, i - reach); k <= std::min ((int) rise.size() - 1, i + reach); ++k)
            {
                mean += rise[(size_t) k];
                ++count;
                top = top && (k < i ? rise[(size_t) k] < rise[(size_t) i] : rise[(size_t) k] <= rise[(size_t) i]);
            }
            mean /= (float) count;
            if (! top || rise[(size_t) i] < 5.0f || rise[(size_t) i] < 2.2f * mean)
                continue;
            // To the sample: where the level first gets near this attack's peak.
            const int from = std::max (0, i * hop - size / 2), to = std::min (length, i * hop + size / 2);
            float peak = 0.0f;
            for (int k = from; k < to; ++k)
                peak = std::max (peak, std::max (std::abs (left[k]), std::abs (right[k])));
            int at = from;
            while (at < to && std::max (std::abs (left[at]), std::abs (right[at])) < 0.35f * peak)
                ++at;
            if (onsets.empty() || at - onsets.back() > (int) (0.03 * sampleRate))
                onsets.push_back (at);
        }
        return onsets;
    }

    //==============================================================================
    struct Stretcher::Band::Tables
    {
        int size = 0;
        float low = 0.0f, high = 0.0f;
        double rate = 0.0;
        std::vector<float> window, mask;
        int firstBin = 0, lastBin = 0;
    };

    Stretcher::Stretcher (Kind k, double sourceRate) : kind (k)
    {
        const int scale = sourceRate > 64000.0 ? 2 : 1;
        int largest = 0;
        if (kind == clean || kind == smooth)
        {
            // Chosen by measuring against sounds whose stretched version is known (kick, snare, chord, bass, voice, loop).
            if (kind == clean)
            {
                bands.resize (2);
                prepareBand (bands[0], 4096 * scale, 0.0f, 4000.0f, sourceRate);
                prepareBand (bands[1], 1024 * scale, 4000.0f, 0.0f, sourceRate);
            }
            else
            {
                bands.resize (3);
                prepareBand (bands[0], 8192 * scale, 0.0f, 500.0f, sourceRate);
                prepareBand (bands[1], 4096 * scale, 500.0f, 4000.0f, sourceRate);
                prepareBand (bands[2], 2048 * scale, 4000.0f, 0.0f, sourceRate);
            }
            largest = bands[0].size;
            const auto n = (size_t) largest;
            for (auto* v : { &re, &im, &workRe, &workIm, &energy })
                v->assign (n, 0.0f);
            for (int ch = 0; ch < 2; ++ch)
                for (auto* v : { &nowRe[ch], &nowIm[ch], &thenRe[ch], &thenIm[ch] })
                    v->assign (n / 2 + 1, 0.0f);
        }
        else
        {
            grainSize = 2 * (int) ((kind == grainShort ? 0.0125 : 0.05) * sourceRate);
            largest = grainSize;
        }
        ringSize = 1;
        while (ringSize < 3 * margin + 2 * largest)
            ringSize *= 2;
        for (auto& r : ring)
            r.assign ((size_t) ringSize, 0.0f);
    }

    void Stretcher::prepareBand (Band& b, int size, float low, float high, double rate)
    {
        b.size = size;
        b.hop = size / 4;
        while ((1 << b.order) < size)
            ++b.order;
        const int bins = size / 2 + 1;

        static std::mutex mutex;
        static std::vector<std::shared_ptr<const Band::Tables>> made;
        const std::lock_guard lock (mutex);   // never on the audio thread
        for (auto& t : made)
            if (t->size == size && std::equal_to<float>() (t->low, low) && std::equal_to<float>() (t->high, high) && std::equal_to<double>() (t->rate, rate))
                b.tables = t;
        if (b.tables == nullptr)
        {
            auto t = std::make_shared<Band::Tables>();
            t->size = size;
            t->low = low;
            t->high = high;
            t->rate = rate;
            t->window.resize ((size_t) size);
            for (int i = 0; i < size; ++i)
                t->window[(size_t) i] = hann (i, size);
            t->mask.resize ((size_t) bins);
            t->firstBin = bins;
            // Neighbouring bands share a narrow slope and add up to one.
            const auto slope = [] (float hz, float edge)   // 0 below the edge, 1 above it
            {
                const float x = std::clamp (0.5f + std::log2 (std::max (hz, 1.0f) / edge) / 0.3f, 0.0f, 1.0f);
                return 0.5f - 0.5f * std::cos ((float) pi * x);
            };
            for (int k = 0; k < bins; ++k)
            {
                const float hz = (float) (k * rate / size);
                float m = 1.0f;
                if (low > 0.0f)  m *= slope (hz, low);
                if (high > 0.0f) m *= 1.0f - slope (hz, high);
                t->mask[(size_t) k] = m;
                if (m > 0.0f)
                {
                    t->firstBin = std::min (t->firstBin, k);
                    t->lastBin = k;
                }
            }
            made.push_back (t);
            b.tables = std::move (t);
        }
        for (int ch = 0; ch < 2; ++ch)
        {
            b.lastRe[ch].assign ((size_t) bins, 0.0f);
            b.lastIm[ch].assign ((size_t) bins, 0.0f);
        }
    }

    void Stretcher::start (const float* left, const float* right, int count, bool backwards, const std::vector<int>& onsets, int firstOnset)
    {
        data[0] = left;
        data[1] = right;
        length = count;
        reverse = backwards;
        starts = kind == clean && ! reverse ? &onsets : nullptr;   // an attack played backwards is no attack
        startOffset = firstOnset;
        for (auto& r : ring)
            std::fill (r.begin(), r.end(), 0.0f);
        cleared = 0;
        nextGrain = 0;
        for (auto& b : bands)
        {
            b.next = -1;
            // The beginning is always an attack: the first half window plays as it is.
            b.locked = true;
            b.lockSource = b.lockTime = b.offset = b.lastSource = 0.0;
            b.onset = 0;
            for (int ch = 0; ch < 2; ++ch)
            {
                std::fill (b.lastRe[ch].begin(), b.lastRe[ch].end(), 0.0f);
                std::fill (b.lastIm[ch].begin(), b.lastIm[ch].end(), 0.0f);
            }
        }
    }

    void Stretcher::makeRoom (int64_t until)
    {
        for (; cleared < until; ++cleared)
            ring[0][(size_t) (cleared & mask())] = ring[1][(size_t) (cleared & mask())] = 0.0f;
    }

    void Stretcher::produce (double until, double now, double source, double rate)
    {
        rate = std::max (rate, 1.0e-4);
        if (grainSize > 0)
            while ((double) (nextGrain * (grainSize / 2) - grainSize / 2) < until)
                grain (now, source, rate);
        for (auto& b : bands)
            while ((double) (b.next * b.hop - b.size / 2) < until)
                frame (b, now, source, rate);
    }

    void Stretcher::grain (double now, double source, double rate)
    {
        const int half = grainSize / 2;
        const int64_t centre = nextGrain * half;
        double from = source + ((double) centre - now) * rate;
        if (nextGrain == 0)
            from = 0.0;
        else if (std::abs (rate - 1.0) > 1.0e-6)
        {
            // A little scatter, the same every time, keeps repeated pieces from ringing.
            auto h = (uint32_t) nextGrain * 2654435761u;
            h ^= h >> 15;
            h *= 2246822519u;
            from += ((double) (h >> 8) / 16777216.0 - 0.5) * 0.25 * half;
        }
        const auto whole = (int64_t) std::floor (from + 0.5);
        makeRoom (centre + half);
        for (int i = -half; i < half; ++i)
        {
            if (centre + i < 0)
                continue;
            const float w = hann (i + half, grainSize);
            const auto cell = (size_t) ((centre + i) & mask());
            ring[0][cell] += w * at (0, whole + i);
            ring[1][cell] += w * at (1, whole + i);
        }
        ++nextGrain;
    }

    // The spectrum of the sample around a moment. Both channels in one transform.
    void Stretcher::fetch (const Band& b, double centre, std::vector<float>* outRe, std::vector<float>* outIm)
    {
        const auto from = (int64_t) std::floor (centre + 0.5) - b.size / 2;
        for (int i = 0; i < b.size; ++i)
        {
            const float w = b.tables->window[(size_t) i];
            // Turned by half a window, so a sound in the middle has phase 0.
            const auto to = (size_t) ((i + b.size / 2) & (b.size - 1));
            re[to] = w * at (0, from + i);
            im[to] = w * at (1, from + i);
        }
        Fft::get (b.order).run (re.data(), im.data(), workRe.data(), workIm.data());
        for (int k = std::max (0, b.tables->firstBin - 2); k <= std::min (b.size / 2, b.tables->lastBin + 2); ++k)
        {
            const auto a = (size_t) k, m = (size_t) ((b.size - k) & (b.size - 1));
            outRe[0][a] = 0.5f * (re[a] + re[m]);
            outIm[0][a] = 0.5f * (im[a] - im[m]);
            outRe[1][a] = 0.5f * (im[a] + im[m]);
            outIm[1][a] = 0.5f * (re[m] - re[a]);
        }
    }

    // One overlapping piece of one band. Where time runs normally it is a plain copy. Otherwise every partial (a peak and
    // the bins around it, both channels together) is turned to the phase in which it best continues the piece before.
    void Stretcher::frame (Band& b, double now, double source, double rate)
    {
        const double time = (double) (b.next * b.hop), half = b.size / 2;
        const double target = source + (time - now) * rate;

        if (b.locked && time >= b.lockTime + half)
        {
            b.locked = false;
            b.offset = b.lastSource + b.hop - target;
        }
        double from = target;
        if (! b.locked)
        {
            const double step = 0.6 * rate * b.hop;   // back to where the sound should be, without a jump
            b.offset = b.offset > 0.0 ? std::max (0.0, b.offset - step) : std::min (0.0, b.offset + step);
            from = target + b.offset;
            while (starts != nullptr && b.onset < starts->size() && (*starts)[b.onset] - startOffset <= std::max (target, b.lockSource))
                ++b.onset;
            if (starts != nullptr && b.onset < starts->size() && (*starts)[b.onset] - startOffset < length)
            {
                const double attack = (*starts)[b.onset] - startOffset, when = time + (attack - target) / rate;
                if (when - time < half)
                {
                    b.locked = true;
                    b.lockTime = when;
                    b.lockSource = attack;
                    ++b.onset;
                }
            }
        }
        if (b.locked)
            from = b.lockSource + (time - b.lockTime);

        fetch (b, from, nowRe, nowIm);
        const int low = b.tables->firstBin, high = b.tables->lastBin;
        if (! b.locked)
        {
            fetch (b, from - b.hop, thenRe, thenIm);
            const int first = std::max (0, low - 2), last = std::min (b.size / 2, high + 2);
            for (int k = first; k <= last; ++k)
            {
                const auto i = (size_t) k;
                energy[i] = nowRe[0][i] * nowRe[0][i] + nowIm[0][i] * nowIm[0][i] + nowRe[1][i] * nowRe[1][i] + nowIm[1][i] * nowIm[1][i];
            }
            const auto isPeak = [&] (int k)
            {
                const float e = energy[(size_t) k];
                return (k - 1 < first || e > energy[(size_t) k - 1]) && (k - 2 < first || e > energy[(size_t) k - 2])
                    && (k + 1 > last || e >= energy[(size_t) k + 1]) && (k + 2 > last || e >= energy[(size_t) k + 2]);
            };
            int begin = low, peak = low;
            while (peak <= high && ! isPeak (peak))
                ++peak;
            while (begin <= high)
            {
                int following = peak + 1;
                while (following <= high && ! isPeak (following))
                    ++following;
                int end = high + 1;
                if (following <= high)
                {
                    end = peak + 1;
                    for (int k = peak + 1; k < following; ++k)
                        if (energy[(size_t) k] < energy[(size_t) end])
                            end = k;
                }
                double cr = 0.0, ci = 0.0;
                for (int ch = 0; ch < 2; ++ch)
                    for (int k = begin; k < end; ++k)
                    {
                        const auto i = (size_t) k;
                        cr += (double) (b.lastRe[ch][i] * thenRe[ch][i] + b.lastIm[ch][i] * thenIm[ch][i]);
                        ci += (double) (b.lastIm[ch][i] * thenRe[ch][i] - b.lastRe[ch][i] * thenIm[ch][i]);
                    }
                const double size = std::sqrt (cr * cr + ci * ci);
                const float c = size > 1.0e-20 ? (float) (cr / size) : 1.0f, s = size > 1.0e-20 ? (float) (ci / size) : 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                    for (int k = begin; k < end; ++k)
                    {
                        const auto i = (size_t) k;
                        const float xr = nowRe[ch][i], xi = nowIm[ch][i];
                        nowRe[ch][i] = xr * c - xi * s;
                        nowIm[ch][i] = xr * s + xi * c;
                    }
                begin = end;
                peak = following;
            }
        }
        b.lastSource = from;

        std::fill (re.begin(), re.begin() + b.size, 0.0f);
        std::fill (im.begin(), im.begin() + b.size, 0.0f);
        for (int k = low; k <= high; ++k)
        {
            const auto i = (size_t) k, m = (size_t) ((b.size - k) & (b.size - 1));
            for (int ch = 0; ch < 2; ++ch)
            {
                b.lastRe[ch][i] = nowRe[ch][i];
                b.lastIm[ch][i] = nowIm[ch][i];
            }
            const float g = b.tables->mask[i], lr = nowRe[0][i] * g, li = nowIm[0][i] * g, rr = nowRe[1][i] * g, ri = nowIm[1][i] * g;
            // L + jR and its mirror, conjugated: a forward transform then does the inverse.
            re[i] = lr - ri;
            im[i] = -(li + rr);
            if (m != i)
            {
                re[m] = lr + ri;
                im[m] = -(rr - li);
            }
        }
        Fft::get (b.order).run (re.data(), im.data(), workRe.data(), workIm.data());

        const auto centre = (int64_t) time;
        makeRoom (centre + b.size / 2);
        const float scale = 1.0f / (1.5f * (float) b.size);
        for (int i = 0; i < b.size; ++i)
        {
            const int64_t t = centre - b.size / 2 + i;
            if (t < 0)
                continue;
            const auto cell = (size_t) (t & mask()), f = (size_t) ((i + b.size / 2) & (b.size - 1));
            const float w = b.tables->window[(size_t) i] * scale;
            ring[0][cell] += re[f] * w;
            ring[1][cell] -= im[f] * w;
        }
        ++b.next;
    }
}
