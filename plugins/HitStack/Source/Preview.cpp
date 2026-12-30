#include "Preview.h"

namespace hs
{
    // How many blocks at the front are the same, -1 = not even the sample.
    int PreviewMaker::sameBlocks (const Front& a, const Front& b)
    {
        if (a.layer.sample != b.layer.sample || ! (a.layer.source == b.layer.source))
            return -1;
        const auto& x = a.layer.effects;
        const auto& y = b.layer.effects;
        const bool sameAround = a.others == b.others;
        size_t n = 0;
        while (n < std::min (x.size(), y.size()) && x[n] == y[n] && (sameAround || x[n].listensTo == 0))
            ++n;
        return (int) n;
    }

    PreviewMaker::Front PreviewMaker::describe (const PreviewJob& job, double rate)
    {
        Front f;
        f.rate = rate;
        f.input = job.input;
        f.input.gate = job.gateMs < 0.0 ? -1 : (int) (job.gateMs * 100.0);   // compared only
        if (job.layer >= 0 && job.layer < (int) job.patch->layers.size())
            f.layer = job.patch->layers[(size_t) job.layer];
        std::erase_if (f.layer.effects, [] (auto& m) { return ! m.on; });
        if (std::any_of (f.layer.effects.begin(), f.layer.effects.end(), [] (auto& m) { return m.listensTo != 0; }))
        {
            f.others = job.patch->layers;
            f.others[(size_t) job.layer].effects.clear();   // compared by itself
        }
        return f;
    }

    bool PreviewMaker::holds (const Front& kept, const Front& wanted, size_t samples) const
    {
        return kept.prefix.complete && kept.covers >= samples && sameBlocks (kept, wanted) >= (int) kept.prefix.index && kept.rate == wanted.rate
            && kept.input.sources == wanted.input.sources && kept.input.semitones == wanted.input.semitones && kept.input.note == wanted.input.note
            && kept.input.bpm == wanted.input.bpm && kept.input.gate == wanted.input.gate;
    }

    double PreviewMaker::costFrom (int block, size_t blocks, bool draft) const
    {
        const auto& known = costs[draft ? 1 : 0];
        if (const auto found = known.find (block); found != known.end())
            return found->second;
        const auto whole = known.find (-1);
        return whole == known.end() ? 0.0 : whole->second * (double) (blocks - (size_t) std::max (0, block)) / (double) (blocks + 1);
    }

    static size_t samplesOf (const PreviewJob& job, double rate, bool draft)
    {
        // Without a note length a loop that waits for the key has no end; anything else is over by then.
        const double all = job.gateMs < 0.0 ? HitRenderer::maxSeconds * rate : 1.0e9;
        return (size_t) (draft ? std::min (all, std::max (1.0, job.visibleMs * 0.001 * rate)) : all);
    }

    // Every column on screen still stands for 16 values or more, and it is only done where a draft wouldn't be smooth otherwise.
    int PreviewMaker::strideFor (const PreviewJob& job, double rate)
    {
        constexpr double columns = 1000.0, smooth = 9.0;   // ms
        const double perColumn = std::min (job.visibleMs, canvas.left.empty() ? 1.0e9 : (double) canvas.left.size() * 1000.0 / rate) * 0.001 * rate / columns;
        for (int n = 1; n <= 4; n *= 2)
            if (every = n; n >= std::min (trusted, maxStride) || perColumn < 32.0 * n || expectedMs (job, rate, true) < smooth)
                break;
        return every;
    }

    // The loudest value in each of 200 parts.
    std::vector<float> PreviewMaker::outline (double samples) const
    {
        std::vector<float> parts (200, 0.0f);
        const auto bins = std::min (canvas.peaks.low.size(), (size_t) (samples / Peaks::size));
        for (size_t i = 0; i < bins; ++i)
        {
            auto& p = parts[i * parts.size() / bins];
            p = std::max (p, std::max (canvas.peaks.high[i], -canvas.peaks.low[i]));
        }
        return parts;
    }

