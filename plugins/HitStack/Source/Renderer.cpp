#include "Renderer.h"

#include <juce_audio_basics/juce_audio_basics.h>

namespace hs
{
    using juce::int64;

    static constexpr float silence = 1.0e-5f;   // -100 dB

    //==============================================================================
    void ParamPlayer::prepare (const ParamDef& d, const Param& p, double sampleRate)
    {
        def = &d;
        param = p;
        rampLength = juce::jmax (1, juce::roundToInt (0.01 * sampleRate));
        segments.clear();
        hasEnvelope = d.envelope && p.env.active();
        if (! hasEnvelope)
            return;

        const auto& points = p.env.points;
        firstOffset = points.front().offset;
        for (size_t i = 0; i < points.size(); ++i)
        {
            Segment s {};
            s.start = points[i].ms * 0.001 * sampleRate;
            s.from = points[i].offset;
            const bool lastPoint = i + 1 == points.size();
            s.to = lastPoint ? s.from : points[i + 1].offset;
            const double length = lastPoint ? 0.0 : points[i + 1].ms * 0.001 * sampleRate - s.start;
            s.inverseLength = length > 0.0 ? 1.0 / length : 0.0;
            s.curve = std::abs (points[i].curve) < 0.001f ? 0.0f : points[i].curve * 8.0f;
            s.scale = s.curve == 0.0f ? 0.0f : 1.0f / (std::exp (s.curve) - 1.0f);
            segments.push_back (s);
        }
    }

    void ParamPlayer::start (const SourceValues& sources)
    {
        cursor = 0;
        rampLeft = 0;
        bool modulated = false;
        for (float m : param.mod)
            modulated = modulated || m != 0.0f;
        base = modulatedNorm (*def, param, sources);
        constant = modulated ? def->fromNorm (base) : param.value;   // untouched values stay exact
    }

    void ParamPlayer::moveTo (const SourceValues& sources)
    {
        const float target = modulatedNorm (*def, param, sources);
        if (target == (rampLeft > 0 ? rampTarget : base))
            return;
        rampTarget = target;
        rampLeft = rampLength;
        rampStep = (target - base) / (float) rampLength;
    }

    void ParamPlayer::fill (float* dest, int64 time, int count)
    {
        if (isConstant())
        {
            std::fill (dest, dest + count, constant);
            return;
        }
        if (! hasEnvelope)
            std::fill (dest, dest + count, 0.0f);
        for (int done = 0; hasEnvelope && done < count;)
        {
            // One segment at a time.
            const int64 now = time + done;
            float* d = dest + done;
            int most = count - done;
            int64 back = 0;
            if (map != nullptr && ! map->turns.empty())
            {
                const int turn = map->before (now);
                const auto& turns = map->turns;
                if (turn + 1 < (int) turns.size())
                    most = (int) std::min ((int64) most, turns[(size_t) turn + 1].at - now);
                if (turn >= 0)
                {
                    const auto& u = turns[(size_t) turn];
                    back = u.back;
                    if (const auto passed = now - u.at; passed < u.fade)
                    {
                        // From where the last round had got to over to where this one begins, so nothing clicks.
                        const int64 before = turn > 0 ? turns[(size_t) turn - 1].back : 0;
                        const float x = (float) (passed + 1) / (float) (u.fade + 1);
                        const float from = offsetAt ((double) (now - before)), to = offsetAt ((double) (now - back));
                        *d = from + (to - from) * x;
                        ++done;
                        continue;
                    }
                }
            }
            const double t = (double) (now - back);
            if (t < segments[cursor].start)
                cursor = 0;
            while (cursor + 1 < segments.size() && t >= segments[cursor + 1].start)
                ++cursor;
            const auto& s = segments[cursor];
            const auto until = [&] (double place) { return (int) juce::jlimit (1.0, (double) most, std::ceil (place - t)); };
            if (t < s.start)
            {
                const int n = until (s.start);
                std::fill (d, d + n, firstOffset);
                done += n;
                continue;
            }
            const int n = cursor + 1 < segments.size() ? until (segments[cursor + 1].start) : most;
            const float x = (float) ((t - s.start) * s.inverseLength), step = (float) s.inverseLength, span = s.to - s.from;
            if (s.curve != 0.0f)
                for (int i = 0; i < n; ++i)
                    d[i] = s.from + span * (dsp::quickExp2 (1.44269504f * s.curve * (x + step * (float) i)) - 1.0f) * s.scale;
            else
                for (int i = 0; i < n; ++i)
                    d[i] = s.from + span * (x + step * (float) i);
            done += n;
        }
        for (int i = 0; i < count; ++i)
        {
            if (rampLeft > 0)
                base = --rampLeft == 0 ? rampTarget : base + rampStep;
            dest[i] = base + param.env.range * dest[i];
        }
        def->fromNorm (dest, count);
        if (! hasEnvelope)
            constant = def->fromNorm (base);
    }

    float ParamPlayer::offsetIn (const Segment& s, double time)
    {
        const float x = (float) ((time - s.start) * s.inverseLength), span = s.to - s.from;
        return s.from + span * (s.curve != 0.0f ? (dsp::quickExp2 (1.44269504f * s.curve * x) - 1.0f) * s.scale : x);
    }

    float ParamPlayer::offsetAt (double time) const
    {
        const auto next = std::upper_bound (segments.begin(), segments.end(), time, [] (double t, const Segment& s) { return t < s.start; });
        return next == segments.begin() ? firstOffset : offsetIn (*(next - 1), time);
    }

    void ParamPlayer::backTo (const Ramp& r, int samplesOn)
    {
        base = r.base;
        constant = r.constant;
        rampLeft = r.left;
        for (; samplesOn > 0 && rampLeft > 0; --samplesOn)
            base = --rampLeft == 0 ? rampTarget : base + rampStep;
        if (! hasEnvelope && r.left > 0)
            constant = def->fromNorm (base);
    }

    //==============================================================================
    void ChainEnd::prepare (const std::vector<std::unique_ptr<Effect>>& effects, double sampleRate)
    {
        needed.clear();
        for (auto& e : effects)
            needed.push_back (e->latency() + e->tailSamples() + juce::roundToInt (0.02 * sampleRate));
    }

    void ChainEnd::start()
    {
        over = 0;
        quiet = 0;
    }

    void ChainEnd::check (const Effect& e, size_t i, float* left, float* right, int count)
    {
        constexpr float nothing = 1.0e-7f;   // -140 dB: still nothing after any drive or makeup that follows
        if (i != over)
            return;
        float peak = 0.0f;
        for (int n = 0; n < count; ++n)
            peak = std::max (peak, std::max (std::abs (left[n]), std::abs (right[n])));
        quiet = peak < nothing ? quiet + count : 0;
        if (quiet < needed[i] || e.ringing (nothing))
            return;
        ++over;
        quiet = 0;
        std::fill (left, left + count, 0.0f);
        std::fill (right, right + count, 0.0f);
    }

    //==============================================================================
    Effect::Effect (const Module& m, double rate) : module (m), sampleRate ((float) rate)
    {
        const auto& d = m.def();
        for (size_t i = 0; i < d.params.size(); ++i)
            players[i].prepare (d.params[i], m.params[i], rate);
    }

    void Effect::start (const HitInput& hit, int64 startsAt)
    {
        semitones = hit.semitones;
        startSource (hit, startsAt);
        const auto count = module.def().params.size();
        for (size_t i = 0; i < count; ++i)
        {
            players[i].start (hit.sources);
            buffers[i].fill (players[i].value());
        }
        filled.fill (false);
        reset();
    }

    void Effect::moveTo (const SourceValues& sources)
    {
        for (size_t i = 0; i < module.def().params.size(); ++i)
            players[i].moveTo (sources);
    }

    const float* Effect::values (int i, int64 time, int count, int delay)
    {
        auto& p = players[(size_t) i];
        auto& b = buffers[(size_t) i];
        if (! p.isConstant())
        {
            p.fill (b.data(), time - delay, count);
            filled[(size_t) i] = true;
        }
        else if (filled[(size_t) i])
        {
            b.fill (p.value());
            filled[(size_t) i] = false;
        }
        return b.data();
    }

    namespace
    {
        // A gain in dB per sample; the constant case is computed once.
        struct GainCache
        {
            float db = 1.0e9f, gain = 1.0f;
            float operator() (float newDb)
            {
                if (newDb != db)
                {
                    db = newDb;
                    gain = db <= -59.95f ? 0.0f : db == 0.0f ? 1.0f : dsp::quickDbToGain (db);
                }
                return gain;
            }
        };

        //==============================================================================
        class Distortion : public Effect
        {
        public:
            Distortion (const Module& m, double rate) : Effect (m, rate)
            {
                for (auto& d : dry)
                    d.prepare (dsp::Oversampler::latency);
                curve.resize (1025);
                const auto& pts = m.shape;
                for (int i = 0; i <= 1024; ++i)
                {
                    const float x = (float) i / 1024.0f;
                    float y = pts.empty() ? x : pts.back().y;
                    if (! pts.empty() && x <= pts.front().x)
                        y = pts.front().x <= 0.0f ? pts.front().y : pts.front().y * x / pts.front().x;
                    else
                        for (size_t k = 1; k < pts.size(); ++k)
                            if (x <= pts[k].x)
                            {
                                const float w = pts[k].x - pts[k - 1].x;
                                y = w <= 0.0f ? pts[k].y : pts[k - 1].y + (pts[k].y - pts[k - 1].y) * (x - pts[k - 1].x) / w;
                                break;
                            }
                    curve[(size_t) i] = y;
                }
            }

            int latency() const override { return dsp::Oversampler::latency; }

            void reset() override
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    if (draft)
                        os[ch].setRough();
                    os[ch].reset();
                    dry[ch].reset();
                    low[ch].reset();
                    keep[ch].reset();
                    toneFilter[ch].reset();
                }
                lowHz = toneHz = -1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace distP;
                constexpr int half = dsp::Oversampler::half, full = dsp::Oversampler::latency;
                const auto* driveV = values (drive, time, count);
                const auto* biasV  = values (bias, time, count, half);
                const auto* lowV   = values (lowKeep, time, count);
                const auto* toneV  = values (tone, time, count, full);
                const auto* outV   = values (out, time, count, full);
                const auto* mixV   = values (mix, time, count, full);
                const int mode = module.choices[distP::mode];
                float* channels[] { left, right };

                const int fast = os[0].valuesPerSample();
                std::array<float, maxBlock> clean[2], body[2], zero;
                for (int i = 0; i < count; ++i)
                {
                    const float g = driveGain (driveV[i]), b = biasV[i] * 0.01f;
                    zero[(size_t) i] = b == 0.0f ? 0.0f : dsp::waveshape (mode, b, curve.data());
                    const bool split = lowV[i] > 20.05f;
                    if (split && lowV[i] != lowHz)
                        lowCoefs.set (dsp::SvfCoefs::lowPass, lowHz = lowV[i], 0.7071f, 0.0f, sampleRate);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const float x = channels[ch][i], c = split ? low[ch].process (x, lowCoefs) : 0.0f;
                        clean[ch][(size_t) i] = c;
                        body[ch][(size_t) i] = (x - c) * g;
                    }
                }

                for (int ch = 0; ch < 2; ++ch)
                {
                    auto& wetSide = body[ch];
                    dsp::Oversampler::Fast values;
                    os[ch].up (wetSide.data(), count, values.data());
                    for (int i = 0; i < count; ++i)
                        for (int k = 0; k < fast; ++k)
                            values[(size_t) (i * fast + k)] += biasV[i] * 0.01f;
                    dsp::waveshape (mode, values.data(), count * fast, curve.data());
                    for (int i = 0; i < count; ++i)
                        for (int k = 0; k < fast; ++k)
                            values[(size_t) (i * fast + k)] -= zero[(size_t) i];
                    os[ch].down (values.data(), count, wetSide.data());
                }

