#include "Engine.h"

namespace hs
{
    //==============================================================================
    HitInput HitKey::input (const Patch& patch) const
    {
        const int rootNote = patch.rootNote;
        HitInput in;
        in.note = note;
        in.semitones = (float) (note - rootNote);
        in.bpm = bpm;
        in.gate = gate;
        for (size_t i = 0; i < numMacros; ++i)
            in.sources[i] = (float) macros[i] / 255.0f;
        in.sources[sourceVelocity] = (float) velocity / (float) (velocitySteps - 1);
        in.sources[sourceKey] = juce::jlimit (-1.0f, 1.0f, (float) (note - rootNote) / 24.0f);
        for (size_t i = 0; i < Chaos::sources; ++i)
            in.sources[sourceChaos1 + i] = patch.chaos.values[variant][i];
        return in;
    }

    PatchUsage PatchUsage::of (const Patch& patch)
    {
        PatchUsage u;
        const auto look = [&u] (const Module& m)
        {
            if (! m.on)
                return;
            for (size_t i = 0; i < m.def().params.size(); ++i)
            {
                const auto& mod = m.params[i].mod;
                for (size_t k = 0; k < numMacros; ++k)
                    u.macros[k] = u.macros[k] || mod[k] != 0.0f;
                u.velocity = u.velocity || mod[sourceVelocity] != 0.0f;
                u.note = u.note || mod[sourceKey] != 0.0f;
                u.chaos = u.chaos || mod[sourceChaos1] != 0.0f || mod[sourceChaos2] != 0.0f;
            }
            u.note = u.note || (m.type == ModuleType::ringMod && m.choices[ringP::notes] == 1);
        };

        // Audible layers, and those that FM and AM blocks listen to: with their effects, or the sample alone.
        std::vector<const Layer*> whole, sampleOnly;
        const auto listen = [&] (const std::vector<Module>& effects, auto&& layer) -> void
        {
            for (auto& m : effects)
            {
                look (m);
                if (m.on && m.canListen() && m.listensTo != 0)
                    if (const auto* other = patch.layerOf (m.listensTo))
                        layer (*other, m.choices[modP::taken] == 1, layer);
            }
        };
        const auto layer = [&] (const Layer& l, bool alone, auto&& self) -> void
        {
            auto& seen = alone ? sampleOnly : whole;
            if (std::find (seen.begin(), seen.end(), &l) != seen.end())
                return;
            seen.push_back (&l);
            look (l.source);
            u.note = u.note || l.source.choices[sampleP::keytrack] == 1;
            u.tempo = u.tempo || l.source.choices[sampleP::sync] != 0 || (l.loops() && l.source.choices[sampleP::loopSync] != 0);
            u.loops = u.loops || l.loopsByKey();
            u.gate = u.gate || l.loopsByKey();
            if (l.source.choices[sampleP::amp] == 1)
            {
                u.gate = true;
                u.releaseMs = std::max ({ 1.0f, u.releaseMs, l.source.params[sampleP::release].value });
            }
            if (! alone)
                listen (l.effects, self);
        };
        for (int i = 0; i < (int) patch.layers.size(); ++i)
            if (patch.audible (i))
                layer (patch.layers[(size_t) i], false, layer);
        listen (patch.sumEffects, layer);
        return u;
    }

    HitKey PatchUsage::reduce (HitKey key, juce::uint64 revision, int rootNote) const
    {
        key.revision = revision;
        if (! note)     key.note = (juce::uint8) rootNote;
        if (! velocity) key.velocity = HitKey::velocitySteps - 1;
        if (! tempo)    key.bpm = 120.0f;
        if (! gate)     key.gate = -1;
        if (! chaos)    key.variant = 0;
        for (size_t i = 0; i < numMacros; ++i)
            if (! macros[i])
                key.macros[i] = 0;
        return key;
    }

    //==============================================================================
    class RenderPool::Worker : public juce::Thread
    {
    public:
        explicit Worker (RenderPool& p) : juce::Thread ("HitStack render"), pool (p) {}
        void run() override { pool.work (*this); }

    private:
        RenderPool& pool;
    };

    RenderPool::RenderPool()
    {
        constexpr size_t mega = 1024 * 1024;
        limit = juce::jlimit ((size_t) 128, (size_t) 1024, (size_t) std::max (0, juce::SystemStats::getMemorySizeInMegabytes()) / 32) * mega;
        for (int i = 0; i < numThreads; ++i)
        {
            workers.push_back (std::make_unique<Worker> (*this));
            workers.back()->startThread (juce::Thread::Priority::low);
        }
    }

    RenderPool::~RenderPool()
    {
        for (auto& w : workers)
            w->signalThreadShouldExit();
        changed.notify_all();
        for (auto& w : workers)
            w->stopThread (10000);
    }

    void RenderPool::add (Client* c)
    {
        const std::lock_guard lock (mutex);
        clients.push_back (c);
    }

    void RenderPool::remove (Client* c)
    {
        std::unique_lock lock (mutex);
        c->removed = true;
        std::erase (clients, c);
        changed.wait (lock, [c] { return c->busy == 0; });
    }

    void RenderPool::wake() { changed.notify_all(); }

    void RenderPool::makeRoom()
    {
        while (bytes.load() > limit.load())
        {
            Client* found = nullptr;
            auto first = std::numeric_limits<juce::uint32>::max();
            for (auto* c : clients)
                if (const auto use = c->oldestRender(); use < first)
                {
                    first = use;
                    found = c;
                }
            if (found == nullptr)
                return;   // everything is playing right now
            found->dropOldestRender();
        }
    }

    void RenderPool::work (juce::Thread& thread)
    {
        const juce::ScopedNoDenormals noDenormals;
        std::unique_lock lock (mutex);
        size_t idle = 0;
        while (! thread.threadShouldExit())
        {
            if (clients.empty() || idle >= clients.size())
            {
                idle = 0;
                changed.wait_for (lock, std::chrono::milliseconds (clients.empty() ? 200 : 4));
                continue;
            }

            auto* client = clients[next++ % clients.size()];
            ++client->busy;
            lock.unlock();
            const bool worked = client->renderSomething();
            lock.lock();
            --client->busy;
            if (worked)
                makeRoom();
            if (client->removed)
                changed.notify_all();
            idle = worked ? 0 : idle + 1;
        }
    }

