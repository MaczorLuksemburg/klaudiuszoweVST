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
        bool modulated = false;
        for (float m : param.mod)
            modulated = modulated || m != 0.0f;
        base = modulatedNorm (*def, param, sources);
        constant = modulated ? def->fromNorm (base) : param.value;   // untouched values stay exact
    }

    void ParamPlayer::fill (float* dest, int64 time, int count)
    {
        if (! hasEnvelope)
        {
            std::fill (dest, dest + count, constant);
            return;
        }
        for (int i = 0; i < count; ++i)
        {
            const double t = (double) (time + i);
            while (cursor + 1 < segments.size() && t >= segments[cursor + 1].start)
                ++cursor;
            const auto& s = segments[cursor];
            float offset = firstOffset;
            if (t >= s.start)
            {
                float x = (float) ((t - s.start) * s.inverseLength);
                if (s.curve != 0.0f)
                    x = (std::exp (s.curve * x) - 1.0f) * s.scale;
                offset = s.from + (s.to - s.from) * x;
            }
            dest[i] = def->fromNorm (base + param.env.range * offset);
        }
    }

    //==============================================================================
    Effect::Effect (const Module& m, double rate) : module (m), sampleRate ((float) rate)
    {
        const auto& d = m.def();
        for (size_t i = 0; i < d.params.size(); ++i)
            players[i].prepare (d.params[i], m.params[i], rate);
    }

    void Effect::start (const SourceValues& sources)
    {
        const auto count = module.def().params.size();
        for (size_t i = 0; i < count; ++i)
        {
            players[i].start (sources);
            buffers[i].fill (players[i].value());
        }
        reset();
    }

    const float* Effect::values (int i, int64 time, int count, int delay)
    {
        auto& p = players[(size_t) i];
        auto& b = buffers[(size_t) i];
        if (! p.isConstant())
            p.fill (b.data(), time - delay, count);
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
                        float y = os[ch].process ((x - clean) * g, [&] (float v)
                                                  { return dsp::waveshape (mode, v + b, curve.data()) - zero; });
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
                neutral = sign > 0.0f && constant (volume) && constant (pan) && constant (width)
                       && players[volume].value() == 0.0f && players[pan].value() == 0.0f && players[width].value() == 100.0f;
            }

            void process (float* left, float* right, int count, int64 time) override
            {
                if (neutral)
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
            bool neutral = true;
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
            case ModuleType::sample:
            case ModuleType::numTypes:   break;
        }
        return nullptr;
    }

    //==============================================================================
    LayerRenderer::LayerRenderer (const Layer& l, int rootNote, double rate) : layer (l), root (rootNote), sampleRate (rate)
    {
        const auto& d = defOf (ModuleType::sample);
        pitch.prepare (d.params[sampleP::pitch], l.source.params[sampleP::pitch], rate);
        gain.prepare (d.params[sampleP::gain], l.source.params[sampleP::gain], rate);
        for (auto& m : l.effects)
            if (m.on)
            {
                effects.push_back (Effect::create (m, rate));
                latency += effects.back()->latency();
                silenceNeeded += effects.back()->tailSamples();
            }
        silenceNeeded += latency + juce::roundToInt (0.02 * rate);
        volume = l.volume <= -59.95f ? 0.0f : l.volume == 0.0f ? 1.0f : dsp::dbToGain (l.volume);
        layer.effects.clear();
        dsp::SincTable::touch();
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
        for (auto& e : effects)
            e->start (hit.sources);

        const auto length = (double) layer.sample->length();
        first = std::round (fixed (sampleP::start) * 0.01 * length);
        last  = std::round (fixed (sampleP::end) * 0.01 * length);
        fadeIn  = fixed (sampleP::fadeIn) * 0.001f * (float) sampleRate;
        fadeOut = fixed (sampleP::fadeOut) * 0.001f * (float) layer.sample->sampleRate;
        fadeInCurve  = fixed (sampleP::fadeInCurve);
        fadeOutCurve = fixed (sampleP::fadeOutCurve);
        reverse = layer.source.choices[sampleP::reverse] == 1;
        const double track = layer.source.choices[sampleP::keytrack] == 1 ? hit.note - root : 0;
        baseRatio = layer.sample->sampleRate / sampleRate * (track == 0.0 ? 1.0 : std::exp2 (track / 12.0));

        const double delayMs = fixed (sampleP::delay) + noteValueMs (layer.source.choices[sampleP::sync], hit.bpm);
        startTime = withDelay ? (int64) std::llround (delayMs * 0.001 * sampleRate) : 0;

        position = 0.0;
        clock = 0;
        silent = 0;
        sourceEnded = last - first < 1.0;
        done = sourceEnded;

        // Run through the chain's latency now: its first output sample then lands exactly on the start.
        for (int left = latency; left > 0 && ! done;)
        {
            const int n = std::min (left, Effect::maxBlock);
            run (tempL.data(), tempR.data(), n);
            left -= n;
        }
    }

    // The sample itself, at the pitch of each moment.
    void LayerRenderer::read (float* left, float* right, int count)
    {
        std::fill (left, left + count, 0.0f);
        std::fill (right, right + count, 0.0f);
        if (sourceEnded)
            return;

        pitch.fill (pitchBuffer.data(), clock, count);
        gain.fill (gainBuffer.data(), clock, count);
        const float* data[] { layer.sample->audio.getReadPointer (0), layer.sample->audio.getReadPointer (1) };
        const double span = last - first;
        GainCache level;
        float lastPitch = 0.0f;
        double ratio = baseRatio;

        for (int i = 0; i < count; ++i)
        {
            if (position > span - 1.0 + 1.0e-9)
            {
                sourceEnded = true;
                break;
            }
            if (pitchBuffer[(size_t) i] != lastPitch)
                ratio = baseRatio * std::exp2 ((lastPitch = pitchBuffer[(size_t) i]) / 12.0f);

            const double at = reverse ? last - 1.0 - position : first + position;
            const auto whole = (int64) std::floor (at);
            const float fraction = (float) (at - (double) whole);
            float l = 0.0f, r = 0.0f;

            if (fraction == 0.0f && ratio <= 1.0)
            {
                l = data[0][whole];
                r = data[1][whole];
            }
            else
            {
                const float squeeze = ratio > 1.0 ? (float) (1.0 / ratio) : 1.0f;
                const int reach = std::min ((int) std::ceil ((float) dsp::SincTable::halfWidth / squeeze), 1024);
                const int from = (int) std::max ((int64) first, whole - reach + 1);
                const int to = (int) std::min ((int64) last - 1, whole + reach);
                for (int k = from; k <= to; ++k)
                {
                    const float w = dsp::SincTable::at (((float) (k - whole) - fraction) * squeeze);
                    l += data[0][k] * w;
                    r += data[1][k] * w;
                }
                l *= squeeze;
                r *= squeeze;
            }

            float g = level (gainBuffer[(size_t) i]);
            if (fadeIn > 0.0f)
                g *= bend (std::min (1.0f, (float) (clock + i) / fadeIn), fadeInCurve);
            if (fadeOut > 0.0f)
                g *= bend (juce::jlimit (0.0f, 1.0f, (float) (span - 1.0 - position) / fadeOut), fadeOutCurve);
            left[i] = l * g;
            right[i] = r * g;
            position += ratio;
        }
    }

    void LayerRenderer::run (float* left, float* right, int count)
    {
        read (left, right, count);
        int64 time = clock;
        for (auto& e : effects)
        {
            e->process (left, right, count, time);
            time -= e->latency();
            if (traces != nullptr && time >= 0)
                traces->values[e->id()].push_back (e->meter());
        }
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
        done = silent >= silenceNeeded;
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
    HitRenderer::HitRenderer (const Patch& patch, double rate, int soloLayer)
        : sampleRate (rate), solo (soloLayer >= 0), maxLength ((int64) (maxSeconds * rate))
    {
        for (int i = 0; i < (int) patch.layers.size(); ++i)
            if (solo ? i == soloLayer && patch.layers[(size_t) i].sample != nullptr : patch.audible (i))
                layers.push_back (std::make_unique<LayerRenderer> (patch.layers[(size_t) i], patch.rootNote, rate));

        if (! solo)
        {
            for (auto& m : patch.sumEffects)
                if (m.on)
                {
                    sumEffects.push_back (Effect::create (m, rate));
                    latency += sumEffects.back()->latency();
                    silenceNeeded += sumEffects.back()->tailSamples();
                }
        }
        silenceNeeded += latency;
    }

    void HitRenderer::collect (Traces* t)
    {
        traces = t;
        for (auto& l : layers)
            l->collect (solo ? t : nullptr);
    }

    void HitRenderer::start (const HitInput& hit)
    {
        for (auto& l : layers)
            l->start (hit, ! solo);
        for (auto& e : sumEffects)
            e->start (hit.sources);

        clock = 0;
        silent = 0;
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

    void HitRenderer::nextBlock()
    {
        bufferL.fill (0.0f);
        bufferR.fill (0.0f);
        bool running = false;
        for (auto& l : layers)
            running = l->add (bufferL.data(), bufferR.data(), block, clock) || running;

        int64 time = clock;
        for (auto& e : sumEffects)
        {
            e->process (bufferL.data(), bufferR.data(), block, time);
            time -= e->latency();
            if (traces != nullptr && time >= 0)
                traces->values[e->id()].push_back (e->meter());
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
            ended = silent > silenceNeeded;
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
