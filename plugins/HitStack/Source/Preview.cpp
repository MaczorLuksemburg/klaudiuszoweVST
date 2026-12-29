#include "Preview.h"

namespace hs
{
    // How many blocks at the front are the same, -1 = not even the sample.
    static int sameBlocks (const Layer& a, const Layer& b)
    {
        if (a.sample != b.sample || ! (a.source == b.source))
            return -1;
        int n = 0;
        while (n < (int) std::min (a.effects.size(), b.effects.size()) && a.effects[(size_t) n] == b.effects[(size_t) n])
            ++n;
        return n;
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
        return f;
    }

    bool PreviewMaker::holds (const Front& kept, const Front& wanted, size_t samples) const
    {
        return kept.prefix.complete && kept.covers >= samples && sameBlocks (kept.layer, wanted.layer) >= (int) kept.prefix.index && kept.rate == wanted.rate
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
        return draft ? (size_t) std::min (1.0e9, std::max (1.0, job.visibleMs * 0.001 * rate)) : (size_t) 1.0e9;
    }

    double PreviewMaker::expectedMs (const PreviewJob& job, double rate, bool draft)
    {
        const auto wanted = describe (job, rate);
        const auto& kept = fronts[draft ? 1 : 0];
        return costFrom (holds (kept, wanted, samplesOf (job, rate, draft)) ? (int) kept.prefix.index : -1, wanted.layer.effects.size(), draft);
    }

    void PreviewMaker::giveUp()
    {
        if (run != nullptr && ! drafting)
            costs[0][run->from] = std::max (run->spent * 2.0, 50.0);
        run = nullptr;
    }

    void PreviewMaker::begin (const PreviewJob& job, double rate, bool draft)
    {
        run = std::make_unique<Run>();
        drafting = draft;
        auto& r = *run;
        r.end = samplesOf (job, rate, draft);
        r.renderer = std::make_unique<HitRenderer> (*job.patch, rate, job.layer, draft);
        r.renderer->collect (&r.traces);
        if (canvas.layer != job.layer || canvas.sampleRate != rate)
        {
            canvas = {};
            canvas.layer = job.layer;
            canvas.sampleRate = rate;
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
            const int unchanged = sameBlocks (r.next.layer, lastLayer);
            if (unchanged < (int) std::max (r.next.layer.effects.size(), lastLayer.effects.size()))
                turned = unchanged;
            lastLayer = r.next.layer;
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
        const auto from = r.position;
        bool over = false;
        while (! over)
        {
            constexpr size_t chunk = 512;
            if (canvas.left.size() < r.position + chunk)
            {
                canvas.left.resize (r.position + chunk, 0.0f);
                canvas.right.resize (r.position + chunk, 0.0f);
            }
            r.renderer->render (canvas.left.data() + r.position, canvas.right.data() + r.position, (int) chunk);
            r.position += chunk;
            over = r.renderer->finished() || r.position >= r.end;
            if (juce::Time::getMillisecondCounterHiRes() - began > milliseconds)
                break;
        }
        canvas.peaks.update (canvas.left.data(), canvas.right.data(), from, r.position);

        // The blocks' own pictures, one value per 64 samples. Blocks that weren't run have shorter ones.
        const auto values = r.position / 64;
        for (auto& [id, fresh] : r.traces.values)
        {
            auto& all = canvas.traces.values[id];
            if (all.size() < values)
                all.resize (values, 0.0f);
            const auto have = std::min (values, fresh.size());
            std::copy_n (fresh.begin(), have, all.begin());
            std::fill (all.begin() + (std::ptrdiff_t) have, all.begin() + (std::ptrdiff_t) values, 0.0f);
        }
        r.spent += juce::Time::getMillisecondCounterHiRes() - began;
        if (! over)
            return false;

        const bool ended = r.renderer->finished();
        if (ended)   // nothing of an older, longer sound may stay
        {
            canvas.left.resize (r.position);
            canvas.right.resize (r.position);
            canvas.peaks.resize (r.position);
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
        costs[drafting ? 1 : 0][r.from] = r.spent;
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