    //==============================================================================
    Engine::Engine()
    {
        // Built here so the audio thread never has to.
        dsp::SincTable::touch();
        dsp::Oversampler::touch();
        dsp::PitchKernel::touch();
        pool->add (this);
    }

    Engine::~Engine()
    {
        latestRevision = ~(juce::uint64) 0;
        pool->remove (this);
        while (numStored > 0)
            remove (0);
    }

    int Engine::oldest() const
    {
        int found = -1;
        for (int i = 0; i < numStored; ++i)
            if (stored[(size_t) i]->users.load() == 0 && (found < 0 || stored[(size_t) i]->lastUse.load() < stored[(size_t) found]->lastUse.load()))
                found = i;
        return found;
    }

    std::unique_ptr<Engine::Stored> Engine::remove (int index)
    {
        std::unique_ptr<Stored> gone (stored[(size_t) index]);
        storedBytes -= gone->bytes();
        pool->bytes -= gone->bytes();
        stored[(size_t) index] = stored[(size_t) --numStored];
        return gone;
    }

    juce::uint32 Engine::oldestRender()
    {
        const juce::SpinLock::ScopedLockType hold (storeLock);
        const int i = oldest();
        return i < 0 ? std::numeric_limits<juce::uint32>::max() : stored[(size_t) i]->lastUse.load();
    }

    void Engine::dropOldestRender()
    {
        std::unique_ptr<Stored> gone;   // freed after the lock
        const juce::SpinLock::ScopedLockType hold (storeLock);
        if (const int i = oldest(); i >= 0)
            gone = remove (i);
    }

    void Engine::prepare (double rate)
    {
        for (auto& v : voices)
            if (v.active)
                release (v);
        tailLeft = 0;
        if (std::abs (rate - sampleRate) < 1.0e-6 && latest != nullptr)
            return;

        PatchPtr patch;
        {
            const std::lock_guard lock (jobs);
            sampleRate = rate;
            patch = latest;
        }
        if (patch != nullptr)
            setPatch (patch);   // a new revision: renders at the old rate are dropped
    }

    void Engine::Compiled::addRenderer()
    {
        const int i = ready.load();
        renderers[(size_t) i] = std::make_unique<HitRenderer> (*patch, rate);
        ready = i + 1;
    }

    void Engine::setPatch (PatchPtr patch)
    {
        auto next = std::make_unique<Compiled>();
        double rate = 0.0;
        {
            const std::lock_guard lock (jobs);
            rate = sampleRate;
        }
        next->patch = patch;
        next->rate = rate;
        next->usage = PatchUsage::of (*patch);
        // While a knob is being turned the next patch is only a moment away, and one note at most will play this one.
        const auto now = juce::Time::getMillisecondCounter();
        const bool turning = now - lastPatch < restMs && backgroundOn.load();
        for (int i = 0; i < (turning ? 2 : liveRenderers); ++i)
            next->addRenderer();

        const std::lock_guard lock (jobs);
        const auto revision = latestRevision.load() + 1;
        next->revision = revision;
        latest = std::move (patch);
        latestUsage = next->usage;
        latestRevision = revision;

        // Have what was played last ready again before it is needed.
        lastEdit = now - lastPatch < restMs ? now : now - restMs;   // a single edit renders at once
        lastPatch = now;
        wanted.clear();
        const int again = juce::jlimit (latestUsage.chaos ? Chaos::variants : 2, maxAgain, (int) (1200.0 / renderMs));   // long sounds: only the newest few
        for (auto& h : recent)
        {
            const auto key = latestUsage.reduce (h.played, revision, latest->rootNote);
            if ((int) wanted.size() < again && timesHeard (key) >= timesNeeded (key))
                for (auto k = key; k.variant < (latestUsage.chaos ? Chaos::variants : 1); ++k.variant)
                    if (std::find (wanted.begin(), wanted.end(), k) == wanted.end())
                        wanted.push_back (k);
        }

        // Whoever takes a patch out of `pending` takes over its first user: here when no block came in between.
        auto* fresh = next.get();
        compiledPatches.push_back (std::move (next));
        if (auto* skipped = pending.exchange (fresh))
            --skipped->users;
        collectGarbage();
        pool->wake();
    }

    // Called with `jobs` held. How often a hit that sounds like this one was played.
    int Engine::timesHeard (const HitKey& reduced) const
    {
        auto key = reduced;
        key.variant = 0;   // chance decides which one comes, so they count together
        int times = 0;
        for (auto& h : recent)
            if (latestUsage.reduce (h.played, key.revision, latest->rootNote) == key)
                times += h.times;
        return times;
    }

    size_t Engine::neededOf (const HitKey& key) const
    {
        if (! latestUsage.loops || key.gate >= 0)
            return 0;
        int longest = 0;
        for (auto& h : recent)
        {
            auto held = latestUsage.reduce (h.played, key.revision, latest->rootNote);
            const int gate = std::exchange (held.gate, -1);
            held.variant = key.variant;
            if (held == key)
                longest = std::max (longest, gate);
        }
        return (size_t) (sampleRate * juce::jlimit (1.5, HitRenderer::maxSeconds, 0.5 + 1.5 * longest * HitRenderer::block / sampleRate));
    }

    void Engine::want (const HitKey& first)
    {
        std::vector<std::unique_ptr<Stored>> tooShort;   // freed after the lock
        for (int v = latestUsage.chaos ? Chaos::variants : 1; --v >= 0;)
        {
            auto key = first;
            key.variant = (juce::uint8) v;
            if (std::find (wanted.begin(), wanted.end(), key) != wanted.end() || std::find (running.begin(), running.end(), key) != running.end())
                continue;
            {
                const juce::SpinLock::ScopedLockType hold (storeLock);
                if (auto* there = findStored (key))
                {
                    there->once = false;
                    if (! there->partial || there->users.load() > 0 || there->left.size() + there->margin() > neededOf (key))
                        continue;
                    tooShort.push_back (remove ((int) (std::find (stored.begin(), stored.begin() + numStored, there) - stored.begin())));
                }
            }
            wanted.push_front (key);
        }
    }