    double PreviewMaker::expectedMs (const PreviewJob& job, double fullRate, bool draft)
    {
        const double rate = draft ? fullRate / every : fullRate;
        const auto wanted = describe (job, rate);
        const auto& kept = fronts[draft ? 1 : 0];
        return (draft ? 1.0 / every : 1.0) * costFrom (holds (kept, wanted, samplesOf (job, rate, draft)) ? (int) kept.prefix.index : -1, wanted.layer.effects.size(), draft);
    }

    void PreviewMaker::giveUp()
    {
        if (run != nullptr && ! drafting)
            costs[0][run->from] = std::max (run->spent * 2.0, 50.0);
        run = nullptr;
    }

    void PreviewMaker::begin (const PreviewJob& job, double fullRate, bool draft)
    {
        if (job.layer != canvas.layer || last.layer.sample == nullptr || job.layer < 0 || job.layer >= (int) job.patch->layers.size()
            || last.layer.sample != job.patch->layers[(size_t) job.layer].sample)
            trusted = 4;
        every = draft ? strideFor (job, fullRate) : 1;
        running = job.patch;
        const double rate = fullRate / every;
        run = std::make_unique<Run>();
        drafting = draft;
        auto& r = *run;
        r.end = samplesOf (job, rate, draft);
        r.renderer = std::make_unique<HitRenderer> (*job.patch, rate, job.layer, draft);
        r.renderer->collect (&r.traces);
        if (canvas.layer != job.layer || canvas.sampleRate != fullRate)
        {
            canvas = {};
            canvas.layer = job.layer;
            canvas.sampleRate = fullRate;
            turned = -1;
        }
        canvas.complete = false;

        auto input = job.input;
        if (job.gateMs >= 0.0)
            input.gate = HitRenderer::gateFor ((juce::int64) (job.gateMs * 0.001 * rate), r.renderer->ahead());
        if (auto* chain = r.renderer->soloLayer())
        {
            r.next = describe (job, rate);
            r.next.ahead = chain->ahead();
            const int unchanged = sameBlocks (r.next, last);
            const auto sameKinds = [&] { return std::equal (r.next.layer.effects.begin(), r.next.layer.effects.end(), last.layer.effects.begin(), last.layer.effects.end(),
                                                            [] (auto& a, auto& b) { return a.id == b.id; }); };
            if (! sameKinds())
                trusted = 4;
            if (unchanged < (int) std::max (r.next.layer.effects.size(), last.layer.effects.size()))
                turned = unchanged;
            last.layer = r.next.layer;
            last.others = r.next.others;
            turned = std::min (turned, (int) r.next.layer.effects.size());

            const auto& kept = fronts[draft ? 1 : 0];
            if (holds (kept, r.next, r.end) && kept.ahead == r.next.ahead)
            {
                chain->playFrom (&kept.prefix);
                r.from = (int) kept.prefix.index;
            }
            if (turned >= 0 && r.from != turned)
            {
                r.next.prefix.index = (size_t) turned;
                r.next.covers = r.end;
                if (r.from <= turned)
                {
                    chain->record (&r.next.prefix);
                    r.recording = true;
                }
            }
        }
        r.renderer->start (input);
    }

