#pragma once

#include "Preview.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

namespace hs
{
    // What makes two hits sound different. Fields the patch doesn't use are set to fixed values, so for example
    // every velocity shares one render when velocity isn't assigned to anything.
    struct HitKey
    {
        juce::uint64 revision = 0;
        std::array<juce::uint8, numMacros> macros {};   // 0..255
        juce::uint8 note = 60, velocity = velocitySteps - 1;
        float bpm = 120.0f;
        int gate = -1;   // blocks of 64 samples until the key is let go, -1 = held
        juce::uint8 variant = 0;   // which pair of chaos values

        static constexpr int velocitySteps = 32;
        bool operator== (const HitKey&) const = default;
        HitInput input (const Patch&) const;
    };

    // Which hit properties a patch listens to.
    struct PatchUsage
    {
        bool note = false, velocity = false, tempo = false, gate = false, chaos = false;
        bool loops = false;       // some layer goes round until the key is let go: held, the sound has no end
        float releaseMs = 0.0f;   // the longest release, 0 = nothing fades when the key is let go
        std::array<bool, numMacros> macros {};
        bool everyHitDiffers() const { return note || velocity; }
        static PatchUsage of (const Patch&);
        HitKey reduce (HitKey key, juce::uint64 revision, int rootNote) const;
    };

    // Two low-priority threads shared by every HitStack in the process, however many are loaded.
    class RenderPool
    {
    public:
        struct Client
        {
            virtual ~Client() = default;
            virtual bool renderSomething() = 0;   // does one job; false when there was nothing to do
            // The stored render that hasn't been played for longest, as RenderPool::uses counted then; none = 2^32 - 1.
            virtual juce::uint32 oldestRender() = 0;
            virtual void dropOldestRender() = 0;

        private:
            friend class RenderPool;
            int busy = 0;
            bool removed = false;
        };

        RenderPool();
        ~RenderPool();
        void add (Client*);
        void remove (Client*);   // waits for a running job to finish
        void wake();             // message thread; the audio thread's requests are picked up by polling

        static constexpr int numThreads = 2;

        // All instances together keep their renders within one limit: a 32nd of the computer's memory. A render is only there
        // to save work, so nothing is lost beyond it: what hasn't been played for longest goes, and is made again when it is.
        std::atomic<size_t> bytes { 0 };
        std::atomic<juce::uint32> uses { 0 };
        std::atomic<size_t> limit;

    private:
        void makeRoom();   // with `mutex` held
        class Worker;
        void work (juce::Thread&);

        std::mutex mutex;
        std::condition_variable changed;
        std::vector<Client*> clients;
        size_t next = 0;
        std::vector<std::unique_ptr<Worker>> workers;
    };

    // Plays hits: from the stored render when there is one, otherwise live until the render is ready.
    class Engine : private RenderPool::Client
    {
    public:
        struct Settings
        {
            std::array<float, numMacros> macros {};
            float outputGain = 1.0f, velocityToLevel = 0.5f, releaseMs = 50.0f;
            bool mono = false, gate = false;
            bool playing = false;          // the song, and where it is at the start of the block, in quarter notes
            double beat = 0.0;
            int press = -1, pressVariant = 0;   // the Play button: this key at velocity 100, always this variant
        };

        struct Stats { int liveVoices = 0, playingVoices = 0, stored = 0; size_t bytes = 0; bool rendering = false; };

        Engine();
        ~Engine() override;

        // Message thread.
        void prepare (double sampleRate);               // audio stopped
        void setPatch (PatchPtr);
        // What is on screen comes first and is shown at once; the rest follows if nothing newer is asked for meanwhile.
        void requestPreview (PatchPtr, int layer, const HitKey& hit, double visibleMs = 1.0e9, double gateMs = -1.0);   // gate: how long the key is held, -1 = to the end
        PreviewPtr getPreview() const;
        void releasePictures();                         // the editor has closed: they take several times the memory of the sound

        // The whole hit as a file would have it, silence at the end cut off. Any thread; empty when aborted.
        static juce::AudioBuffer<float> renderWhole (const Patch&, const HitKey&, double gateMs, double sampleRate, const std::atomic<bool>& abort);
        int previewCount() const { return previewSerial.load(); }
        int previewPasses() const { return passes.load(); }                          // benchmarks: pictures drawn to the end
        Stats stats() const;
        void setBackgroundRendering (bool shouldRun) { backgroundOn = shouldRun; }   // tests and benchmarks
        void setRepeatsNeeded (int n) { repeatsNeeded = n; }                         // tests
        void setTrimming (bool on) { trimming = on; }                                // tests that compare to the bit
        void setMemoryLimit (size_t bytes) { pool->limit = bytes; }                  // tests; of all instances
        size_t memoryOfAll() const { return pool->bytes.load(); }
        void setLoadLimit (float share) { loadLimit = share; }                       // tests; 0 = none
        bool waitUntilIdle (int timeoutMs);                                          // tests
        bool macrosMoving() const { return moving.load(); }
        double getSampleRate() const { return sampleRate; }
        ChaosPlayer chaos;