    // Called with `jobs` held.
    void Engine::collectGarbage()
    {
        std::vector<std::unique_ptr<Compiled>> unused;
        {
            for (auto& c : compiledPatches)
                if (c->users.load() == 0)
                    unused.push_back (std::move (c));
        }
        std::erase_if (compiledPatches, [] (auto& c) { return c == nullptr; });

        // Renders of older patches, then the least recently used ones when there are too many.
        std::vector<std::unique_ptr<Stored>> dropped;
        {
            const juce::SpinLock::ScopedLockType hold (storeLock);
            const auto revision = latestRevision.load();
            const auto now = juce::Time::getMillisecondCounter();
            for (int i = numStored; --i >= 0;)
            {
                const auto& h = *stored[(size_t) i];
                if (h.users.load() == 0 && (h.once || h.key.revision != revision) && (h.made == 0 || now - h.made > 500))   // give its hit time to pick it up
                    dropped.push_back (remove (i));
            }
            for (int i; numStored > maxStored - 8 && (i = oldest()) >= 0;)
                dropped.push_back (remove (i));
        }
    }

    void Engine::requestPreview (PatchPtr patch, int layer, const HitKey& hit, double visibleMs, double gateMs)
    {
        {
            const std::lock_guard lock (jobs);
            const auto input = hit.input (*patch);
            previewJob = std::make_unique<PreviewJob> (PreviewJob { std::move (patch), layer, input, visibleMs, gateMs });
            previewAsked = juce::Time::getMillisecondCounterHiRes();
            closed = false;
        }
        pool->wake();
    }

    void Engine::releasePictures()
    {
        const std::lock_guard lock (jobs);
        closed = true;
        previewJob = nullptr;
        preview = nullptr;
        refine = false;
    }

    PreviewPtr Engine::getPreview() const
    {
        const std::lock_guard lock (jobs);
        return preview;
    }

    Engine::Stats Engine::stats() const
    {
        Stats s;
        s.liveVoices = liveCount.load();
        s.playingVoices = playingCount.load();
        const std::lock_guard lock (jobs);
        s.rendering = ! wanted.empty() || ! running.empty();
        const juce::SpinLock::ScopedLockType hold (storeLock);
        for (int i = 0; i < numStored; ++i)
            if (stored[(size_t) i]->key.revision == latestRevision.load() && ! stored[(size_t) i]->once)
                ++s.stored;
        s.bytes = storedBytes.load();
        return s;
    }

    bool Engine::waitUntilIdle (int timeoutMs)
    {
        const auto end = juce::Time::getMillisecondCounter() + (juce::uint32) timeoutMs;
        while (juce::Time::getMillisecondCounter() < end)
        {
            {
                const std::lock_guard lock (jobs);
                if (wanted.empty() && running.empty() && urgent.empty() && previewJob == nullptr && ! previewRunning && (closed || ! maker.isRunning()) && ! refine
                    && requestFifo.getNumReady() == 0
                    && std::none_of (handovers.begin(), handovers.end(), [] (auto& h) { const int st = h.state.load(); return st == Handover::wanted || st == Handover::working; }))
                    return true;
            }
            juce::Thread::sleep (1);
        }
        return false;
    }

    //==============================================================================
    std::unique_ptr<Engine::Stored> Engine::renderHit (const PatchPtr& patch, const HitKey& key, double rate, bool abortWhenStale, size_t most)
    {
        HitRenderer renderer (*patch, rate);
        renderer.start (key.input (*patch));
        auto result = std::make_unique<Stored>();
        result->key = key;
        result->patch = patch;
        result->ahead = renderer.ahead();
        constexpr size_t chunk = 4096;
        size_t size = 0;
        while (! renderer.finished())
        {
            if (abortWhenStale && latestRevision.load() != key.revision)
                return nullptr;
            if (size + chunk > result->left.capacity())
            {
                const size_t grown = std::max (size + chunk, result->left.capacity() * 2);
                result->left.reserve (grown);
                result->right.reserve (grown);
            }
            result->left.resize (size + chunk);
            result->right.resize (size + chunk);
            renderer.render (result->left.data() + size, result->right.data() + size, (int) chunk);
            size += chunk;
            if (most > 0 && size >= most && ! renderer.finished())
            {
                result->partial = true;
                break;
            }
        }
        // The renderer goes on until it is sure that nothing comes any more; that wait isn't kept. What is the same on both
        // sides is kept once.
        while (trimming && ! result->partial && size > 0 && std::abs (result->left[size - 1]) < 1.0e-5f && std::abs (result->right[size - 1]) < 1.0e-5f)
            --size;
        result->left.resize (size);
        result->right.resize (size);
        if (result->left == result->right)
            result->right.clear();
        result->left.shrink_to_fit();
        result->right.shrink_to_fit();
        return result;
    }

    juce::AudioBuffer<float> Engine::renderWhole (const Patch& patch, const HitKey& key, double gateMs, double rate, const std::atomic<bool>& abort)
    {
        HitRenderer renderer (patch, rate);
        auto input = key.input (patch);
        input.gate = gateMs < 0.0 ? -1 : HitRenderer::gateFor ((juce::int64) (gateMs * 0.001 * rate), renderer.ahead());
        renderer.start (input);
        std::vector<float> left, right;
        size_t end = 0;
        while (! renderer.finished())
        {
            if (abort.load())
                return {};
            constexpr size_t chunk = 4096;
            const auto from = left.size();
            left.resize (from + chunk);
            right.resize (from + chunk);
            renderer.render (left.data() + from, right.data() + from, (int) chunk);
            for (auto i = from; i < from + chunk; ++i)
                if (std::abs (left[i]) > 1.0e-5f || std::abs (right[i]) > 1.0e-5f)
                    end = i + 1;
        }
        juce::AudioBuffer<float> out (2, (int) end);
        out.copyFrom (0, 0, left.data(), (int) end);
        out.copyFrom (1, 0, right.data(), (int) end);
        return out;
    }

