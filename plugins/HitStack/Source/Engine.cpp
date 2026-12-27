#include "Engine.h"

namespace hs
{
    //==============================================================================
    HitInput HitKey::input (int rootNote) const
    {
        HitInput in;
        in.note = note;
        in.semitones = (float) (note - rootNote);
        in.bpm = bpm;
        for (size_t i = 0; i < numMacros; ++i)
            in.sources[i] = (float) macros[i] / 255.0f;
        in.sources[sourceVelocity] = (float) velocity / (float) (velocitySteps - 1);
        in.sources[sourceKey] = juce::jlimit (-1.0f, 1.0f, (float) (note - rootNote) / 24.0f);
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
            }
            u.note = u.note || (m.type == ModuleType::ringMod && m.choices[ringP::notes] == 1);
        };

        for (int i = 0; i < (int) patch.layers.size(); ++i)
        {
            const auto& l = patch.layers[(size_t) i];
            if (! patch.audible (i))
                continue;
            look (l.source);
            for (auto& m : l.effects)
                look (m);
            u.note = u.note || l.source.choices[sampleP::keytrack] == 1;
            u.tempo = u.tempo || l.source.choices[sampleP::sync] != 0;
        }
        for (auto& m : patch.sumEffects)
            look (m);
        return u;
    }

    HitKey PatchUsage::reduce (HitKey key, juce::uint64 revision, int rootNote) const
    {
        key.revision = revision;
        if (! note)     key.note = (juce::uint8) rootNote;
        if (! velocity) key.velocity = HitKey::velocitySteps - 1;
        if (! tempo)    key.bpm = 120.0f;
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
        dsp::Oversampler {}.process (0.0f, [] (float x) { return x; });
        pool->add (this);
    }

    Engine::~Engine()
    {
        latestRevision = ~(juce::uint64) 0;
        pool->remove (this);
        for (int i = 0; i < numStored; ++i)
            delete stored[(size_t) i];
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

    void Engine::setPatch (PatchPtr patch)
    {
        auto next = std::make_unique<Compiled>();
        double rate = 0.0;
        {
            const std::lock_guard lock (jobs);
            rate = sampleRate;
        }
        next->patch = patch;
        next->usage = PatchUsage::of (*patch);
        for (auto& r : next->renderers)
            r = std::make_unique<HitRenderer> (*patch, rate);

        const std::lock_guard lock (jobs);
        const auto revision = latestRevision.load() + 1;
        next->revision = revision;
        latest = std::move (patch);
        latestUsage = next->usage;
        latestRevision = revision;

        // Have what was played last ready again before it is needed.
        const auto now = juce::Time::getMillisecondCounter();
        lastEdit = now - lastPatch < restMs ? now : now - restMs;   // a single edit renders at once
        lastPatch = now;
        wanted.clear();
        for (auto& h : recent)
        {
            const auto key = latestUsage.reduce (h.played, revision, latest->rootNote);
            if ((int) wanted.size() < maxAgain && std::find (wanted.begin(), wanted.end(), key) == wanted.end() && timesHeard (key) >= timesNeeded())
                wanted.push_back (key);
        }

        {
            const juce::SpinLock::ScopedLockType hold (patchLock);
            pending = next.get();
        }
        compiledPatches.push_back (std::move (next));
        collectGarbage();
        pool->wake();
    }

    // Called with `jobs` held. How often a hit that sounds like this one was played.
    int Engine::timesHeard (const HitKey& key) const
    {
        int times = 0;
        for (auto& h : recent)
            if (latestUsage.reduce (h.played, key.revision, latest->rootNote) == key)
                times += h.times;
        return times;
    }

    // Called with `jobs` held.
    void Engine::collectGarbage()
    {
        std::vector<std::unique_ptr<Compiled>> unused;
        {
            const juce::SpinLock::ScopedLockType hold (patchLock);
            for (auto& c : compiledPatches)
                if (c.get() != pending && c->users.load() == 0)
                    unused.push_back (std::move (c));
        }
        std::erase_if (compiledPatches, [] (auto& c) { return c == nullptr; });

        // Renders of older patches, then the least recently used ones when there are too many.
        std::vector<std::unique_ptr<Stored>> dropped;
        {
            const juce::SpinLock::ScopedLockType hold (storeLock);
            const auto revision = latestRevision.load();
            const auto drop = [&] (int i)
            {
                dropped.emplace_back (stored[(size_t) i]);
                storedBytes -= dropped.back()->bytes();
                stored[(size_t) i] = stored[(size_t) --numStored];
            };
            for (int i = numStored; --i >= 0;)
                if (stored[(size_t) i]->key.revision != revision && stored[(size_t) i]->users.load() == 0)
                    drop (i);
            while (numStored > maxStored - 8 || storedBytes.load() > maxBytes)
            {
                int oldest = -1;
                for (int i = 0; i < numStored; ++i)
                    if (stored[(size_t) i]->users.load() == 0
                        && (oldest < 0 || stored[(size_t) i]->lastUse.load() < stored[(size_t) oldest]->lastUse.load()))
                        oldest = i;
                if (oldest < 0)
                    break;
                drop (oldest);
            }
        }
    }

    void Engine::requestPreview (PatchPtr patch, int layer, const HitKey& hit)
    {
        {
            const std::lock_guard lock (jobs);
            previewJob = std::make_unique<PreviewJob> (PreviewJob { std::move (patch), layer, hit });
        }
        pool->wake();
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
            if (stored[(size_t) i]->key.revision == latestRevision.load())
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
                if (wanted.empty() && running.empty() && previewJob == nullptr && ! previewRunning
                    && requestFifo.getNumReady() == 0
                    && std::none_of (handovers.begin(), handovers.end(), [] (auto& h) { const int st = h.state.load(); return st == Handover::wanted || st == Handover::working; }))
                    return true;
            }
            juce::Thread::sleep (1);
        }
        return false;
    }

    //==============================================================================
    std::unique_ptr<Engine::Stored> Engine::renderHit (const Patch& patch, const HitKey& key, double rate, bool abortWhenStale)
    {
        HitRenderer renderer (patch, rate);
        renderer.start (key.input (patch.rootNote));
        auto result = std::make_unique<Stored>();
        result->key = key;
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
        }
        result->left.shrink_to_fit();
        result->right.shrink_to_fit();
        return result;
    }

    void Engine::store (std::unique_ptr<Stored> hit)
    {
        const juce::SpinLock::ScopedLockType hold (storeLock);
        if (numStored >= maxStored || findStored (hit->key) != nullptr)
            return;
        hit->lastUse = ++useCounter;
        storedBytes += hit->bytes();
        stored[(size_t) numStored++] = hit.release();
    }

    Engine::Stored* Engine::findStored (const HitKey& key)
    {
        for (int i = 0; i < numStored; ++i)
            if (stored[(size_t) i]->key == key)
                return stored[(size_t) i];
        return nullptr;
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
                const auto played = requests[(size_t) index];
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
                if (timesHeard (key) < timesNeeded())
                    return;
                bool known = std::find (wanted.begin(), wanted.end(), key) != wanted.end()
                          || std::find (running.begin(), running.end(), key) != running.end();
                if (! known)
                {
                    const juce::SpinLock::ScopedLockType hold (storeLock);
                    known = findStored (key) != nullptr;
                }
                if (! known)
                    wanted.push_front (key);
            });
        }

        // The picture under the mouse comes first.
        if (previewJob != nullptr && ! previewRunning)
        {
            const auto job = std::move (previewJob);
            previewRunning = true;
            const double rate = sampleRate;
            lock.unlock();

            const auto began = juce::Time::getMillisecondCounterHiRes();
            auto view = std::make_shared<Preview>();
            view->sampleRate = rate;
            view->layer = job->layer;
            HitRenderer renderer (*job->patch, rate, job->layer);
            renderer.collect (&view->traces);
            renderer.start (job->hit.input (job->patch->rootNote));
            while (! renderer.finished())
            {
                const auto size = view->left.size();
                view->left.resize (size + 4096);
                view->right.resize (size + 4096);
                renderer.render (view->left.data() + size, view->right.data() + size, 4096);
            }
            view->renderMs = juce::Time::getMillisecondCounterHiRes() - began;

            lock.lock();
            preview = std::move (view);
            previewRunning = false;
            ++previewSerial;
            return true;
        }

        // While a control is being turned every render is out of date before it is done: wait until it rests.
        if (wanted.empty() || latest == nullptr || juce::Time::getMillisecondCounter() - lastEdit < restMs)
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
        const auto patch = latest;
        const double rate = sampleRate;
        lock.unlock();
        auto hit = renderHit (*patch, key, rate, true);
        lock.lock();
        std::erase (running, key);
        if (hit != nullptr && key.revision == latestRevision.load())
            store (std::move (hit));
        collectGarbage();
        return true;
    }

    //==============================================================================
    // Audio thread from here on.
    void Engine::adoptPatch (bool wait)
    {
        // The other side only holds this lock for a moment, so a few tries are enough: giving up at once could make a
        // note in this very block play the previous patch, or nothing at all when it is the first one.
        bool locked = patchLock.tryEnter();
        for (int i = 0; ! locked && i < 200; ++i)
            locked = patchLock.tryEnter();
        if (! locked && wait)
        {
            patchLock.enter();
            locked = true;
        }
        if (! locked)
            return;
        if (pending != nullptr && pending != active)
        {
            ++pending->users;
            if (active != nullptr)
                --active->users;
            active = pending;
            pending = nullptr;
        }
        patchLock.exit();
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

    void Engine::noteOn (int note, int velocity, const Settings& settings, double bpm, bool offline)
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
        for (size_t i = 0; i < numMacros; ++i)
            played.macros[i] = (juce::uint8) juce::roundToInt (juce::jlimit (0.0f, 1.0f, settings.macros[i]) * 255.0f);
        const auto key = active->usage.reduce (played, active->revision, active->patch->rootNote);
        const auto input = key.input (active->patch->rootNote);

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
                found->lastUse = ++useCounter;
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
            store (renderHit (*active->patch, key, sampleRate, false));
            ready = take (true);
        }
        if (! ready && offline)
        {
            voice->own = std::make_unique<HitRenderer> (*active->patch, sampleRate);
            voice->own->start (input);
        }
        else if (! ready)
        {
            int free = -1;
            for (int i = 0; i < liveRenderers; ++i)
                if (! active->busy[(size_t) i])
                    free = i;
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
            active->busy[(size_t) free] = true;
            ++active->users;
            voice->compiled = active;
            voice->renderer = free;
            active->renderers[(size_t) free]->start (input);
        }

        voice->active = voice->held = true;
        voice->note = note;
        voice->key = key;
        voice->played = played;
        voice->sources = input.sources;
        voice->uses = active->usage.macros;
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
            requests[(size_t) scope.startIndex1] = v.played;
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
        if (active == nullptr || v.key.revision != active->revision)
            return;   // an older patch: let it finish as it is
        if (offline)
        {
            auto renderer = std::make_unique<HitRenderer> (*active->patch, sampleRate);
            renderer->start (v.key.input (active->patch->rootNote));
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

            PatchPtr patch;
            double rate = 0.0;
            {
                const std::lock_guard lock (jobs);
                if (latest != nullptr && h.key.revision == latestRevision.load())
                    patch = latest;
                rate = sampleRate;
            }
            bool ok = patch != nullptr;
            if (ok)
            {
                h.renderer = std::make_unique<HitRenderer> (*patch, rate);
                h.renderer->start (h.key.input (patch->rootNote));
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

    void Engine::handle (const juce::MidiMessage& m, const Settings& settings, double bpm, bool offline)
    {
        if (m.isNoteOn())
            noteOn (m.getNoteNumber(), m.getVelocity(), settings, bpm, offline);
        else if (m.isNoteOff())
        {
            for (auto& v : voices)
                if (v.active && v.held && v.note == m.getNoteNumber())
                {
                    v.held = false;
                    if (settings.gate)
                        fadeOut (v, settings.releaseMs);
                }
        }
        else if (m.isAllNotesOff() || m.isAllSoundOff())
            for (auto& v : voices)
                if (v.active && (settings.gate || m.isAllSoundOff()))
                    fadeOut (v, 10.0f);
    }

    void Engine::renderVoices (float* left, float* right, int count)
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
                            if (v.stored != nullptr)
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
            if (auto* found = findStored (v.key))
            {
                ++found->users;
                found->lastUse = ++useCounter;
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
            sourceR = v.stored->right.data() + from;
            last = from + (size_t) available >= size;
        }
        else
        {
            auto& r = *v.live();
            r.render (tempL.data(), tempR.data(), count);
            last = r.finished();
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

    void Engine::process (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& midi, const Settings& settings,
                          double bpm, bool offline)
    {
        adoptPatch (offline);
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
                renderVoices (left + done, right + done, n);
                done += n;
            }
        };

        for (const auto event : midi)
        {
            renderTo (juce::jlimit (0, buffer.getNumSamples(), event.samplePosition));
            handle (event.getMessage(), settings, bpm, offline);
        }
        renderTo (buffer.getNumSamples());

        int live = 0, playing = 0;
        for (auto& v : voices)
        {
            playing += v.active ? 1 : 0;
            live += v.active && v.live() != nullptr ? 1 : 0;
        }
        liveCount = live;
        playingCount = playing;
        if (settings.outputGain != 1.0f)
            buffer.applyGain (settings.outputGain);
    }
}