        // Audio thread. `offline` renders everything to the end first, so an export never depends on timing.
        void process (juce::AudioBuffer<float>&, const juce::MidiBuffer&, const Settings&, double bpm, bool offline);

    private:
        static constexpr int numVoices = 24, liveRenderers = 8, numHandovers = 8, crossLength = 256, maxStored = 512, maxRecent = 128, maxAgain = 24;

        struct Stored
        {
            HitKey key;
            std::vector<float> left, right;   // right is empty when both sides are the same
            const std::vector<float>& rightSide() const { return right.empty() ? left : right; }
            int ahead = 0;           // HitRenderer::ahead
            PatchPtr patch;          // what it was made from, for a voice that has to go on live
            bool partial = false;    // only the beginning of a held loop: whoever gets to the end goes on live
            size_t margin() const { return partial ? left.size() / 3 : 0; }
            std::atomic<bool> once { false };   // made for one sounding hit only, dropped after it
            juce::uint32 made = 0;
            std::atomic<int> users { 0 };
            std::atomic<juce::uint32> lastUse { 0 };
            size_t bytes() const { return (left.capacity() + right.capacity()) * sizeof (float); }
        };

        // A patch made ready for the audio thread, with renderers allocated in advance.
        struct Compiled
        {
            PatchPtr patch;
            juce::uint64 revision = 0;
            PatchUsage usage;
            std::array<std::unique_ptr<HitRenderer>, liveRenderers> renderers;
            std::atomic<int> ready { 0 };              // how many renderers there are; a patch that stays gets the rest later
            std::array<bool, liveRenderers> busy {};   // audio thread only
            void addRenderer();
            double rate = 0.0;
            std::atomic<int> users { 1 };              // voices, plus one while it is pending or active
        };

        // A stored hit whose macros start to move has to go on live. A render thread runs a fresh renderer up to a bit
        // past where the voice is; when the voice gets there, both are identical, so it changes over unheard.
        struct Handover
        {
            enum State { idle, wanted, working, ready, failed, finished };
            std::atomic<int> state { idle };
            std::atomic<bool> abandoned { false };
            std::atomic<size_t> voicePosition { 0 };
            HitKey key;
            Stored* from = nullptr;  // counted as a user until its patch has been read
            std::unique_ptr<HitRenderer> renderer;
            size_t position = 0;
        };

        struct Voice
        {
            bool active = false, held = false;
            int note = 0;
            HitKey key;
            SourceValues sources {};
            std::array<bool, numMacros> uses {};
            bool moved = false;          // macros changed during the hit: it is nobody's stored render any more
            bool asked = false;          // its render has been requested
            Stored* stored = nullptr;
            Compiled* compiled = nullptr;
            int renderer = -1;           // of the compiled patch
            Handover* handover = nullptr;
            bool handedOver = false;
            std::unique_ptr<HitRenderer> own;   // offline only
            HitKey played;
            size_t position = 0;
            bool fades = false;          // some layer has a release
            bool gated = false;          // the patch listens to when the key is let go
            float releaseMs = 0.0f;
            // Let go while playing from a render, and there is none yet for this note length: it fades until the live
            // renderer that knows about it takes over.
            float interim = 1.0f, interimStep = 0.0f;
            Stored* leaving = nullptr;
            int crossLeft = 0;
            float gain = 1.0f, fade = 1.0f, fadeStep = 0.0f;
            float level = 1.0f;          // recent peak
            juce::uint32 age = 0;

            HitRenderer* live() const
            {
                return own != nullptr ? own.get() : handedOver ? handover->renderer.get()
                     : compiled != nullptr ? compiled->renderers[(size_t) renderer].get() : nullptr;
            }
        };

        bool renderSomething() override;
        juce::uint32 oldestRender() override;
        void dropOldestRender() override;
        int oldest() const;                            // with storeLock held, -1 = none that can go
        std::unique_ptr<Stored> remove (int index);    // with storeLock held
        bool drawPreview (std::unique_lock<std::mutex>&);
        bool relieve (std::unique_lock<std::mutex>&);
        std::unique_ptr<Stored> renderHit (const PatchPtr&, const HitKey&, double sampleRate, bool abortWhenStale, size_t most = 0);   // most: samples, 0 = to the end
        size_t neededOf (const HitKey&) const;         // of a held loop: as long as such keys were held lately and a bit; 0 = all of it
        void store (std::unique_ptr<Stored>);
        void collectGarbage();
        Stored* findStored (const HitKey&);            // call with storeLock held