    void Engine::store (std::unique_ptr<Stored> hit)
    {
        const juce::SpinLock::ScopedLockType hold (storeLock);
        if (numStored >= maxStored || findStored (hit->key) != nullptr)
            return;
        hit->lastUse = ++pool->uses;
        storedBytes += hit->bytes();
        pool->bytes += hit->bytes();
        stored[(size_t) numStored++] = hit.release();
    }

    Engine::Stored* Engine::findStored (const HitKey& key)
    {
        for (int i = 0; i < numStored; ++i)
            if (stored[(size_t) i]->key == key)
                return stored[(size_t) i];
        return nullptr;
    }

    // One slice of the picture. Called with `jobs` held, gives it back held; false = nothing to draw now.
    bool Engine::drawPreview (std::unique_lock<std::mutex>& lock)
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (closed)
        {
            if (previewRunning || shownJob.patch == nullptr)
                return false;
            maker = {};
            shownJob = {};
            return false;
        }
        const bool newer = previewJob != nullptr, rested = now - previewAsked > 120.0;
        if (previewRunning || now < nextPreview || ! (newer || maker.isRunning() || (refine && rested)))
            return false;
        previewRunning = true;
        const double rate = sampleRate;

        // A draft is drawn to its end even if the knob has moved on: starting over each time, the right side would never come.
        if (newer && maker.isRunning() && ! maker.isDraft())
            maker.giveUp();
        const bool begins = ! maker.isRunning();
        bool draft = maker.isDraft();
        if (begins)
        {
            if (newer)
            {
                shownJob = std::move (*previewJob);
                previewJob = nullptr;
            }
            const auto& job = shownJob;
            lock.unlock();
            constexpr double cheap = 6.0;   // ms: no need for drafts
            draft = newer && maker.expectedMs (job, rate, false) > cheap;
            maker.begin (job, rate, draft);
            lock.lock();
        }
        const auto& job = shownJob;
        lock.unlock();
        const bool quick = maker.expectedMs (job, rate, draft) < 12.0;   // in one go, without a visible seam
        // Long sounds are megabytes to hand over, so they come in bigger slices.
        const bool over = maker.step (std::max (quick ? 25.0 : sounding.load() ? 4.0 : 11.0, 4.0 * handOverMs));
        const auto drawn = juce::Time::getMillisecondCounterHiRes();
        auto picture = maker.picture();
        lock.lock();
        handOverMs = juce::Time::getMillisecondCounterHiRes() - drawn;
        if (! closed)
            preview = std::move (picture);
        ++previewSerial;
        if (over && ! closed)
        {
            refine = draft;
            ++passes;
        }
        previewRunning = false;
        const double cost = juce::Time::getMillisecondCounterHiRes() - now;
        nextPreview = now + std::clamp (cost / (sounding.load() ? 0.25 : 0.85), over ? 14.0 : 0.0, cost + 100.0);
        return true;
    }

    // Called with `jobs` held, gives it back held.
    bool Engine::relieve (std::unique_lock<std::mutex>& lock)
    {
        const auto now = juce::Time::getMillisecondCounter();
        while (! urgent.empty() && (now - urgent.front().since > 250 || urgent.size() > 8))
            urgent.pop_front();   // too late to be of much help, and there is more to do than time
        if (urgent.empty() || relieving > 0)
            return false;
        const auto key = urgent.back().key;
        urgent.pop_back();
        const auto source = std::find_if (compiledPatches.begin(), compiledPatches.end(), [&] (auto& c) { return c->revision == key.revision; });
        if (source == compiledPatches.end() || std::find (running.begin(), running.end(), key) != running.end())
            return true;
        {
            const juce::SpinLock::ScopedLockType hold (storeLock);
            if (findStored (key) != nullptr)
                return true;
        }
        const auto patch = (*source)->patch;
        const double rate = (*source)->rate;
        ++relieving;
        running.push_back (key);
        lock.unlock();
        const auto began = juce::Time::getMillisecondCounterHiRes();
        auto hit = renderHit (patch, key, rate, false);
        lock.lock();
        --relieving;
        std::erase (running, key);
        renderMs += 0.3 * (std::max (1.0, juce::Time::getMillisecondCounterHiRes() - began) - renderMs);
        if (std::abs (rate - sampleRate) < 1.0e-6)
        {
            hit->once = key.revision != latestRevision.load() || timesHeard (key) < timesNeeded (key);
            hit->made = juce::Time::getMillisecondCounter();
            if (! hit->once)
                std::erase (wanted, key);
            store (std::move (hit));
        }
        collectGarbage();
        return true;
    }

    bool Engine::renderSomething()
    {
        std::unique_lock lock (jobs);
        if (! backgroundOn.load())
            return false;
        lock.unlock();
        if (serveHandovers())
            return true;
        lock.lock();

        // Hits the audio thread has played.
        {
            const auto scope = requestFifo.read (requestFifo.getNumReady());
            scope.forEach ([this] (int index)
            {
                const auto& request = requests[(size_t) index];
                if (request.live)
                    urgent.push_back ({ request.key, juce::Time::getMillisecondCounter() });
                auto played = request.played;
                played.variant = 0;
                if (latest == nullptr)
                    return;
                const auto key = latestUsage.reduce (played, latestRevision.load(), latest->rootNote);
                Heard heard { played, 1 };
                const auto before = std::find_if (recent.begin(), recent.end(), [&] (auto& h) { return h.played == played; });
                if (before != recent.end())
                {
                    heard.times = std::min (before->times + 1, 1000);
                    recent.erase (before);
                }
                recent.insert (recent.begin(), heard);
                if ((int) recent.size() > maxRecent)
                    recent.pop_back();
                if (timesHeard (key) < timesNeeded (key))
                    return;
                want (key);
            });
        }

        if (relieve (lock))
            return true;

        // Then the picture under the mouse.
        if (drawPreview (lock))
            return true;

        const bool rested = juce::Time::getMillisecondCounter() - lastEdit >= restMs;
        if (rested && ! compiledPatches.empty())
            if (auto& c = *compiledPatches.back(); c.revision == latestRevision.load() && c.ready.load() < liveRenderers)
            {
                c.addRenderer();
                return true;
            }

        // While a control is being turned every render is out of date before it is done: wait until it rests.
        if (wanted.empty() || latest == nullptr || ! rested)
        {
            collectGarbage();
            return false;
        }

        const auto key = wanted.front();
        wanted.pop_front();
        {
            const juce::SpinLock::ScopedLockType hold (storeLock);
            if (findStored (key) != nullptr)
                return true;
        }
        running.push_back (key);
        const auto most = neededOf (key);
        const auto patch = latest;
        const double rate = sampleRate;
        lock.unlock();
        const auto began = juce::Time::getMillisecondCounterHiRes();
        auto hit = renderHit (patch, key, rate, true, most);
        lock.lock();
        if (hit != nullptr)
            renderMs += 0.3 * (std::max (1.0, juce::Time::getMillisecondCounterHiRes() - began) - renderMs);
        std::erase (running, key);
        if (hit != nullptr && key.revision == latestRevision.load())
            store (std::move (hit));
        collectGarbage();
        return true;
    }

    //==============================================================================
    // Audio thread from here on.
    void Engine::adoptPatch()
    {
        if (auto* next = pending.exchange (nullptr))
        {
            if (earlier.back() != nullptr)
                --earlier.back()->users;
            std::move_backward (earlier.begin(), earlier.end() - 1, earlier.end());
            earlier.front() = active;   // with its user
            active = next;
        }
        // Not needed once the knob rests and this patch has all of its own, or when the sample rate has changed.
        const bool complete = active != nullptr && active->ready.load() >= liveRenderers;
        for (auto& e : earlier)
            if (e != nullptr && (complete || std::abs (e->rate - active->rate) > 1.0e-6))
                --std::exchange (e, nullptr)->users;
    }

    void Engine::leave (Handover& h)
    {
        h.abandoned = true;   // first, so a render thread that finishes meanwhile sees it and throws the renderer away
        for (int from : { (int) Handover::wanted, (int) Handover::ready, (int) Handover::failed })
        {
            int expected = from;
            if (h.state.compare_exchange_strong (expected, from == Handover::wanted ? Handover::idle : Handover::finished))
                return;
        }
    }

    void Engine::release (Voice& v)
    {
        if (v.stored != nullptr)
            --v.stored->users;
        if (v.leaving != nullptr)
            --v.leaving->users;
        if (v.compiled != nullptr)
        {
            v.compiled->busy[(size_t) v.renderer] = false;
            --v.compiled->users;
        }
        if (v.handover != nullptr)
            leave (*v.handover);
        v = {};
    }

    void Engine::fadeOut (Voice& v, float ms)
    {
        const float step = 1.0f / std::max (1.0f, ms * 0.001f * (float) sampleRate);
        v.fadeStep = std::max (v.fadeStep, step);
        v.held = false;
    }

    void Engine::noteOn (int note, int velocity, int variant, const Settings& settings, double bpm, bool offline)
    {
        if (active == nullptr)
            return;

        if (settings.mono)
            for (auto& v : voices)
                if (v.active)
                    fadeOut (v, 3.0f);

        HitKey played;
        played.note = (juce::uint8) note;
        played.velocity = (juce::uint8) juce::roundToInt ((float) (velocity - 1) / 126.0f * (float) (HitKey::velocitySteps - 1));
        played.bpm = (float) bpm;
        played.variant = (juce::uint8) variant;
        for (size_t i = 0; i < numMacros; ++i)
            played.macros[i] = (juce::uint8) juce::roundToInt (juce::jlimit (0.0f, 1.0f, settings.macros[i]) * 255.0f);
        auto* from = active;   // the patch this note plays
        auto key = from->usage.reduce (played, from->revision, from->patch->rootNote);
        auto input = key.input (*from->patch);

        Voice* voice = nullptr;
        for (auto& v : voices)
            if (! v.active)
            {
                voice = &v;
                break;
            }
        if (voice == nullptr)
        {
            for (auto& v : voices)
                if (voice == nullptr || v.age < voice->age)
                    voice = &v;
            release (*voice);
        }

        const auto take = [&] (bool wait)
        {
            if (wait)
                storeLock.enter();
            else if (! storeLock.tryEnter())
                return false;
            auto* found = findStored (key);
            if (found != nullptr)
            {
                ++found->users;
                found->lastUse = ++pool->uses;
                voice->stored = found;
            }
            storeLock.exit();
            return found != nullptr;
        };

        // While a macro moves, every hit is different: nothing is looked up or rendered ahead, it just plays.
        const bool onTheMove = moving.load();
        bool ready = ! onTheMove && take (offline);
        if (! ready && offline && ! onTheMove)
        {
            // Exporting: time doesn't matter, the result does.
            store (renderHit (active->patch, key, sampleRate, false, active->usage.loops && key.gate < 0 ? (size_t) (4.0 * sampleRate) : 0));
            ready = take (true);
        }
        if (! ready && offline)
        {
            voice->own = std::make_unique<HitRenderer> (*active->patch, sampleRate);
            voice->own->start (input);
        }
        else if (! ready)
        {
            const auto idle = [] (const Compiled& c)
            {
                for (int i = c.ready.load(); --i >= 0;)
                    if (! c.busy[(size_t) i])
                        return i;
                return -1;
            };
            int free = idle (*active);
            for (auto* e : earlier)
                if (free < 0 && e != nullptr && (free = idle (*e)) >= 0)
                {
                    from = e;
                    key = from->usage.reduce (played, from->revision, from->patch->rootNote);
                    input = key.input (*from->patch);
                }
            if (free < 0)
            {
                // The oldest live voice of this patch gives its renderer up, with a very short fade.
                Voice* oldest = nullptr;
                for (auto& v : voices)
                    if (v.active && v.compiled == active && (oldest == nullptr || v.age < oldest->age))
                        oldest = &v;
                if (oldest == nullptr)
                    return;
                free = oldest->renderer;
                active->renderers[(size_t) free]->render (tailL.data(), tailR.data(), (int) tailL.size());
                tailLeft = (int) tailL.size();
                for (int i = 0; i < tailLeft; ++i)
                {
                    const float g = oldest->gain * oldest->fade * (1.0f - (float) i / (float) tailLeft);
                    tailL[(size_t) i] *= g;
                    tailR[(size_t) i] *= g;
                }
                release (*oldest);
            }
            from->busy[(size_t) free] = true;
            ++from->users;
            voice->compiled = from;
            voice->renderer = free;
            from->renderers[(size_t) free]->start (input);
        }

        voice->active = voice->held = true;
        voice->note = note;
        voice->key = key;
        voice->played = played;
        voice->sources = input.sources;
        voice->uses = from->usage.macros;
        voice->gated = from->usage.gate;
        voice->fades = from->usage.releaseMs > 0.0f;
        voice->releaseMs = std::max (5.0f, from->usage.releaseMs);
        voice->gain = 1.0f - settings.velocityToLevel * (1.0f - (float) velocity / 127.0f);
        voice->age = ++ageCounter;
        if (! onTheMove)
            ask (*voice);
    }

    // Tells the render threads about a hit, so it is ready next time.
    void Engine::ask (Voice& v)
    {
        v.asked = true;
        const auto scope = requestFifo.write (1);
        if (scope.blockSize1 > 0)
            requests[(size_t) scope.startIndex1] = { v.played, v.key, v.compiled != nullptr && (! v.gated || v.key.gate >= 0) };
    }

    //==============================================================================
    // Automation and hands on macros. Works out whether one is moving, and takes sounding hits along.
    void Engine::followMacros (const Settings& settings, int numSamples, bool offline)
    {
        if (! macrosKnown)
        {
            lastMacros = settings.macros;
            macrosKnown = true;
        }
        for (size_t i = 0; i < numMacros; ++i)
            if (settings.macros[i] != lastMacros[i])
            {
                lastMacros[i] = settings.macros[i];
                if (active != nullptr && active->usage.macros[i])
                    samplesSinceMove = 0;
            }
        moving = samplesSinceMove < (int) (0.4 * sampleRate);
        samplesSinceMove = std::min (samplesSinceMove + numSamples, 1 << 30);

        for (auto& v : voices)
        {
            if (! v.active)
                continue;
            bool different = false;
            for (size_t i = 0; i < numMacros; ++i)
                // The first change has to be more than the rounding of the key, the next ones count exactly.
                if (v.uses[i] && std::abs (settings.macros[i] - v.sources[i]) > (v.moved ? 0.0f : 0.6f / 255.0f))
                    different = true;
            if (different)
            {
                if (v.live() == nullptr)
                    goLive (v, offline);
                if (auto* renderer = v.live())
                {
                    for (size_t i = 0; i < numMacros; ++i)
                        if (v.uses[i])
                            v.sources[i] = settings.macros[i];
                    renderer->moveTo (v.sources);
                    v.moved = true;
                }
            }
            else if (! moving.load() && ! v.moved && ! v.asked)
                ask (v);   // started just after a move that is over now
        }
    }

    void Engine::goLive (Voice& v, bool offline)
    {
        if (v.stored == nullptr || v.stored->patch == nullptr)
            return;
        if (offline)
        {
            const auto& patch = *v.stored->patch;
            auto renderer = std::make_unique<HitRenderer> (patch, sampleRate);
            renderer->start (v.key.input (patch));
            for (size_t left = v.position; left > 0;)
            {
                const auto n = std::min (left, tempL.size());
                renderer->render (tempL.data(), tempR.data(), (int) n);
                left -= n;
            }
            v.own = std::move (renderer);
            --v.stored->users;
            v.stored = nullptr;
            return;
        }
        if (v.handover != nullptr)
            return;
        for (auto& h : handovers)
            if (h.state.load() == Handover::idle)
            {
                h.key = v.key;
                h.from = v.stored;
                ++h.from->users;
                h.voicePosition = v.position;
                h.abandoned = false;
                h.state = Handover::wanted;
                v.handover = &h;
                return;
            }
    }

    // Render threads.
    bool Engine::serveHandovers()
    {
        for (auto& h : handovers)
        {
            int expected = Handover::finished;
            if (h.state.compare_exchange_strong (expected, Handover::working))
            {
                h.renderer = nullptr;
                h.state = Handover::idle;
                return true;
            }
            expected = Handover::wanted;
            if (! h.state.compare_exchange_strong (expected, Handover::working))
                continue;

            const PatchPtr patch = h.from->patch;
            --std::exchange (h.from, nullptr)->users;
            double rate = 0.0;
            {
                const std::lock_guard lock (jobs);
                rate = sampleRate;
            }
            bool ok = ! h.abandoned.load();
            if (ok)
            {
                h.renderer = std::make_unique<HitRenderer> (*patch, rate);
                h.renderer->start (h.key.input (*patch));
                h.position = 0;
                std::array<float, 256> l, r;
                const auto margin = (size_t) (0.012 * rate);
                while (ok && h.position < h.voicePosition.load() + margin)
                {
                    h.renderer->render (l.data(), r.data(), (int) l.size());
                    h.position += l.size();
                    ok = ! h.renderer->finished() && ! h.abandoned.load();
                }
            }
            h.state = ok ? Handover::ready : Handover::failed;
            // The voice may have ended meanwhile without seeing either.
            expected = ok ? Handover::ready : Handover::failed;
            if (h.abandoned.load())
                h.state.compare_exchange_strong (expected, Handover::finished);
            return true;
        }
        return false;
    }

    // The key of this voice was let go. The release belongs to the layers, before their effects, so it needs a render (or a
    // renderer) that knows about it. Up to this block that one is the same as the held sound, to the bit.
    void Engine::letGo (Voice& v, bool offline)
    {
        v.held = false;
        if (! v.gated || v.key.gate >= 0)
            return;
        // Held while the patch was edited: the release is the one the knob shows now.
        const bool edited = active != nullptr && v.key.revision != active->revision && active->usage.gate;
        if (edited)
            v.releaseMs = std::max (5.0f, active->usage.releaseMs);
        if (auto* renderer = v.live())
        {
            if (edited)
            {
                renderer->takeRelease (*active->patch);
                v.moved = true;   // no longer what its key says
            }
            v.key.gate = v.played.gate = renderer->letGo();
            if (! v.moved)
                ask (v);
            return;
        }
        if (v.stored == nullptr)
            return;
        v.key.gate = v.played.gate = HitRenderer::gateFor ((juce::int64) v.position, v.stored->ahead);

        bool locked = true;
        if (offline)
            storeLock.enter();
        else
            locked = storeLock.tryEnter();
        if (locked)
        {
            if (auto* found = findStored (v.key))
            {
                ++found->users;
                found->lastUse = ++pool->uses;
                --v.stored->users;
                v.stored = found;
                storeLock.exit();
                ask (v);
                return;
            }
            storeLock.exit();
        }
        ask (v);
        if (! edited || ! v.fades)
            goLive (v, offline);
        if (v.live() != nullptr)
            return;
        if (v.handover != nullptr)
            v.interimStep = v.fades ? 1.0f / (v.releaseMs * 0.001f * (float) sampleRate) : 0.0f;
        else
            fadeOut (v, v.releaseMs);
    }

    void Engine::handle (const juce::MidiMessage& m, int offset, const Settings& settings, double bpm, bool offline)
    {
        if (m.isNoteOn())
        {
            const int variant = chaos.next (settings.playing, settings.beat + offset / sampleRate * bpm / 60.0, samplesPlayed + offset, sampleRate);
            noteOn (m.getNoteNumber(), m.getVelocity(), variant, settings, bpm, offline);
        }
        else if (m.isNoteOff())
        {
            for (auto& v : voices)
                if (v.active && v.held && v.note == m.getNoteNumber())
                {
                    letGo (v, offline);
                    if (settings.gate)
                        fadeOut (v, settings.releaseMs);
                }
        }
        else if (m.isAllNotesOff() || m.isAllSoundOff())
            for (auto& v : voices)
                if (v.active)
                {
                    if (settings.gate || m.isAllSoundOff())
                        fadeOut (v, 10.0f);
                    else if (v.held)
                        letGo (v, offline);
                }
    }

    void Engine::renderVoices (float* left, float* right, int count, bool offline)
    {
        for (int i = 0; i < std::min (count, tailLeft); ++i)
        {
            const auto k = tailL.size() - (size_t) tailLeft + (size_t) i;
            left[i] += tailL[k];
            right[i] += tailR[k];
        }
        tailLeft = std::max (0, tailLeft - count);

        for (auto& v : voices)
        {
            for (int done = 0; v.active && done < count;)
            {
                int n = count - done;
                if (v.stored != nullptr && v.stored->partial)
                {
                    // Held for longer than was rendered: a live renderer takes over in time. If none can, it ends softly.
                    const auto rest = v.stored->left.size() - std::min (v.position, v.stored->left.size());
                    if (rest <= v.stored->margin() && v.handover == nullptr)
                        goLive (v, offline);
                    if (v.stored != nullptr && rest < (size_t) (0.03 * sampleRate) && v.fadeStep == 0.0f)
                        fadeOut (v, 25.0f);
                }
                if (auto* h = v.handover; h != nullptr && ! v.handedOver)
                {
                    h->voicePosition = v.position;
                    const int state = h->state.load();
                    if (state == Handover::failed)
                    {
                        v.handover = nullptr;
                        h->state = Handover::finished;
                    }
                    else if (state == Handover::ready)
                    {
                        // Late: the renderer catches up here, which is a few milliseconds of sound at most.
                        while (h->position < v.position && v.position - h->position < 4096)
                        {
                            const auto step = std::min (v.position - h->position, tempL.size());
                            h->renderer->render (tempL.data(), tempR.data(), (int) step);
                            h->position += step;
                        }
                        if (h->position < v.position)
                        {
                            v.handover = nullptr;   // much too late: ask again
                            leave (*h);
                        }
                        else if (h->position == v.position)
                        {
                            v.handedOver = v.moved = true;
                            if (v.key.gate >= 0 && h->key.gate < 0)
                                h->renderer->letGo();
                            // A key let go meanwhile: the held sound went on, the renderer knows better.
                            if (v.stored != nullptr && (v.interimStep > 0.0f || (h->key.gate >= 0 && v.stored->key.gate < 0)))
                            {
                                v.leaving = v.stored;
                                v.crossLeft = crossLength;
                            }
                            else if (v.stored != nullptr)
                                --v.stored->users;
                            v.stored = nullptr;
                            for (size_t i = 0; i < numMacros; ++i)
                                if (v.uses[i])
                                    v.sources[i] = lastMacros[i];
                            h->renderer->moveTo (v.sources);
                        }
                        else
                            n = (int) std::min ((size_t) n, h->position - v.position);
                    }
                }
                renderVoice (v, left + done, right + done, n);
                done += n;
            }
        }
    }

    void Engine::renderVoice (Voice& v, float* left, float* right, int count)
    {
        // Live until the background render of the same hit arrives: the samples are the same, so it just carries on.
        if (v.stored == nullptr && ! v.moved && v.compiled != nullptr && storeLock.tryEnter())
        {
            if (auto* found = findStored (v.key); found != nullptr && (! found->partial || v.position + found->margin() < found->left.size()))
            {
                ++found->users;
                found->lastUse = ++pool->uses;
                v.stored = found;
            }
            storeLock.exit();
            if (v.stored != nullptr)
            {
                v.compiled->busy[(size_t) v.renderer] = false;
                --v.compiled->users;
                v.compiled = nullptr;
                v.renderer = -1;
            }
        }

        const float* sourceL = tempL.data();
        const float* sourceR = tempR.data();
        int available = count;
        bool last = false;
        if (v.stored != nullptr)
        {
            const auto size = v.stored->left.size();
            const auto from = std::min (v.position, size);
            available = (int) std::min ((size_t) count, size - from);
            sourceL = v.stored->left.data() + from;
            sourceR = v.stored->rightSide().data() + from;
            last = from + (size_t) available >= size;
            if (v.interimStep > 0.0f)
            {
                for (int i = 0; i < available; ++i)
                {
                    v.interim = std::max (0.0f, v.interim - v.interimStep);
                    tempL[(size_t) i] = sourceL[i] * v.interim;
                    tempR[(size_t) i] = sourceR[i] * v.interim;
                }
                sourceL = tempL.data();
                sourceR = tempR.data();
            }
        }
        else
        {
            auto& r = *v.live();
            r.render (tempL.data(), tempR.data(), count);
            last = r.finished();
            if (v.leaving != nullptr)
            {
                const auto& old = *v.leaving;
                for (int i = 0; i < count && v.crossLeft > 0; ++i, --v.crossLeft)
                {
                    const float a = (float) v.crossLeft / (float) crossLength;
                    const auto at = v.position + (size_t) i;
                    v.interim = std::max (0.0f, v.interim - v.interimStep);
                    const float g = at < old.left.size() ? a * v.interim : 0.0f;
                    tempL[(size_t) i] = tempL[(size_t) i] * (1.0f - a) + (g > 0.0f ? old.left[at] * g : 0.0f);
                    tempR[(size_t) i] = tempR[(size_t) i] * (1.0f - a) + (g > 0.0f ? old.rightSide()[at] * g : 0.0f);
                }
                if (v.crossLeft == 0)
                {
                    --v.leaving->users;
                    v.leaving = nullptr;
                }
            }
        }

        if (v.stored == nullptr)
        {
            const auto l = juce::FloatVectorOperations::findMinAndMax (sourceL, available), r = juce::FloatVectorOperations::findMinAndMax (sourceR, available);
            const float peak = v.gain * std::max ({ -l.getStart(), l.getEnd(), -r.getStart(), r.getEnd() });
            v.level = std::max (peak, v.level * std::exp (-(float) count / (0.05f * (float) sampleRate)));
        }

        if (v.fadeStep == 0.0f)
        {
            juce::FloatVectorOperations::addWithMultiply (left, sourceL, v.gain, available);
            juce::FloatVectorOperations::addWithMultiply (right, sourceR, v.gain, available);
        }
        else
            for (int i = 0; i < available; ++i)
            {
                v.fade = std::max (0.0f, v.fade - v.fadeStep);
                left[i] += sourceL[i] * v.gain * v.fade;
                right[i] += sourceR[i] * v.gain * v.fade;
            }

        v.position += (size_t) count;
        if (last || v.fade <= 0.0f)
            release (v);
    }

    // Long sounds that overlap can add up to more than the computer has. Then the quietest live voices, which are old tails
    // nearly always, fade out early instead of the whole project crackling. The newest one always stays.
    void Engine::limitLoad (double seconds, int numSamples)
    {
        const double block = numSamples / sampleRate;
        if (block <= 0.0)
            return;
        load += (seconds / block - load) * std::min (1.0, block / 0.03);
        const double limit = loadLimit.load();
        if (limit <= 0.0 || load <= limit)
            return;

        int count = 0;
        juce::uint32 newest = 0;
        for (auto& v : voices)
            if (v.active && v.live() != nullptr && v.fadeStep == 0.0f)
            {
                ++count;
                newest = std::max (newest, v.age);
            }
        const int keep = std::max (1, (int) (count * limit / load));
        for (int left = count; left > keep; --left)
        {
            Voice* quietest = nullptr;
            for (auto& v : voices)
                if (v.active && v.live() != nullptr && v.fadeStep == 0.0f && v.age != newest && (quietest == nullptr || v.level < quietest->level))
                    quietest = &v;
            if (quietest == nullptr)
                break;
            fadeOut (*quietest, 15.0f);
        }
        if (count > keep)
            load *= (double) keep / count;
    }

    void Engine::process (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& midi, const Settings& settings,
                          double bpm, bool offline)
    {
        const auto began = juce::Time::getHighResolutionTicks();
        adoptPatch();
        followMacros (settings, buffer.getNumSamples(), offline);
        buffer.clear();
        if (buffer.getNumChannels() < 2)
            return;
        auto* left = buffer.getWritePointer (0);
        auto* right = buffer.getWritePointer (1);

        auto renderTo = [&, done = 0] (int end) mutable
        {
            while (done < end)
            {
                const int n = std::min (end - done, (int) tempL.size());
                renderVoices (left + done, right + done, n, offline);
                done += n;
            }
        };

        chaos.follow (settings.playing, settings.beat);
        if (settings.press >= 0)
        {
            for (auto& v : voices)   // pressed again before it was let go
                if (v.active && v.held && v.note == settings.press)
                    letGo (v, offline);
            noteOn (settings.press, 100, settings.pressVariant, settings, bpm, offline);
        }
        for (const auto event : midi)
        {
            renderTo (juce::jlimit (0, buffer.getNumSamples(), event.samplePosition));
            handle (event.getMessage(), event.samplePosition, settings, bpm, offline);
        }
        renderTo (buffer.getNumSamples());
        samplesPlayed += buffer.getNumSamples();

        int live = 0, playing = 0;
        for (auto& v : voices)
        {
            playing += v.active ? 1 : 0;
            live += v.active && v.live() != nullptr ? 1 : 0;
        }
        liveCount = live;
        sounding = settings.playing || playing > 0;
        playingCount = playing;
        if (settings.outputGain != 1.0f)
            buffer.applyGain (settings.outputGain);
        if (! offline)
            limitLoad (juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - began), buffer.getNumSamples());
    }
}
