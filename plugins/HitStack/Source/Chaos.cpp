#include "Chaos.h"

namespace hs
{
    const std::array<Chaos::Rate, 5>& Chaos::rates()
    {
        static const std::array<Rate, 5> r { { { "1/16", 0.25 }, { "1/8", 0.5 }, { "1/4", 1.0 }, { "1/2", 2.0 }, { "1 bar", 4.0 } } };
        return r;
    }

    void Chaos::newValues (juce::Random& r)
    {
        // One value from each eighth of the range, in another order for each source.
        for (size_t s = 0; s < sources; ++s)
        {
            std::array<int, variants> order {};
            for (int i = 0; i < variants; ++i)
                order[(size_t) i] = i;
            for (int i = variants; --i > 0;)
                std::swap (order[(size_t) i], order[(size_t) r.nextInt (i + 1)]);
            for (size_t v = 0; v < variants; ++v)
                values[v][s] = ((float) order[v] + 0.15f + 0.7f * r.nextFloat()) / (float) variants * 2.0f - 1.0f;
        }
    }

    void Chaos::newSteps (juce::Random& r)
    {
        std::array<int, variants> age {};
        for (auto& a : age)
            a = 1 + r.nextInt (4);
        int previous = -1;
        for (auto& step : steps)
        {
            std::array<int, variants> weight {};
            int sum = 0;
            for (int v = 0; v < variants; ++v)
                sum += weight[(size_t) v] = v == previous ? 0 : age[(size_t) v] * age[(size_t) v];
            int pick = r.nextInt (sum), v = 0;
            while ((pick -= weight[(size_t) v]) >= 0)
                ++v;
            for (auto& a : age)
                ++a;
            age[(size_t) v] = 1;
            step = (juce::uint8) v;
            previous = v;
        }
    }

    Chaos Chaos::random (juce::Random& r)
    {
        Chaos c;
        c.newValues (r);
        c.newSteps (r);
        return c;
    }

    //==============================================================================
    ChaosPlayer::ChaosPlayer()
    {
        for (auto& s : steps)
            s = 0;
    }

    void ChaosPlayer::set (const Chaos& c)
    {
        for (size_t i = 0; i < steps.size(); ++i)
            steps[i] = c.steps[i];
        count = c.length();
        stepBeats = c.stepBeats();
    }

    void ChaosPlayer::follow (bool playing, double beat)
    {
        if (playing && ! wasPlaying)   // from here on everything depends on the song alone
        {
            last = used = -1;
            lastPlace = std::numeric_limits<juce::int64>::min();
        }
        wasPlaying = playing;
        const auto n = (juce::int64) count.load();
        step = playing ? (int) (((place (beat, stepBeats.load()) % n) + n) % n) : -1;
    }

    int ChaosPlayer::next (bool playing, double beat, juce::int64 time, double sampleRate)
    {
        if (last >= 0 && (double) (time - lastTime) < 0.02 * sampleRate)
            return last;
        lastTime = time;

        const int n = count.load();
        int from = used + 1;
        if (playing)
        {
            const auto now = place (beat, stepBeats.load());
            if (now != lastPlace)
                from = (int) (((now % n) + n) % n);
            lastPlace = now;
        }
        used = ((from % n) + n) % n;
        for (int i = 0; i < n; ++i)
            if ((int) steps[(size_t) ((from + i) % n)].load() != last)
            {
                used = (from + i) % n;
                break;
            }
        last = juce::jlimit (0, Chaos::variants - 1, (int) steps[(size_t) used].load());
        usedStep = used;
        usedVariant = last;
        ++hits;
        return last;
    }
}
