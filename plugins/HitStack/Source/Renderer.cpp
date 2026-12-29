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
        for (int i = 0; i < count; ++i)
        {
            if (rampLeft > 0)
                base = --rampLeft == 0 ? rampTarget : base + rampStep;
            float offset = 0.0f;
            if (hasEnvelope)
            {
                const double t = (double) (time + i);
                while (cursor + 1 < segments.size() && t >= segments[cursor + 1].start)
                    ++cursor;
                const auto& s = segments[cursor];
                offset = firstOffset;
                if (t >= s.start)
                {
                    float x = (float) ((t - s.start) * s.inverseLength);
                    if (s.curve != 0.0f)
                        x = (std::exp (s.curve * x) - 1.0f) * s.scale;
                    offset = s.from + (s.to - s.from) * x;
                }
            }
            dest[i] = def->fromNorm (base + param.env.range * offset);
        }
        if (! hasEnvelope)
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

    void Effect::start (const HitInput& hit)
    {
        semitones = hit.semitones;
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
                    gain = db <= -59.95f ? 0.0f : db == 0.0f ? 1.0f : dsp::dbToGain (db);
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
                for (auto& r : rough)
                    r.prepare (dsp::Oversampler::latency);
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
                    os[ch].reset();
                    rough[ch].reset();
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
                constexpr int half = dsp::Oversampler::latency / 2, full = dsp::Oversampler::latency;
                const auto* driveV = values (drive, time, count);
                const auto* biasV  = values (bias, time, count, half);
                const auto* lowV   = values (lowKeep, time, count);
                const auto* toneV  = values (tone, time, count, full);
                const auto* outV   = values (out, time, count, full);
                const auto* mixV   = values (mix, time, count, full);
                const int mode = module.choices[distP::mode];
                float* channels[] { left, right };

                for (int i = 0; i < count; ++i)
                {
                    const float g = driveGain (driveV[i]), o = outGain (outV[i]), wet = mixV[i] * 0.01f;
                    const float b = biasV[i] * 0.01f, zero = b == 0.0f ? 0.0f : dsp::waveshape (mode, b, curve.data());
                    const bool split = lowV[i] > 20.05f, toned = toneV[i] < 19950.0f;
                    if (split && lowV[i] != lowHz)
                        lowCoefs.set (dsp::SvfCoefs::lowPass, lowHz = lowV[i], 0.7071f, 0.0f, sampleRate);
                    if (toned && toneV[i] != toneHz)
                        toneCoefs.set (dsp::SvfCoefs::lowPass, toneHz = toneV[i], 0.7071f, 0.0f, sampleRate);

                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const float x = channels[ch][i];
                        const float clean = split ? low[ch].process (x, lowCoefs) : 0.0f;
                        const auto shape = [&] (float v) { return dsp::waveshape (mode, v + b, curve.data()) - zero; };
                        float y = draft ? rough[ch].process ((x - clean) * g, shape) : os[ch].process ((x - clean) * g, shape);
                        if (toned)
                            y = toneFilter[ch].process (y, toneCoefs);
                        y = y * o + keep[ch].process (clean);
                        const float d = dry[ch].process (x);
                        channels[ch][i] = d + (y - d) * wet;
                    }
                }
            }

        private:
            struct Keep : dsp::FixedDelay { Keep() { prepare (dsp::Oversampler::latency); } };
            dsp::Oversampler os[2];
            dsp::Undersampler rough[2];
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

                for (int i = 0; i < count; ++i)
                {
                    if (attV[i] != attackMs)
                        attackCoef = 1.0f - std::exp (-1000.0f / ((attackMs = attV[i]) * sampleRate));
                    if (relV[i] != releaseMs)
                        releaseCoef = 1.0f - std::exp (-1000.0f / ((releaseMs = relV[i]) * sampleRate));

                    const float level = dsp::gainToDb (std::max (std::abs (left[i]), std::abs (right[i])));
                    const float target = dsp::compressorGain (level, threshV[i], ratioV[i]);
                    gainDb += (target - gainDb) * (target < gainDb ? attackCoef : releaseCoef);
                    meterValue = gainDb;

                    const float g = dsp::dbToGain (gainDb + makeV[i]), wet = mixV[i] * 0.01f;
                    const float amount = 1.0f + (g - 1.0f) * wet;
                    left[i]  = delay[0].process (left[i]) * amount;
                    right[i] = delay[1].process (right[i]) * amount;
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
                        const float q = dsp::filterQ (lastRes);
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
            float lastCutoff = -1.0f, lastRes = 0.0f, lastSpread = 0.0f;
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
                    const float rising  = juce::jlimit (0.0f, 1.0f, dsp::gainToDb (fast + 1.0e-5f) / 12.0f - dsp::gainToDb (slow + 1.0e-5f) / 12.0f);
                    const float falling = juce::jlimit (0.0f, 1.0f, dsp::gainToDb (body + 1.0e-5f) / 12.0f - dsp::gainToDb (fast + 1.0e-5f) / 12.0f);
                    const float target = 0.15f * (attV[i] * rising + susV[i] * falling);
                    gainDb += (target - gainDb) * smooth;
                    meterValue = gainDb;

                    const float g = 1.0f + (dsp::dbToGain (gainDb) - 1.0f) * mixV[i] * 0.01f;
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
                    length[k] = juce::jlimit (16, (int) lines[k].size(), (int) (lineMs[k] * scale * 0.001f * sampleRate));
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

                for (int i = 0; i < count; ++i)
                {
                    if (decayV[i] != lastDecay)
                    {
                        lastDecay = decayV[i];
                        for (size_t k = 0; k < 8; ++k)
                            feedback[k] = std::exp (-6.9078f * (float) length[k] / (lastDecay * sampleRate));
                    }
                    if (dampV[i] != lastDamp)
                        dampCoef = 1.0f - std::exp (-juce::MathConstants<float>::twoPi * (lastDamp = dampV[i]) / sampleRate);
                    if (cutV[i] != lastCut)
                        cutCoefs.set (dsp::SvfCoefs::highPass, lastCut = cutV[i], 0.7071f, 0.0f, sampleRate);

                    float in[2] { left[i], right[i] };
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        auto& p = pre[ch];
                        p[(size_t) prePos] = in[ch];
                        float x = p[(size_t) ((prePos - preLength + maxPre) % maxPre)];
                        x = cut[ch].process (x, cutCoefs);
                        for (int a = 0; a < 4; ++a)
                        {
                            auto& line = allpass[ch][a];
                            auto& pos = allpassPos[ch][a];
                            const float delayed = line[pos];
                            const float v = x - 0.62f * delayed;
                            line[pos] = v;
                            x = delayed + 0.62f * v;
                            if (++pos == line.size())
                                pos = 0;
                        }
                        in[ch] = x;
                    }
                    if (++prePos == maxPre)
                        prePos = 0;

                    float outs[8], sum = 0.0f;
                    for (size_t k = 0; k < 8; ++k)
                    {
                        outs[k] = lines[k][(size_t) position[k]];
                        dampState[k] += (outs[k] - dampState[k]) * dampCoef;
                        outs[k] = dampState[k];
                        sum += outs[k] * feedback[k];
                    }
                    sum *= 0.25f;   // Householder: x - 2/8 * sum
                    for (size_t k = 0; k < 8; ++k)
                    {
                        lines[k][(size_t) position[k]] = in[k & 1] * ((k & 2) != 0 ? -0.5f : 0.5f) + outs[k] * feedback[k] - sum;
                        if (++position[k] == length[k])
                            position[k] = 0;
                    }

                    const float wetL = 0.5f * (outs[0] - outs[2] + outs[4] - outs[6]);
                    const float wetR = 0.5f * (outs[1] - outs[3] + outs[5] - outs[7]);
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
                for (auto& r : rough)
                    r.prepare (dsp::Oversampler::latency);
                for (auto& d : dry)
                    d.prepare (dsp::Oversampler::latency);
            }

            int latency() const override { return dsp::Oversampler::latency; }

            void reset() override
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    os[ch].reset();
                    rough[ch].reset();
                    dry[ch].reset();
                }
                started = false;
                follow = module.choices[ringP::notes] == 1 ? std::exp2 (semitones / 12.0f) : 1.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                using namespace ringP;
                constexpr int half = dsp::Oversampler::latency / 2, full = dsp::Oversampler::latency;
                const auto* freqV    = values (freq, time, count, half);
                const auto* spreadV  = values (spread, time, count, half);
                const auto* carrierV = values (carrier, time, count, half);
                const auto* mixV     = values (mix, time, count, full);
                const int wave = module.choices[ringP::shape];
                float* channels[] { left, right };

                for (int i = 0; i < count; ++i)
                {
                    const float side = spreadV[i] == 0.0f ? 1.0f : std::exp2 (spreadV[i] * 0.01f);
                    const float am = carrierV[i] * 0.01f, wet = mixV[i] * 0.01f;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const double hz = std::min (0.45 * sampleRate, (double) (freqV[i] * follow * (ch == 0 ? 1.0f / side : side)));
                        const double step = hz / (sampleRate * dsp::Oversampler::factor);
                        auto& p = phases[ch];
                        if (! started)
                            p = phaseAt (players[phase].value() / 360.0, hz, time - half, sampleRate);
                        const float x = channels[ch][i];
                        const double advance = draft ? step * dsp::Oversampler::factor : step;
                        const auto multiply = [&] (float v)
                        {
                            const auto t = (float) (p - std::floor (p));
                            p += advance;
                            const float c = oscillator (wave, t, (float) step);
                            return v * (c + am * (0.5f - 0.5f * c));
                        };
                        const float y = draft ? rough[ch].process (x, multiply) : os[ch].process (x, multiply);
                        const float d = dry[ch].process (x);
                        channels[ch][i] = d + (y - d) * wet;
                    }
                    started = true;
                }
            }

        private:
            static float oscillator (int wave, float t, float step)
            {
                if (wave == 0)
                    return std::sin (juce::MathConstants<float>::twoPi * t);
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
            dsp::Undersampler rough[2];
            dsp::FixedDelay dry[2];
            double phases[2] {};
            float follow = 1.0f;
            bool started = false;
        };

        //==============================================================================
        // A chain of identical second-order allpasses (state-variable, so the frequency can move fast without trouble).
        // Written so that 128 of them stay cheap: a stage's output is a * input + (something of its own state), so
        // everything but that one product is worked out for all stages side by side.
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

                for (int i = 0; i < count; ++i)
                {
                    if (freqV[i] != lastFreq || pinchV[i] != lastPinch || spreadV[i] != lastSpread)
                    {
                        lastFreq = freqV[i]; lastPinch = pinchV[i]; lastSpread = spreadV[i];
                        const float side = lastSpread == 0.0f ? 1.0f : std::exp2 (lastSpread * 0.01f);
                        chains[0].set (lastFreq / side, 1.0f / lastPinch, sampleRate);
                        chains[1].set (lastFreq * side, 1.0f / lastPinch, sampleRate);
                    }

                    // Whole stages, and a blend with the next one in between, so an envelope can move the number smoothly.
                    const float wanted = juce::jlimit (0.0f, (float) maxStages, stagesV[i]);
                    const int whole = (int) wanted;
                    const float part = wanted - (float) whole;
                    const int needed = whole + (part > 0.0f ? 1 : 0);
                    for (auto& c : chains)
                        for (int s = used; s < needed; ++s)
                            c.s1[(size_t) s] = c.s2[(size_t) s] = 0.0f;
                    used = needed;

                    const float wet = mixV[i] * 0.01f;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        auto& x = channels[ch][i];
                        const auto& y = chains[ch].run (x, needed);
                        const float out = part > 0.0f ? y[(size_t) whole] + (y[(size_t) whole + 1] - y[(size_t) whole]) * part : y[(size_t) whole];
                        x += (out - x) * wet;
                    }
                }

                level = 0.0f;
                for (auto& c : chains)
                    for (int s = 0; s < used; ++s)
                        level = std::max (level, std::max (std::abs (c.s1[(size_t) s]), std::abs (c.s2[(size_t) s])));
            }

        private:
            struct Coefs { float a = 1.0f, own1 = 0.0f, own2 = 0.0f, s11 = 1.0f, s12 = 0.0f, in1 = 0.0f, s22 = 1.0f, in2 = 0.0f; };

            struct Chain : Coefs
            {
                std::array<float, maxStages + 4> s1 {}, s2 {}, own {}, y {};

                void set (float hz, float k, float rate)
                {
                    const float g = std::tan (juce::MathConstants<float>::pi * juce::jlimit (10.0f, rate * 0.49f, hz) / rate);
                    const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
                    a = 1.0f - 2.0f * k * a2;
                    own1 = -2.0f * k * a1;
                    own2 = 2.0f * k * a2;
                    s11 = 2.0f * a1 - 1.0f;
                    s12 = in1 = 2.0f * a2;
                    s22 = 1.0f - 2.0f * a3;
                    in2 = 2.0f * a3;
                }

                // y[n] = the signal after n stages
                const std::array<float, maxStages + 4>& run (float x, int stages)
                {
                    // Local pointers that can't overlap: MSVC doesn't vectorise the loops without them.
                    const int n = stages;
                    const Coefs c = *this;
                    float* __restrict p1 = s1.data();
                    float* __restrict p2 = s2.data();
                    float* __restrict o = own.data();
                    float* __restrict out = y.data();
                    for (int i = 0; i < n; ++i)
                        o[i] = c.own1 * p1[i] + c.own2 * p2[i];
                    out[0] = x;
                    int i = 0;
                    for (const float b = c.a * c.a, d = b * b, e = b * c.a; i + 4 <= n; i += 4)
                    {
                        const float t1 = o[i], t2 = c.a * t1 + o[i + 1], t3 = c.a * t2 + o[i + 2], t4 = c.a * t3 + o[i + 3];
                        out[i + 1] = c.a * x + t1;
                        out[i + 2] = b * x + t2;
                        out[i + 3] = e * x + t3;
                        x = out[i + 4] = d * x + t4;
                    }
                    for (; i < n; ++i)
                        x = out[i + 1] = c.a * x + o[i];
                    for (i = 0; i < n; ++i)
                    {
                        const float p = p1[i], q = p2[i], v = out[i];
                        p1[i] = c.s11 * p - c.s12 * q + c.in1 * v;
                        p2[i] = c.s12 * p + c.s22 * q + c.in2 * v;
                    }
                    return y;
                }
            };

            Chain chains[2];
            int used = 0;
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
    }

    std::unique_ptr<Effect> Effect::create (const Module& m, double rate)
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
            case ModuleType::sample:
            case ModuleType::numTypes:   break;
        }
        return nullptr;
    }

    //==============================================================================
    LayerRenderer::LayerRenderer (const Layer& l, int rootNote, double rate, bool rough) : layer (l), root (rootNote), sampleRate (rate), draft (rough)
    {
        const auto& d = defOf (ModuleType::sample);
        pitch.prepare (d.params[sampleP::pitch], l.source.params[sampleP::pitch], rate);
        gain.prepare (d.params[sampleP::gain], l.source.params[sampleP::gain], rate);
        length.prepare (d.params[sampleP::length], l.source.params[sampleP::length], rate);
        if (const int mode = l.source.choices[sampleP::stretch]; mode > 0)
            stretcher = std::make_unique<Stretcher> ((Stretcher::Kind) (mode - 1), l.sample->sampleRate);
        for (auto& m : l.effects)
            if (m.on)
            {
                effects.push_back (Effect::create (m, rate));
                effects.back()->draft = draft;
                latency += effects.back()->latency();
                silenceNeeded += effects.back()->tailSamples();
            }
        silenceNeeded += latency + juce::roundToInt (0.02 * rate);
        chainEnd.prepare (effects, rate);
        volume = l.volume <= -59.95f ? 0.0f : l.volume == 0.0f ? 1.0f : dsp::dbToGain (l.volume);
        layer.effects.clear();
        dsp::PitchKernel::table();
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
        for (auto& e : effects)
            e->start (hit);

        const auto fileLength = (double) layer.sample->length();
        first = std::round (fixed (sampleP::start) * 0.01 * fileLength);
        last  = std::round (fixed (sampleP::end) * 0.01 * fileLength);
        fadeIn  = fixed (sampleP::fadeIn) * 0.001f * (float) sampleRate;
        fadeOut = fixed (sampleP::fadeOut) * 0.001f * (float) layer.sample->sampleRate;
        fadeInCurve  = fixed (sampleP::fadeInCurve);
        fadeOutCurve = fixed (sampleP::fadeOutCurve);
        reverse = layer.source.choices[sampleP::reverse] == 1;
        const double track = layer.source.choices[sampleP::keytrack] == 1 ? hit.note - root : 0;
        baseRatio = layer.sample->sampleRate / sampleRate * (track == 0.0 ? 1.0 : std::exp2 (track / 12.0));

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
        stretched = 0.0;
        if (stretching)
            stretcher->start (layer.sample->audio.getReadPointer (0) + (int) first, layer.sample->audio.getReadPointer (1) + (int) first,
                              (int) (last - first), reverse, layer.sample->onsets, (int) first);

        const double delayMs = fixed (sampleP::delay) + noteValueMs (layer.source.choices[sampleP::sync], hit.bpm);
        startTime = withDelay ? (int64) std::llround (delayMs * 0.001 * sampleRate) : 0;

        position = 0.0;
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
            for (auto& [id, values] : prefix->traces.values)
                traces->values[id] = values;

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
        for (auto& e : effects)
            e->moveTo (sources);
    }

    void LayerRenderer::takeRelease (const Patch& newer)
    {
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

    // The sample itself, at the pitch and speed of each moment.
    void LayerRenderer::read (float* left, float* right, int count)
    {
        std::fill (left, left + count, 0.0f);
        std::fill (right, right + count, 0.0f);
        if (sourceEnded)
            return;

        pitch.fill (pitchBuffer.data(), clock, count);
        gain.fill (gainBuffer.data(), clock, count);
        const float* data[] { layer.sample->audio.getReadPointer (0), layer.sample->audio.getReadPointer (1) };
        const double span = last - first, fileRatio = layer.sample->sampleRate / sampleRate;
        GainCache level;
        float lastPitch = 0.0f;
        double ratio = baseRatio;
        const auto ratioAt = [this] (float semitones) { return baseRatio * std::exp2 (semitones / 12.0f); };

        const float* stretchedData[2] {};
        if (stretching)
        {
            // Time first, then pitch by resampling the result: envelopes on the pitch stay exact to the sample.
            length.fill (lengthBuffer.data(), clock, count);
            double ahead = stretched, highest = 1.0;
            for (int i = 0; i < count; ++i)
            {
                const double r = i > 0 && pitchBuffer[(size_t) i] == pitchBuffer[(size_t) i - 1] ? ratio : (ratio = ratioAt (pitchBuffer[(size_t) i]));
                ahead += r;
                highest = std::max (highest, r);
            }
            stretcher->produce (ahead + std::min (1024.0, dsp::PitchKernel::halfWidth * highest) + 2.0, stretched, position,
                                fileRatio / (lengthBuffer[0] * 0.01) / ratioAt (pitchBuffer[0]));
            stretchedData[0] = stretcher->output (0);
            stretchedData[1] = stretcher->output (1);
            ratio = baseRatio;
        }
        const bool plain = pitch.isConstant() && ratioAt (pitch.value()) == 1.0;

        for (int i = 0; i < count; ++i)
        {
            if (position > span - 1.0 + 1.0e-9)
            {
                sourceEnded = true;
                break;
            }
            if (pitchBuffer[(size_t) i] != lastPitch)
                ratio = ratioAt (lastPitch = pitchBuffer[(size_t) i]);

            float l = 0.0f, r = 0.0f;
            const double at = stretching ? stretched : reverse ? last - 1.0 - position : first + position;
            const auto* const* from = stretching ? stretchedData : data;
            const int64 mask = stretching ? stretcher->mask() : -1;
            if (plain && at == std::floor (at))
            {
                l = from[0][(int64) at & mask];
                r = from[1][(int64) at & mask];
            }
            else if (draft)
                readRoughly (from, at, stretching ? 0 : (int64) first, stretching ? std::numeric_limits<int64>::max() : (int64) last - 1, mask, l, r);
            else if (stretching)
                readBetween (from, at, ratio, 0, std::numeric_limits<int64>::max(), mask, l, r);
            else
                readBetween (from, at, ratio, (int64) first, (int64) last - 1, mask, l, r);

            float g = level (gainBuffer[(size_t) i]);
            if (usesKey)
            {
                const int64 now = clock + i;
                g *= releasedAt < 0 ? adsr.held ((float) now) : adsr.releasing (releasedFrom, (float) (now - releasedAt));
            }
            else
            {
                if (fadeIn > 0.0f)
                    g *= bend (std::min (1.0f, (float) (clock + i) / fadeIn), fadeInCurve);
                if (fadeOut > 0.0f)
                    g *= bend (juce::jlimit (0.0f, 1.0f, (float) (span - 1.0 - position) / fadeOut), fadeOutCurve);
            }
            left[i] = l * g;
            right[i] = r * g;
            if (stretching)
            {
                stretched += ratio;
                position += fileRatio / (lengthBuffer[(size_t) i] * 0.01);
            }
            else
                position += ratio;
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
        : sampleRate (rate), solo (soloLayer >= 0), maxLength ((int64) (maxSeconds * rate))
    {
        for (int i = 0; i < (int) patch.layers.size(); ++i)
            if (solo ? i == soloLayer && patch.layers[(size_t) i].sample != nullptr : patch.audible (i))
                layers.push_back (std::make_unique<LayerRenderer> (patch.layers[(size_t) i], patch.rootNote, rate, draft));

        if (! solo)
        {
            for (auto& m : patch.sumEffects)
                if (m.on)
                {
                    sumEffects.push_back (Effect::create (m, rate));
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
        for (auto& e : sumEffects)
            e->start (hit);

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