        void handle (const juce::MidiMessage&, int offset, const Settings&, double bpm, bool offline);
        void noteOn (int note, int velocity, int variant, const Settings&, double bpm, bool offline);
        void renderVoices (float* left, float* right, int count, bool offline);
        void renderVoice (Voice&, float* left, float* right, int count);
        void followMacros (const Settings&, int numSamples, bool offline);
        void goLive (Voice&, bool offline);
        void leave (Handover&);
        void limitLoad (double seconds, int numSamples);
        void ask (Voice&);
        bool serveHandovers();
        void release (Voice&);
        void letGo (Voice&, bool offline);
        void fadeOut (Voice&, float ms);
        void adoptPatch();

        juce::SharedResourcePointer<RenderPool> pool;
        std::atomic<bool> backgroundOn { true }, trimming { true };
        double sampleRate = 48000.0;

        // Audio thread.
        std::array<Voice, numVoices> voices;
        Compiled* active = nullptr;
        // The patches before it. While a knob turns each one has only a few renderers, so the other notes of a chord
        // play one from a moment ago.
        std::array<Compiled*, 5> earlier {};
        juce::uint32 ageCounter = 0;
        juce::int64 samplesPlayed = 0;
        std::array<float, 512> tempL {}, tempR {};
        std::array<float, 64> tailL {}, tailR {};      // the last bit of a voice that had to give up its renderer
        int tailLeft = 0;
        std::array<float, numMacros> lastMacros {};
        bool macrosKnown = false;
        int samplesSinceMove = 1 << 30;
        std::atomic<bool> moving { false };
        double load = 0.0;                             // share of real time that live playback takes, smoothed
        std::atomic<float> loadLimit { 0.5f };
        std::array<Handover, numHandovers> handovers;

        // Shared under short spin locks; the audio thread only ever tries them.
        std::atomic<Compiled*> pending { nullptr };    // no lock: a note right after an edit must never miss it
        juce::SpinLock storeLock;
        std::array<Stored*, maxStored> stored {};
        int numStored = 0;
        std::atomic<size_t> storedBytes { 0 };

        juce::AbstractFifo requestFifo { 256 };
        struct Request { HitKey played, key; bool live = false; };
        std::array<Request, 256> requests;

        // Message and render threads.
        mutable std::mutex jobs;
        std::vector<std::unique_ptr<Compiled>> compiledPatches;
        PatchPtr latest;
        PatchUsage latestUsage;
        std::atomic<juce::uint64> latestRevision { 0 };
        std::deque<HitKey> wanted;                     // reduced keys
        void want (const HitKey&);                     // with `jobs` held: all variants of this one, as far as they are missing
        // Hits as they were played, newest first, and how often each came. Where the note or the velocity changes the
        // sound, a hit is only worth rendering once it has come back: one that never repeats stays live and costs nothing more.
        struct Heard { HitKey played; int times = 0; };
        std::vector<Heard> recent;
        std::atomic<int> repeatsNeeded { 2 };
        int timesHeard (const HitKey& reduced) const;
        int timesNeeded (const HitKey& k) const { return latestUsage.everyHitDiffers() || k.gate >= 0 ? repeatsNeeded.load() : 1; }
        std::vector<HitKey> running;
        // Hits that are sounding live right now, newest last. They are rendered before anything else, whatever patch they
        // belong to: a few milliseconds on a render thread, and the audio thread only has to copy the rest.
        struct Urgent { HitKey key; juce::uint32 since = 0; };
        std::deque<Urgent> urgent;
        int relieving = 0;
        std::unique_ptr<PreviewJob> previewJob;        // asked for, not begun
        PreviewJob shownJob;                           // begun last
        PreviewMaker maker;                            // whoever has set previewRunning
        bool closed = false;                           // no editor: nothing to draw, and its memory can go
        bool refine = false;                           // the last picture was a draft
        double previewAsked = 0.0;
        static constexpr juce::uint32 restMs = 200;
        juce::uint32 lastEdit = 0, lastPatch = 0;
        double renderMs = 20.0;                        // what one hit takes, smoothed
        bool previewRunning = false;
        // Pictures may take a part of one core only, a smaller one while something plays.
        double nextPreview = 0.0;
        double handOverMs = 0.0;                       // what copying the last picture took
        std::atomic<bool> sounding { false };
        PreviewPtr preview;
        std::atomic<int> previewSerial { 0 }, passes { 0 };
        std::atomic<int> liveCount { 0 }, playingCount { 0 };
    };
}