    bool PreviewMaker::step (double milliseconds)
    {
        const juce::ScopedNoDenormals none;
        auto& r = *run;
        const auto began = juce::Time::getMillisecondCounterHiRes();
        const auto from = r.position * (size_t) every;
        bool over = false;
        while (! over)
        {
            constexpr size_t chunk = 512;
            const size_t place = r.position * (size_t) every, size = chunk * (size_t) every;
            if (canvas.left.size() < place + size)
            {
                canvas.left.resize (place + size, 0.0f);
                canvas.right.resize (place + size, 0.0f);
            }
            if (every == 1)
                r.renderer->render (canvas.left.data() + place, canvas.right.data() + place, (int) chunk);
            else
            {
                std::array<float, chunk> l, right;
                r.renderer->render (l.data(), right.data(), (int) chunk);
                for (size_t i = 0; i < size; ++i)
                {
                    canvas.left[place + i] = l[i / (size_t) every];
                    canvas.right[place + i] = right[i / (size_t) every];
                }
            }
            r.position += chunk;
            over = r.renderer->finished() || r.position >= r.end;
            if (juce::Time::getMillisecondCounterHiRes() - began > milliseconds)
                break;
        }
        const size_t reached = r.position * (size_t) every;
        canvas.peaks.update (canvas.left.data(), canvas.right.data(), from, reached);

        // The blocks' own pictures, one value per 64 samples. Blocks that weren't run have shorter ones.
        const auto values = reached / 64;
        for (auto& [id, fresh] : r.traces.values)
        {
            auto& all = canvas.traces.values[id];
            if (all.size() < values)
                all.resize (values, 0.0f);
            const auto have = std::min (values, fresh.size() * (size_t) every);
            for (size_t i = 0; i < have; ++i)
                all[i] = fresh[i / (size_t) every];
            std::fill (all.begin() + (std::ptrdiff_t) have, all.begin() + (std::ptrdiff_t) values, 0.0f);
        }
        // The loop's rounds, at the full rate. Until this pass is over the ones beyond it are the last picture's.
        auto& turns = canvas.traces.turns;
        std::erase_if (turns, [&] (auto& t) { return over || t.at < (juce::int64) reached; });
        std::vector<TimeMap::Turn> fresh;
        for (const auto& t : r.traces.turns)
            if (t.at * every < (juce::int64) reached)
                fresh.push_back ({ t.at * every, t.back * every, t.fade * every });
        turns.insert (turns.begin(), fresh.begin(), fresh.end());
        r.spent += juce::Time::getMillisecondCounterHiRes() - began;
        if (! over)
            return false;

        const bool ended = r.renderer->finished();
        if (ended)   // nothing of an older, longer sound may stay
        {
            canvas.left.resize (reached);
            canvas.right.resize (reached);
            canvas.peaks.resize (reached);
            for (auto& [id, all] : canvas.traces.values)
                all.resize (values, 0.0f);
        }
        std::erase_if (canvas.traces.values, [&] (auto& t) { return ! r.traces.values.contains (t.first); });
        canvas.complete = ! drafting;
        if (r.recording)
        {
            r.renderer->soloLayer()->finishRecording();
            if (ended)
                r.next.covers = (size_t) 1.0e9;
            fronts[drafting ? 1 : 0] = std::move (r.next);
        }
        costs[drafting ? 1 : 0][r.from] = r.spent * every;
        if (drafting)
        {
            sketchedSamples = (double) reached;
            sketch = outline (sketchedSamples);
            sketched = every > 1 ? running : nullptr;
            sketchedEvery = every;
        }
        else if (sketched == running && sketched != nullptr)
        {
            // How far off was the draft before this?
            const auto exact = outline (std::min (sketchedSamples, (double) reached));
            float error = 0.0f, whole = 0.0f;
            for (size_t i = 0; i < exact.size(); ++i)
            {
                error += std::abs (exact[i] - sketch[i]);
                whole += exact[i];
            }
            if (error > 0.08f * whole)
                trusted = std::max (1, sketchedEvery / 2);
            sketched = nullptr;
        }
        run = nullptr;
        return true;
    }

    PreviewPtr PreviewMaker::picture()
    {
        // Pictures nobody looks at any more are used again: a new one of several megabytes per frame would cost more than the copy.
        for (auto& c : copies)
        {
            if (c == nullptr)
                c = std::make_shared<Preview>();
            if (c.use_count() == 1)
            {
                *c = canvas;
                return c;
            }
        }
        return std::make_shared<Preview> (canvas);
    }
}