                for (int i = 0; i < count; ++i)
                {
                    const float o = outGain (outV[i]), wet = mixV[i] * 0.01f;
                    const bool toned = toneV[i] < 19950.0f;
                    if (toned && toneV[i] != toneHz)
                        toneCoefs.set (dsp::SvfCoefs::lowPass, toneHz = toneV[i], 0.7071f, 0.0f, sampleRate);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        float y = body[ch][(size_t) i];
                        if (toned)
                            y = toneFilter[ch].process (y, toneCoefs);
                        y = y * o + keep[ch].process (clean[ch][(size_t) i]);
                        const float d = dry[ch].process (channels[ch][i]);
                        channels[ch][i] = d + (y - d) * wet;
                    }
                }
            }

        private:
            struct Keep : dsp::FixedDelay { Keep() { prepare (dsp::Oversampler::latency); } };
            dsp::Oversampler os[2];
            dsp::FixedDelay dry[2];
            Keep keep[2];
            dsp::Svf low[2], toneFilter[2];
            dsp::SvfCoefs lowCoefs, toneCoefs;
            float lowHz = -1.0f, toneHz = -1.0f;
            GainCache driveGain, outGain;
            std::vector<float> curve;
        };

        //==============================================================================
        class Compressor : public Effect
        {
        public:
            Compressor (const Module& m, double rate) : Effect (m, rate)
            {
                static constexpr double ms[] { 0.0, 2.0, 8.0 };
                ahead = juce::roundToInt (ms[juce::jlimit (0, 2, m.choices[compP::lookahead])] * 0.001 * rate);
                for (auto& d : delay)
                    d.prepare (ahead);
            }

            int latency() const override { return ahead; }

            void reset() override
            {
                for (auto& d : delay)
                    d.reset();
                gainDb = 0.0f;
                attackMs = releaseMs = -1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace compP;
                const auto* threshV = values (threshold, time, count, ahead);
                const auto* ratioV  = values (ratio, time, count, ahead);
                const auto* attV    = values (attack, time, count, ahead);
                const auto* relV    = values (release, time, count, ahead);
                const auto* makeV   = values (makeup, time, count, ahead);
                const auto* mixV    = values (mix, time, count, ahead);

                std::array<float, maxBlock> level, gain;
                for (int i = 0; i < count; ++i)
                    level[(size_t) i] = dsp::quickGainToDb (std::max (std::abs (left[i]), std::abs (right[i])));
                for (int i = 0; i < count; ++i)
                {
                    if (attV[i] != attackMs)
                        attackCoef = 1.0f - std::exp (-1000.0f / ((attackMs = attV[i]) * sampleRate));
                    if (relV[i] != releaseMs)
                        releaseCoef = 1.0f - std::exp (-1000.0f / ((releaseMs = relV[i]) * sampleRate));

                    const float target = dsp::compressorGain (level[(size_t) i], threshV[i], ratioV[i]);
                    gainDb += (target - gainDb) * (target < gainDb ? attackCoef : releaseCoef);
                    gain[(size_t) i] = gainDb + makeV[i];
                }
                meterValue = gainDb;
                delay[0].process (left, left, count);
                delay[1].process (right, right, count);
                for (int i = 0; i < count; ++i)
                {
                    const float amount = 1.0f + (dsp::quickDbToGain (gain[(size_t) i]) - 1.0f) * mixV[i] * 0.01f;
                    left[i]  *= amount;
                    right[i] *= amount;
                }
            }

        private:
            int ahead = 0;
            dsp::FixedDelay delay[2];
            float gainDb = 0.0f, attackMs = -1.0f, releaseMs = -1.0f, attackCoef = 1.0f, releaseCoef = 1.0f;
        };

        //==============================================================================
        class Filter : public Effect
        {
        public:
            using Effect::Effect;

            void reset() override
            {
                for (auto& channel : stages)
                    for (auto& s : channel)
                        s.reset();
                lastCutoff = -1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace filtP;
                const auto* cutV    = values (cutoff, time, count);
                const auto* resV    = values (resonance, time, count);
                const auto* spreadV = values (spread, time, count);
                const auto* mixV    = values (mix, time, count);
                const auto type = (dsp::SvfCoefs::Type) (module.choices[filtP::shape] / 2);
                const bool steep = module.choices[filtP::shape] % 2 == 1;

                for (int i = 0; i < count; ++i)
                {
                    if (cutV[i] != lastCutoff || resV[i] != lastRes || spreadV[i] != lastSpread)
                    {
                        lastCutoff = cutV[i]; lastRes = resV[i]; lastSpread = spreadV[i];
                        const float q = lastRes == qFor ? lastQ : (lastQ = dsp::filterQ (qFor = lastRes));
                        const float ratio = lastSpread == 0.0f ? 1.0f : std::exp2 (lastSpread * 0.01f);
                        for (int ch = 0; ch < 2; ++ch)
                        {
                            const float hz = juce::jlimit (10.0f, 22000.0f, ch == 0 ? lastCutoff / ratio : lastCutoff * ratio);
                            coefs[ch][0].set (type, hz, q, 0.0f, sampleRate);
                            coefs[ch][1].set (type, hz, 0.7071f, 0.0f, sampleRate);
                        }
                    }
                    const float wet = mixV[i] * 0.01f;
                    const auto run = [&] (int ch, float x)
                    {
                        float y = stages[ch][0].process (x, coefs[ch][0]);
                        if (steep)
                            y = stages[ch][1].process (y, coefs[ch][1]);
                        return x + (y - x) * wet;
                    };
                    left[i]  = run (0, left[i]);
                    right[i] = run (1, right[i]);
                }
            }

        private:
            dsp::Svf stages[2][2];
            dsp::SvfCoefs coefs[2][2];
            float lastCutoff = -1.0f, lastRes = 0.0f, lastSpread = 0.0f, qFor = -1.0f, lastQ = 1.0f;
        };

        //==============================================================================
        class Eq : public Effect
        {
        public:
            using Effect::Effect;

            void reset() override
            {
                for (auto& band : filters)
                    for (auto& f : band)
                        f.reset();
                last.fill (-1000.0f);
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                const float* v[7];
                for (int p = 0; p < 7; ++p)
                    v[p] = values (p, time, count);

                for (int i = 0; i < count; ++i)
                {
                    using C = dsp::SvfCoefs;
                    using namespace eqP;
                    if (changed (v, i, lowFreq, lowGain))
                        coefs[0].set (C::lowShelf, v[lowFreq][i], 0.7071f, v[lowGain][i], sampleRate);
                    if (changed (v, i, midFreq, midQ))
                        coefs[1].set (C::bell, v[midFreq][i], v[midQ][i], v[midGain][i], sampleRate);
                    if (changed (v, i, highFreq, highGain))
                        coefs[2].set (C::highShelf, v[highFreq][i], 0.7071f, v[highGain][i], sampleRate);

                    static constexpr int gains[] { lowGain, midGain, highGain };
                    for (int band = 0; band < 3; ++band)
                    {
                        if (constant (gains[band]) && v[gains[band]][i] == 0.0f)
                            continue;
                        left[i]  = filters[band][0].process (left[i], coefs[band]);
                        right[i] = filters[band][1].process (right[i], coefs[band]);
                    }
                }
            }

        private:
            bool changed (const float* const* v, int i, int from, int to)
            {
                bool any = false;
                for (int p = from; p <= to; ++p)
                    if (v[p][i] != last[(size_t) p])
                    {
                        last[(size_t) p] = v[p][i];
                        any = true;
                    }
                return any;
            }

            dsp::Svf filters[3][2];
            dsp::SvfCoefs coefs[3];
            std::array<float, 7> last {};
        };

        //==============================================================================
        class Transient : public Effect
        {
        public:
            using Effect::Effect;

            void reset() override
            {
                const float speed = players[transP::speed].value();
                const auto coef = [this] (float ms) { return 1.0f - std::exp (-1000.0f / (ms * sampleRate)); };
                quick = coef (0.2f);
                attackCoef = coef (speed);
                releaseCoef = coef (speed * 2.0f);
                slowRelease = coef (speed * 16.0f);
                smooth = coef (0.5f);
                fast = slow = body = gainDb = 0.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                const auto* attV = values (transP::attack, time, count);
                const auto* susV = values (transP::sustain, time, count);
                const auto* mixV = values (transP::mix, time, count);

                for (int i = 0; i < count; ++i)
                {
                    const float x = std::max (std::abs (left[i]), std::abs (right[i]));
                    fast += (x - fast) * (x > fast ? quick : releaseCoef);
                    slow += (x - slow) * (x > slow ? attackCoef : releaseCoef);
                    body += (x - body) * (x > body ? quick : slowRelease);

                    // Attack: the fast follower is above the slow one. Sustain: the level is falling.
                    const float rising  = juce::jlimit (0.0f, 1.0f, dsp::quickGainToDb (fast + 1.0e-5f) / 12.0f - dsp::quickGainToDb (slow + 1.0e-5f) / 12.0f);
                    const float falling = juce::jlimit (0.0f, 1.0f, dsp::quickGainToDb (body + 1.0e-5f) / 12.0f - dsp::quickGainToDb (fast + 1.0e-5f) / 12.0f);
                    const float target = 0.15f * (attV[i] * rising + susV[i] * falling);
                    gainDb += (target - gainDb) * smooth;
                    meterValue = gainDb;

                    const float g = 1.0f + (dsp::quickDbToGain (gainDb) - 1.0f) * mixV[i] * 0.01f;
                    left[i] *= g;
                    right[i] *= g;
                }
            }

        private:
            float quick = 0.0f, attackCoef = 0.0f, releaseCoef = 0.0f, slowRelease = 0.0f, smooth = 0.0f;
            float fast = 0.0f, slow = 0.0f, body = 0.0f, gainDb = 0.0f;
        };

        //==============================================================================
        // Eight-line feedback delay network behind four allpass diffusers per side.
        class Reverb : public Effect
        {
        public:
            Reverb (const Module& m, double rate) : Effect (m, rate)
            {
                maxPre = juce::roundToInt (0.2 * rate) + 1;
                for (auto& p : pre)
                    p.assign ((size_t) maxPre, 0.0f);
                for (size_t k = 0; k < lines.size(); ++k)
                    lines[k].assign ((size_t) (lineMs[k] * maxScale * 0.001f * sampleRate) + 2, 0.0f);
                for (int ch = 0; ch < 2; ++ch)
                    for (int a = 0; a < 4; ++a)
                        allpass[ch][a].assign ((size_t) ((allpassMs[a] + (float) ch * 0.31f) * 0.001f * sampleRate) + 1, 0.0f);
            }

            int tailSamples() const override { return (int) (0.35f * sampleRate); }

            void reset() override
            {
                const float scale = minScale + (maxScale - minScale) * players[revP::size].value() * 0.01f;
                for (size_t k = 0; k < lines.size(); ++k)
                {
                    length[k] = juce::jlimit (std::min (maxBlock, (int) lines[k].size()), (int) lines[k].size(), (int) (lineMs[k] * scale * 0.001f * sampleRate));
                    std::fill (lines[k].begin(), lines[k].begin() + length[k], 0.0f);
                    dampState[k] = 0.0f;
                    position[k] = 0;
                }
                for (int ch = 0; ch < 2; ++ch)
                {
                    std::fill (pre[ch].begin(), pre[ch].end(), 0.0f);
                    cut[ch].reset();
                    for (int a = 0; a < 4; ++a)
                    {
                        std::fill (allpass[ch][a].begin(), allpass[ch][a].end(), 0.0f);
                        allpassPos[ch][a] = 0;
                    }
                }
                prePos = 0;
                preLength = juce::jlimit (0, maxPre - 1, juce::roundToInt (players[revP::preDelay].value() * 0.001f * sampleRate));
                lastDecay = lastDamp = lastCut = -1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace revP;
                const auto* decayV = values (decay, time, count);
                const auto* dampV  = values (damp, time, count);
                const auto* cutV   = values (lowCut, time, count);
                const auto* mixV   = values (mix, time, count);
                meterValue = 0.0f;

                // Every delay in here is longer than a block (the shortest is 3.6 ms), so each step runs over the whole
                // block at once: what comes out of the lines during it went in before it.
                std::array<float, maxBlock> in[2];
                const float* inputs[] { left, right };
                for (int i = 0; i < count; ++i)
                    if (cutV[i] != lastCut)
                        cutCoefs.set (dsp::SvfCoefs::highPass, lastCut = cutV[i], 0.7071f, 0.0f, sampleRate);
                for (int ch = 0; ch < 2; ++ch)
                {
                    auto& p = pre[ch];
                    int to = prePos, from = (prePos - preLength + maxPre) % maxPre;
                    for (int i = 0; i < count; ++i)
                    {
                        p[(size_t) to] = inputs[ch][i];
                        in[ch][(size_t) i] = cut[ch].process (p[(size_t) from], cutCoefs);
                        if (++to == maxPre)   to = 0;
                        if (++from == maxPre) from = 0;
                    }
                    for (int a = 0; a < 4; ++a)
                    {
                        auto& line = allpass[ch][a];
                        auto& pos = allpassPos[ch][a];
                        for (size_t i = 0; i < (size_t) count;)
                        {
                            const size_t n = std::min ((size_t) count - i, line.size() - pos);
                            float* memory = line.data() + pos;
                            float* x = in[ch].data() + i;
                            for (size_t k = 0; k < n; ++k)
                            {
                                const float delayed = memory[k], v = x[k] - 0.62f * delayed;
                                memory[k] = v;
                                x[k] = delayed + 0.62f * v;
                            }
                            i += n;
                            if ((pos += n) == line.size())
                                pos = 0;
                        }
                    }
                }
                prePos = (prePos + count) % maxPre;

                alignas (16) std::array<std::array<float, 8>, maxBlock> outs, back;
                alignas (16) std::array<std::array<float, 4>, maxBlock> fresh;
                for (int i = 0; i < count; ++i)
                {
                    const float l = 0.5f * in[0][(size_t) i], r = 0.5f * in[1][(size_t) i];
                    fresh[(size_t) i] = { l, r, -l, -r };
                }
                for (size_t k = 0; k < 8; ++k)
                    for (int i = 0, at = position[k]; i < count; ++i)
                    {
                        outs[(size_t) i][k] = lines[k][(size_t) at];
                        if (++at == length[k])
                            at = 0;
                    }
                using F4 = dsp::F4;
                F4 state1 = F4::load (dampState.data()), state2 = F4::load (dampState.data() + 4);
                for (int i = 0; i < count; ++i)
                {
                    if (decayV[i] != lastDecay)
                    {
                        lastDecay = decayV[i];
                        for (size_t k = 0; k < 8; ++k)
                            feedback[k] = dsp::quickExp2 (-9.96578f * (float) length[k] / (lastDecay * sampleRate));
                    }
                    if (dampV[i] != lastDamp)
                        dampCoef = 1.0f - std::exp (-juce::MathConstants<float>::twoPi * (lastDamp = dampV[i]) / sampleRate);
                    auto& o = outs[(size_t) i];
                    const F4 coef = F4::all (dampCoef);
                    state1 = state1 + (F4::load (o.data()) - state1) * coef;
                    state2 = state2 + (F4::load (o.data() + 4) - state2) * coef;
                    state1.store (o.data());
                    state2.store (o.data() + 4);
                    const F4 a = state1 * F4::load (feedback.data()), b = state2 * F4::load (feedback.data() + 4);
                    const F4 sum = F4::all ((a + b).sum() * 0.25f);   // Householder: x - 2/8 * sum
                    const F4 rest = F4::load (fresh[(size_t) i].data()) - sum;
                    (a + rest).store (back[(size_t) i].data());
                    (b + rest).store (back[(size_t) i].data() + 4);
                }
                state1.store (dampState.data());
                state2.store (dampState.data() + 4);
                for (size_t k = 0; k < 8; ++k)
                    for (int i = 0; i < count; ++i)
                    {
                        lines[k][(size_t) position[k]] = back[(size_t) i][k];
                        if (++position[k] == length[k])
                            position[k] = 0;
                    }

                for (int i = 0; i < count; ++i)
                {
                    const auto& o = outs[(size_t) i];
                    const float wetL = 0.5f * (o[0] - o[2] + o[4] - o[6]);
                    const float wetR = 0.5f * (o[1] - o[3] + o[5] - o[7]);
                    const float m = mixV[i] * 0.01f, dry = std::min (1.0f, 2.0f * (1.0f - m)), wet = std::min (1.0f, 2.0f * m);
                    left[i]  = left[i] * dry + wetL * wet;
                    right[i] = right[i] * dry + wetR * wet;
                    meterValue = std::max (meterValue, std::max (std::abs (wetL), std::abs (wetR)) * wet);
                }
            }

        private:
            static constexpr float minScale = 0.15f, maxScale = 1.6f;
            static constexpr std::array<float, 8> lineMs { 29.7f, 31.9f, 37.1f, 39.7f, 41.9f, 45.1f, 53.3f, 56.9f };
            static constexpr float allpassMs[4] { 4.77f, 3.59f, 12.73f, 9.31f };

            int maxPre = 1, preLength = 0, prePos = 0;
            std::vector<float> pre[2], allpass[2][4];
            size_t allpassPos[2][4] {};
            std::array<std::vector<float>, 8> lines;
            std::array<int, 8> length {}, position {};
            std::array<float, 8> feedback {}, dampState {};
            dsp::Svf cut[2];
            dsp::SvfCoefs cutCoefs;
            float dampCoef = 1.0f, lastDecay = -1.0f, lastDamp = -1.0f, lastCut = -1.0f;
        };

        //==============================================================================
        class Control : public Effect
        {
        public:
            using Effect::Effect;

            void reset() override
            {
                using namespace ctrlP;
                sign = module.choices[polarity] == 1 ? -1.0f : 1.0f;
            }

            bool neutral() const
            {
                using namespace ctrlP;
                return sign > 0.0f && constant (volume) && constant (pan) && constant (width)
                    && players[volume].value() == 0.0f && players[pan].value() == 0.0f && players[width].value() == 100.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                if (neutral())
                    return;
                const auto* volumeV = values (ctrlP::volume, time, count);
                const auto* panV    = values (ctrlP::pan, time, count);
                const auto* widthV  = values (ctrlP::width, time, count);

                for (int i = 0; i < count; ++i)
                {
                    const float g = level (volumeV[i]) * sign, p = panV[i] * 0.01f, w = widthV[i] * 0.01f;
                    float l = left[i], r = right[i];
                    if (w != 1.0f)
                    {
                        const float mid = 0.5f * (l + r), side = 0.5f * (l - r) * w;
                        l = mid + side;
                        r = mid - side;
                    }
                    left[i]  = l * g * std::min (1.0f, 1.0f - p);
                    right[i] = r * g * std::min (1.0f, 1.0f + p);
                }
            }

        private:
            GainCache level;
            float sign = 1.0f;
        };

        // The start phase of an oscillator so that it is at `phase` exactly when the hit starts: blocks run through
        // the latency before that, at negative times.
        double phaseAt (double phase, double hz, int64 time, double rate) { return phase + hz * (double) time / rate; }

        //==============================================================================
        class RingMod : public Effect
        {
        public:
            RingMod (const Module& m, double rate) : Effect (m, rate)
            {
                for (auto& d : dry)
                    d.prepare (dsp::Oversampler::latency);
            }

            int latency() const override { return dsp::Oversampler::latency; }

            void reset() override
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    if (draft)
                        os[ch].setRough();
                    os[ch].reset();
                    dry[ch].reset();
                }
                started = false;
                follow = module.choices[ringP::notes] == 1 ? std::exp2 (semitones / 12.0f) : 1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace ringP;
                constexpr int half = dsp::Oversampler::half, full = dsp::Oversampler::latency;
                const auto* freqV    = values (freq, time, count, half);
                const auto* spreadV  = values (spread, time, count, half);
                const auto* carrierV = values (carrier, time, count, half);
                const auto* mixV     = values (mix, time, count, full);
                const int wave = module.choices[ringP::shape];
                float* channels[] { left, right };

                const int fast = os[0].valuesPerSample();
                for (int ch = 0; ch < 2; ++ch)
                {
                    dsp::Oversampler::Fast values, turns;
                    os[ch].up (channels[ch], count, values.data());
                    auto& p = phases[ch];
                    std::array<float, maxBlock> steps;
                    for (int i = 0; i < count; ++i)
                    {
                        const float side = spreadV[i] == 0.0f ? 1.0f : std::exp2 (spreadV[i] * 0.01f);
                        const double hz = std::min (0.45 * sampleRate, (double) (freqV[i] * follow * (ch == 0 ? 1.0f / side : side)));
                        if (! started && i == 0)
                            p = phaseAt (players[phase].value() / 360.0, hz, time - half, sampleRate);
                        p -= std::floor (p);
                        const double step = hz / (sampleRate * fast);
                        steps[(size_t) i] = (float) (hz / (sampleRate * dsp::Oversampler::factor));
                        for (int k = 0; k < fast; ++k)
                            turns[(size_t) (i * fast + k)] = (float) (p + step * k);
                        p += hz / sampleRate;
                    }
                    if (wave == 0)
                        for (int i = 0; i < count * fast; ++i)
                            turns[(size_t) i] = dsp::sineOfTurns (turns[(size_t) i]);
                    else
                        for (int i = 0; i < count * fast; ++i)
                            turns[(size_t) i] = oscillator (wave, turns[(size_t) i] - std::floor (turns[(size_t) i]), steps[(size_t) (i / fast)]);
                    for (int i = 0; i < count; ++i)
                    {
                        const float am = carrierV[i] * 0.01f;
                        for (int k = 0; k < fast; ++k)
                        {
                            const auto n = (size_t) (i * fast + k);
                            values[n] *= turns[n] + am * (0.5f - 0.5f * turns[n]);
                        }
                    }
                    std::array<float, maxBlock> y;
                    os[ch].down (values.data(), count, y.data());
                    for (int i = 0; i < count; ++i)
                    {
                        const float d = dry[ch].process (channels[ch][i]);
                        channels[ch][i] = d + (y[(size_t) i] - d) * mixV[i] * 0.01f;
                    }
                }
                started = started || count > 0;
            }

        private:
            static float oscillator (int wave, float t, float step)
            {
                if (wave == 1)
                    return t < 0.25f ? 4.0f * t : t < 0.75f ? 2.0f - 4.0f * t : 4.0f * t - 4.0f;
                // Square with its corners rounded off to a sample either side (polyBLEP).
                const auto blep = [step] (float u)
                {
                    if (u < step)        { u /= step; return u + u - u * u - 1.0f; }
                    if (u > 1.0f - step) { u = (u - 1.0f) / step; return u * u + u + u + 1.0f; }
                    return 0.0f;
                };
                return (t < 0.5f ? 1.0f : -1.0f) + blep (t) - blep (t < 0.5f ? t + 0.5f : t - 0.5f);
            }

            dsp::Oversampler os[2];
            dsp::FixedDelay dry[2];
            double phases[2] {};
            float follow = 1.0f;
            bool started = false;
        };

        //==============================================================================
        // A chain of identical second-order allpasses (state-variable, so the frequency can move fast without trouble).
        // Eight stages (sixteen with AVX2) of both channels run at once, each stage one sample behind the one before it: that is where most of
        // the speed comes from, since a chain can't be split into stages at the same moment. Every group finishes its block
        // of 64 before the next one starts, so nothing is delayed.
        class Allpass : public Effect
        {
        public:
            static constexpr int maxStages = 128;

            using Effect::Effect;

            void reset() override
            {
                for (auto& c : chains)
                {
                    c.s1.fill (0.0f);
                    c.s2.fill (0.0f);
                }
                used = 0;
                lastFreq = -1.0f;
                uniform = false;
                level = 0.0f;
            }

            bool ringing (float above) const override { return level > above; }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace apP;
                const auto* freqV   = values (freq, time, count);
                const auto* stagesV = values (stages, time, count);
                const auto* pinchV  = values (pinch, time, count);
                const auto* spreadV = values (spread, time, count);
                const auto* mixV    = values (mix, time, count);
                float* channels[] { left, right };

                // The coefficients of every sample of the block, last sample first. Left alone while nothing moves.
                const auto moved = [&] (int i) { return freqV[i] != lastFreq || pinchV[i] != lastPinch || spreadV[i] != lastSpread; };
                bool moving = false;
                for (int i = 0; i < count; ++i)
                    moving = moving || moved (i);
                if (moving || ! uniform)
                {
                    uniform = ! moving;
                    for (int i = 0; i < (moving ? count : maxBlock); ++i)
                    {
                        if (moving && moved (i))
                        {
                            lastFreq = freqV[i]; lastPinch = pinchV[i]; lastSpread = spreadV[i];
                            const float side = lastSpread == 0.0f ? 1.0f : std::exp2 (lastSpread * 0.01f);
                            now[0] = Coefs::make (lastFreq / side, 1.0f / lastPinch, sampleRate);
                            now[1] = side == 1.0f ? now[0] : Coefs::make (lastFreq * side, 1.0f / lastPinch, sampleRate);
                        }
                        for (int ch = 0; ch < 2; ++ch)
                            chains[ch].put (i, now[ch]);
                    }
                }

                // Whole stages, and a blend with the next one in between, so an envelope can move the number smoothly.
                float most = 0.0f, fewest = (float) maxStages;
                std::array<float, maxBlock> wanted;
                for (int i = 0; i < count; ++i)
                {
                    wanted[(size_t) i] = juce::jlimit (0.0f, (float) maxStages, stagesV[i]);
                    most = std::max (most, wanted[(size_t) i]);
                    fewest = std::min (fewest, wanted[(size_t) i]);
                }
                const int needed = (int) std::ceil (most);
                for (auto& c : chains)
                    for (int s = used; s < needed; ++s)
                        c.s1[(size_t) s] = c.s2[(size_t) s] = 0.0f;   // from its last time
                used = needed;

                std::array<float, maxBlock> wetL, wetR;
                std::copy_n (left, count, wetL.data());
                std::copy_n (right, count, wetR.data());
                int first = 0;
               #if JUCE_INTEL
                for (; dsp::hasAvx2 && fewest >= (float) (first + 16); first += 16)
                    runSixteen (first, wetL.data(), wetR.data(), count);
               #endif
                for (; first < needed; first += 8)
                    runGroup (first, wetL.data(), wetR.data(), count, fewest >= (float) (first + 8), wanted.data());

                for (int i = 0; i < count; ++i)
                {
                    const float wet = mixV[i] * 0.01f;
                    channels[0][i] += (wetL[(size_t) i] - channels[0][i]) * wet;
                    channels[1][i] += (wetR[(size_t) i] - channels[1][i]) * wet;
                }

                level = 0.0f;
                for (auto& c : chains)
                    for (int s = 0; s < used; ++s)
                        level = std::max (level, std::max (std::abs (c.s1[(size_t) s]), std::abs (c.s2[(size_t) s])));
            }

        private:
            using F4 = dsp::F4;
            static constexpr int room = 16, lanes = 8;   // room = what the lanes read past both ends of a block

            struct Coefs
            {
                float in = 0.0f, back = 0.0f, up = 0.0f, out = 0.0f;
                static Coefs make (float hz, float k, float rate)
                {
                    const float g = dsp::warp (juce::jlimit (10.0f, rate * 0.49f, hz) / rate);
                    return { g / (1.0f + g * (g + k)), g + k, 2.0f * g, 2.0f * k };
                }
            };

            struct Chain
            {
                std::array<float, maxStages> s1 {}, s2 {};   // the memory of the stages
                using Line = std::array<float, maxBlock + 2 * room>;
                Line in {}, back {}, up {}, out {};
                void put (int i, const Coefs& c)
                {
                    const auto at = (size_t) (room + maxBlock - 1 - i);
                    in[at] = c.in; back[at] = c.back; up[at] = c.up; out[at] = c.out;
                }
            };

            // x - 2k * bandpass is the allpass; the four steps are the usual trapezoidal state-variable filter.
            struct Four
            {
                F4 s1, s2, x;
                F4 step (F4 in, F4 back, F4 up, F4 out)
                {
                    const F4 u = in * (x - (back * s1 + s2)), band = u + s1;
                    s1 = band + u;
                    s2 = s2 + up * band;
                    return x - out * band;
                }
            };

            void runGroup (int first, float* left, float* right, int count, bool full, const float* wanted)
            {
                float* io[] { left, right };
                // Lanes past the wanted number of stages pass on what comes in (`out` = 0), a last one in part.
                std::array<std::array<float, (size_t) (lanes * (maxBlock + lanes))>, 2> own;
                if (! full)
                    for (int ch = 0; ch < 2; ++ch)
                        for (int t = 0; t < count + lanes - 1; ++t)
                            for (int l = 0; l < lanes; ++l)
                            {
                                const int i = t - l;
                                own[(size_t) ch][(size_t) (t * lanes + l)] = i < 0 || i >= count ? 0.0f
                                    : chains[ch].out[(size_t) (room + maxBlock - 1 - i)] * juce::jlimit (0.0f, 1.0f, wanted[i] - (float) (first + l));
                            }

                Four a[2], b[2];
                for (int ch = 0; ch < 2; ++ch)
                {
                    const float* s1 = chains[ch].s1.data() + first;
                    const float* s2 = chains[ch].s2.data() + first;
                    a[ch] = { F4::load (s1), F4::load (s2), F4::load (zeros.data()) };
                    b[ch] = { F4::load (s1 + 4), F4::load (s2 + 4), F4::load (zeros.data()) };
                }

                const auto run = [&] (int from, int to, auto edge)
                {
                    for (int t = from; t < to; ++t)
                        for (int ch = 0; ch < 2; ++ch)
                        {
                            const auto& c = chains[ch];
                            auto& p = a[ch];
                            auto& q = b[ch];
                            const auto at = (size_t) (room + maxBlock - 1 - t);
                            p.x = F4::follow (t < count ? io[ch][t] : 0.0f, p.x);   // x holds the last step's results
                            const float* o = full ? c.out.data() + at : own[(size_t) ch].data() + t * lanes;
                            const Four beforeP = p, beforeQ = q;
                            const F4 yp = p.step (F4::load (c.in.data() + at), F4::load (c.back.data() + at), F4::load (c.up.data() + at), F4::load (o));
                            const F4 yq = q.step (F4::load (c.in.data() + at + 4), F4::load (c.back.data() + at + 4), F4::load (c.up.data() + at + 4), F4::load (o + 4));
                            if constexpr (edge.value)
                            {
                                // Lane l works on sample t - l.
                                std::array<juce::uint32, lanes> m;
                                for (int l = 0; l < lanes; ++l)
                                    m[(size_t) l] = t - l >= 0 && t - l < count ? ~(juce::uint32) 0 : 0;
                                const F4 mp = F4::mask (m.data()), mq = F4::mask (m.data() + 4);
                                p.s1 = F4::choose (mp, p.s1, beforeP.s1);
                                p.s2 = F4::choose (mp, p.s2, beforeP.s2);
                                q.s1 = F4::choose (mq, q.s1, beforeQ.s1);
                                q.s2 = F4::choose (mq, q.s2, beforeQ.s2);
                            }
                            if (t >= lanes - 1)
                                io[ch][t - (lanes - 1)] = yq.last();
                            q.x = F4::follow (yp, yq);
                            p.x = yp;
                        }
                };
                const int in = std::min (lanes - 1, count);
                run (0, in, std::true_type {});
                run (in, count, std::false_type {});
                run (count, count + lanes - 1, std::true_type {});

                for (int ch = 0; ch < 2; ++ch)
                {
                    float* s1 = chains[ch].s1.data() + first;
                    float* s2 = chains[ch].s2.data() + first;
                    a[ch].s1.store (s1);
                    a[ch].s2.store (s2);
                    b[ch].s1.store (s1 + 4);
                    b[ch].s2.store (s2 + 4);
                }
            }

           #if JUCE_INTEL
            // The same with sixteen whole stages at once.
            HS_AVX2 void runSixteen (int first, float* left, float* right, int count)
            {
                constexpr int size = 16;
                float* io[] { left, right };
                __m256 s1[2][2], s2[2][2], x[2][2];
                for (int ch = 0; ch < 2; ++ch)
                    for (int h = 0; h < 2; ++h)
                    {
                        s1[ch][h] = _mm256_loadu_ps (chains[ch].s1.data() + first + 8 * h);
                        s2[ch][h] = _mm256_loadu_ps (chains[ch].s2.data() + first + 8 * h);
                        x[ch][h] = _mm256_setzero_ps();
                    }
                const __m256i back = _mm256_setr_epi32 (7, 0, 1, 2, 3, 4, 5, 6);
                const __m256i lane[] { _mm256_setr_epi32 (0, 1, 2, 3, 4, 5, 6, 7), _mm256_setr_epi32 (8, 9, 10, 11, 12, 13, 14, 15) };
                const __m256i before = _mm256_set1_epi32 (-1), after = _mm256_set1_epi32 (count);

                for (int t = 0; t < count + size - 1; ++t)
                {
                    const bool edge = t < size - 1 || t >= count;
                    const auto at = (size_t) (room + maxBlock - 1 - t);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const auto& c = chains[ch];
                        x[ch][0] = _mm256_blend_ps (x[ch][0], _mm256_castps128_ps256 (_mm_set_ss (t < count ? io[ch][t] : 0.0f)), 1);
                        __m256 y[2];
                        for (int h = 0; h < 2; ++h)
                        {
                            const auto from = at + (size_t) (8 * h);
                            __m256& p1 = s1[ch][h];
                            __m256& p2 = s2[ch][h];
                            const __m256 rest = _mm256_fmadd_ps (_mm256_loadu_ps (c.back.data() + from), p1, p2);
                            const __m256 u = _mm256_mul_ps (_mm256_loadu_ps (c.in.data() + from), _mm256_sub_ps (x[ch][h], rest));
                            const __m256 band = _mm256_add_ps (u, p1);
                            const __m256 n1 = _mm256_add_ps (band, u), n2 = _mm256_fmadd_ps (_mm256_loadu_ps (c.up.data() + from), band, p2);
                            y[h] = _mm256_fnmadd_ps (_mm256_loadu_ps (c.out.data() + from), band, x[ch][h]);
                            if (edge)
                            {
                                const __m256i i = _mm256_sub_epi32 (_mm256_set1_epi32 (t), lane[h]);
                                const __m256 inside = _mm256_castsi256_ps (_mm256_and_si256 (_mm256_cmpgt_epi32 (i, before), _mm256_cmpgt_epi32 (after, i)));
                                p1 = _mm256_blendv_ps (p1, n1, inside);
                                p2 = _mm256_blendv_ps (p2, n2, inside);
                            }
                            else
                            {
                                p1 = n1;
                                p2 = n2;
                            }
                        }
                        const __m256 low = _mm256_permutevar8x32_ps (y[0], back), high = _mm256_permutevar8x32_ps (y[1], back);
                        if (t >= size - 1)
                            io[ch][t - (size - 1)] = _mm256_cvtss_f32 (high);
                        x[ch][0] = low;
                        x[ch][1] = _mm256_blend_ps (high, low, 1);
                    }
                }
                for (int ch = 0; ch < 2; ++ch)
                    for (int h = 0; h < 2; ++h)
                    {
                        _mm256_storeu_ps (chains[ch].s1.data() + first + 8 * h, s1[ch][h]);
                        _mm256_storeu_ps (chains[ch].s2.data() + first + 8 * h, s2[ch][h]);
                    }
                _mm256_zeroupper();
            }
           #endif

            static constexpr std::array<float, 4> zeros {};
            Chain chains[2];
            Coefs now[2];
            int used = 0;
            bool uniform = false;   // the coefficients are the same for a whole block
            float level = 0.0f, lastFreq = -1.0f, lastPinch = 0.0f, lastSpread = 0.0f;
        };

        //==============================================================================
        // Band-limited noise (or a sine) moves the read position of a very short delay, which scatters every partial
        // into grit around it. The Add modes mix the noise in instead. The noise is the same on every hit: Take picks another.
        class Erode : public Effect
        {
        public:
            Erode (const Module& m, double rate) : Effect (m, rate)
            {
                reach = (int) std::ceil (maxShiftMs * 0.001 * rate);
                centre = reach + dsp::SincTable::halfWidth + 1;
                size = juce::nextPowerOfTwo (2 * centre + 4);
                for (auto& l : line)
                    l.assign ((size_t) (2 * size), 0.0f);   // written twice, so any stretch of it can be read in one go
                dsp::SincTable::touch();
            }

            int latency() const override { return centre; }

            void reset() override
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    std::fill (line[ch].begin(), line[ch].end(), 0.0f);
                    band[ch].reset();
                    random[ch] = 0x9e3779b9u * (juce::uint32) (2 * juce::roundToInt (players[erodeP::take].value()) + ch + 1);
                }
                write = 0;
                started = false;
                follower = 0.0f;
                release = 1.0f - std::exp (-1.0f / (0.015f * sampleRate));
                lastFreq = -1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace erodeP;
                const auto* amountV = values (amount, time, count, centre);
                const auto* freqV   = values (freq, time, count, centre);
                const auto* widthV  = values (width, time, count, centre);
                const auto* followV = values (follow, time, count, centre);
                const auto* mixV    = values (mix, time, count, centre);
                const int kind = module.choices[erodeP::mode];
                const bool wide = kind == 1 || kind == 4, sine = kind == 2, adds = kind >= 3;
                float* channels[] { left, right };

                for (int i = 0; i < count; ++i)
                {
                    if (freqV[i] != lastFreq || widthV[i] != lastWidth)
                    {
                        lastFreq = freqV[i]; lastWidth = widthV[i];
                        const float hz = std::min (lastFreq, sampleRate * 0.45f), q = 12.0f * std::pow (0.025f, lastWidth * 0.01f);
                        coefs.set (dsp::SvfCoefs::bandPass, hz, q, 0.0f, sampleRate);
                        // White noise through this band, brought back to one level whatever the width.
                        level = 0.6f / std::max (0.03f, std::min (1.0f, std::sqrt (juce::MathConstants<float>::pi * hz / (q * sampleRate))));
                    }
                    if (! started)
                    {
                        phase = phaseAt (0.0, freqV[i], time - centre, sampleRate);
                        started = true;
                    }

                    float shake[2];
                    if (sine)
                    {
                        shake[0] = shake[1] = std::sin (juce::MathConstants<float>::twoPi * (float) (phase - std::floor (phase)));
                        phase += freqV[i] / sampleRate;
                    }
                    else
                    {
                        shake[0] = band[0].process (next (0), coefs) * level;
                        shake[1] = wide ? band[1].process (next (1), coefs) * level : shake[0];
                    }

                    const int mask = size - 1;
                    line[0][(size_t) write] = line[0][(size_t) (write + size)] = left[i];
                    line[1][(size_t) write] = line[1][(size_t) (write + size)] = right[i];
                    const int middle = write - centre;
                    const float now = std::max (std::abs (line[0][(size_t) (middle & mask)]), std::abs (line[1][(size_t) (middle & mask)]));
                    follower = now > follower ? now : follower + (now - follower) * release;

                    const float a = amountV[i] * 0.01f, track = followV[i] * 0.01f, wet = mixV[i] * 0.01f;
                    const float loud = std::min (1.0f, follower);
                    const float depth = adds ? 1.2f * a * a * std::pow (loud, 0.5f + 0.5f * track)
                                             : a * a * (float) reach * (track > 0.0f ? std::pow (loud, track) : 1.0f);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const auto& l = line[ch];
                        const float dry = l[(size_t) (middle & mask)];
                        float y = dry;
                        if (adds)
                            y += shake[ch] * depth;
                        else if (const float shift = depth * juce::jlimit (-1.0f, 1.0f, shake[ch]); shift != 0.0f)
                        {
                            const float whole = std::floor (shift), fraction = shift - whole;
                            const int at = middle + (int) whole;
                            if (draft)
                            {
                                const float* n = l.data() + (at & mask);
                                y = n[0] + (n[1] - n[0]) * fraction;
                            }
                            else
                                y = dsp::SincTable::read (l.data() + ((at + 1 - dsp::SincTable::halfWidth) & mask), fraction);
                        }
                        channels[ch][i] = dry + (y - dry) * wet;
                    }
                    write = (write + 1) & mask;
                }
            }

        private:
            static constexpr double maxShiftMs = 0.6;

            float next (int ch)   // xorshift, -1..1
            {
                auto& r = random[ch];
                r ^= r << 13;
                r ^= r >> 17;
                r ^= r << 5;
                return (float) (juce::int32) r * (1.0f / 2147483648.0f);
            }

            int reach = 1, centre = 1, size = 1, write = 0;
            std::vector<float> line[2];
            dsp::Svf band[2];
            dsp::SvfCoefs coefs;
            juce::uint32 random[2] {};
            double phase = 0.0;
            bool started = false;
            float level = 1.0f, follower = 0.0f, release = 1.0f, lastFreq = -1.0f, lastWidth = 0.0f;
        };

        //==============================================================================
        // The sound that moves another one: this very signal, or a layer of its own, sample by sample in step with the hit.
        class Listener
        {
        public:
            Listener (const Module& m, double rate, const Around& around) : uses (m.choices[modP::uses]), sampleRate ((float) rate)
            {
                self = m.listensTo == 0;
                if (self || around.patch == nullptr || around.left == nullptr || *around.left <= 0)
                    return;
                const auto* from = around.patch->layerOf (m.listensTo);
                if (from == nullptr)
                    return;
                --*around.left;
                auto layer = *from;
                layer.volume = 0.0f;   // its fader is about what is heard
                if (m.choices[modP::taken] == 1 || std::find (around.path.begin(), around.path.end(), m.listensTo) != around.path.end())
                    layer.effects.clear();
                other = std::make_unique<LayerRenderer> (layer, around.patch->rootNote, rate, around);
            }

            bool hears() const { return self || other != nullptr; }

            void start (const HitInput& hit, int64 at)
            {
                startsAt = at;
                now = at;
                follower = 0.0f;
                release = 1.0f - std::exp (-1.0f / (0.02f * sampleRate));
                toneHz = -1.0f;
                for (auto& f : tone)
                    f.reset();
                if (other != nullptr)
                    other->start (hit, true);
            }

            void moveTo (const SourceValues& v)   { if (other != nullptr) other->moveTo (v); }
            void letGo()                          { if (other != nullptr) other->letGo (now); }
            void takeRelease (const Patch& newer) { if (other != nullptr) other->takeRelease (newer); }

            // `left` and `right` hold the block's own input and get what moves it. `level` = follow how loud it is.
            void next (float* left, float* right, int count, int64 time, const float* toneV)
            {
                now = startsAt + time;
                if (other != nullptr)
                {
                    std::fill (left, left + count, 0.0f);
                    std::fill (right, right + count, 0.0f);
                    other->add (left, right, count, now);
                }
                now += count;
                if (uses != 0)
                    for (int i = 0; i < count; ++i)
                    {
                        const float x = std::max (std::abs (left[i]), std::abs (right[i]));
                        follower = x > follower ? x : follower + (x - follower) * release;
                        left[i] = right[i] = follower;
                    }
                for (int i = 0; i < count; ++i)
                {
                    if (toneV[i] >= 19950.0f)
                        continue;
                    if (toneV[i] != toneHz)
                        coefs.set (dsp::SvfCoefs::lowPass, toneHz = toneV[i], 0.7071f, 0.0f, sampleRate);
                    left[i]  = tone[0].process (left[i], coefs);
                    right[i] = tone[1].process (right[i], coefs);
                }
            }

            const int uses;   // 0 = the wave, 1 = its level, 2 = the level turned round

        private:
            std::unique_ptr<LayerRenderer> other;
            bool self = false;
            float sampleRate, follower = 0.0f, release = 1.0f, toneHz = -1.0f;
            int64 startsAt = 0, now = 0;
            dsp::Svf tone[2];
            dsp::SvfCoefs coefs;
        };

        // What FM and AM have in common.
        class ListeningEffect : public Effect
        {
        public:
            ListeningEffect (const Module& m, double rate, const Around& around) : Effect (m, rate), listener (m, rate, around) {}

            void moveTo (const SourceValues& v) override       { Effect::moveTo (v); listener.moveTo (v); }
            void letGo() override                              { listener.letGo(); }
            void takeRelease (const Patch& newer) override     { listener.takeRelease (newer); }

        protected:
            void startSource (const HitInput& hit, int64 startsAt) override { listener.start (hit, startsAt); }

            void restart()
            {
                for (int ch = 0; ch < 2; ++ch)
                    for (auto* o : { &os[ch], &moverOs[ch] })
                    {
                        if (draft)
                            o->setRough();
                        o->reset();
                    }
            }

            void measure (const float* left, const float* right, int count, float gain)
            {
                float peak = 0.0f;
                for (int i = 0; i < count; ++i)
                    peak = std::max (peak, std::max (std::abs (left[i]), std::abs (right[i])));
                meterValue = peak * gain;
            }

            Listener listener;
            dsp::Oversampler os[2], moverOs[2];
        };

        //==============================================================================
        // Phase modulation, as "FM" nearly always is: the sound runs through a delay line and the other one moves the place
        // where it is read. The line's middle is the block's latency, so both sides of the wave can be reached.
        class Fm : public ListeningEffect
        {
        public:
            Fm (const Module& m, double rate, const Around& around) : ListeningEffect (m, rate, around)
            {
                reach = (int) std::ceil (m.def().params[fmP::depth].max * 0.001 * rate) + room;
                for (int ch = 0; ch < 2; ++ch)
                {
                    late[ch].prepare (reach);
                    dry[ch].prepare (latency());
                }
            }

            int latency() const override { return dsp::Oversampler::latency + reach; }

            void reset() override
            {
                restart();
                const int fast = os[0].valuesPerSample();
                size = juce::nextPowerOfTwo ((2 * reach + maxBlock + 8) * fast);
                for (int ch = 0; ch < 2; ++ch)
                {
                    line[ch].assign ((size_t) size, 0.0f);
                    late[ch].reset();
                    dry[ch].reset();
                }
                write = 0;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace fmP;
                const auto* depthV  = values (depth, time, count, dsp::Oversampler::half + reach);
                const auto* spreadV = values (spread, time, count, dsp::Oversampler::half + reach);
                const auto* toneV   = values (tone, time, count);
                const auto* mixV    = values (mix, time, count, latency());
                float* channels[] { left, right };
                std::array<float, maxBlock> mover[2];
                std::copy_n (left, count, mover[0].data());
                std::copy_n (right, count, mover[1].data());
                listener.next (mover[0].data(), mover[1].data(), count, time, toneV);
                measure (mover[0].data(), mover[1].data(), count, 1.0f);

                const int fast = os[0].valuesPerSample(), mask = size - 1;
                const float direction = listener.uses == 2 ? -1.0f : 1.0f, perMs = 0.001f * sampleRate * (float) fast, most = (float) ((reach - room) * fast);
                for (int ch = 0; ch < 2; ++ch)
                {
                    dsp::Oversampler::Fast x, m;
                    late[ch].process (mover[ch].data(), mover[ch].data(), count);
                    moverOs[ch].up (mover[ch].data(), count, m.data());
                    os[ch].up (channels[ch], count, x.data());
                    float* memory = line[ch].data();
                    for (int i = 0; i < count * fast; ++i)
                        memory[(write + i) & mask] = x[(size_t) i];
                    if (listener.hears())
                        for (int i = 0; i < count; ++i)
                        {
                            const float far = depthV[i] * perMs * direction * (ch == 0 ? 1.0f : 1.0f - 0.02f * spreadV[i]);
                            for (int k = 0; k < fast; ++k)
                            {
                                const auto n = (size_t) (i * fast + k);
                                const float shift = juce::jlimit (-most, most, m[n] * far), whole = std::floor (shift);
                                x[n] = read (memory, write + (int) n - reach * fast + (int) whole, shift - whole, mask);
                            }
                        }
                    else
                        for (int i = 0; i < count * fast; ++i)
                            x[(size_t) i] = memory[(write + i - reach * fast) & mask];
                    std::array<float, maxBlock> y;
                    os[ch].down (x.data(), count, y.data());
                    for (int i = 0; i < count; ++i)
                    {
                        const float d = dry[ch].process (channels[ch][i]), wet = listener.hears() ? mixV[i] * 0.01f : 0.0f;
                        channels[ch][i] = d + (y[(size_t) i] - d) * wet;
                    }
                }
                write = (write + count * fast) & mask;
            }

        private:
            // Six points, fifth order: at four times the rate that leaves nothing to hear.
            static float read (const float* d, int at, float t, int mask)
            {
                if (t == 0.0f)
                    return d[at & mask];
                const float a = d[(at - 2) & mask], b = d[(at - 1) & mask], c = d[at & mask], e = d[(at + 1) & mask], f = d[(at + 2) & mask], h = d[(at + 3) & mask];
                const float p2 = t + 2.0f, p1 = t + 1.0f, m1 = t - 1.0f, m2 = t - 2.0f, m3 = t - 3.0f;
                const float x = p1 * t, y = m1 * m2, z = p2 * m3;
                return a * (x * y * m3) * (-1.0f / 120.0f) + b * (z * t * y) * (1.0f / 24.0f) + c * (z * p1 * y) * (-1.0f / 12.0f)
                     + e * (z * x * m2) * (1.0f / 12.0f) + f * (z * x * m1) * (-1.0f / 24.0f) + h * (p2 * x * y) * (1.0f / 120.0f);
            }

            static constexpr int room = 4;   // for the points around the place that is read
            int reach = 1, size = 1, write = 0;
            std::vector<float> line[2];
            dsp::FixedDelay late[2], dry[2];
        };

        //==============================================================================
        class Am : public ListeningEffect
        {
        public:
            Am (const Module& m, double rate, const Around& around) : ListeningEffect (m, rate, around)
            {
                for (auto& d : dry)
                    d.prepare (latency());
            }

            int latency() const override { return dsp::Oversampler::latency; }

            void reset() override
            {
                restart();
                for (auto& d : dry)
                    d.reset();
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace amP;
                const auto* levelV   = values (level, time, count);
                const auto* toneV    = values (tone, time, count);
                const auto* carrierV = values (carrier, time, count, dsp::Oversampler::half);
                const auto* mixV     = values (mix, time, count, latency());
                float* channels[] { left, right };
                std::array<float, maxBlock> mover[2];
                std::copy_n (left, count, mover[0].data());
                std::copy_n (right, count, mover[1].data());
                listener.next (mover[0].data(), mover[1].data(), count, time, toneV);
                for (int i = 0; i < count; ++i)
                {
                    const float g = gain (levelV[i]);
                    for (auto& m : mover)
                    {
                        auto& v = m[(size_t) i];
                        v *= g;
                        if (listener.uses == 1)
                            v = std::min (1.0f, v);
                        else if (listener.uses == 2)
                            v = std::max (0.0f, 1.0f - v);
                    }
                }
                measure (mover[0].data(), mover[1].data(), count, 1.0f);

                const int fast = os[0].valuesPerSample();
                for (int ch = 0; ch < 2; ++ch)
                {
                    dsp::Oversampler::Fast x, m;
                    moverOs[ch].up (mover[ch].data(), count, m.data());
                    os[ch].up (channels[ch], count, x.data());
                    for (int i = 0; i < count; ++i)
                    {
                        const float keep = carrierV[i] * 0.01f;
                        for (int k = 0; k < fast; ++k)
                        {
                            const auto n = (size_t) (i * fast + k);
                            x[n] *= m[n] + keep * (0.5f - 0.5f * m[n]);
                        }
                    }
                    std::array<float, maxBlock> y;
                    os[ch].down (x.data(), count, y.data());
                    for (int i = 0; i < count; ++i)
                    {
                        const float d = dry[ch].process (channels[ch][i]), wet = listener.hears() ? mixV[i] * 0.01f : 0.0f;
                        channels[ch][i] = d + (y[(size_t) i] - d) * wet;
                    }
                }
            }

        private:
            GainCache gain;
            dsp::FixedDelay dry[2];
        };
    }

    std::unique_ptr<Effect> Effect::create (const Module& m, double rate, const Around& around)
    {
        switch (m.type)
        {
            case ModuleType::distortion: return std::make_unique<Distortion> (m, rate);
            case ModuleType::compressor: return std::make_unique<Compressor> (m, rate);
            case ModuleType::filter:     return std::make_unique<Filter> (m, rate);
            case ModuleType::eq:         return std::make_unique<Eq> (m, rate);
            case ModuleType::transient:  return std::make_unique<Transient> (m, rate);
            case ModuleType::reverb:     return std::make_unique<Reverb> (m, rate);
            case ModuleType::control:    return std::make_unique<Control> (m, rate);
            case ModuleType::ringMod:    return std::make_unique<RingMod> (m, rate);
            case ModuleType::allpass:    return std::make_unique<Allpass> (m, rate);
            case ModuleType::erode:      return std::make_unique<Erode> (m, rate);
            case ModuleType::fm:         return std::make_unique<Fm> (m, rate, around);
            case ModuleType::am:         return std::make_unique<Am> (m, rate, around);
            case ModuleType::sample:
            case ModuleType::numTypes:   break;
        }
        return nullptr;
    }

    //==============================================================================
    LayerRenderer::LayerRenderer (const Layer& l, int rootNote, double rate, const Around& outside) : layer (l), root (rootNote), sampleRate (rate), draft (outside.draft)
    {
        auto around = outside;
        around.path.push_back (l.source.id);
        const auto& d = defOf (ModuleType::sample);
        pitch.prepare (d.params[sampleP::pitch], l.source.params[sampleP::pitch], rate);
        gain.prepare (d.params[sampleP::gain], l.source.params[sampleP::gain], rate);
        length.prepare (d.params[sampleP::length], l.source.params[sampleP::length], rate);
        loop = (LoopMode) l.source.choices[sampleP::loop];
        if (loop != loopOff)
        {
            map.prepare();
            loopStart.prepare (d.params[sampleP::loopStart], l.source.params[sampleP::loopStart], rate);
            loopLength.prepare (d.params[sampleP::loopLength], l.source.params[sampleP::loopLength], rate);
            for (auto* p : { &pitch, &gain, &length, &loopStart, &loopLength })
                p->setMap (&map);
        }
        wave = l.sample->wave;
        if (isNoise (wave))
            noise = &Noise::get (wave);
        else if (wave != Wave::none)
            tone = Tone (wave);
        if (const int mode = l.source.choices[sampleP::stretch]; mode > 0 && wave == Wave::none)
        {
            stretcher = std::make_unique<Stretcher> ((Stretcher::Kind) (mode - 1), l.sample->sampleRate);
            blocky = mode < 3;
            if (loop != loopOff)
                stretcher2 = std::make_unique<Stretcher> ((Stretcher::Kind) (mode - 1), l.sample->sampleRate);
        }
        for (auto& m : l.effects)
            if (m.on)
            {
                effects.push_back (Effect::create (m, rate, around));
                effects.back()->draft = draft;
                if (loop != loopOff)
                    effects.back()->setMap (&map);
                latency += effects.back()->latency();
                silenceNeeded += effects.back()->tailSamples();
            }
        silenceNeeded += latency + juce::roundToInt (0.02 * rate);
        chainEnd.prepare (effects, rate);
        volume = l.volume <= -59.95f ? 0.0f : l.volume == 0.0f ? 1.0f : dsp::dbToGain (l.volume);
        layer.effects.clear();
        dsp::PitchKernel::touch();
    }

    void LayerRenderer::start (const HitInput& hit, bool withDelay)
    {
        const auto& d = defOf (ModuleType::sample);
        const auto fixed = [&] (int i)
        {
            const auto& p = layer.source.params[(size_t) i];
            return d.params[(size_t) i].fromNorm (modulatedNorm (d.params[(size_t) i], p, hit.sources));
        };

        pitch.start (hit.sources);
        gain.start (hit.sources);
        length.start (hit.sources);
        if (loop != loopOff)
        {
            loopStart.start (hit.sources);
            loopLength.start (hit.sources);
            repeats = juce::roundToInt (fixed (sampleP::loopRepeats));
            crossfade = fixed (sampleP::loopFade) * 0.001f * (float) sampleRate;
            syncSamples = noteValueMs (layer.source.choices[sampleP::loopSync], hit.bpm) * 0.001 * sampleRate;
        }
        map.turns.clear();
        if (prefix != nullptr)
            map.turns = prefix->traces.turns;
        inside = false;
        keyDown = true;
        rounds = crossLeft = crossTotal = 0;
        syncCarry = 0.0;
        exitLevel = -1.0f;
        roundBegan = envelopeBegan = 0;

        const auto fileLength = (double) layer.sample->length();
        first = std::round (fixed (sampleP::start) * 0.01 * fileLength);
        last  = std::round (fixed (sampleP::end) * 0.01 * fileLength);
        fadeIn  = fixed (sampleP::fadeIn) * 0.001f * (float) sampleRate;
        fadeOut = fixed (sampleP::fadeOut) * 0.001f * (float) layer.sample->sampleRate;
        fadeInCurve  = fixed (sampleP::fadeInCurve);
        fadeOutCurve = fixed (sampleP::fadeOutCurve);
        reverse = layer.source.choices[sampleP::reverse] == 1;
        const double track = layer.source.choices[sampleP::keytrack] == 1 ? hit.note - root : 0;
        baseRatio = (wave != Wave::none ? 1.0 : layer.sample->sampleRate / sampleRate) * (track == 0.0 ? 1.0 : std::exp2 (track / 12.0));

        if (wave != Wave::none)
        {
            // The start handle moves over a wave that stays where it is, so it decides where in the cycle the sound begins, too.
            const double seconds = (reverse ? last - 1.0 : first) / layer.sample->sampleRate, phase = fixed (sampleP::phase) / 360.0;
            turnStep = noise != nullptr ? 1.0 : layer.sample->frequency / sampleRate;
            turns = noise != nullptr ? std::round (seconds * sampleRate) + std::round (phase * Noise::size) : seconds * layer.sample->frequency + phase;
            if (reverse)
                turnStep = -turnStep;
        }

        usesKey = layer.source.choices[sampleP::amp] == 1;
        const float perMs = 0.001f * (float) sampleRate;
        adsr = { fixed (sampleP::attack) * perMs, fixed (sampleP::decay) * perMs, fixed (sampleP::sustain) * 0.01f,
                 std::max (1.0f, fixed (sampleP::release)) * perMs,   // never a click
                 fixed (sampleP::attackCurve), fixed (sampleP::decayCurve), fixed (sampleP::releaseCurve) };
        releasedAt = -1;
        hitSources = hit.sources;

        // At its own pitch and length a sample needs no stretching, unless something could still move it.
        const auto fixedForGood = [&] (const ParamPlayer& p, int i)
        {
            const auto& mod = layer.source.params[(size_t) i].mod;
            return p.isConstant() && std::all_of (mod.begin(), mod.begin() + numMacros, [] (float m) { return m == 0.0f; });
        };
        stretching = stretcher != nullptr
                  && ! (fixedForGood (pitch, sampleP::pitch) && fixedForGood (length, sampleP::length)
                        && std::abs (std::exp2 ((pitch.value() + track) / 12.0) * length.value() * 0.01 - 1.0) < 1.0e-4);
        head = {};
        head.stretcher = stretcher.get();
        older = {};
        older.stretcher = stretcher2.get();
        if (stretching)
            stretcher->start (layer.sample->audio.getReadPointer (0) + (int) first, layer.sample->audio.getReadPointer (1) + (int) first,
                              (int) (last - first), reverse, layer.sample->onsets, (int) first);

        const double delayMs = fixed (sampleP::delay) + noteValueMs (layer.source.choices[sampleP::sync], hit.bpm);
        const auto place = (int64) std::llround (delayMs * 0.001 * sampleRate);
        startTime = withDelay ? place : 0;
        for (auto& e : effects)
            e->start (hit, place);

        clock = 0;
        silent = 0;
        chainEnd.start();
        sourceEnded = last - first < 1.0;
        done = sourceEnded;
        prefixPosition = 0;
        waitFor = silenceNeeded;
        for (size_t i = 0; prefix != nullptr && i < prefix->index; ++i)
            waitFor -= effects[i]->tailSamples();   // the wait for these is over already
        if (prefix != nullptr && traces != nullptr)
        {
            for (auto& [id, values] : prefix->traces.values)
                traces->values[id] = values;
            traces->turns = prefix->traces.turns;
        }

        // Run through the chain's latency now: its first output sample then lands exactly on the start.
        for (int left = latency; left > 0 && ! done;)
        {
            const int n = std::min (left, Effect::maxBlock);
            run (tempL.data(), tempR.data(), n);
            left -= n;
        }
    }

    void LayerRenderer::moveTo (const SourceValues& sources)
    {
        pitch.moveTo (sources);
        gain.moveTo (sources);
        length.moveTo (sources);
        if (loop != loopOff)
        {
            loopStart.moveTo (sources);
            loopLength.moveTo (sources);
        }
        for (auto& e : effects)
            e->moveTo (sources);
    }

    void LayerRenderer::takeRelease (const Patch& newer)
    {
        for (auto& e : effects)
            e->takeRelease (newer);
        for (auto& l : newer.layers)
            if (l.source.id == layer.source.id && l.source.choices[sampleP::amp] == 1)
            {
                const auto value = [&] (int i)
                {
                    const auto& d = defOf (ModuleType::sample).params[(size_t) i];
                    return d.fromNorm (modulatedNorm (d, l.source.params[(size_t) i], hitSources));
                };
                adsr.release = std::max (1.0f, value (sampleP::release)) * 0.001f * (float) sampleRate;
                adsr.releaseCurve = value (sampleP::releaseCurve);
            }
    }

    void LayerRenderer::letGo (int64 time)
    {
        for (auto& e : effects)
            e->letGo();
        keyDown = false;
        if (! usesKey || releasedAt >= 0)
            return;
        if (time < startTime)
        {
            done = true;   // still waiting for its start delay
            return;
        }
        releasedAt = clock;
        releasedFrom = adsr.held ((float) clock);
    }

    namespace
    {
        // The same from the four samples around the place (Catmull-Rom), for drafts.
        void readRoughly (const float* const* data, double at, int64 low, int64 high, int64 mask, float& l, float& r)
        {
            const auto whole = (int64) std::floor (at);
            const float t = (float) (at - (double) whole);
            const float w[] { ((2.0f - t) * t - 1.0f) * t * 0.5f, ((3.0f * t - 5.0f) * t * t + 2.0f) * 0.5f, ((4.0f - 3.0f * t) * t + 1.0f) * t * 0.5f, (t - 1.0f) * t * t * 0.5f };
            l = r = 0.0f;
            for (int k = 0; k < 4; ++k)
                if (const int64 i = whole - 1 + k; i >= low && i <= high)
                {
                    l += w[k] * data[0][i & mask];
                    r += w[k] * data[1][i & mask];
                }
        }

        // Both channels between their samples. `mask` >= 0: the data is a ring.
        void readBetween (const float* const* data, double at, double ratio, int64 low, int64 high, int64 mask, float& l, float& r)
        {
            using Kernel = dsp::PitchKernel;
            const auto whole = (int64) std::floor (at);
            const float fraction = (float) (at - (double) whole), squeeze = ratio > 1.0 ? (float) (1.0 / ratio) : 1.0f;
            const int reach = std::min ((int) std::ceil ((float) Kernel::halfWidth / squeeze), Kernel::maxReach);
            const int64 from = std::max (low, whole - reach + 1), to = std::min (high, whole + reach);
            l = r = 0.0f;
            if (from > to)
                return;
            if (squeeze == 1.0f && to - from + 1 == 2 * Kernel::halfWidth && (mask < 0 || (from & mask) + 2 * Kernel::halfWidth <= mask + 1))
            {
                const auto start = mask < 0 ? from : from & mask;
                Kernel::readAll (data[0] + start, data[1] + start, fraction, l, r);
                return;
            }
            const int count = (int) (to - from + 1);
            const float x = (float) (from - whole) - fraction;
            if (mask < 0 || (from & mask) + count <= mask + 1)
            {
                const auto start = mask < 0 ? from : from & mask;
                Kernel::read (data[0] + start, data[1] + start, count, x, squeeze, l, r);
                return;
            }
            std::array<float, 2 * Kernel::maxReach> unrolled[2];
            for (int k = 0; k < count; ++k)
                for (int ch = 0; ch < 2; ++ch)
                    unrolled[ch][(size_t) k] = data[ch][(from + k) & mask];
            Kernel::read (unrolled[0].data(), unrolled[1].data(), count, x, squeeze, l, r);
        }
    }

    // Makes the stretcher of this place ready for the samples from..count of the block.
    void LayerRenderer::prepareHead (Head& h, int from, int count)
    {
        if (h.direct)
            return;
        // Time first, then pitch by resampling the result: envelopes on the pitch stay exact to the sample.
        const auto ratioAt = [this] (float semitones) { return baseRatio * std::exp2 (semitones / 12.0f); };
        double ahead = h.stretched, highest = 1.0, ratio = baseRatio;
        for (int i = from; i < count; ++i)
        {
            if (i == from || pitchBuffer[(size_t) i] != pitchBuffer[(size_t) i - 1])
                ratio = ratioAt (pitchBuffer[(size_t) i]);
            ahead += ratio;
            highest = std::max (highest, ratio);
        }
        h.stretcher->produce (ahead + std::min (1024.0, dsp::PitchKernel::halfWidth * highest) + 2.0, h.stretched, h.position - h.origin,
                              layer.sample->sampleRate / sampleRate / (lengthBuffer[(size_t) from] * 0.01) / ratioAt (pitchBuffer[(size_t) from]));
    }

    // The loop's start from the start point on, in the direction of playback.
    double LayerRenderer::loopFrom (float percent) const
    {
        const double place = std::round ((double) percent * 0.01 * layer.sample->length());
        return juce::jlimit (0.0, std::max (0.0, last - first - 16.0), reverse ? last - place : place - first);
    }

    // How alike the two sides of a crossfade are (-1..1): the more, the less their sum has to be lifted in the middle.
    float LayerRenderer::seam (const Head& a, const Head& b, int count) const
    {
        const float* data[] { layer.sample->audio.getReadPointer (0), layer.sample->audio.getReadPointer (1) };
        const double span = last - first;
        const auto place = [&] (const Head& h, int i)
        {
            const double p = std::floor (h.position) + i;
            return p > span - 1.0 ? (int64) -1 : (int64) (reverse ? last - 1.0 - p : first + p);
        };
        double ab = 0.0, aa = 1.0e-9, bb = 1.0e-9;
        for (int i = 0; i < std::min (count, 1024); ++i)
        {
            const auto p = place (a, i), q = place (b, i);
            if (p < 0 || q < 0)
                break;
            for (auto* d : data)
            {
                ab += d[p] * d[q];
                aa += d[p] * d[p];
                bb += d[q] * d[q];
            }
        }
        return (float) juce::jlimit (-0.3, 1.0, ab / std::sqrt (aa * bb));
    }

    // The sample itself, at the pitch and speed of each moment.
    void LayerRenderer::read (float* left, float* right, int count)
    {
        std::fill (left, left + count, 0.0f);
        std::fill (right, right + count, 0.0f);
        if (sourceEnded)
            return;

        const bool looping = loop != loopOff, needsLength = stretching || wave != Wave::none;
        const std::array<std::pair<ParamPlayer*, float*>, 5> players { {
            { &pitch, pitchBuffer.data() }, { &gain, gainBuffer.data() }, { needsLength ? &length : nullptr, lengthBuffer.data() },
            { looping ? &loopStart : nullptr, loopStartBuffer.data() }, { looping ? &loopLength : nullptr, loopLengthBuffer.data() } } };
        std::array<ParamPlayer::Ramp, 5> ramps {};
        for (size_t p = 0; p < players.size(); ++p)
            if (players[p].first != nullptr)
            {
                ramps[p] = players[p].first->ramp();
                players[p].first->fill (players[p].second, clock, count);
            }

        const float* data[] { layer.sample->audio.getReadPointer (0), layer.sample->audio.getReadPointer (1) };
        const double span = last - first, fileRatio = layer.sample->sampleRate / sampleRate;
        GainCache level;
        float lastPitch = 0.0f;
        double ratio = baseRatio;
        const auto ratioAt = [this] (float semitones) { return baseRatio * std::exp2 (semitones / 12.0f); };
        if (stretching)
        {
            prepareHead (head, 0, count);
            if (crossLeft > 0)
                prepareHead (older, 0, count);
        }
        const float* noiseData[2] { noise != nullptr ? noise->left.data() : nullptr, noise != nullptr ? noise->right.data() : nullptr };
        const auto brightnessAt = [this] (double r) { return Tone::levelFor ((float) (0.5 / (std::abs (turnStep) * r))); };
        if (wave != Wave::none && noise == nullptr)
            brightness = brightnessAt (ratio);
        const bool plain = pitch.isConstant() && ratioAt (pitch.value()) == 1.0;

        // One value of the file from one of the two places.
        const auto sample = [&] (const Head& h, float& l, float& r)
        {
            const bool windows = stretching && ! h.direct;
            const double place = h.direct ? h.origin + h.stretched : h.position;
            const double at = windows ? h.stretched : reverse ? last - 1.0 - place : first + place;
            const float* const stretchedData[] { windows ? h.stretcher->output (0) : nullptr, windows ? h.stretcher->output (1) : nullptr };
            const auto* const* from = windows ? stretchedData : data;
            const int64 mask = windows ? h.stretcher->mask() : -1;
            if (looping && h.position >= span)
                l = r = 0.0f;
            else if (plain && at == std::floor (at))
            {
                const auto i = (int64) at & mask;
                l = from[0][i];
                r = from[1][i];
            }
            else if (draft)
                readRoughly (from, at, windows ? 0 : (int64) first, windows ? std::numeric_limits<int64>::max() : (int64) last - 1, mask, l, r);
            else if (windows)
                readBetween (from, at, ratio, 0, std::numeric_limits<int64>::max(), mask, l, r);
            else
                readBetween (from, at, ratio, (int64) first, (int64) last - 1, mask, l, r);
        };
        const auto fadeOutAt = [&] (double position) { return fadeOut > 0.0f ? bend (juce::jlimit (0.0f, 1.0f, (float) (span - 1.0 - position) / fadeOut), fadeOutCurve) : 1.0f; };
        // A layer that loops as a whole takes its fades along, otherwise they belong to the way in and the way out.
        const auto fades = [&] (const Head& h, int64 now)
        {
            float g = 1.0f;
            if (fadeIn > 0.0f)
                g *= bend (juce::jlimit (0.0f, 1.0f, (float) (now - h.back) / fadeIn), fadeInCurve);
            if (loop != loopSustain)
                g *= fadeOutAt (h.position);
            else if (exitLevel >= 0.0f)
                g *= std::min (1.0f, fadeOutAt (h.position) / std::max (1.0e-4f, exitLevel));
            return g;
        };

        for (int i = 0; i < count; ++i)
        {
            const int64 now = clock + i;
            bool waiting = false;   // for the next beat, with nothing left to play
            if (looping)
            {
                const bool goesRound = armed();
                if (! goesRound && exitLevel < 0.0f)
                    exitLevel = fadeOutAt (head.position);
                if (! inside)
                {
                    loopStarts = loopFrom (loopStartBuffer[(size_t) i]);
                    if (head.position >= loopStarts)
                    {
                        inside = true;
                        roundBegan = now;
                        envelopeBegan = now;
                    }
                }
                if (inside && goesRound)
                {
                    const double wantedMs = loopLengthBuffer[(size_t) i];
                    double wait = 0.0, end = 0.0;
                    if (syncSamples > 0.0)
                        wait = std::max (16.0, syncSamples * wantedMs / layer.source.params[sampleP::loopLength].value) + syncCarry;
                    else
                    {
                        // Whole samples unless it is short enough to be a tone, which has to be in tune.
                        const double size = wantedMs * 0.001 * layer.sample->sampleRate;
                        end = std::min (span, loopStarts + std::max (8.0, size > 2000.0 ? std::round (size) : size));
                    }
                    waiting = syncSamples > 0.0 && head.position > span - 1.0 + 1.0e-9;
                    if (crossLeft == 0 && (syncSamples > 0.0 ? (double) (now - roundBegan) >= wait : head.position >= end))
                    {
                        waiting = false;
                        const double over = syncSamples > 0.0 ? 0.0 : head.position - end;
                        const auto took = now - roundBegan;
                        syncCarry = syncSamples > 0.0 ? wait - (double) took : 0.0;
                        ++rounds;
                        const auto leaving = head;
                        head = older;
                        older = leaving;
                        loopStarts = loopFrom (loopStartBuffer[(size_t) i]);
                        head.position = loopStarts + std::min (over, 64.0 * std::max (1.0, ratio));
                        head.stretched = 0.0;
                        head.origin = loopStarts;
                        head.back = loop == loopFull ? now - envelopeBegan : 0;
                        roundBegan = now;

                        const int fade = (int) std::min ((double) crossfade, 0.5 * (double) took);
                        const TimeMap::Turn turn { now, head.back, loop == loopFull ? (int) std::min (0.003 * sampleRate, 0.25 * (double) took) : 0 };
                        map.add (turn);
                        if (traces != nullptr)
                            traces->turns.push_back (turn);
                        if (wave == Wave::none)
                        {
                            crossLeft = crossTotal = fade;   // a generated wave just goes on
                            likeness = fade > 0 ? seam (older, head, fade) : 0.0f;
                        }
                        if (loop == loopFull)
                            for (size_t p = 0; p < players.size(); ++p)
                                if (players[p].first != nullptr)
                                {
                                    players[p].first->backTo (ramps[p], i);
                                    players[p].first->fill (players[p].second + i, now, count - i);
                                }
                        if (stretching)
                        {
                            const int from = (int) (reverse ? first : first + loopStarts);
                            head.position = loopStarts;
                            // What a stretcher makes of the first moments is the file as it is.
                            const double heard = syncSamples > 0.0 ? wait : (end - loopStarts) / (fileRatio / (lengthBuffer[(size_t) i] * 0.01));
                            head.direct = blocky && (heard + std::min ((double) crossfade, 0.5 * heard)) * ratio < 0.03 * layer.sample->sampleRate;
                            if (! head.direct)
                                head.stretcher->start (data[0] + from, data[1] + from, (int) (span - loopStarts), reverse, layer.sample->onsets, from);
                            prepareHead (head, i, count);
                            if (crossLeft > 0)
                                prepareHead (older, i, count);
                        }
                    }
                }
                else
                    waiting = false;
            }
            if (head.position > span - 1.0 + 1.0e-9 && ! waiting && ! (looping && inside && armed()))
            {
                sourceEnded = true;
                break;
            }
            if (pitchBuffer[(size_t) i] != lastPitch)
            {
                ratio = ratioAt (lastPitch = pitchBuffer[(size_t) i]);
                if (wave != Wave::none && noise == nullptr)
                    brightness = brightnessAt (ratio);
            }

            float l = 0.0f, r = 0.0f;
            if (noise != nullptr)
            {
                constexpr int64 ring = Noise::size - 1, far = (int64) 1 << 40;
                if (plain)
                {
                    l = noiseData[0][(int64) turns & ring];
                    r = noiseData[1][(int64) turns & ring];
                }
                else if (draft)
                    readRoughly (noiseData, turns, -far, far, ring, l, r);
                else
                    readBetween (noiseData, turns, ratio, -far, far, ring, l, r);
            }
            else if (wave != Wave::none)
                l = r = tone.at (turns, brightness);
            else
                sample (head, l, r);

            float g = level (gainBuffer[(size_t) i]);
            float own = 1.0f;
            if (usesKey)
                g *= releasedAt < 0 ? adsr.held ((float) now) : adsr.releasing (releasedFrom, (float) (now - releasedAt));
            else
                own = fades (head, now);
            if (crossLeft > 0)
            {
                float oldL = 0.0f, oldR = 0.0f;
                sample (older, oldL, oldR);
                const float x = 1.0f - (float) crossLeft / (float) (crossTotal + 1), y = 1.0f - x;
                const float lift = 1.0f / std::sqrt (x * x + y * y + 2.0f * likeness * x * y);
                const float a = x * lift * own, b = y * lift * (usesKey ? 1.0f : fades (older, now));
                l = l * a + oldL * b;
                r = r * a + oldR * b;
                --crossLeft;
            }
            else
                g *= own;
            left[i] = l * g;
            right[i] = r * g;

            const double step = needsLength ? fileRatio / (lengthBuffer[(size_t) i] * 0.01) : ratio;
            if (wave != Wave::none)
                turns += turnStep * ratio;
            for (auto* h : { &head, &older })
            {
                h->position += step;
                if (stretching)
                    h->stretched += ratio;
            }
        }
        if (usesKey && (releasedAt >= 0 ? (float) (clock + count - releasedAt) >= adsr.release
                                        : adsr.sustain <= 0.0f && (float) (clock + count) >= adsr.attack + adsr.decay))
            sourceEnded = true;
    }

    void LayerRenderer::keep (size_t index, const float* left, const float* right, int count)
    {
        if (recording == nullptr || recording->index != index || recording->complete)
            return;
        recording->left.insert (recording->left.end(), left, left + count);
        recording->right.insert (recording->right.end(), right, right + count);
        if (sourceEnded && (index == 0 || chainEnd.isOver (index - 1)))
            finishRecording();
    }

    void LayerRenderer::finishRecording()
    {
        if (recording == nullptr || recording->complete)
            return;
        recording->complete = true;
        recording->traces.turns = traces != nullptr ? traces->turns : map.turns;
        if (traces != nullptr)
            for (size_t i = 0; i < recording->index; ++i)
                if (const auto found = traces->values.find (effects[i]->id()); found != traces->values.end())
                    recording->traces.values[found->first] = found->second;
    }

    void LayerRenderer::run (float* left, float* right, int count)
    {
        int64 time = clock;
        size_t begin = 0;
        if (prefix != nullptr)
        {
            const auto n = (size_t) count, size = prefix->left.size(), there = std::min (n, size - std::min (size, prefixPosition));
            for (auto& [from, to] : { std::pair { &prefix->left, left }, { &prefix->right, right } })
            {
                std::copy_n (from->data() + std::min (size, prefixPosition), there, to);
                std::fill (to + there, to + n, 0.0f);
            }
            prefixPosition += n;
            begin = prefix->index;
            for (size_t i = 0; i < begin; ++i)
                time -= effects[i]->latency();
            if (prefixPosition >= size)
            {
                sourceEnded = true;
                chainEnd.skipTo (begin);
            }
        }
        else
            read (left, right, count);
        for (size_t i = begin; i < effects.size(); ++i)
        {
            keep (i, left, right, count);
            auto& e = *effects[i];
            const bool over = chainEnd.isOver (i);
            if (! over)
            {
                e.process (left, right, count, time);
                if (sourceEnded)
                    chainEnd.check (e, i, left, right, count);
            }
            time -= e.latency();
            if (traces != nullptr && time >= 0)
                traces->values[e.id()].push_back (over ? 0.0f : e.meter());
        }
        keep (effects.size(), left, right, count);
        if (volume != 1.0f)
        {
            juce::FloatVectorOperations::multiply (left, volume, count);
            juce::FloatVectorOperations::multiply (right, volume, count);
        }
        clock += count;

        if (! sourceEnded)
            return;
        float peak = 0.0f;
        for (int i = 0; i < count; ++i)
            peak = std::max (peak, std::max (std::abs (left[i]), std::abs (right[i])));
        silent = peak < silence ? silent + count : 0;
        done = silent >= waitFor && std::none_of (effects.begin(), effects.end(), [] (auto& e) { return e->ringing (silence); });
        if (done)
            finishRecording();   // what is still to come can't be heard
    }

    bool LayerRenderer::add (float* left, float* right, int count, int64 time)
    {
        if (done)
            return false;
        const int skip = (int) juce::jlimit ((int64) 0, (int64) count, startTime - time);
        const int n = count - skip;
        if (n > 0)
        {
            run (tempL.data(), tempR.data(), n);
            for (int i = 0; i < n; ++i)
            {
                left[skip + i] += tempL[(size_t) i];
                right[skip + i] += tempR[(size_t) i];
            }
        }
        return true;
    }

    //==============================================================================
    HitRenderer::HitRenderer (const Patch& patch, double rate, int soloLayer, bool draft)
        : sampleRate (rate), solo (soloLayer >= 0)
    {
        int listeners = 24;
        const Around around { &patch, {}, &listeners, draft };
        for (int i = 0; i < (int) patch.layers.size(); ++i)
            if (solo ? i == soloLayer && patch.layers[(size_t) i].sample != nullptr : patch.audible (i))
                layers.push_back (std::make_unique<LayerRenderer> (patch.layers[(size_t) i], patch.rootNote, rate, around));

        if (! solo)
        {
            for (auto& m : patch.sumEffects)
                if (m.on)
                {
                    sumEffects.push_back (Effect::create (m, rate, around));
                    sumEffects.back()->draft = draft;
                    latency += sumEffects.back()->latency();
                    silenceNeeded += sumEffects.back()->tailSamples();
                }
        }
        silenceNeeded += latency;
        chainEnd.prepare (sumEffects, rate);
    }

    void HitRenderer::collect (Traces* t)
    {
        traces = t;
        for (auto& l : layers)
            l->collect (solo ? t : nullptr);
    }

    void HitRenderer::start (const HitInput& hit)
    {
        gate = hit.gate;
        blocks = 0;
        released = false;
        for (auto& l : layers)
            l->start (hit, ! solo);
        const bool waits = std::any_of (layers.begin(), layers.end(), [] (auto& l) { return l->waitsForKey(); });
        maxLength = (int64) ((waits ? maxHeldSeconds : maxSeconds) * sampleRate);
        for (auto& e : sumEffects)
            e->start (hit, 0);

        clock = 0;
        silent = 0;
        chainEnd.start();
        ended = layers.empty();
        fifoRead = fifoSize = 0;

        for (int skip = latency; skip > 0 && ! ended;)
        {
            nextBlock();
            const int n = std::min (skip, fifoSize);
            fifoRead = n;
            skip -= n;
        }
    }

    void HitRenderer::moveTo (const SourceValues& sources)
    {
        for (auto& l : layers)
            l->moveTo (sources);
        for (auto& e : sumEffects)
            e->moveTo (sources);
    }

    int HitRenderer::letGo()
    {
        if (gate < 0)
            gate = blocks;
        return gate;
    }

    void HitRenderer::nextBlock()
    {
        if (gate >= 0 && blocks >= gate && ! released)
        {
            released = true;
            for (auto& l : layers)
                l->letGo (clock);
            for (auto& e : sumEffects)
                e->letGo();
        }
        ++blocks;
        bufferL.fill (0.0f);
        bufferR.fill (0.0f);
        bool running = false;
        for (auto& l : layers)
            running = l->add (bufferL.data(), bufferR.data(), block, clock) || running;

        int64 time = clock;
        for (size_t i = 0; i < sumEffects.size(); ++i)
        {
            auto& e = *sumEffects[i];
            const bool over = chainEnd.isOver (i);
            if (! over)
            {
                e.process (bufferL.data(), bufferR.data(), block, time);
                if (! running)
                    chainEnd.check (e, i, bufferL.data(), bufferR.data(), block);
            }
            time -= e.latency();
            if (traces != nullptr && time >= 0)
                traces->values[e.id()].push_back (over ? 0.0f : e.meter());
        }
        clock += block;
        fifoRead = 0;
        fifoSize = block;

        if (! running)
        {
            float peak = 0.0f;
            for (int i = 0; i < block; ++i)
                peak = std::max (peak, std::max (std::abs (bufferL[(size_t) i]), std::abs (bufferR[(size_t) i])));
            silent = peak < silence ? silent + block : 0;
            ended = silent > silenceNeeded && std::none_of (sumEffects.begin(), sumEffects.end(), [] (auto& e) { return e->ringing (silence); });
        }

        // Very long sounds end in a short fade.
        const auto fade = (int64) (0.02 * sampleRate);
        if (clock > maxLength - fade)
        {
            for (int i = 0; i < block; ++i)
            {
                const float g = juce::jlimit (0.0f, 1.0f, (float) (maxLength - (clock - block + i)) / (float) fade);
                bufferL[(size_t) i] *= g;
                bufferR[(size_t) i] *= g;
            }
            ended = ended || clock >= maxLength;
        }
    }

    void HitRenderer::render (float* left, float* right, int count)
    {
        while (count > 0)
        {
            if (fifoRead >= fifoSize)
            {
                if (ended)
                {
                    std::fill (left, left + count, 0.0f);
                    std::fill (right, right + count, 0.0f);
                    return;
                }
                nextBlock();
            }
            const int n = std::min (count, fifoSize - fifoRead);
            std::copy_n (bufferL.data() + fifoRead, n, left);
            std::copy_n (bufferR.data() + fifoRead, n, right);
            fifoRead += n;
            left += n;
            right += n;
            count -= n;
        }
    }
}
