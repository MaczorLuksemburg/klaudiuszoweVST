// Offline checks for HitStack: live and stored playback, envelopes, effects, MIDI, state, plus an optional
// screenshot of the editor.  Usage: HitStack_Tests [--no-gui] [--snapshot <dir>] [--gui-only] [--bench] [--bench-heavy] [--stress]
// [--fuzz <count> <seed>] [--window <seconds>]
#include "../Source/PluginEditor.h"
#include "../Source/EffectMenu.h"
#include "../Source/PluginProcessor.h"

#if JUCE_LINUX
 #include <malloc.h>
#endif
#include <set>
#include <iostream>
#include <thread>

using namespace hs;
using hs::ui::WaveEditor;

namespace
{
    constexpr double sr = 48000.0;
    int failures = 0;

    void expect (bool condition, const juce::String& what)
    {
        std::cout << (condition ? "  ok    " : "  FAIL  ") << what << std::endl;
        if (! condition)
            ++failures;
    }

    using Buffer = juce::AudioBuffer<float>;

    SamplePtr makeSample (int length, const std::function<float (int channel, int i)>& f, double rate = sr)
    {
        auto s = std::make_shared<SampleData>();
        s->audio.setSize (2, length);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < length; ++i)
                s->audio.setSample (ch, i, f (ch, i));
        s->sampleRate = rate;
        s->name = "test";
        s->analyse();

        // A real WAV inside, so state tests can save and reload it.
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream> (s->fileBytes, false);
        if (auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (rate).withNumChannels (2)
                                                           .withBitsPerSample (32)
                                                           .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)))
            writer->writeFromAudioSampleBuffer (s->audio, 0, length);
        return s;
    }

    SamplePtr noise (int length = 9600)
    {
        auto random = std::make_shared<juce::Random> (7);
        return makeSample (length, [random] (int, int) { return random->nextFloat() - 0.5f; });
    }

    SamplePtr sine (double hz, int length = 24000, double rate = sr, float level = 0.5f)
    {
        return makeSample (length, [=] (int, int i)
                           { return level * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / rate); }, rate);
    }

    SamplePtr kick()
    {
        double phase = 0.0;
        std::vector<float> v;
        for (int i = 0; i < 19200; ++i)
        {
            const double t = i / sr;
            phase += juce::MathConstants<double>::twoPi * (48.0 + 190.0 * std::exp (-t * 28.0)) / sr;
            v.push_back ((float) (0.9 * std::sin (phase) * std::exp (-t * 9.0)));
        }
        return makeSample ((int) v.size(), [v] (int, int i) { return v[(size_t) i]; });
    }

    struct Note { int time, note, velocity; bool on = true; };

    Buffer play (HitStackProcessor& p, int length, const std::vector<Note>& notes, int blockSize = 512)
    {
        Buffer out (2, length);
        for (int start = 0; start < length; start += blockSize)
        {
            const int n = std::min (blockSize, length - start);
            Buffer block (out.getArrayOfWritePointers(), 2, start, n);
            juce::MidiBuffer midi;
            for (auto& e : notes)
                if (e.time >= start && e.time < start + n)
                    midi.addEvent (e.on ? juce::MidiMessage::noteOn (1, e.note, (juce::uint8) e.velocity)
                                        : juce::MidiMessage::noteOff (1, e.note), e.time - start);
            p.processBlock (block, midi);
        }
        return out;
    }

    std::unique_ptr<HitStackProcessor> make (bool background = false)
    {
        auto p = std::make_unique<HitStackProcessor>();
        p->engine.setBackgroundRendering (background);
        p->engine.setRepeatsNeeded (1);
        p->engine.setTrimming (false);
        p->engine.setLoadLimit (0.0f);   // tests run at any speed
        p->prepareToPlay (sr, 512);
        return p;
    }

    float difference (const Buffer& a, const Buffer& b, int from = 0)
    {
        float d = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = from; i < std::min (a.getNumSamples(), b.getNumSamples()); ++i)
                d = std::max (d, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
        return d;
    }

    bool sane (const Buffer& b, float limit = 100.0f)
    {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.getNumSamples(); ++i)
                if (! (std::abs (b.getSample (ch, i)) < limit))
                    return false;
        return true;
    }

    float rmsDb (const Buffer& b, int from, int count, int ch = 0)
    {
        return juce::Decibels::gainToDecibels (b.getRMSLevel (ch, from, count), -200.0f);
    }

    double frequency (const Buffer& b, int from, int count)
    {
        double first = -1.0, last = -1.0;
        int crossings = 0;
        for (int i = from + 1; i < from + count; ++i)
        {
            const float a = b.getSample (0, i - 1), c = b.getSample (0, i);
            if (a < 0.0f && c >= 0.0f)
            {
                last = i - 1 + a / (a - c);
                if (first < 0.0) first = last; else ++crossings;
            }
        }
        return crossings / (last - first) * sr;
    }

    // Every block type, envelopes, delays, macros and velocity in one patch.
    void fillRichPatch (Patch& p)
    {
        auto& a = p.addLayer (kick());
        a.source.params[sampleP::pitch].env.points = { { 0.0f, 0.3f, -0.4f }, { 40.0f, 0.0f }, { 400.0f, -0.05f } };
        a.source.params[sampleP::pitch].mod[sourceVelocity] = 0.05f;
        p.addEffect (0, 99, ModuleType::distortion).params[distP::drive].env.points = { { 0.0f, 0.0f }, { 100.0f, 0.4f, 0.5f }, { 300.0f, -0.2f } };
        p.layers[0].effects[0].params[distP::lowKeep].value = 90.0f;
        p.layers[0].effects[0].params[distP::tone].value = 9000.0f;
        p.addEffect (0, 99, ModuleType::compressor).choices[compP::lookahead] = 2;
        p.addEffect (0, 99, ModuleType::distortion).choices[distP::mode] = dsp::drawShape;

        p.addLayer (noise());
        p.layers[1].source.params[sampleP::delay].value = 12.5f;
        p.layers[1].source.params[sampleP::start].mod[sourceMacro1] = 0.5f;
        p.addEffect (1, 99, ModuleType::filter).params[filtP::cutoff].env.points = { { 0.0f, 0.3f }, { 80.0f, -0.4f, 0.3f } };
        p.addEffect (1, 99, ModuleType::transient).params[transP::attack].value = 60.0f;
        p.addEffect (1, 99, ModuleType::eq).params[eqP::midGain].env.points = { { 0.0f, 0.2f }, { 90.0f, -0.2f } };
        p.addEffect (1, 99, ModuleType::ringMod).params[ringP::mix].value = 40.0f;
        p.layers[1].effects[3].params[ringP::freq].env.points = { { 0.0f, 0.2f }, { 120.0f, -0.2f } };
        p.addEffect (1, 99, ModuleType::allpass).params[apP::stages].env.points = { { 0.0f, 0.1f }, { 150.0f, -0.1f } };
        p.addEffect (1, 99, ModuleType::erode).params[erodeP::width].value = 30.0f;
        p.addEffect (-1, 99, ModuleType::reverb).params[revP::decay].value = 0.4f;
        p.addEffect (-1, 99, ModuleType::distortion).params[distP::mix].value = 30.0f;
        p.addEffect (-1, 99, ModuleType::control).params[ctrlP::pan].env.points = { { 0.0f, -0.2f }, { 200.0f, 0.2f } };
        p.layers[1].volume = -3.0f;

        // FM and AM: from the other layer, from a muted one with an effect of its own, from the sum itself, and in a circle.
        auto& quiet = p.addLayer (sine (170.0, 9600));
        quiet.mute = true;
        quiet.source.params[sampleP::pitch].mod[sourceVelocity] = 0.1f;
        p.addEffect (2, 99, ModuleType::filter).params[filtP::cutoff].env.points = { { 0.0f, 0.2f }, { 90.0f, -0.2f } };
        auto& back = p.addEffect (2, 99, ModuleType::am);
        back.listensTo = p.layers[0].source.id;
        back.params[amP::carrier].value = 70.0f;
        auto& fm = p.addEffect (0, 1, ModuleType::fm);
        fm.listensTo = p.layers[2].source.id;
        fm.params[fmP::depth].env.points = { { 0.0f, 0.1f }, { 120.0f, -0.1f } };
        auto& am = p.addEffect (1, 1, ModuleType::am);
        am.listensTo = p.layers[0].source.id;
        am.choices[modP::uses] = 2;
        am.params[amP::level].mod[sourceMacro1] = 0.2f;
        p.addEffect (-1, 0, ModuleType::fm).params[fmP::depth].value = 0.05f;
    }

    //==============================================================================
    void testPlayback()
    {
        std::cout << "Playback" << std::endl;
        {
            auto p = make();
            const auto s = noise();
            p->edit ([&] (Patch& patch) { patch.addLayer (s); });
            const auto out = play (*p, 12000, { { 100, 60, 127 } });
            float d = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 12000; ++i)
                    d = std::max (d, std::abs (out.getSample (ch, i)
                                               - (i >= 100 && i - 100 < s->length() ? s->audio.getSample (ch, i - 100) : 0.0f)));
            expect (d == 0.0f, "an untouched layer plays the file bit for bit");
            expect (p->getLatencySamples() == 0, "no latency reported");
        }

        const std::vector<Note> notes { { 37, 60, 100 }, { 15000, 67, 40 }, { 30011, 48, 127 } };
        Buffer live;
        {
            auto p = make (false);
            p->edit (fillRichPatch);
            live = play (*p, 96000, notes, 512);
            expect (sane (live, 8.0f) && live.getMagnitude (0, 96000) > 0.1f, "a patch with every block plays");
            const auto tiny = [&] { auto q = make (false); q->edit (fillRichPatch); return play (*q, 96000, notes, 61); }();
            expect (difference (live, tiny) == 0.0f, "block size doesn't change a sample");
        }
        {
            auto p = make (true);
            p->edit (fillRichPatch);
            play (*p, 96000, notes);
            expect (p->engine.waitUntilIdle (20000), "background renders finish");
            expect (p->engine.stats().stored == 3, "each different hit is stored once (" + juce::String (p->engine.stats().stored) + ")");
            play (*p, 200000, {});
            const auto stored = play (*p, 96000, notes);
            expect (difference (live, stored) == 0.0f, "stored playback is identical to live, to the bit");
            {
                auto t = make (true);
                t->engine.setTrimming (true);
                t->edit (fillRichPatch);
                play (*t, 96000, notes);
                t->engine.waitUntilIdle (20000);
                play (*t, 200000, {});
                const float d = difference (live, play (*t, 96000, notes));
                expect (d < 3.1e-5f && t->engine.stats().bytes < p->engine.stats().bytes, "without the silence at the end it takes less memory ("
                        + juce::String ((double) p->engine.stats().bytes / 1.0e6, 2) + " -> " + juce::String ((double) t->engine.stats().bytes / 1.0e6, 2) + " MB) and only what is under -100 dB is missing");
            }

            // Switching from live to stored in the middle of a sounding hit.
            auto q = make (false);
            q->edit (fillRichPatch);
            Buffer mixed (2, 96000);
            int liveBlocks = 0, storedBlocks = 0;
            for (int start = 0; start < 96000; start += 480)
            {
                if (start == 4800)
                {
                    q->engine.setBackgroundRendering (true);
                    q->engine.waitUntilIdle (20000);
                }
                Buffer block (mixed.getArrayOfWritePointers(), 2, start, 480);
                juce::MidiBuffer midi;
                for (auto& e : notes)
                    if (e.time >= start && e.time < start + 480)
                        midi.addEvent (juce::MidiMessage::noteOn (1, e.note, (juce::uint8) e.velocity), e.time - start);
                q->processBlock (block, midi);
                const auto s = q->engine.stats();
                (start < 4800 ? liveBlocks : storedBlocks) += start < 14400 ? s.liveVoices : 0;
            }
            expect (difference (live, mixed) == 0.0f && liveBlocks > 0 && storedBlocks == 0,
                    "a sounding hit moves from live to stored without a trace");
        }
        {
            // A note in the first block after an edit, while the render threads are busy with the same patch.
            auto p = make (true);
            const auto a = noise(), b = kick();
            p->edit ([&] (Patch& patch) { patch.addLayer (a); });
            int lost = 0;
            for (int i = 0; i < 3000; ++i)
            {
                p->edit ([&] (Patch& patch) { patch.layers[0].sample = i % 2 == 0 ? b : a; });
                const auto out = play (*p, 64, { { 0, 60, 127 } }, 64);
                const auto& expected = i % 2 == 0 ? b : a;
                lost += out.getSample (0, 40) == expected->audio.getSample (0, 40) ? 0 : 1;
                Buffer rest (2, 64);
                juce::MidiBuffer off;
                off.addEvent (juce::MidiMessage::allSoundOff (1), 0);
                for (int k = 0; k < 10; ++k)
                {
                    p->processBlock (rest, off);
                    off.clear();
                }
            }
            expect (lost == 0, "a note right after an edit always plays the new patch (" + juce::String (lost) + " of 3000 missed)");
        }
        {
            auto p = make (false);
            p->edit (fillRichPatch);
            p->setNonRealtime (true);
            const auto exported = play (*p, 96000, notes);
            expect (difference (live, exported) == 0.0f, "an offline export is identical too");

            std::vector<Note> crowd;
            for (int i = 0; i < 12; ++i)
                crowd.push_back ({ i * 200, 50 + i, 100 });
            auto a = make (false), b = make (true);
            a->setNonRealtime (true);
            for (auto* x : { a.get(), b.get() })
                x->edit (fillRichPatch);
            play (*b, 48000, crowd);
            b->engine.waitUntilIdle (20000);
            play (*b, 200000, {});
            expect (difference (play (*a, 48000, crowd), play (*b, 48000, crowd)) == 0.0f, "12 overlapping new notes export completely");
        }
    }

    void testEnvelopes()
    {
        std::cout << "Envelopes" << std::endl;
        const auto dc = makeSample (24000, [] (int, int) { return 0.25f; });
        const auto stepAt = [&] (const std::function<void (Patch&)>& extra)
        {
            auto p = make();
            p->edit ([&] (Patch& patch)
            {
                patch.addLayer (dc);
                extra (patch);
                patch.addEffect (0, 99, ModuleType::control).params[ctrlP::volume].env.points = { { 0.0f, 0.0f }, { 50.0f, 0.0f }, { 50.0f, -1.0f } };
            });
            const auto out = play (*p, 12000, { { 0, 60, 127 } });
            int at = -1;
            for (int i = 1; i < 12000 && at < 0; ++i)
                if (std::abs (out.getSample (0, i - 1)) > 0.05f && std::abs (out.getSample (0, i)) < 1.0e-6f)
                    at = i;
            return at;
        };
        expect (stepAt ([] (Patch&) {}) == 2400, "a volume step drawn at 50 ms lands on sample 2400");
        const int late = stepAt ([] (Patch& p)
        {
            p.addEffect (0, 0, ModuleType::distortion);
            p.addEffect (0, 1, ModuleType::compressor).choices[compP::lookahead] = 2;
            p.addEffect (0, 2, ModuleType::distortion);
        });
        expect (late == 2400, "and stays there behind oversampling and lookahead (" + juce::String (late) + ")");

        const auto impulse = makeSample (4800, [] (int, int i) { return i == 1000 ? 0.5f : 0.0f; });
        auto p = make();
        p->edit ([&] (Patch& patch)
        {
            patch.addLayer (impulse);
            patch.addEffect (0, 0, ModuleType::distortion).params[distP::drive].value = 0.0f;
            patch.addEffect (0, 1, ModuleType::compressor).choices[compP::lookahead] = 1;
            patch.addEffect (-1, 0, ModuleType::distortion).params[distP::drive].value = 0.0f;
        });
        const auto out = play (*p, 6000, { { 0, 60, 127 } });
        int peak = 0;
        for (int i = 0; i < 6000; ++i)
            if (std::abs (out.getSample (0, i)) > std::abs (out.getSample (0, peak)))
                peak = i;
        expect (peak == 1000, "effects don't move the sound (" + juce::String (peak) + ")");

        // Turning the knob: the drawn points are never touched, only what is played is limited.
        const auto& def = defOf (ModuleType::distortion).params[distP::drive];
        Param drive;
        drive.value = def.def;
        drive.env.points = { { 0.0f, 0.5f, 0.3f }, { 30.0f, -0.2f }, { 90.0f, 0.1f } };
        auto turned = drive;
        turned.value = def.max;
        ParamPlayer player;
        std::array<float, 64> v {};
        player.prepare (def, turned, sr);
        player.start ({});
        player.fill (v.data(), 0, 64);
        expect (v[0] == def.max && turned.env == drive.env, "a knob at full keeps the envelope, the sound just stops at the limit");
        turned.value = drive.value;
        ParamPlayer a, b;
        std::array<float, 64> va {}, vb {};
        a.prepare (def, drive, sr);  a.start ({});  a.fill (va.data(), 900, 64);
        b.prepare (def, turned, sr); b.start ({});  b.fill (vb.data(), 900, 64);
        expect (va == vb, "turning it back gives the same sound again");

        bool same = true;
        a.start ({});
        for (int i = 0; i < 6400; i += 64)
        {
            a.fill (va.data(), i, 64);
            for (int k = 0; k < 64; ++k)
            {
                const float expected = def.fromNorm (def.toNorm (drive.value) + drive.env.offsetAt ((float) ((i + k) * 1000.0 / sr)));
                same = same && std::abs (expected - va[(size_t) k]) < 0.01f;
            }
        }
        expect (same, "the editor's curve and the played curve agree");
    }

    void testSamplePart()
    {
        std::cout << "Sample block" << std::endl;
        const auto start = [] (const std::function<void (Layer&)>& set)
        {
            auto p = make();
            p->edit ([&] (Patch& patch) { set (patch.addLayer (noise())); });
            const auto out = play (*p, 24000, { { 0, 60, 127 } });
            for (int i = 0; i < 24000; ++i)
                if (out.getSample (0, i) != 0.0f)
                    return i;
            return -1;
        };
        expect (start ([] (Layer& l) { l.source.params[sampleP::delay].value = 10.0f; }) == 480, "a 10 ms delay is 480 samples");
        expect (start ([] (Layer& l) { l.source.choices[sampleP::sync] = 4; }) == 6000, "+1/16 at 120 BPM is 125 ms");

        const auto rendered = [] (SamplePtr s, float semitones, int note)
        {
            auto p = make();
            p->edit ([&] (Patch& patch) { patch.addLayer (s).source.params[sampleP::pitch].value = semitones; });
            return play (*p, 20000, { { 0, note, 127 } });
        };
        const auto up = rendered (sine (440.0), 12.0f, 60);
        expect (std::abs (frequency (up, 1000, 9000) - 880.0) < 0.05, "+12 st doubles the frequency");
        const auto key = rendered (sine (440.0), 0.0f, 67);
        expect (std::abs (frequency (key, 1000, 12000) - 440.0 * std::pow (2.0, 7.0 / 12.0)) < 0.05, "notes transpose from the root");
        const auto alias = rendered (sine (15000.0), 12.0f, 60);
        expect (rmsDb (alias, 1000, 8000) < -70.0f, "15 kHz an octave up doesn't fold back (" + juce::String (rmsDb (alias, 1000, 8000), 1) + " dB)");

        const auto converted = rendered (sine (1000.0, 22050, 44100.0), 0.0f, 60);
        double error = 0.0;
        for (int i = 1000; i < 15000; ++i)
            error = std::max (error, std::abs (converted.getSample (0, i) - 0.5 * std::sin (juce::MathConstants<double>::twoPi * 1000.0 * i / sr)));
        expect (error < 1.0e-4, "a 44.1 kHz file at 48 kHz is clean (error " + juce::String (juce::Decibels::gainToDecibels (error * 2.0, -200.0), 1) + " dB)");

        auto p = make();
        const auto s = noise();
        p->edit ([&] (Patch& patch) { patch.addLayer (s).source.choices[sampleP::reverse] = 1; });
        const auto back = play (*p, 9600, { { 0, 60, 127 } });
        expect (back.getSample (0, 0) == s->audio.getSample (0, 9599) && back.getSample (1, 9599) == s->audio.getSample (1, 0), "reverse");
    }

    double lengthOf (const Buffer& b)   // samples until it stays silent
    {
        for (int i = b.getNumSamples(); --i >= 0;)
            if (std::abs (b.getSample (0, i)) > 1.0e-4f)
                return i + 1;
        return 0;
    }

    void testStretch()
    {
        std::cout << "Stretching" << std::endl;
        enum { tape, clean, smooth, grainShort, grainLong };
        const auto rendered = [] (SamplePtr s, int mode, float percent, float semitones, const std::function<void (Layer&)>& more = {})
        {
            auto p = make();
            p->edit ([&] (Patch& patch)
            {
                auto& l = patch.addLayer (s);
                l.source.choices[sampleP::stretch] = mode;
                l.source.params[sampleP::length].value = percent;
                l.source.params[sampleP::pitch].value = semitones;
                if (more)
                    more (l);
            });
            return play (*p, 120000, { { 0, 60, 127 } });
        };
        const char* names[] { "Tape", "Clean", "Smooth", "Grains short", "Grains long" };
        const auto tone = sine (440.0);
        const auto plain = rendered (tone, tape, 100.0f, 0.0f);
        expect (difference (rendered (tone, tape, 300.0f, 0.0f), plain) == 0.0f, "Tape ignores Length");
        for (int mode = clean; mode <= grainLong; ++mode)
        {
            const juce::String name = names[mode];
            expect (difference (rendered (tone, mode, 100.0f, 0.0f), plain) == 0.0f, name + " at 100 % and 0 st changes nothing, to the bit");
            const auto twice = rendered (tone, mode, 200.0f, 0.0f), half = rendered (tone, mode, 50.0f, 0.0f), up = rendered (tone, mode, 100.0f, 12.0f);
            const double off = mode > smooth ? 400 : 50;   // the last grains run out of sound a little early
            expect (std::abs (lengthOf (twice) - 48000) < off && std::abs (lengthOf (half) - 12000) < off && std::abs (lengthOf (up) - 24000) < off,
                    name + " has the length on the knob (" + juce::String (lengthOf (twice), 0) + ", " + juce::String (lengthOf (half), 0) + ", " + juce::String (lengthOf (up), 0) + ")");
            if (mode > smooth)
                continue;
            expect (std::abs (frequency (twice, 6000, 36000) - 440.0) < 0.3 && std::abs (frequency (half, 2000, 8000) - 440.0) < 1.0
                    && std::abs (frequency (up, 3000, 18000) - 880.0) < 0.6, name + " keeps the pitch (" + juce::String (frequency (twice, 6000, 36000), 2) + " Hz)");
            const float level = rmsDb (twice, 6000, 36000) - rmsDb (plain, 1000, 20000);
            expect (std::abs (level) < 0.3f, "and the level (" + juce::String (level, 2) + " dB)");
        }

        // Attacks: the first one is on time and untouched, a later one lands where stretching puts it, still sharp.
        const auto k = kick();
        const auto dry = rendered (k, tape, 100.0f, 0.0f), slow = rendered (k, clean, 200.0f, 0.0f);
        Buffer a (2, 400), b (2, 400);
        for (int ch = 0; ch < 2; ++ch)
        {
            a.copyFrom (ch, 0, dry, ch, 0, 400);
            b.copyFrom (ch, 0, slow, ch, 0, 400);
        }
        expect (difference (a, b) < 0.02f, "a stretched kick starts like the kick (" + juce::String (difference (a, b), 4) + ")");
        const auto two = makeSample (24000, [&] (int ch, int i) { return (i < 9600 ? 0.0f : k->audio.getSample (ch, i - 9600)) + 0.6f * k->audio.getSample (ch, std::min (i, 19199)) * (i < 19200 ? 1.0f : 0.0f); });
        const auto stretchedTwo = rendered (two, clean, 200.0f, 0.0f);
        const auto rise = [&] (const Buffer& x, int from, int to)   // where the level jumps the most
        {
            int best = from;
            float most = 0.0f;
            for (int i = from; i < to; i += 8)
                if (const float d = x.getRMSLevel (0, i, 96) - x.getRMSLevel (0, i - 96, 96); d > most)
                {
                    most = d;
                    best = i;
                }
            return best;
        };
        const int at = rise (stretchedTwo, 15000, 23000), was = rise (rendered (two, tape, 100.0f, 0.0f), 7500, 11500);
        expect (std::abs (at - 2 * was) < 400, "the second attack is twice as late (" + juce::String (was) + " -> " + juce::String (at) + ")");

        // Pitch envelopes act on the finished stretch, exact to the sample.
        const auto step = [] (Layer& l) { l.source.params[sampleP::pitch].env = { { { 0.0f, 0.0f }, { 500.0f, 0.0f }, { 500.0f, 12.0f / 96.0f } }, 1.0f, true }; };
        const float octave = defOf (ModuleType::sample).params[sampleP::pitch].toNorm (12.0f) - defOf (ModuleType::sample).params[sampleP::pitch].toNorm (0.0f);
        const auto jumped = rendered (tone, clean, 200.0f, 0.0f, [&] (Layer& l) { step (l); l.source.params[sampleP::pitch].env.points[2].offset = octave; });
        expect (std::abs (frequency (jumped, 4000, 19000) - 440.0) < 0.3 && std::abs (frequency (jumped, 25000, 18000) - 880.0) < 0.6 && std::abs (lengthOf (jumped) - 48000) < 50,
                "a pitch envelope changes the pitch and not the length");

        // An envelope on the length: normal speed first, then four times slower.
        const auto& d = defOf (ModuleType::sample).params[sampleP::length];
        const auto slowing = rendered (tone, smooth, 100.0f, 0.0f, [&] (Layer& l)
            { l.source.params[sampleP::length].env = { { { 0.0f, 0.0f }, { 250.0f, 0.0f }, { 250.0f, d.toNorm (400.0f) - d.toNorm (100.0f) } }, 1.0f, true }; });
        expect (std::abs (lengthOf (slowing) - 60000) < 60, "Length has an envelope (" + juce::String (lengthOf (slowing), 0) + ")");

        bool fine = true;
        for (const float percent : { 10.0f, 1000.0f })
            for (const float st : { -48.0f, 48.0f })
                for (int mode = clean; mode <= grainLong; ++mode)
                    for (int reversed = 0; reversed < 2; ++reversed)
                        fine = fine && sane (rendered (two, mode, percent, st, [=] (Layer& l) { l.source.choices[sampleP::reverse] = reversed; }), 3.0f);
        expect (fine, "the ends of both knobs, forwards and backwards, stay in bounds");

        // Live and stored are one sound here too, at any block size.
        for (int mode = clean; mode <= grainLong; ++mode)
        {
            const auto set = [&] (Patch& patch)
            {
                auto& l = patch.addLayer (two);
                l.source.choices[sampleP::stretch] = mode;
                l.source.params[sampleP::length].value = 170.0f;
                l.source.params[sampleP::pitch].env = { { { 0.0f, 0.3f }, { 120.0f, 0.0f } }, 0.5f, true };
            };
            auto live = make(), stored = make (true);
            live->edit (set);
            stored->edit (set);
            play (*stored, 512, { { 0, 60, 127 } });
            play (*stored, 96000, {});
            stored->engine.waitUntilIdle (20000);
            const int ready = stored->engine.stats().stored;
            const auto x = play (*live, 60000, { { 37, 60, 127 } }, 333), y = play (*stored, 60000, { { 37, 60, 127 } }, 512);
            expect (ready == 1 && difference (x, y) == 0.0f, juce::String (names[mode]) + ": live = stored");
        }
    }

    void testAdsr()
    {
        std::cout << "ADSR" << std::endl;
        const auto dc = makeSample (96000, [] (int, int) { return 0.5f; });
        const auto set = [&] (Patch& patch)
        {
            auto& s = patch.addLayer (dc).source;
            s.choices[sampleP::amp] = 1;
            s.choices[sampleP::keytrack] = 0;
            s.params[sampleP::fadeIn].value = 300.0f;   // the fades wait, unused
            for (auto [i, v] : { std::pair { (int) sampleP::attack, 10.0f }, { sampleP::decay, 100.0f }, { sampleP::sustain, 50.0f }, { sampleP::release, 200.0f },
                                 { sampleP::attackCurve, 0.0f }, { sampleP::decayCurve, 0.0f }, { sampleP::releaseCurve, 0.0f } })
                s.params[(size_t) i].value = v;
        };
        const std::vector<Note> held { { 0, 60, 127 } }, let { { 0, 60, 127 }, { 24000, 60, 0, false } };
        auto p = make();
        p->edit (set);
        const auto near = [] (float a, float b) { return std::abs (a - b) < 0.002f; };
        const auto hold = play (*p, 96000, held);
        expect (near (hold.getSample (0, 240), 0.25f) && near (hold.getSample (0, 480), 0.5f) && near (hold.getSample (0, 480 + 2400), 0.375f)
                && near (hold.getSample (0, 6000), 0.25f) && near (hold.getSample (0, 90000), 0.25f), "attack, decay and sustain are what the knobs say");
        p = make();
        p->edit (set);
        const auto off = play (*p, 96000, let);
        expect (near (off.getSample (0, 23990), 0.25f) && near (off.getSample (0, 24000 + 4800), 0.125f) && off.getMagnitude (24000 + 9700, 20000) == 0.0f,
                "letting go starts the release, 200 ms to silence");
        const auto attackCut = [&]
        {
            auto q = make();
            q->edit (set);
            return play (*q, 9600 + 2000, { { 0, 60, 127 }, { 240, 60, 0, false } });
        }();
        expect (attackCut.getMagnitude (0, 11600) < 0.28f, "a key let go during the attack releases from where the level was");

        {
            auto q = make();
            q->edit (set);
            q->edit ([] (Patch& patch) { patch.layers[0].source.params[sampleP::delay].value = 50.0f; });
            const auto out = play (*q, 48000, { { 0, 60, 127 }, { 1200, 60, 0, false } });
            expect (out.getMagnitude (0, 48000) == 0.0f, "a key let go before the start delay is over plays nothing");
        }

        // The release comes before the effects: a reverb rings out.
        auto wet = make();
        wet->edit (set);
        wet->edit ([] (Patch& patch) { patch.addEffect (0, 0, ModuleType::reverb).params[revP::mix].value = 50.0f; });
        const auto room = play (*wet, 96000, { { 0, 60, 127 }, { 4800, 60, 0, false } });
        expect (room.getMagnitude (4800 + 9700, 4800) > 1.0e-3f, "a reverb behind it rings on");

        // A stored render per note length: the same samples as live. The first time a length comes up, live takes over.
        const auto rich = [&] (Patch& patch)
        {
            fillRichPatch (patch);
            for (auto& l : patch.layers)
            {
                l.source.choices[sampleP::amp] = 1;
                l.source.params[sampleP::release].value = 120.0f;
            }
        };
        const std::vector<Note> notes { { 100, 60, 100 }, { 5000, 60, 0, false } };
        auto live = make(), stored = make (true);
        live->edit (rich);
        stored->edit (rich);
        play (*stored, 96000, notes);
        play (*stored, 96000, {});
        stored->engine.waitUntilIdle (20000);
        const auto x = play (*live, 96000, notes), y = play (*stored, 96000, notes);
        expect (stored->engine.stats().stored >= 1 && difference (x, y) == 0.0f, "live = stored with a key that is let go");

        auto other = make (true);
        other->edit (set);
        play (*other, 2000, held);
        play (*other, 96000, { { 0, 60, 0, false } });
        other->edit ([] (Patch& patch) { patch.layers[0].volume = -1.0e-6f; });
        play (*other, 480, held);
        for (int i = 0; i < 100; ++i)
            play (*other, 960, {});
        other->engine.waitUntilIdle (20000);
        // Real time from here: the render thread needs a moment to take over.
        Buffer heard (2, 48000);
        for (int start = 0; start < 48000; start += 480)
        {
            const auto part = play (*other, 480, start == 0 ? held : start == 9600 ? std::vector<Note> { { 0, 60, 0, false } } : std::vector<Note> {});
            for (int ch = 0; ch < 2; ++ch)
                heard.copyFrom (ch, start, part, ch, 0, 480);
            juce::Thread::sleep (start >= 9600 && start < 19200 ? 5 : 0);
        }
        float jump = 0.0f;
        for (int i = 7000; i < 47000; ++i)
            jump = std::max (jump, std::abs (heard.getSample (0, i) - heard.getSample (0, i - 1)));
        expect (jump < 0.01f && heard.getMagnitude (9600 + 10500, 20000) == 0.0f, "a note length never heard before releases without a click (" + juce::String (jump, 4) + ")");

        // A chord while a knob is being turned: every note of it sounds, held to the end, and lets go with the knob's
        // latest release.
        {
            auto q = make (true);
            q->edit ([&] (Patch& patch)
            {
                set (patch);
                patch.layers[0].sample = sine (440.0, 192000);
                patch.layers[0].source.choices[sampleP::keytrack] = 1;
                patch.layers[0].source.params[sampleP::sustain].value = 100.0f;
            });
            for (int i = 0; i < 12; ++i)
            {
                q->edit ([i] (Patch& patch) { patch.layers[0].source.params[sampleP::release].value = 300.0f + (float) i; }, "knob");
                play (*q, 480, {});
            }
            std::vector<Note> chord, up;
            const int keys[] { 48, 52, 55, 60, 64, 67 };
            for (int k : keys)
            {
                chord.push_back ({ 0, k, 127 });
                up.push_back ({ 0, k, 0, false });
            }
            play (*q, 480, chord);
            for (int i = 0; i < 12; ++i)
            {
                q->edit ([i] (Patch& patch) { patch.layers[0].source.params[sampleP::release].value = 400.0f + 50.0f * (float) i; }, "knob");
                play (*q, 480, {});
            }
            const auto sound = play (*q, 9600, {});
            int sounding = 0;
            for (int k : keys)
            {
                std::complex<double> sum = 0.0;
                const double hz = 440.0 * std::exp2 ((k - 60) / 12.0);
                for (int i = 0; i < 9600; ++i)
                    sum += (double) sound.getSample (0, i) * std::polar (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / 9600.0), -juce::MathConstants<double>::twoPi * hz * i / sr);
                sounding += std::abs (sum) * 4.0 / 9600.0 > 0.3 ? 1 : 0;
            }
            const auto tail = play (*q, 72000, up);
            expect (sounding == 6, "a chord while a knob turns: all of its notes sound (" + juce::String (sounding) + " of 6)");
            expect (tail.getMagnitude (36000, 4800) > 0.001f && tail.getMagnitude (48000, 24000) == 0.0f, "and they let go with the release the knob has by then ("
                    + juce::String (lengthOf (tail) / 48.0, 0) + " of 950 ms)");
        }

        // Fades ignore the key.
        auto fades = make();
        fades->edit (set);
        fades->edit ([] (Patch& patch) { patch.layers[0].source.choices[sampleP::amp] = 0; });
        expect (near (play (*fades, 96000, let).getSample (0, 60000), 0.5f), "with Fades the key only starts the sound");

        // Exports know the key as well.
        auto x1 = make(), x2 = make();
        x1->edit (rich);
        x2->edit (rich);
        x1->setNonRealtime (true);
        expect (difference (play (*x1, 96000, notes), play (*x2, 96000, notes)) == 0.0f, "an export equals playback");
    }

    // A song for the processor to play in: 120 BPM.
    struct Song : juce::AudioPlayHead
    {
        bool playing = false;
        double beat = 0.0;
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo i;
            i.setIsPlaying (playing);
            i.setBpm (120.0);
            i.setPpqPosition (beat);
            return i;
        }
    };

    Buffer playSong (HitStackProcessor& p, Song& song, double fromBeat, int length, const std::vector<Note>& notes, int blockSize)
    {
        Buffer out (2, length);
        song.playing = false;
        play (p, 480, {});
        song.playing = true;
        for (int start = 0; start < length; start += blockSize)
        {
            song.beat = fromBeat + start / sr * 2.0;
            const int n = std::min (blockSize, length - start);
            std::vector<Note> here;
            for (auto e : notes)
                if (e.time >= start && e.time < start + n)
                {
                    e.time -= start;
                    here.push_back (e);
                }
            const auto part = play (p, n, here, blockSize);
            for (int ch = 0; ch < 2; ++ch)
                out.copyFrom (ch, start, part, ch, 0, n);
        }
        song.playing = false;
        return out;
    }

    void testChaos()
    {
        std::cout << "Chaos" << std::endl;
        juce::Random r (4);
        bool spread = true, fresh = true, even = true;
        for (int i = 0; i < 50; ++i)
        {
            const auto c = Chaos::random (r);
            for (size_t s = 0; s < Chaos::sources; ++s)
            {
                std::set<int> parts;
                for (auto& v : c.values)
                    parts.insert ((int) ((v[s] + 1.0f) * 0.5f * (float) Chaos::variants));
                spread = spread && parts.size() == Chaos::variants;
            }
            std::array<int, Chaos::variants> count {};
            for (int k = 0; k < Chaos::maxSteps; ++k)
            {
                fresh = fresh && (k == 0 || c.steps[(size_t) k] != c.steps[(size_t) k - 1]);
                ++count[c.steps[(size_t) k]];
            }
            for (int n : count)
                even = even && n > 40 && n < 88;
        }
        expect (spread, "eight values, one from each eighth of the range");
        expect (fresh && even, "a sequence never repeats a variant right away and uses all of them");

        // The player on its own.
        Chaos c = Chaos::random (r);
        c.pages = 2;
        const auto variants = [&] (double from, double to, double every, int note = 1)
        {
            ChaosPlayer player;
            player.set (c);
            std::vector<int> v;
            juce::int64 time = 0;
            player.follow (false, 0.0);
            for (double beat = from; beat < to; beat += every, time += (juce::int64) (every * 24000.0))
            {
                player.follow (true, beat);
                for (int i = 0; i < note; ++i)
                    v.push_back (player.next (true, beat, time + i * 100, sr));
            }
            return v;
        };
        const auto quarters = variants (0.0, 128.0, 1.0);
        bool asWritten = true;
        for (int i = 0; i < 128; ++i)
            asWritten = asWritten && quarters[(size_t) i] == c.steps[(size_t) (i % 64)];
        expect (asWritten || c.steps[0] == c.steps[63], "one hit a bar plays the sequence as it is written, and starts over after two pages");
        const auto sixteenths = variants (0.0, 64.0, 0.25);
        bool twice = false, next = true;
        for (size_t i = 1; i < sixteenths.size(); ++i)
            twice = twice || sixteenths[i] == sixteenths[i - 1];
        next = sixteenths[0] == c.steps[0] && sixteenths[1] == c.steps[1] && sixteenths[2] == c.steps[2] && sixteenths[3] == c.steps[3];
        expect (! twice && next, "sixteenths in one bar take the bars after it, never the same variant twice in a row");
        const auto later = variants (20.0, 64.0, 0.25);
        int different = 0;
        for (size_t i = 0; i < later.size(); ++i)
            different += later[i] != sixteenths[i + 80] ? 1 : 0;
        expect (different <= 4, "started in the middle it finds the same variants (" + juce::String (different) + " of " + juce::String ((int) later.size()) + " hits differ)");
        const auto chord = variants (0.0, 32.0, 1.0, 3);
        bool together = true;
        for (size_t i = 0; i < chord.size(); i += 3)
            together = together && chord[i] == chord[i + 1] && chord[i] == chord[i + 2];
        expect (together, "the notes of a chord share one");
        auto same = c;
        same.steps.fill (3);
        std::swap (c, same);
        const auto constant = variants (0.0, 8.0, 0.25);
        std::swap (c, same);
        expect (std::all_of (constant.begin(), constant.end(), [] (int v) { return v == 3; }), "a sequence of one variant only is respected");

        // In the plugin: live, stored and exported are the same song, to the bit.
        const auto set = [&] (Patch& patch)
        {
            auto& l = patch.addLayer (kick());
            l.source.choices[sampleP::keytrack] = 0;
            l.source.params[sampleP::pitch].mod[sourceChaos1] = 0.03f;
            patch.addEffect (0, 0, ModuleType::distortion).params[distP::drive].mod[sourceChaos2] = 0.3f;
            patch.chaos = c;
        };
        std::vector<Note> beat;
        for (int i = 0; i < 24; ++i)
            beat.push_back ({ i * 6000, 60, 100 });
        Song a, b, e;
        auto live = make(), stored = make (true), exported = make();
        for (auto& [q, song] : { std::pair { live.get(), &a }, { stored.get(), &b }, { exported.get(), &e } })
        {
            q->setPlayHead (song);
            q->edit (set);
        }
        play (*stored, 480, { { 0, 60, 100 } });
        stored->engine.waitUntilIdle (20000);
        expect (stored->engine.stats().stored == Chaos::variants, "one hit is enough to have all eight rendered (" + juce::String (stored->engine.stats().stored) + ")");
        play (*stored, 48000, {});
        exported->setNonRealtime (true);
        const auto x = playSong (*live, a, 8.0, 160000, beat, 441), y = playSong (*stored, b, 8.0, 160000, beat, 512), z = playSong (*exported, e, 8.0, 160000, beat, 1000);
        const float rounding = 1.0e-6f;   // overlapping hits are added up in another order
        expect (difference (x, y) < rounding && difference (x, z) < rounding, "live = stored = exported");
        std::set<int> sounds;   // how different the eight are
        for (int i = 0; i < 24; ++i)
            sounds.insert ((int) (1.0e6f * std::abs (x.getSample (0, i * 6000 + 700))));
        expect (sounds.size() >= 6, "and the hits do differ");

        // Another bar for one place: no new renders.
        stored->editSequence ([&] (Chaos& q)
        {
            const int now = q.steps[11], before = q.steps[10], after = q.steps[12];
            for (int v = 0; v < Chaos::variants; ++v)
                if (v != now && v != before && v != after)
                    q.steps[11] = (juce::uint8) v;
        });
        const bool kept = stored->engine.stats().stored == Chaos::variants;
        const auto moved = playSong (*stored, b, 8.0, 160000, beat, 512);
        expect (kept && moved.getMagnitude (0, 1000) > 0.0f, "changing the sequence keeps every render");
        stored->undo();
        expect (stored->getPatch()->chaos == c && difference (playSong (*stored, b, 8.0, 160000, beat, 512), x) < rounding, "undo brings the sequence back, with the same sound");

        // Quarter notes: exactly the changed bar changes.
        std::vector<Note> slow;
        for (int i = 0; i < 8; ++i)
            slow.push_back ({ i * 24000, 60, 100 });
        const auto was = playSong (*stored, b, 8.0, 192000, slow, 512);
        stored->editSequence ([] (Chaos& q) { const int before = q.steps[10], now = q.steps[11], after = q.steps[12]; int v = 0; while (v == before || v == now || v == after) ++v; q.steps[11] = (juce::uint8) v; });
        const auto is = playSong (*stored, b, 8.0, 192000, slow, 512);
        std::vector<int> changed;
        for (int i = 0; i < 8; ++i)
        {
            float d = 0.0f;
            for (int k = i * 24000; k < i * 24000 + 9000; ++k)
                d = std::max (d, std::abs (was.getSample (0, k) - is.getSample (0, k)));
            if (d > 1.0e-6f)
                changed.push_back (i);
        }
        expect (changed == std::vector<int> { 3 }, "a changed bar changes the hit at that place and no other");

        // By hand, with the song stopped: one bar after the other.
        std::set<int> played;
        stored->viewVariant = 4;
        for (int i = 0; i < 12; ++i)
        {
            play (*stored, 4800, { { 0, 60, 100 } });
            played.insert (stored->engine.chaos.usedVariant.load());
        }
        expect (played.size() >= 5, "with the song stopped every key takes the next one");
        const int hitsBefore = stored->engine.chaos.hits.load();
        play (*stored, 48000, {});
        stored->audition();
        const auto four = play (*stored, 19200, {});
        const auto alone = stored->renderForExport (stored->getPatch(), stored->viewHit(), -1.0, std::atomic<bool> { false });
        float off = 0.0f;
        for (int i = 0; i < std::min (alone.getNumSamples(), 19200); ++i)
            off = std::max (off, std::abs (alone.getSample (0, i) - four.getSample (0, i)));
        expect (stored->engine.chaos.hits.load() == hitsBefore && off < 1.0e-6f && alone.getNumSamples() > 1000, "Play and the WAV use the variant on screen and leave the sequence alone");

        juce::MemoryBlock state;
        stored->getStateInformation (state);
        auto copy = make();
        copy->setStateInformation (state.getData(), (int) state.getSize());
        const auto want = stored->getPatch()->chaos, got = copy->getPatch()->chaos;
        bool values = true;
        for (size_t v = 0; v < Chaos::variants; ++v)
            for (size_t k = 0; k < Chaos::sources; ++k)
                values = values && want.values[v][k] == got.values[v][k];
        expect (values && want.steps == got.steps && want.pages == got.pages && want.rate == got.rate && copy->viewVariant.load() == 4, "a project keeps the variants and the sequence");
        for (auto& q : { live.get(), stored.get(), exported.get() })
            q->setPlayHead (nullptr);
    }

    // The user's hi-hat: sixteenths at 120 BPM from the sequencer, chaos on two knobs, one knob being turned.
    void fillHatPatch (Patch& patch)
    {
        auto random = std::make_shared<juce::Random> (9);
        auto& l = patch.addLayer (makeSample (9200, [random] (int, int i) { return (random->nextFloat() - 0.5f) * std::exp (-(float) i / 1200.0f); }, 44100.0));
        l.source.choices[sampleP::keytrack] = 1;
        auto& erode = patch.addEffect (0, 0, ModuleType::erode);
        erode.params[erodeP::amount].value = 30.0f;
        erode.params[erodeP::freq].value = 15000.0f;
        erode.params[erodeP::mix].value = 100.0f;
        erode.params[erodeP::amount].mod[sourceChaos1] = 0.1f;
        auto& reverb = patch.addEffect (0, 1, ModuleType::reverb);
        reverb.params[revP::size].value = 16.7f;
        reverb.params[revP::decay].value = 0.2f;
        reverb.params[revP::mix].value = 25.0f;
        auto& dist = patch.addEffect (0, 2, ModuleType::distortion);
        dist.params[distP::drive].value = 2.0f;
        dist.params[distP::drive].mod[sourceChaos2] = 0.1f;
        patch.addEffect (0, 3, ModuleType::compressor);
        patch.addEffect (0, 4, ModuleType::control);
        juce::Random fixed (12);
        patch.chaos = Chaos::random (fixed);
    }

    // Four seconds through eight blocks: what the picture has to keep up with.
    void fillLongPatch (Patch& patch)
    {
        auto random = std::make_shared<juce::Random> (9);
        auto& l = patch.addLayer (makeSample (4 * 44100, [random] (int, int i) { return 0.4f * (float) std::sin (i * 0.02 + 3.0 * std::sin (i * 0.0007)) * std::exp (-(float) i / 90000.0f) + 0.1f * (random->nextFloat() - 0.5f); }, 44100.0));
        l.source.choices[sampleP::keytrack] = 0;
        for (auto t : { ModuleType::erode, ModuleType::filter, ModuleType::distortion, ModuleType::eq, ModuleType::allpass, ModuleType::compressor, ModuleType::reverb, ModuleType::ringMod })
            patch.addEffect (0, (int) patch.layers[0].effects.size(), t);
        patch.layers[0].effects[4].params[apP::stages].value = 64.0f;
    }

    // While a knob is turned: shortcuts save the CPU, the sound and the picture stay what they were.
    // Many instances share one limit for their renders.
    void testMemory()
    {
        std::cout << "Memory" << std::endl;
        std::vector<std::unique_ptr<HitStackProcessor>> many;
        for (int i = 0; i < 4; ++i)
        {
            many.push_back (make (true));
            many.back()->engine.setTrimming (true);
            many.back()->edit (fillRichPatch);
        }
        auto& e = many[0]->engine;
        const std::vector<Note> note { { 0, 60, 100 } };
        play (*many[0], 4800, note);
        for (auto& p : many)
            p->engine.waitUntilIdle (20000);
        const auto one = e.memoryOfAll();
        e.setMemoryLimit (one * 5 / 2);   // room for two
        for (auto& p : many)
        {
            play (*p, 200000, note);
            for (auto& q : many)
                q->engine.waitUntilIdle (20000);
            juce::Thread::sleep (20);
        }
        int kept = 0;
        for (auto& p : many)
            kept += p->engine.stats().stored;
        expect (one > 0 && e.memoryOfAll() <= one * 5 / 2 && kept == 2 && many[3]->engine.stats().stored == 1 && many[0]->engine.stats().stored == 0,
                "all instances stay under one limit, what hasn't been played for longest goes first (" + juce::String (kept) + " of 4 kept)");
        const auto again = play (*many[0], 96000, note);
        auto live = make (false);
        live->edit (fillRichPatch);
        expect (difference (again, play (*live, 96000, note)) < 3.1e-5f, "a sound that had to go plays as before");

        const auto file = kick()->fileBytes;
        const auto a = SampleData::fromMemory (file, "kick", "x"), b = SampleData::fromMemory (file, "kick", "x"), c = SampleData::fromMemory (file, "other", "y");
        expect (a != nullptr && a == b && a != c, "the same file is only in memory once");
        many.clear();
        expect (live->engine.memoryOfAll() == 0, "closed instances leave nothing behind");
        live->engine.setMemoryLimit ((size_t) 512 * 1024 * 1024);
    }

    void testTurning()
    {
        std::cout << "Turning a knob" << std::endl;
        bool same = true, tracesSame = true;
        for (int block = 0; block < 5; ++block)
        {
            auto p = make (true);
            p->edit (fillHatPatch);
            for (int i = 0; i < 4; ++i)
            {
                p->edit ([=] (Patch& patch)
                {
                    auto& m = patch.layers[0].effects[(size_t) block];
                    m.params[m.type == ModuleType::control ? (size_t) ctrlP::pan : 0].value = -20.0f + (float) i;
                    if (i == 3)
                        patch.layers[0].effects[1].on = false;
                }, "drag");
                p->engine.requestPreview (p->getPatch(), 0, p->viewHit(), 100.0);
                p->engine.waitUntilIdle (10000);
                const auto shown = p->engine.getPreview();
                Traces traces;
                HitRenderer fresh (*p->getPatch(), sr, 0);
                fresh.collect (&traces);
                fresh.start (p->viewHit().input (*p->getPatch()));
                std::vector<float> l (shown->left.size()), r (l.size());
                fresh.render (l.data(), r.data(), (int) l.size());
                const auto close = [] (const std::vector<float>& x, const std::vector<float>& y)
                {
                    bool ok = x.size() == y.size() && x.size() > 4000;
                    for (size_t k = 0; ok && k < x.size(); ++k)
                        ok = std::abs (x[k] - y[k]) < 1.0e-6f;   // the front was cut off where nobody hears it
                    return ok;
                };
                same = same && shown->complete && close (l, shown->left) && close (r, shown->right);
                for (auto& [id, values] : traces.values)
                    for (size_t k = 0; k < std::min (values.size(), shown->traces.values.at (id).size()); ++k)
                        tracesSame = tracesSame && std::abs (values[k] - shown->traces.values.at (id)[k]) < 1.0e-3f;
            }
        }
        expect (same && tracesSame, "a picture that reuses the front of the chain is the same as a new one (-120 dB)");

        // Long sounds are drafted while the knob moves; at rest the picture is the real sound again.
        {
            auto p = make (true);
            p->edit (fillLongPatch);
            bool drafts = false;
            for (int i = 0; i < 40; ++i)
            {
                p->edit ([i] (Patch& patch) { patch.layers[0].effects[2].params[distP::drive].value = 3.0f + (float) i * 0.1f; }, "drag");
                p->engine.requestPreview (p->getPatch(), 0, p->viewHit(), 3000.0);
                juce::Thread::sleep (16);
                if (const auto now = p->engine.getPreview())
                    drafts = drafts || ! now->complete;
            }
            p->engine.waitUntilIdle (20000);
            const auto shown = p->engine.getPreview();
            HitRenderer fresh (*p->getPatch(), sr, 0), rough (*p->getPatch(), sr, 0, true);
            fresh.start (p->viewHit().input (*p->getPatch()));
            rough.start (p->viewHit().input (*p->getPatch()));
            std::vector<float> l (shown->left.size()), r (l.size()), l2 (l.size()), r2 (l.size());
            fresh.render (l.data(), r.data(), (int) l.size());
            rough.render (l2.data(), r2.data(), (int) l.size());
            float off = 0.0f, high = 0.0f, difference = 0.0f;
            int bins = 0;
            for (size_t i = 0; i + 256 < 144000; i += 256)   // what a column of the picture shows
            {
                float a = 0.0f, b = 0.0f;
                for (size_t k = i; k < i + 256; ++k)
                {
                    off = std::max (off, std::abs (l[k] - shown->left[k]));
                    a = std::max (a, std::abs (l[k]));
                    b = std::max (b, std::abs (l2[k]));
                }
                high = std::max (high, a);
                difference += std::abs (a - b);
                ++bins;
            }
            expect (drafts && shown->complete && off < 1.0e-6f, "a long sound is drafted while a knob moves and drawn exactly when it rests");
            expect (difference / (float) bins < 0.03f * high, "drafts look like it (columns " + juce::String (100.0f * difference / (float) bins / high, 1) + " % off on average)");
            bool peaks = shown->peaks.low.size() * Peaks::size >= shown->left.size();
            for (size_t i = 0; i < shown->left.size(); ++i)
                peaks = peaks && shown->left[i] >= shown->peaks.low[i / Peaks::size] && shown->right[i] <= shown->peaks.high[i / Peaks::size];
            expect (peaks, "the peaks it is drawn from cover every sample");
        }

        const auto run = [] (HitStackProcessor& p, bool slowly, int& liveBlocks)
        {
            Buffer out (2, 48000);
            for (int start = 0; start < 48000; start += 480)
            {
                if (start % 1440 == 0)
                    p.edit ([start] (Patch& patch) { patch.layers[0].effects[2].params[distP::drive].value = 2.0f + (float) start / 6000.0f; }, "drag");
                const auto part = play (p, 480, start % 6240 == 0 ? std::vector<Note> { { 0, 60, 100 } } : std::vector<Note> {});
                for (int ch = 0; ch < 2; ++ch)
                    out.copyFrom (ch, start, part, ch, 0, 480);
                liveBlocks += p.engine.stats().liveVoices;
                if (slowly)
                    juce::Thread::sleep (10);
            }
            return out;
        };
        int always = 0, briefly = 0;
        auto live = make (false), helped = make (true);
        live->edit (fillHatPatch);
        helped->edit (fillHatPatch);
        const auto a = run (*live, false, always), b = run (*helped, true, briefly);
        expect (difference (a, b) < 1.0e-6f && a.getMagnitude (0, 48000) > 0.05f, "hits are taken over by the background without a trace");
        expect (briefly < always / 2, "and are live only for a moment (" + juce::String (briefly) + " instead of " + juce::String (always) + " voice blocks)");
    }

    void testEffects()
    {
        std::cout << "Effects" << std::endl;
        const auto run = [] (SamplePtr s, const std::function<void (Patch&)>& set, int length = 48000)
        {
            auto p = make();
            p->edit ([&] (Patch& patch) { patch.addLayer (s); set (patch); });
            return play (*p, length, { { 0, 60, 127 } });
        };

        const auto dry = run (sine (1000.0), [] (Patch&) {});
        const auto filtered = run (sine (8000.0), [] (Patch& p) { p.addEffect (0, 0, ModuleType::filter).params[filtP::cutoff].value = 1000.0f; });
        const auto curve = dsp::SvfCoefs::magnitude (dsp::SvfCoefs::lowPass, 1000.0f, dsp::filterQ (10.0f), 0.0f, (float) sr, 8000.0f)
                         * dsp::SvfCoefs::magnitude (dsp::SvfCoefs::lowPass, 1000.0f, 0.7071f, 0.0f, (float) sr, 8000.0f);
        const float measured = rmsDb (filtered, 6000, 12000) - rmsDb (dry, 6000, 12000);
        expect (std::abs (measured - juce::Decibels::gainToDecibels (curve)) < 0.1f, "filter matches the drawn response (" + juce::String (measured, 1) + " dB)");

        const auto boosted = run (sine (1000.0), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::eq);
            m.params[eqP::midFreq].value = 1000.0f;
            m.params[eqP::midGain].value = 6.0f;
        });
        expect (std::abs (rmsDb (boosted, 6000, 12000) - rmsDb (dry, 6000, 12000) - 6.0f) < 0.05f, "EQ bell gives the gain on its knob");

        const auto squeezed = run (sine (1000.0), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::compressor);
            m.params[compP::threshold].value = -26.0f;
            m.params[compP::ratio].value = 4.0f;
            m.params[compP::attack].value = 0.05f;
            m.params[compP::release].value = 1000.0f;
        });
        const float reduction = rmsDb (squeezed, 12000, 6000) - rmsDb (dry, 12000, 6000);
        expect (std::abs (reduction + 15.0f) < 0.6f, "20 dB over at 4:1 comes down by 15 dB (" + juce::String (reduction, 1) + ")");

        const auto low = run (sine (100.0), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::distortion);
            m.params[distP::drive].value = 0.0f;
            m.choices[distP::mode] = dsp::hardShape;
        });
        expect (difference (low, run (sine (100.0), [] (Patch&) {}), 200) < 2.0e-3f, "distortion below its limit is transparent");

        const auto folded = run (sine (13000.0, 24000, sr, 0.9f), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::distortion);
            m.params[distP::drive].value = 12.0f;
        });
        // The third harmonic (39 kHz) would fold to 9 kHz without oversampling.
        std::complex<double> sum = 0.0;
        for (int i = 4800; i < 14400; ++i)
            sum += (double) folded.getSample (0, i) * std::polar (1.0, -juce::MathConstants<double>::twoPi * 9000.0 * i / sr);
        const double fold = juce::Decibels::gainToDecibels (std::abs (sum) * 2.0 / 9600.0, -200.0);
        expect (fold < -65.0, "distortion doesn't alias (" + juce::String (fold, 1) + " dB)");

        const auto click = makeSample (480, [] (int, int i) { return i < 48 ? 0.9f : 0.0f; });
        const auto room = run (click, [] (Patch& p)
        {
            auto& m = p.addEffect (-1, 0, ModuleType::reverb);
            m.params[revP::mix].value = 100.0f;
            m.params[revP::decay].value = 1.0f;
            m.params[revP::damp].value = 20000.0f;
            m.params[revP::lowCut].value = 20.0f;
        }, 72000);
        const float fall = rmsDb (room, 12000, 4800) - rmsDb (room, 12000 + 24000, 4800);
        expect (std::abs (fall - 30.0f) < 5.0f, "a 1 s reverb falls 30 dB in half a second (" + juce::String (fall, 1) + ")");

        const auto shaped = [&] (float attack, float sustain)
        {
            return run (kick(), [=] (Patch& p)
            {
                auto& m = p.addEffect (0, 0, ModuleType::transient);
                m.params[transP::attack].value = attack;
                m.params[transP::sustain].value = sustain;
            });
        };
        const auto flat = shaped (0.0f, 0.0f), punch = shaped (100.0f, 0.0f), tight = shaped (0.0f, -100.0f);
        expect (difference (flat, run (kick(), [] (Patch&) {})) < 1.0e-6f, "transient shaper at zero changes nothing");
        expect (punch.getMagnitude (0, 480) > 1.8f * flat.getMagnitude (0, 480) && rmsDb (tight, 9600, 4800) < rmsDb (flat, 9600, 4800) - 3.0f,
                "attack gets louder, sustain gets shorter");

        const auto order = [&] (bool swap)
        {
            return run (noise(), [=] (Patch& p)
            {
                p.addEffect (0, 0, ModuleType::filter);
                p.addEffect (0, swap ? 0 : 1, ModuleType::distortion).params[distP::drive].value = 30.0f;
            });
        };
        // Control, the layer level and fades.
        const auto turned = run (sine (1000.0), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::control);
            m.params[ctrlP::pan].value = 100.0f;
            m.choices[ctrlP::polarity] = 1;
            p.layers[0].volume = -6.0f;
        });
        expect (turned.getMagnitude (0, 0, 24000) == 0.0f && std::abs (rmsDb (turned, 6000, 12000, 1) - rmsDb (dry, 6000, 12000, 1) + 6.0f) < 0.01f
                    && turned.getSample (1, 6012) * dry.getSample (1, 6012) < 0.0f, "Control pans and inverts, the layer level turns down");
        const auto idle = run (noise(), [] (Patch& p) { p.addEffect (0, 0, ModuleType::control); });
        expect (difference (idle, run (noise(), [] (Patch&) {})) == 0.0f, "an untouched Control changes nothing");
        const auto flatLine = makeSample (24000, [] (int, int) { return 0.5f; });
        const auto faded = [&] (float shapeOfFade)
        {
            return run (flatLine, [shapeOfFade] (Patch& p)
            {
                auto& s = p.layers[0].source;
                s.params[sampleP::fadeIn].value = 100.0f;
                s.params[sampleP::fadeOut].value = 200.0f;
                s.params[sampleP::fadeInCurve].value = shapeOfFade;
            });
        };
        const auto straight = faded (0.0f), slow = faded (0.5f);
        expect (std::abs (straight.getSample (0, 2400) - 0.25f) < 1.0e-3f && std::abs (straight.getSample (0, 24000 - 4800) - 0.25f) < 1.0e-3f,
                "fades are half way in the middle");
        expect (slow.getSample (0, 2400) < 0.1f && std::abs (slow.getSample (0, 4800) - 0.5f) < 1.0e-3f, "and can be bent");

        expect (difference (order (false), order (true)) > 0.05f, "the order of blocks matters");
        const auto twice = run (sine (100.0), [] (Patch& p)
        {
            p.addEffect (0, 0, ModuleType::distortion);
            p.addEffect (0, 1, ModuleType::distortion);
        });
        const auto once = run (sine (100.0), [] (Patch& p) { p.addEffect (0, 0, ModuleType::distortion); });
        expect (difference (once, twice) > 0.05f, "the same effect can be used twice");

        const auto still = run (kick(), [] (Patch& p) { p.addEffect (0, 0, ModuleType::distortion).params[distP::bias].value = 80.0f; }, 60000);
        expect (std::abs (still.getSample (0, 40000)) < 1.0e-5f, "bias leaves no offset behind");
    }

    // Level of one frequency in dB (a full-scale sine is 0), over a Hann window.
    double toneDb (const Buffer& b, double hz, int from, int count, int ch = 0)
    {
        double re = 0.0, im = 0.0;
        for (int i = 0; i < count; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / count), a = juce::MathConstants<double>::twoPi * hz * i / sr;
            re += w * b.getSample (ch, from + i) * std::cos (a);
            im += w * b.getSample (ch, from + i) * std::sin (a);
        }
        return juce::Decibels::gainToDecibels (std::sqrt (re * re + im * im) * 4.0 / count, -200.0);
    }

    double energy (const Buffer& b)
    {
        double e = 0.0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.getNumSamples(); ++i)
                e += (double) b.getSample (ch, i) * b.getSample (ch, i);
        return e;
    }

    void testListening()
    {
        std::cout << "FM, AM" << std::endl;
        const auto run = [] (const std::function<void (Patch&)>& fill, std::vector<Note> notes = { { 0, 60, 127 } }, int length = 48000)
        {
            auto p = make();
            p->edit (fill);
            return play (*p, length, notes);
        };
        // 1 kHz, moved by a muted layer of 100 Hz (or whatever comes).
        const auto two = [] (ModuleType type, SamplePtr mover, std::function<void (Module&)> set)
        {
            return [=] (Patch& p)
            {
                p.addLayer (sine (1000.0));
                p.addLayer (mover).mute = true;
                auto& m = p.addEffect (0, 0, type);
                m.listensTo = p.layers[1].source.id;
                set (m);
            };
        };
        const auto fm = run (two (ModuleType::fm, sine (100.0), [] (Module& m) { m.params[fmP::depth].value = 0.4f; }));
        // 0.2 ms either way at 1 kHz: an index of 1.2566, so the Bessel functions J0..J3 say how loud each partial is.
        const double theory[] { 0.642512, 0.512191, 0.172665, 0.037419 };
        double worst = 0.0;
        for (int k = 0; k < 4; ++k)
            for (double side : { -1.0, 1.0 })
                worst = std::max (worst, std::abs (toneDb (fm, 1000.0 + side * k * 100.0, 4800, 9600) - juce::Decibels::gainToDecibels (0.5 * theory[k])));
        expect (worst < 0.1, "FM gives the partials it has to (off by " + juce::String (worst, 3) + " dB)");

        const auto am = run (two (ModuleType::am, sine (300.0), [] (Module& m) { m.params[amP::level].value = 0.0f; }));
        expect (std::abs (toneDb (am, 700.0, 4800, 9600) + 18.06) < 0.05 && std::abs (toneDb (am, 1300.0, 4800, 9600) + 18.06) < 0.05 && toneDb (am, 1000.0, 4800, 9600) < -90.0,
                "AM without carrier leaves only the sum and the difference");
        const auto carrier = run (two (ModuleType::am, sine (300.0), [] (Module& m) { m.params[amP::level].value = 0.0f; m.params[amP::carrier].value = 100.0f; }));
        expect (std::abs (toneDb (carrier, 1000.0, 4800, 9600) + 12.04) < 0.05 && std::abs (toneDb (carrier, 700.0, 4800, 9600) + 24.08) < 0.05, "Carrier brings the original back in");
        const auto self = run ([] (Patch& p)
        {
            p.addLayer (sine (1000.0));
            p.addEffect (0, 0, ModuleType::am).params[amP::level].value = 0.0f;
        });
        expect (std::abs (toneDb (self, 2000.0, 4800, 9600) + 18.06) < 0.05 && toneDb (self, 1000.0, 4800, 9600) < -90.0, "Self: a sound times itself is an octave up");

        // Everything in place: a gate that is open from 100 to 150 ms, whatever the delays and latencies in between.
        const auto gate = [&] (int uses)
        {
            return run ([=] (Patch& p)
            {
                p.addLayer (makeSample (24000, [] (int, int) { return 0.5f; })).source.params[sampleP::delay].value = 20.0f;
                auto& g = p.addLayer (makeSample (4800, [] (int, int i) { return i < 2400 ? 1.0f : 0.0f; }));
                g.mute = true;
                g.source.params[sampleP::delay].value = 100.0f;
                p.addEffect (1, 0, ModuleType::compressor).choices[compP::lookahead] = 2;
                p.layers[1].effects[0].params[compP::ratio].value = 1.0f;
                p.addEffect (0, 0, ModuleType::distortion).params[distP::mix].value = 0.0f;
                auto& m = p.addEffect (0, 1, ModuleType::am);
                m.listensTo = p.layers[1].source.id;
                m.params[amP::level].value = 0.0f;
                m.choices[modP::uses] = uses;
            });
        };
        const auto open = gate (0), shut = gate (2);
        const auto at = [] (const Buffer& b, int i) { return std::abs (b.getSample (0, i)); };
        expect (at (open, 4780) < 0.01f && at (open, 4820) > 0.49f && at (open, 7180) > 0.49f && at (open, 7220) < 0.01f && at (shut, 4780) > 0.49f && at (shut, 4820) < 0.01f && at (shut, 5000) < 0.01f,
                "the other layer is heard at its own time, start delay included; Inverse turns it round");

        const auto far = run (two (ModuleType::fm, nullptr, [] (Module& m) { m.listensTo = 4711; m.params[fmP::depth].value = 5.0f; }));
        const auto plain = run ([] (Patch& p) { p.addLayer (sine (1000.0)); });
        expect (difference (far, plain) < 1.0e-6f, "a layer that is gone changes nothing");
        const auto still = run (two (ModuleType::fm, makeSample (24000, [] (int, int) { return 0.0f; }), [] (Module& m) { m.params[fmP::depth].value = 5.0f; }));
        expect (difference (still, plain, 200) < 1.0e-2f && std::abs (toneDb (still, 1000.0, 4800, 9600) + 6.02) < 0.001, "nor does a silent one");

        // Live = stored, with a key that is let go and velocity on the muted layer only.
        const auto keyed = [] (Patch& p)
        {
            p.addLayer (sine (200.0, 48000));
            auto& mover = p.addLayer (sine (330.0, 48000));
            mover.mute = true;
            mover.source.choices[sampleP::amp] = 1;
            mover.source.params[sampleP::pitch].mod[sourceVelocity] = 0.2f;
            auto& m = p.addEffect (0, 0, ModuleType::fm);
            m.listensTo = p.layers[1].source.id;
            m.params[fmP::depth].value = 2.0f;
        };
        const std::vector<Note> notes { { 0, 60, 100 }, { 9600, 60, 0, false }, { 60000, 60, 40 }, { 80000, 60, 0, false } };
        const auto live = run (keyed, notes, 120000);
        auto p = make (true);
        p->edit (keyed);
        play (*p, 120000, notes);
        p->engine.waitUntilIdle (20000);
        const int kept = p->engine.stats().stored;
        expect (difference (live, play (*p, 120000, notes)) == 0.0f && kept >= 2, "what only a muted layer listens to makes different hits (" + juce::String (kept) + "), live = stored");

        // The picture of a layer changes with the one it listens to.
        const auto picture = [] (HitStackProcessor& h)
        {
            h.engine.requestPreview (h.getPatch(), 0, h.viewHit());
            h.engine.waitUntilIdle (20000);
            const auto v = h.engine.getPreview();
            Buffer b (2, 9600);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 9600; ++i)
                    b.setSample (ch, i, (ch == 0 ? v->left : v->right)[(size_t) i]);
            return b;
        };
        const auto before = picture (*p);
        p->edit ([] (Patch& q) { q.addEffect (0, 1, ModuleType::control); });
        picture (*p);
        p->edit ([] (Patch& q) { q.layers[0].effects[1].params[ctrlP::pan].value = 10.0f; });
        picture (*p);
        p->edit ([] (Patch& q) { q.layers[0].effects[1].params[ctrlP::pan].value = 0.0f; q.layers[1].source.params[sampleP::pitch].value = 12.0f; });
        const auto after = picture (*p);
        auto fresh = make (true);
        fresh->edit ([&] (Patch& q) { q = *p->getPatch(); });
        expect (difference (before, after) > 0.05f && difference (after, picture (*fresh)) < 1.0e-6f, "a layer's picture follows the layer it listens to");

        const auto back = Patch::fromTree (p->getPatch()->toTree());
        expect (back.layers[0].effects[0] == p->getPatch()->layers[0].effects[0] && back.layers[0].effects[0].listensTo == back.layers[1].source.id, "projects keep the source");

        // Everyone listens to everyone: it has to end somewhere.
        Patch crowd;
        for (int i = 0; i < maxLayers; ++i)
            crowd.addLayer (kick());
        for (int i = 0; i < maxLayers; ++i)
            for (int k = 0; k < maxLayers; ++k)
                crowd.addEffect (i, 0, k % 2 == 0 ? ModuleType::fm : ModuleType::am).listensTo = crowd.layers[(size_t) k].source.id;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        const auto all = run ([&] (Patch& q) { q = crowd; }, { { 0, 60, 100 } }, 4800);
        expect (sane (all, 100.0f), "eight layers that all listen to each other still play (" + juce::String (juce::Time::getMillisecondCounterHiRes() - t0, 0) + " ms)");
    }

    void testWaves()
    {
        std::cout << "Waves" << std::endl;
        const auto run = [] (const std::function<void (Patch&)>& fill, std::vector<Note> notes = { { 0, 60, 127 } }, int length = 48000)
        {
            auto p = make();
            p->edit (fill);
            return play (*p, length, notes);
        };
        // One wave alone, at full level.
        const auto alone = [] (Wave w, std::function<void (Layer&)> set = {})
        {
            return [=] (Patch& p)
            {
                p.setRoot (69);
                auto& l = p.addWave (w);
                l.volume = 0.0f;
                if (set)
                    set (l);
            };
        };
        const auto pitch = [] (float st) { return [st] (Layer& l) { l.source.params[sampleP::pitch].value = st; }; };

        const auto a = run (alone (Wave::sine), { { 0, 69, 127 } });
        expect (std::abs (toneDb (a, 440.0, 4800, 9600)) < 0.001 && a.getSample (0, 0) == 0.0f && a.getSample (0, 5) > 0.2f, "a sine: 440 Hz on the A it is made for, at full level, from 0 upwards");
        const auto up = run (alone (Wave::sine), { { 0, 81, 127 } });
        expect (std::abs (toneDb (up, 880.0, 4800, 9600)) < 0.001, "it follows the keys");

        // The harmonics that each shape has to have, and nothing in between them.
        struct Case { Wave wave; double levels[4]; };
        double worst = 0.0, between = -200.0;
        for (auto& c : { Case { Wave::saw, { 2.0, 1.0, 2.0 / 3.0, 0.5 } }, Case { Wave::square, { 4.0, 0.0, 4.0 / 3.0, 0.0 } }, Case { Wave::triangle, { 8.0 / 3.14159265, 0.0, 8.0 / 3.14159265 / 9.0, 0.0 } } })
        {
            const auto b = run (alone (c.wave));
            for (int h = 1; h <= 4; ++h)
            {
                const double got = toneDb (b, 440.0 * std::exp2 (-9.0 / 12.0) * h, 4800, 19200), want = c.levels[h - 1] / 3.14159265;
                if (want > 0.0)
                    worst = std::max (worst, std::abs (got - juce::Decibels::gainToDecibels (want)));
                else
                    between = std::max (between, got);
            }
            // Three and a half octaves up, where a resampled or naive one would alias.
            const double hz = 440.0 * std::exp2 (42.0 / 12.0);
            const auto high = run (alone (c.wave, pitch (42.0f)), { { 0, 69, 127 } });
            for (double f = 150.0; f < 20000.0; f += 150.0)
                if (const double off = std::fmod (f, hz); off > 100.0 && hz - off > 100.0)
                    between = std::max (between, toneDb (high, f, 4800, 19200));
        }
        expect (worst < 0.05 && between < -85.0, "saw, square and triangle have their harmonics (off by " + juce::String (worst, 3) + " dB) and nothing else (" + juce::String (between, 0) + " dB)");

        const auto low = run (alone (Wave::saw, pitch (-36.0f)), { { 0, 69, 127 } });
        expect (toneDb (low, 55.0 * 300, 4800, 38400) > juce::Decibels::gainToDecibels (2.0 / 3.14159265 / 300.0) - 0.2, "transposed down it keeps its highs");

        // A pitch envelope bends it without making it longer.
        const auto lengthOf = [] (const Buffer& b)
        {
            int n = b.getNumSamples();
            while (n > 0 && b.getMagnitude (0, n - 1, 1) == 0.0f)
                --n;
            return n;
        };
        const auto swept = run (alone (Wave::saw, [] (Layer& l)
        {
            l.source.params[sampleP::pitch].env = { { { 0.0f, 1.0f }, { 80.0f, 0.0f } }, 0.5f, true };
            l.source.params[sampleP::length].value = 50.0f;
        }), { { 0, 69, 127 } });
        expect (std::abs (lengthOf (swept) - 24000) < 40 && std::abs (toneDb (swept, 440.0, 12000, 9600) - toneDb (run (alone (Wave::saw), { { 0, 69, 127 } }), 440.0, 12000, 9600)) < 0.01,
                "a pitch envelope doesn't change its length, Length does (" + juce::String (lengthOf (swept)) + " samples)");

        // As long as the longest layer.
        const auto longest = run ([] (Patch& p)
        {
            p.addLayer (sine (200.0, 9600)).mute = true;
            auto& slow = p.addLayer (sine (200.0, 9600));
            slow.mute = true;
            slow.source.params[sampleP::pitch].value = -12.0f;
            slow.source.params[sampleP::start].value = 25.0f;
            slow.source.params[sampleP::delay].value = 50.0f;
            p.addWave (Wave::sine).source.params[sampleP::fadeOut].value = 0.0f;
        });
        expect (std::abs (lengthOf (longest) - 16800) < 60, "it is as long as the longest layer, as that one is trimmed, pitched and delayed (" + juce::String (lengthOf (longest)) + " samples)");

        // Noise: how steep, stereo, the same every time, no seam.
        const auto slope = [&] (Wave w)
        {
            const auto b = run (alone (w), { { 0, 60, 127 } });
            const auto band = [&] (double from) { double e = 0.0; int n = 0; for (double f = from; f < from * 2.0; f += from / 40.0, ++n) e += std::pow (10.0, toneDb (b, f, 2400, 24000) / 10.0); return 10.0 * std::log10 (e / n); };
            return (band (6400.0) - band (200.0)) / 5.0;
        };
        const double white = slope (Wave::white), pink = slope (Wave::pink), brown = slope (Wave::brown);
        expect (std::abs (white) < 0.7 && std::abs (pink + 3.01) < 0.7 && std::abs (brown + 6.02) < 0.7, "white, pink and brown noise fall by " + juce::String (-white, 1) + ", " + juce::String (-pink, 1) + " and " + juce::String (-brown, 1) + " dB per octave");
        const auto& n = Noise::get (Wave::brown);
        float step = 0.0f;
        for (size_t i = 1; i < n.left.size(); ++i)
            step = std::max (step, std::abs (n.left[i] - n.left[i - 1]));
        expect (std::abs (n.left.front() - n.left.back()) <= step && n.left != n.right, "noise has no seam where it repeats, and two sides");

        // Phase, reverse, chaos on the phase: live = stored.
        const auto turned = run (alone (Wave::sine, [] (Layer& l) { l.source.params[sampleP::phase].value = 90.0f; }), { { 0, 69, 127 } });
        expect (std::abs (turned.getSample (0, 0) - 1.0f) < 1.0e-5f, "Phase 90 starts a sine at its top");
        const auto busy = [] (Patch& p)
        {
            for (auto w : { Wave::saw, Wave::pink, Wave::sine })
            {
                auto& l = p.addWave (w);
                l.source.params[sampleP::phase].mod[sourceChaos1] = 0.5f;
                l.source.params[sampleP::pitch].env = { { { 0.0f, 1.0f }, { 60.0f, -0.4f } }, 0.3f, true };
                l.source.params[sampleP::length].value = 30.0f;
                l.source.choices[sampleP::reverse] = w == Wave::saw ? 1 : 0;
            }
            auto& m = p.addEffect (0, 0, ModuleType::fm);
            m.listensTo = p.layers[2].source.id;
        };
        const std::vector<Note> notes { { 0, 60, 100 }, { 30000, 64, 100 }, { 60000, 60, 90 } };
        const auto live = run (busy, notes, 96000);
        auto p = make (true);
        p->edit (busy);
        p->edit ([&] (Patch& q) { q.chaos = Chaos {}; });
        auto q = make();
        q->edit ([&] (Patch& r) { r = *p->getPatch(); });
        const auto direct = play (*q, 96000, notes);
        play (*p, 96000, notes);
        p->engine.waitUntilIdle (20000);
        expect (sane (live, 4.0f) && difference (direct, play (*p, 96000, notes)) < 1.0e-6f && p->engine.stats().stored > 0, "waves sound the same live and stored");

        // Saved as what they are, not as audio; the root moves them along.
        const auto tree = p->getPatch()->toTree();
        juce::MemoryOutputStream bytes;
        tree.writeToStream (bytes);
        const auto back = Patch::fromTree (tree);
        expect (bytes.getDataSize() < 40000 && back.layers[0].sample->wave == Wave::saw && back.layers[0].sample->length() == p->getPatch()->layers[0].sample->length()
                && back.layers[1].source.choices[sampleP::keytrack] == 0, "a project keeps the recipe (" + juce::String ((int) bytes.getDataSize() / 1024) + " kB)");
        Patch moved = back;
        moved.setRoot (48);
        expect (std::abs (moved.layers[0].sample->frequency - 130.8128) < 0.001 && moved.layers[1].sample == back.layers[1].sample, "a new root note keeps waves in tune");

        const auto& d = defOf (ModuleType::sample).params[sampleP::pitch];
        expect (std::abs (d.parse ("x3") - 19.0196f) < 0.001f && std::abs (d.parse ("3:2") - 7.01955f) < 0.001f && std::abs (d.parse ("0.5x") + 12.0f) < 0.001f && d.parse ("-7 st") == -7.0f, "pitch can be typed as a ratio");
    }

    void testLooping()
    {
        std::cout << "Looping" << std::endl;
        using P = Patch&;
        const auto on = [] (Note n) { return std::vector<Note> { n }; };
        const std::vector<Note> held { { 0, 60, 127 } };
        const auto loop = [] (Patch& patch, SamplePtr s, LoopMode mode, float startPercent, float ms, float fade = 0.0f, float rounds = 0.0f) -> Layer&
        {
            auto& l = patch.addLayer (s);
            l.source.choices[sampleP::loop] = mode;
            l.source.params[sampleP::loopStart].value = startPercent;
            l.source.params[sampleP::loopLength].value = ms;
            l.source.params[sampleP::loopFade].value = fade;
            l.source.params[sampleP::loopRepeats].value = rounds;
            return l;
        };
        const auto run = [] (std::function<void (Patch&)> set, int length, const std::vector<Note>& notes)
        {
            auto p = make();
            p->edit (set);
            return play (*p, length, notes);
        };
        const auto roughest = [] (const Buffer& b, int from, int count)
        {
            float most = 0.0f;
            for (int i = from + 2; i < from + count; ++i)
                most = std::max (most, std::abs (b.getSample (0, i) - 2.0f * b.getSample (0, i - 1) + b.getSample (0, i - 2)));
            return most;
        };

        // Ten cycles go round without a seam, and the way out is the rest of the sample.
        {
            const auto s = sine (100.0, 24000);
            const auto out = run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 100.0f); }, 192000, { { 0, 60, 127 }, { 100000, 60, 0, false } });
            const float step = roughest (sine (100.0, 24000)->audio, 0, 24000);
            expect (std::abs (frequency (out, 40000, 48000) - 100.0) < 0.01 && roughest (out, 0, 99000) < step * 1.1f, "a loop of whole cycles goes on as one tone (roughest "
                    + juce::String (roughest (out, 0, 99000), 5) + ", the sine itself " + juce::String (step, 5) + ")");
            int last = 0;
            for (int i = 0; i < out.getNumSamples(); ++i)
                if (std::abs (out.getSample (0, i)) > 1.0e-4f)
                    last = i;
            // Let go 100000 in: 6000 + 19 x 4800 + 2800, so 24000 - 8800 are left.
            expect (std::abs (last - (100000 + 15200)) < 40, "letting go plays the rest of the sample to its end (ends at " + juce::String (last) + ")");
        }
        // Under 30 ms it is a tone, in tune to the fraction of a sample.
        {
            float low = 0.0f;   // little above 3 kHz, so that reading between samples is easy
            const auto n = makeSample (24000, [&, random = std::make_shared<juce::Random> (3)] (int, int) { return low += 0.2f * (random->nextFloat() * 2.0f - 1.0f - low); });
            for (float ms : { 5.0f, 2.2727f })
                for (int note : { 60, 67 })
                {
                    const auto out = run ([&] (P patch) { loop (patch, n, loopSustain, 30.0f, ms, 1.0f); }, 96000, on ({ 0, note, 127 }));
                    const double period = ms * 48.0 / std::exp2 ((note - 60) / 12.0);
                    double ab = 0.0, aa = 0.0, bb = 0.0;
                    for (int i = 30000; i < 60000; ++i)
                    {
                        const double at = i + period * 60.0;
                        const auto k = (int) at;
                        const double f = at - k, b = out.getSample (0, k) * (1.0 - f) + out.getSample (0, k + 1) * f, a = out.getSample (0, i);
                        ab += a * b; aa += a * a; bb += b * b;
                    }
                    expect (ab / std::sqrt (aa * bb) > 0.98, juce::String (ms, 2) + " ms of noise on note " + juce::String (note) + " repeat every " + juce::String (period, 2) + " samples ("
                            + juce::String (ab / std::sqrt (aa * bb), 3) + ")");
                }
        }
        // The crossfade: no click where the sides don't meet, and noise keeps its level through it.
        {
            const auto s = sine (103.7, 48000);
            const auto hard = run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 100.0f, 0.0f); }, 96000, held);
            const auto soft = run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 100.0f, 10.0f); }, 96000, held);
            expect (roughest (soft, 20000, 60000) < 0.02f * roughest (hard, 20000, 60000), "the crossfade takes the click out (" + juce::String (roughest (hard, 20000, 60000), 4) + " to "
                    + juce::String (roughest (soft, 20000, 60000), 5) + ")");
            const auto n = noise (48000);
            const auto wide = run ([&] (P patch) { loop (patch, n, loopSustain, 25.0f, 100.0f, 50.0f); }, 144000, held);
            float least = 100.0f, most = -100.0f;
            for (int k = 0; k < 40; ++k)
            {
                double sum = 0.0;
                for (int round = 0; round < 20; ++round)   // the same place of twenty rounds
                    sum += std::pow (10.0, rmsDb (wide, 24000 + round * 4800 + k * 120, 480) / 10.0);
                const float level = (float) (10.0 * std::log10 (sum / 20.0));
                least = std::min (least, level);
                most = std::max (most, level);
            }
            const auto plainLevel = run ([&] (P patch) { patch.addLayer (n); }, 48000, held);
            float a = 100.0f, b = -100.0f;
            for (int k = 0; k < 40; ++k)
            {
                a = std::min (a, rmsDb (plainLevel, 12000 + k * 120, 480));
                b = std::max (b, rmsDb (plainLevel, 12000 + k * 120, 480));
            }
            expect (most - least < b - a + 1.5f, "noise keeps its level through it (" + juce::String (most - least, 2) + " dB up and down, the noise itself " + juce::String (b - a, 2) + ")");
        }
        // Rounds: 6000 + 4 x 4800 and the rest, with or without the key.
        {
            const auto s = makeSample (24000, [] (int, int i) { return i == 6000 ? 1.0f : i == 23999 ? 0.5f : 0.0f; });
            const auto clicks = [] (const Buffer& b)
            {
                std::vector<int> at;
                for (int i = 0; i < b.getNumSamples(); ++i)
                    if (std::abs (b.getSample (0, i)) > 0.2f)
                        at.push_back (i);
                return at;
            };
            const auto four = clicks (run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 100.0f, 0.0f, 4.0f); }, 96000, { { 0, 60, 127 }, { 2000, 60, 0, false } }));
            expect (four == std::vector<int> ({ 6000, 10800, 15600, 20400, 20400 + 17999 }), "four rounds, then the rest, whatever the key does");

            // In time with the song, to the sample, however long the loop goes on.
            for (double bpm : { 120.0, 133.0, 174.3 })
            {
                Patch patch;
                auto& l = loop (patch, s, loopSustain, 25.0f, 20000.0f);
                l.source.choices[sampleP::loopSync] = 4;   // 1/16
                HitRenderer r (patch, sr);
                HitInput hit;
                hit.bpm = bpm;
                r.start (hit);
                Buffer b (2, 192000);
                r.render (b.getWritePointer (0), b.getWritePointer (1), b.getNumSamples());
                const auto at = clicks (b);
                double worst = 0.0;
                for (size_t i = 0; i < at.size(); ++i)
                    worst = std::max (worst, std::abs (at[i] - (6000.0 + (double) i * 60.0 / bpm / 4.0 * sr)));
                expect (at.size() >= 30 && worst <= 1.0, "1/16 at " + juce::String (bpm) + " bpm: " + juce::String (at.size()) + " rounds, at most " + juce::String (worst, 2) + " samples off");
            }
            // Longer than what is left of the sample: silence until the beat.
            const auto quarter = clicks (run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 20000.0f).source.choices[sampleP::loopSync] = 8; }, 120000, held));
            expect (quarter == std::vector<int> ({ 6000, 23999, 54000, 71999, 102000, 119999 }), "half a bar is longer than the sample: it waits for the beat");
        }
        // The two modes: the envelope runs once, or starts over with every round.
        {
            const auto dc = makeSample (48000, [] (int, int) { return 0.5f; });
            const auto envelope = [&] (LoopMode mode)
            {
                return run ([&] (P patch) { loop (patch, dc, mode, 25.0f, 100.0f).source.params[sampleP::gain].env = { { { 250.0f, 0.0f, 0.0f }, { 350.0f, -0.3f, 0.0f } }, 1.0f, true }; }, 96000, held);
            };
            const auto once = envelope (loopSustain), every = envelope (loopFull);
            const float low = once.getSample (0, 40000);
            expect (low < 0.2f && once.getMagnitude (0, 20000, 60000) <= low + 1.0e-4f, "Sustain: the envelope runs once");
            bool same = true;
            for (int i = 200; i < 4700; i += 100)
                for (int round = 1; round < 12; ++round)
                    same = same && std::abs (every.getSample (0, 12000 + i) - every.getSample (0, 12000 + round * 4800 + i)) < 1.0e-5f;
            float step = 0.0f;
            for (int i = 12000; i < 90000; ++i)
                step = std::max (step, std::abs (every.getSample (0, i) - every.getSample (0, i - 1)));
            expect (same && every.getSample (0, 12200) > 0.44f && every.getSample (0, 16700) < 0.2f, "Loop: it starts over with every round, the same each time (" + juce::String (every.getSample (0, 12200), 3) + " to " + juce::String (every.getSample (0, 16700), 3) + ")");
            expect (step < 0.02f, "and its way back doesn't click (" + juce::String (step, 4) + ")");

            // Behind a block with latency it turns at the same moment.
            const auto behind = run ([&] (P patch)
            {
                auto& l = loop (patch, dc, loopFull, 25.0f, 100.0f);
                l.effects.push_back (Module::create (ModuleType::compressor, 50));
                l.effects[0].choices[compP::lookahead] = 3;
                l.effects[0].params[compP::mix].value = 0.0f;
                l.effects.push_back (Module::create (ModuleType::control, 51));
                l.effects[1].params[ctrlP::volume].env = { { { 250.0f, 0.0f, 0.0f }, { 350.0f, -0.3f, 0.0f } }, 1.0f, true };
            }, 96000, held);
            int up = 0, upThere = 0;
            for (int i = 16700; i < 17100; ++i)
            {
                if (up == 0 && every.getSample (0, i) > 0.4f) up = i;
                if (upThere == 0 && behind.getSample (0, i) > 0.4f) upThere = i;
            }
            expect (up > 0 && std::abs (up - upThere) <= 48, "an effect behind a lookahead turns back at the same moment (" + juce::String (up) + ", " + juce::String (upThere) + ")");

            // ADSR: it goes round to the end of the release, and the ADSR never starts over.
            const auto keyed = run ([&] (P patch)
            {
                auto& l = loop (patch, dc, loopFull, 25.0f, 100.0f, 5.0f);
                l.source.choices[sampleP::amp] = 1;
                l.source.params[sampleP::attack].value = 100.0f;
                l.source.params[sampleP::sustain].value = 100.0f;
                l.source.params[sampleP::release].value = 500.0f;
            }, 192000, { { 0, 60, 127 }, { 120000, 60, 0, false } });
            expect (std::abs (keyed.getSample (0, 100000) - 0.5f) < 0.005f && keyed.getSample (0, 120000 + 12000) > 0.05f && keyed.getMagnitude (0, 120000 + 24100, 40000) == 0.0f,
                    "with ADSR it goes round until the release is over");

            // An envelope on the length: ever faster in Sustain.
            const auto s = makeSample (48000, [] (int, int i) { return i == 12010 ? 1.0f : 0.0f; });
            const auto rush = run ([&] (P patch) { loop (patch, s, loopSustain, 25.0f, 200.0f).source.params[sampleP::loopLength].env = { { { 250.0f, 0.0f, 0.0f }, { 2000.0f, -0.3f, 0.0f } }, 1.0f, true }; }, 96000, held);
            std::vector<int> at;
            for (int i = 0; i < 96000; ++i)
                if (rush.getSample (0, i) > 0.2f && (at.empty() || i - at.back() > 20))
                    at.push_back (i);
            bool faster = at.size() > 12;
            for (size_t i = 2; i < at.size(); ++i)
                faster = faster && at[i] - at[i - 1] <= at[i - 1] - at[i - 2] + 1;
            expect (faster, "an envelope on the length makes it faster and faster (" + juce::String (at.size()) + " rounds)");
        }
        // Everything a layer can be: backwards, stretched, a wave.
        {
            const auto s = sine (100.0, 48000);
            const auto back = run ([&] (P patch) { loop (patch, s, loopSustain, 75.0f, 100.0f).source.choices[sampleP::reverse] = 1; }, 96000, held);
            expect (std::abs (frequency (back, 20000, 48000) - 100.0) < 0.02 && roughest (back, 100, 90000) < 1.0e-3f, "backwards");
            for (int mode = 1; mode < 5; ++mode)
            {
                const auto stretched = [&] (LoopMode m) { return run ([&] (P patch)
                {
                    auto& l = loop (patch, s, m, 25.0f, 200.0f, 30.0f);
                    l.source.choices[sampleP::stretch] = mode;
                    l.source.params[sampleP::length].value = 150.0f;
                    l.source.params[sampleP::pitch].value = 5.0f;
                }, 144000, held); };
                const auto out = stretched (loopSustain), plain = stretched (loopOff);
                const double wanted = frequency (plain, 10000, 50000);   // Grains are off by themselves on a pure tone
                float least = 0.0f;
                for (int i = 24000; i < 130000; i += 2400)
                    least = std::min (least, rmsDb (out, i, 2400) + 9.0f);
                expect (std::abs (frequency (out, 40000, 90000) / wanted - 1.0) < (mode < 3 ? 0.005 : 0.1) && sane (out, 0.8f) && out.getMagnitude (0, 140000, 4000) > 0.2f && least > -9.0f,
                        "stretched (" + juce::String (mode) + "): " + juce::String (frequency (out, 40000, 90000), 2) + " Hz for " + juce::String (wanted, 2) + ", never under " + juce::String (least, 1) + " dB");
            }
            const auto tone = run ([&] (P patch)
            {
                patch.addWave (Wave::sine);
                auto& l = patch.layers[0];
                l.source.choices[sampleP::loop] = loopSustain;
                l.source.params[sampleP::loopLength].value = 137.0f;
            }, 192000, held);
            expect (roughest (tone, 1000, 180000) < 0.004f && tone.getMagnitude (0, 150000, 30000) > 0.2f, "a wave goes on through every turn (" + juce::String (roughest (tone, 1000, 180000), 5) + ")");
        }
        // Stored = live, held, let go, and held for longer than what is stored.
        {
            const auto rich = [&] (Patch& patch)
            {
                fillRichPatch (patch);
                int i = 0;
                for (auto& l : patch.layers)
                {
                    l.source.choices[sampleP::loop] = 1 + i % 2;
                    l.source.params[sampleP::loopStart].value = 20.0f;
                    l.source.params[sampleP::loopLength].value = 40.0f + 13.0f * (float) i++;
                    l.source.params[sampleP::loopLength].env.points = { { 0.0f, 0.0f }, { 300.0f, -0.1f } };
                }
                patch.layers[1].source.choices[sampleP::loopSync] = 4;
                patch.layers[1].source.choices[sampleP::amp] = 1;
                patch.layers[2].source.choices[sampleP::stretch] = 1;
                patch.layers[2].source.params[sampleP::length].value = 130.0f;
            };
            for (const int up : { 30000, 150000 })
            {
                const std::vector<Note> notes { { 100, 60, 100 }, { up, 60, 0, false } };
                auto live = make(), stored = make (true);
                live->edit (rich);
                stored->edit (rich);
                for (int k = 0; k < 2; ++k)
                {
                    play (*stored, up + 60000, notes);
                    play (*stored, 192000, {});
                    stored->engine.waitUntilIdle (20000);
                }
                const auto x = play (*live, up + 60000, notes);
                // In real time, so the render threads get to take over where the stored beginning ends.
                Buffer y (2, up + 60000);
                for (int start = 0; start < y.getNumSamples(); start += 512)
                {
                    const int n = std::min (512, y.getNumSamples() - start);
                    std::vector<Note> now;
                    for (auto e : notes)
                        if (e.time >= start && e.time < start + n)
                            now.push_back ({ e.time - start, e.note, e.velocity, e.on });
                    const auto part = play (*stored, n, now);
                    for (int ch = 0; ch < 2; ++ch)
                        y.copyFrom (ch, start, part, ch, 0, n);
                    if (start % 4096 == 0)
                        stored->engine.waitUntilIdle (20000);
                }
                expect (stored->engine.stats().stored >= 1 && difference (x, y) == 0.0f && x.getMagnitude (0, up - 2000, 2000) > 0.001f,
                        "stored = live, let go after " + juce::String (up / 48000.0, 2) + " s (" + juce::String (difference (x, y)) + ")");
            }
        }
        // The picture shows what is heard, and so does a render of a whole hit.
        {
            Patch patch;
            loop (patch, kick(), loopFull, 10.0f, 80.0f, 5.0f);
            patch.addEffect (0, 0, ModuleType::reverb).params[revP::mix].value = 30.0f;
            HitInput hit;
            hit.gate = HitRenderer::gateFor (72000, 0);
            HitRenderer a (patch, sr), b (patch, sr);
            a.start (hit);
            b.start (hit);
            Buffer x (2, 144000), y (2, 144000);
            a.render (x.getWritePointer (0), x.getWritePointer (1), 144000);
            for (int i = 0; i < 144000; i += 77)
                b.render (y.getWritePointer (0) + i, y.getWritePointer (1) + i, std::min (77, 144000 - i));
            expect (difference (x, y) == 0.0f, "the same in any block size");
        }
    }

    void benchLooping()
    {
        const auto s = noise (48000);
        for (int stretch = 0; stretch < 5; ++stretch)
            for (float ms : { 1.0f, 5.0f, 30.0f, 250.0f })
                for (int mode : { 1, 2 })
                {
                    Patch patch;
                    auto& l = patch.addLayer (s);
                    l.source.choices[sampleP::loop] = mode;
                    l.source.choices[sampleP::stretch] = stretch;
                    l.source.params[sampleP::length].value = stretch > 0 ? 130.0f : 100.0f;
                    l.source.params[sampleP::pitch].value = 3.0f;
                    l.source.params[sampleP::pitch].env.points = { { 0.0f, 0.0f }, { 500.0f, 0.1f } };
                    l.source.params[sampleP::loopLength].value = ms;
                    HitRenderer r (patch, sr);
                    r.start ({});
                    Buffer b (2, 480000);
                    const auto t0 = juce::Time::getMillisecondCounterHiRes();
                    r.render (b.getWritePointer (0), b.getWritePointer (1), 480000);
                    std::cout << "  stretch " << stretch << ", " << ms << " ms, mode " << mode << ": " << juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 100.0, 2) << " % of a core" << std::endl;
                }
    }

    void testCreative()
    {
        std::cout << "Ring Mod, Allpass, Erode" << std::endl;
        const auto run = [] (SamplePtr s, const std::function<void (Patch&)>& set, int length = 48000, int note = 60)
        {
            auto p = make();
            p->edit ([&] (Patch& patch) { patch.addLayer (s).source.choices[sampleP::keytrack] = 0; set (patch); });
            return play (*p, length, { { 0, note, 127 } });
        };

        // sine 1 kHz (-6 dB) x 300 Hz = 700 and 1300 Hz, 6 dB lower each
        const auto ring = [] (std::vector<std::pair<int, float>> v, int shape = 0, int notes = 0)
        {
            return [=] (Patch& p)
            {
                auto& m = p.addEffect (0, 0, ModuleType::ringMod);
                m.params[ringP::freq].value = 300.0f;
                m.choices[ringP::shape] = shape;
                m.choices[ringP::notes] = notes;
                for (auto& [i, x] : v)
                    m.params[(size_t) i].value = x;
            };
        };
        const auto a = run (sine (1000.0), ring ({}));
        expect (std::abs (toneDb (a, 700.0, 4800, 9600) + 12.04) < 0.05 && std::abs (toneDb (a, 1300.0, 4800, 9600) + 12.04) < 0.05
                && toneDb (a, 1000.0, 4800, 9600) < -90.0, "ring modulation leaves only the sum and the difference");
        const auto am = run (sine (1000.0), ring ({ { ringP::carrier, 100.0f } }));
        expect (std::abs (toneDb (am, 1000.0, 4800, 9600) + 12.04) < 0.05 && std::abs (toneDb (am, 700.0, 4800, 9600) + 18.06) < 0.05,
                "Carrier brings the original pitch back in");
        const auto octave = run (sine (1000.0), ring ({}, 0, 1), 48000, 72);
        expect (toneDb (octave, 400.0, 4800, 9600) > -12.2 && toneDb (octave, 700.0, 4800, 9600) < -90.0, "Follow takes the frequency along with the note");
        const auto wide = run (sine (1000.0), ring ({ { ringP::spread, 100.0f } }));
        expect (toneDb (wide, 850.0, 4800, 9600, 0) > -12.2 && toneDb (wide, 400.0, 4800, 9600, 1) > -12.2, "Spread moves left down and right up");
        const auto square = run (sine (1000.0), ring ({ { ringP::freq, 5300.0f } }, 2));
        // 7 x 5300 = 37100 Hz, which would fold to 9.9 and 11.9 kHz
        expect (toneDb (square, 9900.0, 4800, 9600) < -70.0 && toneDb (square, 11900.0, 4800, 9600) < -70.0,
                "a square wave doesn't alias (" + juce::String (std::max (toneDb (square, 9900.0, 4800, 9600), toneDb (square, 11900.0, 4800, 9600)), 1) + " dB)");
        const auto loud = run (makeSample (4800, [] (int, int) { return 0.5f; }), ring ({ { ringP::phase, 90.0f }, { ringP::freq, 1000.0f } }));
        expect (std::abs (loud.getSample (0, 48) - 0.5f) < 0.01f && std::abs (loud.getSample (0, 24) + 0.5f) < 0.01f, "Phase is exact from the first sample on");

        const auto chain = [] (float stages, float mix = 100.0f, float freq = 150.0f, float pinch = 0.7f)
        {
            return [=] (Patch& p)
            {
                auto& m = p.addEffect (0, 0, ModuleType::allpass);
                m.params[apP::freq].value = freq;
                m.params[apP::stages].value = stages;
                m.params[apP::pinch].value = pinch;
                m.params[apP::mix].value = mix;
            };
        };
        const auto s = noise();
        const auto plain = run (s, [] (Patch&) {}, 96000);
        expect (difference (plain, run (s, chain (0.0f), 96000)) == 0.0f, "no stages change nothing");
        {
            // Blocks that are over are skipped. One that is waiting for a pre-delay or a slow chain in front must not be.
            const auto late = run (kick(), [] (Patch& p)
            {
                p.addEffect (0, 99, ModuleType::distortion);
                auto& r = p.addEffect (0, 99, ModuleType::reverb);
                r.params[revP::preDelay].value = 200.0f;
                r.params[revP::decay].value = 3.0f;
                r.params[revP::mix].value = 100.0f;
                p.addEffect (0, 99, ModuleType::compressor);
                p.addEffect (0, 99, ModuleType::control).params[ctrlP::volume].value = 12.0f;
            }, 192000);
            expect (rmsDb (late, 28800, 4800) > -40.0f && rmsDb (late, 96000, 4800) > -60.0f && rmsDb (late, 168000, 4800) > -100.0f && rmsDb (late, 168000, 4800) < rmsDb (late, 96000, 4800) - 20.0f,
                    "a reverb's tail comes through the blocks after it to the end");
        }
        for (float stages : { 1.0f, 37.0f, 128.0f })
        {
            const auto smeared = run (s, chain (stages), 96000);
            const double change = 10.0 * std::log10 (energy (smeared) / energy (plain));
            expect (std::abs (change) < 0.02 && difference (plain, smeared) > 0.1f, juce::String (stages, 0) + " stages only move things in time (level " + juce::String (change, 4) + " dB)");
        }
        // A click through 128 stages: 1 kHz comes out when theory says, 128 x 4 Q / w0 later.
        const auto click = run (makeSample (64, [] (int, int i) { return i == 0 ? 1.0f : 0.0f; }), chain (128.0f, 100.0f, 1000.0f, 1.0f), 48000);
        int last = 0;
        double top = -200.0;
        for (int i = 0; i < 24000; i += 48)
            if (const double now = toneDb (click, 1000.0, i, 960); now > top)
            {
                top = now;
                last = i + 480;
            }
        const double theory = 128.0 * 4.0 / (juce::MathConstants<double>::twoPi * 1000.0) * sr;
        expect (std::abs (last - theory) < theory * 0.1, "a click becomes a chirp: 1 kHz comes out after " + juce::String (last / 48.0, 1) + " ms, in theory " + juce::String (theory / 48.0, 1));
        Patch old;
        old.addLayer (kick());
        chain (200.0f, 100.0f, 150.0f, 10.0f) (old);   // as saved while the limits were higher
        const auto loaded = Patch::fromTree (old.toTree());
        expect (loaded.layers[0].effects[0].params[apP::stages].value == 128.0f && loaded.layers[0].effects[0].params[apP::pinch].value == 9.0f,
                "older projects with more stages or pinch load at today's limits");
        const auto glide = run (sine (150.0, 24000), [] (Patch& p)
        {
            auto& m = p.addEffect (0, 0, ModuleType::allpass);
            m.params[apP::stages].value = 0.0f;
            m.params[apP::stages].env = { { { 0.0f, 0.0f }, { 400.0f, 1.0f } }, 1.0f, true };
        });
        float jump = 0.0f;
        for (int i = 1; i < 20000; ++i)
            jump = std::max (jump, std::abs (glide.getSample (0, i) - glide.getSample (0, i - 1)));
        expect (jump < 0.06f, "an envelope can sweep the number of stages without clicks (" + juce::String (jump, 3) + ")");

        const auto erode = [] (int mode, std::vector<std::pair<int, float>> v)
        {
            return [=] (Patch& p)
            {
                auto& m = p.addEffect (0, 0, ModuleType::erode);
                m.choices[erodeP::mode] = mode;
                for (auto& [i, x] : v)
                    m.params[(size_t) i].value = x;
            };
        };
        expect (difference (plain, run (s, erode (0, { { erodeP::amount, 0.0f } }), 96000)) == 0.0f, "Erode at zero changes nothing, and is on time");
        const auto grit = run (sine (1000.0), erode (0, {})), again = run (sine (1000.0), erode (0, {})), other = run (sine (1000.0), erode (0, { { erodeP::take, 2.0f } }));
        expect (difference (grit, again) == 0.0f && difference (grit, other) > 0.01f, "the noise is the same on every hit, Take picks another");
        const auto wideGrit = run (sine (1000.0), erode (1, {}));
        const auto sides = [] (const Buffer& x)
        {
            float d = 0.0f;
            for (int i = 0; i < x.getNumSamples(); ++i)
                d = std::max (d, std::abs (x.getSample (0, i) - x.getSample (1, i)));
            return d;
        };
        expect (sides (grit) == 0.0f && sides (wideGrit) > 0.02f, "Noise is mono, Wide noise is stereo");
        const auto fm = run (sine (1000.0), erode (2, { { erodeP::amount, 40.0f }, { erodeP::freq, 3000.0f } }));
        expect (toneDb (fm, 4000.0, 4800, 9600) > -30.0 && toneDb (fm, 2500.0, 4800, 9600) < -80.0, "Sine puts clean tones either side (" + juce::String (toneDb (fm, 4000.0, 4800, 9600), 1) + " dB)");
        const auto noisy = run (sine (1000.0), erode (3, { { erodeP::freq, 8000.0f }, { erodeP::width, 20.0f }, { erodeP::amount, 60.0f } }), 96000);
        double near = 0.0, away = 0.0;
        for (int k = 0; k < 20; ++k)
        {
            near += std::pow (10.0, toneDb (noisy, 7600.0 + k * 40.0, 4800, 14400) / 10.0);
            away += std::pow (10.0, toneDb (noisy, 14600.0 + k * 40.0, 4800, 14400) / 10.0);
        }
        expect (near > away * 100.0 && std::abs (toneDb (noisy, 1000.0, 4800, 14400) + 6.02) < 0.5 && noisy.getMagnitude (0, 60000, 30000) < 1.0e-4f,
                "Add noise sits at its frequency, leaves the sound and ends with it");
        float levels[2] {};
        for (int w = 0; w < 2; ++w)
        {
            auto n = run (sine (1000.0), erode (3, { { erodeP::width, w == 0 ? 10.0f : 100.0f }, { erodeP::amount, 60.0f } }));
            const auto d = run (sine (1000.0), [] (Patch&) {});
            for (int ch = 0; ch < 2; ++ch)
                n.addFrom (ch, 0, d, ch, 0, 48000, -1.0f);
            levels[w] = rmsDb (n, 2400, 19200);
        }
        expect (std::abs (levels[0] - levels[1]) < 3.0f, "Width keeps the noise at one level (" + juce::String (levels[0], 1) + ", " + juce::String (levels[1], 1) + " dB)");
    }

    // Macros that move while things sound: everything plays live and follows, nothing is rendered ahead.
    void testMovingMacros()
    {
        std::cout << "Moving macros" << std::endl;
        const auto set = [] (Patch& patch)
        {
            patch.addLayer (sine (1000.0, 48000));
            patch.addEffect (0, 0, ModuleType::control).params[ctrlP::volume].mod[0] = -24.0f / 72.0f;   // macro 1 at full: -24 dB
        };
        const auto steepest = [] (const Buffer& b, int from, int to)
        {
            float d = 0.0f;
            for (int i = from + 1; i < to; ++i)
                d = std::max (d, std::abs (b.getSample (0, i) - b.getSample (0, i - 1)));
            return d;
        };
        const float sineSlope = 0.5f * juce::MathConstants<float>::twoPi * 1000.0f / (float) sr;
        for (bool stored : { false, true })
        {
            auto p = make (true);
            auto* macro = p->apvts.getParameter ("macro1");
            p->edit (set);
            if (stored)
            {
                play (*p, 512, { { 0, 60, 127 } });
                p->engine.waitUntilIdle (10000);
                play (*p, 60000, {});
            }
            else
                p->engine.setBackgroundRendering (false);
            const int before = p->engine.stats().stored;
            Buffer out (2, 48000);
            int storedWhileMoving = before;
            for (int start = 0; start < 48000; start += 480)
            {
                Buffer block (out.getArrayOfWritePointers(), 2, start, 480);
                juce::MidiBuffer midi;
                if (start == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
                if (start >= 9600 && start < 19200)
                    macro->setValueNotifyingHost ((float) (start - 9600 + 480) / 9600.0f);
                p->processBlock (block, midi);
                if (stored)
                    p->engine.waitUntilIdle (10000);
                if (start == 24000)
                    storedWhileMoving = p->engine.stats().stored;
            }
            const float first = rmsDb (out, 1000, 7000), end = rmsDb (out, 24000, 20000), middle = rmsDb (out, 14160, 480);
            expect (std::abs (end - first + 24.0f) < 0.02f && std::abs (middle - first + 12.0f) < 1.5f && steepest (out, 0, 47000) < sineSlope * 1.02f,
                    juce::String (stored ? "a stored" : "a live") + " hit follows the macro while it sounds, without a click ("
                        + juce::String (middle - first, 1) + " dB half way, " + juce::String (end - first, 2) + " at the end)");
            expect (storedWhileMoving == before, "and nothing is rendered ahead meanwhile");
        }
        {
            // The hand-over itself must not be heard: a macro that ends up where it was.
            auto p = make (true), q = make (false);
            for (auto* x : { p.get(), q.get() })
                x->edit ([] (Patch& patch) { fillRichPatch (patch); patch.addEffect (-1, 99, ModuleType::control).params[ctrlP::volume].mod[1] = 0.001f; });
            play (*p, 512, { { 0, 60, 100 } });
            p->engine.waitUntilIdle (20000);
            play (*p, 200000, {});
            const auto reference = play (*q, 48000, { { 0, 60, 100 } });
            Buffer out (2, 48000);
            int live = 0;
            for (int start = 0; start < 48000; start += 256)
            {
                const int n = std::min (256, 48000 - start);
                Buffer block (out.getArrayOfWritePointers(), 2, start, n);
                juce::MidiBuffer midi;
                if (start == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
                p->apvts.getParameter ("macro2")->setValueNotifyingHost (start >= 4096 && start < 4608 ? 0.02f : 0.0f);
                p->processBlock (block, midi);
                p->engine.waitUntilIdle (20000);
                live += p->engine.stats().liveVoices;
            }
            expect (live > 50 && difference (reference, out) < 2.0e-4f, "changing over from stored to live can't be heard (" + juce::String (juce::Decibels::gainToDecibels (difference (reference, out)), 0) + " dB)");
        }
        {
            auto p = make (true);
            auto* macro = p->apvts.getParameter ("macro1");
            p->edit (set);
            // Automation under a run of hits, then rest.
            int most = 0;
            for (int b = 0; b < 200; ++b)
            {
                macro->setValueNotifyingHost ((float) (b % 100) / 100.0f);
                play (*p, 480, b % 20 == 5 ? std::vector<Note> { { 0, 60, 127 } } : std::vector<Note> {});
                p->engine.waitUntilIdle (10000);
                most = std::max (most, p->engine.stats().stored);
            }
            expect (most == 0, "hits under automation leave nothing to render");
            play (*p, 24000, {});
            play (*p, 480, { { 0, 60, 127 } });
            p->engine.waitUntilIdle (10000);
            expect (p->engine.stats().stored == 1 && ! p->engine.macrosMoving(), "once it rests, hits are rendered again");
            p->apvts.getParameter ("macro3")->setValueNotifyingHost (0.7f);
            play (*p, 480, {});
            expect (! p->engine.macrosMoving(), "a macro the sound doesn't use changes nothing");
        }
        {
            const auto bounce = [&] (bool offline)
            {
                auto p = make (false);
                p->edit (set);
                p->setNonRealtime (offline);
                Buffer out (2, 48000);
                for (int start = 0; start < 48000; start += 480)
                {
                    Buffer block (out.getArrayOfWritePointers(), 2, start, 480);
                    juce::MidiBuffer midi;
                    if (start == 0)
                        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
                    p->apvts.getParameter ("macro1")->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, (float) (start - 9600) / 9600.0f));
                    p->processBlock (block, midi);
                }
                return out;
            };
            expect (difference (bounce (true), bounce (false)) < 1.0e-6f, "an export follows automation exactly like playback");
        }
    }

    void testMidi()
    {
        std::cout << "MIDI" << std::endl;
        {
            auto p = make (true);
            p->edit ([] (Patch& patch) { patch.addLayer (kick()).source.choices[sampleP::keytrack] = 0; });
            play (*p, 24000, { { 0, 60, 30 }, { 1000, 64, 90 }, { 2000, 50, 127 } });
            p->engine.waitUntilIdle (10000);
            expect (p->engine.stats().stored == 1, "notes and velocities share one render when nothing depends on them");

            p->edit ([] (Patch& patch) { patch.layers[0].source.params[sampleP::gain].mod[sourceVelocity] = 0.3f; });
            p->engine.waitUntilIdle (10000);
            expect (p->engine.stats().stored == 3, "with velocity assigned, the last played hits are rendered again on their own ("
                                                     + juce::String (p->engine.stats().stored) + ")");
        }
        {
            auto p = make (true);
            p->engine.setRepeatsNeeded (2);   // as it ships
            p->edit ([] (Patch& patch)
            {
                auto& l = patch.addLayer (kick());
                l.source.choices[sampleP::keytrack] = 0;
                l.source.params[sampleP::gain].mod[sourceVelocity] = 0.3f;
            });
            const auto stored = [&] { p->engine.waitUntilIdle (10000); return p->engine.stats().stored; };
            for (int v = 4; v <= 124; v += 8)
                play (*p, 2400, { { 0, 60, v } });
            const int once = stored();
            for (int i = 0; i < 2; ++i)
                play (*p, 4800, { { 0, 60, 100 }, { 2400, 60, 60 } });
            const int twice = stored();
            p->edit ([] (Patch& patch) { patch.layers[0].source.params[sampleP::gain].value = -3.0f; });
            const int edited = stored();
            p->edit ([] (Patch& patch) { patch.layers[0].source.params[sampleP::gain].mod[sourceVelocity] = 0.0f; });
            expect (once == 0 && twice == 2 && edited == 2 && stored() == 1,
                    "with velocity assigned only hits that repeat are rendered (" + juce::String (once) + ", " + juce::String (twice) + ", " + juce::String (edited) + ")");
            p->edit ([] (Patch& patch) { patch.addLayer (noise()).source.choices[sampleP::keytrack] = 0; });
            play (*p, 24000, {});
            play (*p, 480, { { 0, 60, 90 } });
            expect (stored() == 1, "without, the first one is");
        }
        {
            auto p = make();
            p->apvts.getParameter ("vel_level")->setValueNotifyingHost (0.0f);
            p->edit ([] (Patch& patch)
            {
                auto& l = patch.addLayer (sine (500.0));
                l.effects.push_back (Module::create (ModuleType::control, 50));
                l.effects[0].params[ctrlP::volume].value = -24.0f;
                l.effects[0].params[ctrlP::volume].mod[sourceVelocity] = 24.0f / 72.0f;
                l.effects[0].params[ctrlP::volume].mod[sourceMacro1 + 2] = -12.0f / 72.0f;
            });
            const float loud = rmsDb (play (*p, 30000, { { 0, 60, 127 } }), 2000, 9600);
            const float quiet = rmsDb (play (*p, 30000, { { 0, 60, 1 } }), 2000, 9600);
            p->apvts.getParameter ("macro3")->setValueNotifyingHost (1.0f);
            const float macro = rmsDb (play (*p, 30000, { { 0, 60, 127 } }), 2000, 9600);
            expect (std::abs (loud - quiet - 24.0f) < 0.01f, "velocity moves a knob like a macro");
            expect (std::abs (loud - macro - 12.0f) < 0.01f, "macros reach the sound");
        }
        {
            auto p = make();
            p->apvts.getParameter ("trigger")->setValueNotifyingHost (1.0f);
            p->edit ([] (Patch& patch) { patch.addLayer (sine (500.0)); });
            const auto out = play (*p, 24000, { { 0, 60, 127 }, { 4800, 60, 0, false } });
            expect (rmsDb (out, 1000, 3000) > -10.0f && out.getMagnitude (7300, 10000) == 0.0f, "Gate stops the sound on note-off");
            p->apvts.getParameter ("trigger")->setValueNotifyingHost (0.0f);
            p->apvts.getParameter ("voices")->setValueNotifyingHost (1.0f);
            play (*p, 30000, {});
            const auto mono = play (*p, 24000, { { 0, 60, 127 }, { 4800, 72, 127 } });
            expect (std::abs (frequency (mono, 6000, 4000) - 1000.0) < 0.1, "Mono cuts the previous hit");
        }
        {
            auto p = make();
            p->edit (fillRichPatch);
            std::vector<Note> many;
            for (int i = 0; i < 60; ++i)
                many.push_back ({ i * 700, 30 + i, 1 + i * 2 });
            expect (sane (play (*p, 96000, many), 30.0f), "60 different hits live, without the background");
        }
    }

    void testState()
    {
        std::cout << "State and undo" << std::endl;
        auto p = make();
        p->edit (fillRichPatch);
        p->edit ([] (Patch& patch) { patch.macroNames[2] = "Punch"; patch.rootNote = 55; patch.layers[1].solo = true; });
        p->apvts.getParameter ("macro1")->setValueNotifyingHost (0.4f);
        juce::MemoryBlock state;
        p->getStateInformation (state);

        auto q = make();
        q->setStateInformation (state.getData(), (int) state.getSize());
        const auto a = p->getPatch(), b = q->getPatch();
        bool same = b->layers.size() == a->layers.size() && b->sumEffects == a->sumEffects
                 && b->rootNote == 55 && b->macroNames[2] == "Punch" && b->layers[1].solo;
        for (size_t i = 0; same && i < a->layers.size(); ++i)
            same = a->layers[i].source == b->layers[i].source && a->layers[i].volume == b->layers[i].volume && a->layers[i].effects == b->layers[i].effects;
        expect (same, "a project brings back every block, envelope and assignment");
        expect (difference (play (*p, 48000, { { 0, 62, 90 } }), play (*q, 48000, { { 0, 62, 90 } })) == 0.0f,
                "and the same sound, with the samples saved inside (" + juce::String (state.getSize() / 1024) + " KB)");

        // A project from the first prototype: eight macros, numbered sources, a fixed Output block, "depth".
        juce::ValueTree old ("HITSTACK"), oldPatch ("PATCH"), oldLayer ("LAYER"), oldOut ("MODULE"), oldParam ("PARAM"), oldEnv ("ENV"), oldPoint ("P"), oldFilter ("MODULE");
        oldPatch.setProperty ("version", 1, nullptr);
        oldLayer.setProperty ("file", kick()->fileBytes, nullptr);
        oldOut.setProperty ("type", "output", nullptr);
        oldOut.setProperty ("id", 3, nullptr);
        oldParam.setProperty ("id", "volume", nullptr);
        oldParam.setProperty ("value", -7.0f, nullptr);
        oldParam.setProperty ("mod8", 0.4f, nullptr);
        oldEnv.setProperty ("depth", 0.5f, nullptr);
        oldPoint.setProperty ("ms", 20.0f, nullptr);
        oldPoint.setProperty ("offset", -0.5f, nullptr);
        oldFilter.setProperty ("type", "filter", nullptr);
        oldFilter.setProperty ("id", 4, nullptr);
        oldFilter.setProperty ("c_type", 1, nullptr);
        oldEnv.appendChild (oldPoint, nullptr);
        oldParam.appendChild (oldEnv, nullptr);
        oldOut.appendChild (oldParam, nullptr);
        oldLayer.appendChild (oldOut, nullptr);
        oldLayer.appendChild (oldFilter, nullptr);
        oldPatch.appendChild (oldLayer, nullptr);
        old.appendChild (oldPatch, nullptr);
        juce::MemoryBlock oldState;
        {
            juce::MemoryOutputStream stream (oldState, false);
            old.writeToStream (stream);
        }
        auto r = make();
        r->setStateInformation (oldState.getData(), (int) oldState.getSize());
        const auto& oldEffects = r->getPatch()->layers.at (0).effects;
        expect (oldEffects.size() == 2 && oldEffects[0].choices[filtP::shape] == 3 && oldEffects[1].type == ModuleType::control
                    && oldEffects[1].params[ctrlP::volume].value == -7.0f && oldEffects[1].params[ctrlP::volume].mod[sourceVelocity] == 0.4f
                    && oldEffects[1].params[ctrlP::volume].env.range == 0.5f, "projects of the first prototype still open");

        q->setStateInformation ("garbage", 7);
        expect (q->getPatch()->layers.size() == 3, "broken state is ignored");

        const int steps = 5;
        const auto before = p->getPatch();
        for (int i = 0; i < steps; ++i)
            p->edit ([i] (Patch& patch) { patch.layers[0].source.params[0].value = (float) i; }, "drag");
        p->endGesture();
        p->undo();
        expect (p->getPatch() == before && p->canRedo(), "a whole drag is one undo step");
        p->redo();
        expect (p->getPatch()->layers[0].source.params[0].value == 4.0f, "redo");
    }

    void randomEdit (Patch& patch, juce::Random& r)
    {
        const int layer = r.nextInt (3) - 1;
        auto& list = patch.effectsOf (layer);
        const int action = r.nextInt (6);
        if (action == 0 && list.size() < 4)
            patch.addEffect (layer, r.nextInt (4), (ModuleType) (2 + r.nextInt ((int) ModuleType::numTypes - 2)))
                 .listensTo = r.nextInt (3) == 0 ? 0 : patch.layers[(size_t) r.nextInt ((int) patch.layers.size())].source.id;
        else if (action == 1 && ! list.empty())
            list.erase (list.begin() + r.nextInt ((int) list.size()));
        else
        {
            auto& m = ! list.empty() ? list[(size_t) r.nextInt ((int) list.size())]
                    : patch.layers[(size_t) std::max (0, layer)].source;
            const auto k = (size_t) r.nextInt ((int) m.def().params.size());
            auto& param = m.params[k];
            param.value = m.def().params[k].fromNorm (r.nextFloat());
            for (size_t c = 0; action == 4 && c < m.def().choices.size(); ++c)
                m.choices[c] = r.nextInt (m.def().choices[c].options.size());
            if (action == 2)
                param.env.points = { { 0.0f, r.nextFloat() * 2 - 1, r.nextFloat() * 2 - 1 }, { r.nextFloat() * 200.0f, r.nextFloat() * 2 - 1 } };
            if (action == 3)
                param.mod[(size_t) r.nextInt (numSources)] = r.nextFloat() * 2 - 1;
        }
    }

    // Knob settings nobody would choose. Loud is fine (makeup, EQ and level add up), running away is not.
    // `--fuzz <count> <seed>` runs more of them.
    void testExtremes (int count = 1500, int seed = 11)
    {
        std::cout << "Extremes" << std::endl;
        juce::Random r (seed);
        bool finite = true;
        float loudest = 0.0f;
        Patch patch;
        fillRichPatch (patch);
        for (int i = 0; i < count; ++i)
        {
            for (int k = 0; k < 4; ++k)
                randomEdit (patch, r);
            if (r.nextInt (8) == 0)
                patch.addWave ((Wave) (1 + r.nextInt (numWaves - 1)), r.nextInt ((int) patch.layers.size()));
            HitRenderer renderer (patch, i % 3 == 0 ? 96000.0 : i % 3 == 1 ? 44100.0 : sr);
            HitKey key;
            key.note = (juce::uint8) (24 + r.nextInt (80));
            key.velocity = (juce::uint8) r.nextInt (HitKey::velocitySteps);
            for (auto& m : key.macros)
                m = (juce::uint8) r.nextInt (256);
            renderer.start (key.input (patch));
            Buffer block (2, 512);
            for (int b = 0; b < 60 && ! renderer.finished(); ++b)
            {
                renderer.render (block.getWritePointer (0), block.getWritePointer (1), 512);
                finite = finite && sane (block, 1.0e9f);
                loudest = std::max (loudest, block.getMagnitude (0, 512));
            }
        }
        expect (finite, juce::String (count) + " random patches stay finite (loudest " + juce::String (juce::Decibels::gainToDecibels (loudest), 0) + " dB)");
    }

    // More overlapping live tails than fit: the quietest go first, the new note never does, nothing clicks.
    void testLoadLimit()
    {
        std::cout << "Load limit" << std::endl;
        auto p = make (false);
        p->edit ([] (Patch& patch)
        {
            auto& l = patch.addLayer (sine (200.0, 96000));
            l.source.choices[sampleP::keytrack] = 0;
            l.effects.push_back (Module::create (ModuleType::control, 60));
            l.effects[0].params[ctrlP::volume].env = { { { 0.0f, 0.0f }, { 1500.0f, -1.0f } }, 1.0f, true };
        });
        std::vector<Note> notes;
        for (int i = 0; i < 6; ++i)
            notes.push_back ({ i * 4800, 60 + i, 127 });
        play (*p, 28800, notes, 480);
        const int before = p->engine.stats().liveVoices;
        p->engine.setLoadLimit (1.0e-6f);   // nothing is fast enough for this
        const auto after = play (*p, 4800, {}, 480);
        const int left = p->engine.stats().liveVoices;
        float jump = 0.0f;
        for (int i = 1; i < 4800; ++i)
            jump = std::max (jump, std::abs (after.getSample (0, i) - after.getSample (0, i - 1)));
        const auto next = play (*p, 4800, { { 0, 70, 127 } }, 480);
        expect (before == 6 && left == 1 && jump < 0.1f, "old tails fade out, the newest hit stays (" + juce::String (before) + " to " + juce::String (left) + " voices, steepest step " + juce::String (jump, 3) + ")");
        expect (rmsDb (next, 960, 960) > -11.0f, "and a new note plays in full");
    }

    void testStress()
    {
        std::cout << "Stress" << std::endl;
        auto p = make (true);
        p->edit (fillRichPatch);
        p->edit ([] (Patch& patch)
        {
            patch.layers[0].source.choices[sampleP::amp] = 1;
            patch.layers[1].source.choices[sampleP::loop] = loopFull;   // held keys that go round, until they are let go
        });
        std::atomic<bool> stop { false }, ok { true };
        std::atomic<float> loudest { 0.0f };
        std::thread audio ([&]
        {
            juce::Random r (3);
            Buffer block (2, 256);
            while (! stop)
            {
                juce::MidiBuffer midi;
                if (r.nextInt (6) == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 40 + r.nextInt (40), (juce::uint8) (1 + r.nextInt (127))), r.nextInt (256));
                if (r.nextInt (6) == 0)   // the same few again and again, so stored ones are let go too
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60 + r.nextInt (2), (juce::uint8) 100), 0);
                if (r.nextInt (4) == 0)
                    midi.addEvent (juce::MidiMessage::noteOff (1, 60 + r.nextInt (2)), 128);
                p->processBlock (block, midi);
                if (! sane (block, 1.0e9f))
                    ok = false;
                loudest = std::max (loudest.load(), block.getMagnitude (0, 256));
                juce::Thread::sleep (1);
            }
        });

        juce::Random r (5);
        const auto end = juce::Time::getMillisecondCounter() + 6000;
        while (juce::Time::getMillisecondCounter() < end)
        {
            if (r.nextInt (3) == 0)
                p->edit ([&] (Patch& patch) { randomEdit (patch, r); });
            p->apvts.getParameter ("macro" + juce::String (1 + r.nextInt (4)))->setValueNotifyingHost (r.nextFloat());
            if (r.nextInt (4) == 0)
                p->editSequence ([&] (Chaos& c) { c.newSteps (r); c.rate = r.nextInt (5); });
            if (r.nextInt (4) == 0)
                p->engine.requestPreview (p->getPatch(), r.nextInt (3) - 1, p->viewHit(), 1.0e9, p->viewGate());
            juce::Thread::sleep (r.nextInt (12));
        }
        stop = true;
        audio.join();
        expect (ok, "random edits while playing: always finite (loudest " + juce::String (juce::Decibels::gainToDecibels (loudest.load()), 0) + " dB)");
        const auto began = juce::Time::getMillisecondCounter();
        const bool idle = p->engine.waitUntilIdle (200000);   // a sanitizer takes its time
        expect (idle, "and the render threads catch up (" + juce::String ((juce::Time::getMillisecondCounter() - began) / 1000.0, 1) + " s)");
    }

    //==============================================================================
    void timePainting (juce::Component& c, const char* name)
    {
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 20; ++i)
            c.createComponentSnapshot (c.getLocalBounds());
        std::cout << "        painting " << name << ": " << juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 20.0, 1) << " ms" << std::endl;
    }

    void saveSnapshot (juce::Component& component, const juce::File& file, float scale = 1.0f)
    {
        const auto image = component.createComponentSnapshot (component.getLocalBounds(), true, scale);
        file.deleteFile();
        juce::FileOutputStream stream (file);
        juce::PNGImageFormat png;
        expect (stream.openedOk() && png.writeImageToStream (image, stream), "wrote " + file.getFullPathName());
    }

    juce::MouseEvent mouse (juce::Component& c, juce::Point<float> at, juce::Point<float> down, int modifiers = juce::ModifierKeys::leftButtonModifier)
    {
        const auto now = juce::Time::getCurrentTime();
        return { juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys (modifiers), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                 &c, &c, now, down, now, 1, at != down };
    }

    void testGui (const juce::File& folder)
    {
        std::cout << "GUI" << std::endl;
        folder.createDirectory();
        auto p = make (true);
        std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
        auto& view = static_cast<HitStackEditor*> (editor.get())->mainView();
        const auto settle = [&]
        {
            view.update();
            p->engine.waitUntilIdle (20000);
            view.update();
        };
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-empty.png"));
        {
            ModuleType got = ModuleType::numTypes;
            hs::ui::EffectMenu menu ([&] (ModuleType t) { got = t; });
            menu.setLookAndFeel (&view.getLookAndFeel());
            bool all = true, apart = true;
            for (int t = (int) ModuleType::control; t < (int) ModuleType::numTypes; ++t)
            {
                auto* tile = menu.tile ((ModuleType) t);
                all = all && tile != nullptr && menu.getLocalBounds().contains (tile->getBounds());
                for (int u = (int) ModuleType::control; all && u < t; ++u)
                    apart = apart && ! tile->getBounds().intersects (menu.tile ((ModuleType) u)->getBounds());
                if (tile != nullptr)
                    tile->onClick();
                all = all && got == (ModuleType) t;
            }
            expect (all && apart, "every effect has its tile in the menu, and a click picks it");
            saveSnapshot (menu, folder.getChildFile ("hitstack-menu.png"), 2.0f);
            menu.setLookAndFeel (nullptr);
        }

        p->edit (fillRichPatch);
        settle();
        expect (view.state().layer == 0, "the first layer opens by itself");

        // Click the drive knob's envelope into shape, then turn the knob: neither the points nor the picture move.
        const auto layer = [&] { return p->getPatch()->layers[0]; };
        const auto drive = [&] { return layer().effects[0].params[distP::drive]; };
        p->edit ([] (Patch& patch) { patch.layers[0].effects[0].params[distP::drive].env = {}; });
        view.state().select ({ layer().effects[0].id, distP::drive });
        settle();
        auto& wave = view.waveEditor();
        const auto at = wave.pointPosition (100.0, 0.75f);
        wave.mouseDown (mouse (wave, at, at));
        const auto to = wave.pointPosition (120.0, 0.6f);
        wave.mouseDrag (mouse (wave, to, at));
        wave.mouseUp (mouse (wave, to, at));
        const auto& def = defOf (ModuleType::distortion).params[distP::drive];
        const auto drawn = drive().env;
        expect (drawn.points.size() == 3 && std::abs (drawn.points[1].ms - 120.0f) < 0.6f && std::abs (drawn.points[1].offset - 0.6f) < 0.01f,
                "clicking the waveform draws a point where the mouse is (" + juce::String (drawn.points[1].ms, 2) + " ms)");
        expect (std::abs (def.rangeToUnits (drawn.range) - 24.0f) < 0.01f, "a new envelope reaches 24 dB either way");
        const auto before = wave.pointPosition (drawn.points[1].ms, drawn.points[1].offset);
        view.state().change ({ layer().effects[0].id, distP::drive }, [] (Param& q) { q.value = 48.0f; });
        settle();
        expect (drive().env == drawn && wave.pointPosition (drawn.points[1].ms, drawn.points[1].offset) == before,
                "turning the knob to full leaves the drawing and its place on screen alone");
        p->undo();
        expect (drive().env == drawn && drive().value == def.def, "undo takes back the knob only");
        settle();
        const auto point = wave.pointPosition (drawn.points[1].ms, drawn.points[1].offset);
        wave.mouseDown (mouse (wave, point, point, juce::ModifierKeys::rightButtonModifier));
        wave.mouseUp (mouse (wave, point, point, juce::ModifierKeys::rightButtonModifier));
        expect (drive().env.points.size() == 2, "right-click removes a point");
        p->undo();

        // Right-drag a frame around points, then move them together.
        const auto original = drive().env;
        view.state().change ({ layer().effects[0].id, distP::drive }, [] (Param& q) { q.env.points = { { 0.0f, 0.1f }, { 50.0f, 0.2f, 0.3f }, { 100.0f, 0.5f }, { 150.0f, -0.2f }, { 300.0f, 0.0f } }; });
        settle();
        const auto gesture = [&] (juce::Point<float> from, juce::Point<float> end, int button)
        {
            wave.mouseDown (mouse (wave, from, from, button));
            wave.mouseDrag (mouse (wave, (from + end) * 0.5f, from, button));
            wave.mouseDrag (mouse (wave, end, from, button));
            wave.mouseUp (mouse (wave, end, from, button));
            settle();
        };
        gesture (wave.pointPosition (30.0, 0.9f), wave.pointPosition (170.0, -0.6f), juce::ModifierKeys::rightButtonModifier);
        expect (wave.numSelected() == 3 && drive().env.points.size() == 5, "right-dragging a frame selects the points in it");
        saveSnapshot (*editor, folder.getChildFile ("hitstack-selection.png"));
        gesture (wave.pointPosition (100.0, 0.5f), wave.pointPosition (120.0, 0.3f), juce::ModifierKeys::leftButtonModifier);
        const auto near = [] (const EnvPoint& q, float ms, float offset) { return std::abs (q.ms - ms) < 0.6f && std::abs (q.offset - offset) < 0.01f; };
        auto e = drive().env.points;
        expect (near (e[0], 0.0f, 0.1f) && near (e[1], 70.0f, 0.0f) && near (e[2], 120.0f, 0.3f) && near (e[3], 170.0f, -0.4f) && near (e[4], 300.0f, 0.0f)
                && e[1].curve == 0.3f, "and dragging one moves them all by the same amount");
        gesture (wave.pointPosition (120.0, 0.3f), wave.pointPosition (380.0, 1.0f), juce::ModifierKeys::leftButtonModifier);
        e = drive().env.points;
        expect (near (e[3], 300.0f, 0.3f) && near (e[2], 250.0f, 1.0f) && near (e[1], 200.0f, 0.7f), "as a group they stop at the next point and at the top, keeping their shape");
        p->undo();
        settle();
        expect (near (drive().env.points[2], 120.0f, 0.3f) && wave.numSelected() == 3, "which is one undo step");
        const auto nothing = wave.pointPosition (230.0, 0.8f);
        gesture (nothing, nothing, juce::ModifierKeys::leftButtonModifier);
        expect (wave.numSelected() == 0 && drive().env.points.size() == 5, "a click elsewhere lets go of them and adds nothing");
        gesture (wave.pointPosition (30.0, 0.9f), wave.pointPosition (180.0, -0.8f), juce::ModifierKeys::rightButtonModifier);
        expect (wave.deleteSelected() && drive().env.points.size() == 2 && ! wave.deleteSelected(), "Delete removes the selected ones");
        view.state().change ({ layer().effects[0].id, distP::drive }, [&] (Param& q) { q.env = original; });
        settle();

        // The knob's own value pulls points in, Alt lets them go anywhere.
        {
            const int left = juce::ModifierKeys::leftButtonModifier, alt = left | juce::ModifierKeys::altModifier;
            view.state().change ({ layer().effects[0].id, distP::drive }, [] (Param& q) { q.env.points = { { 0.0f, 0.4f }, { 100.0f, 0.6f }, { 300.0f, 0.2f } }; });
            settle();
            const auto close = wave.pointPosition (200.0, 0.0f) - juce::Point<float> (0.0f, 5.0f);
            gesture (wave.pointPosition (300.0, 0.2f), close, left);
            expect (drive().env.points[2].offset == 0.0f, "a point near the middle line sticks to it");
            gesture (wave.pointPosition (200.0, 0.0f), close, alt);
            expect (drive().env.points.size() == 3 && drive().env.points[2].offset > 0.01f && drive().env.points[2].offset < 0.1f, "with Alt it doesn't");
            gesture (wave.pointPosition (50.0, 0.8f), wave.pointPosition (50.0, 0.6f), alt);
            expect (drive().env.points.size() == 3 && drive().env.points[0].curve != 0.0f, "Alt on the line still bends it");
            view.state().change ({ layer().effects[0].id, distP::drive }, [&] (Param& q) { q.env = original; });
            settle();
        }

        // Ctrl on a knob: whole semitones.
        {
            const hs::ui::ParamRef pitchRef { layer().source.id, sampleP::pitch };
            const auto pitchNow = [&] { return layer().source.params[sampleP::pitch].value; };
            const auto pitchBefore = layer().source.params[sampleP::pitch];
            view.state().change (pitchRef, [] (Param& q) { q.value = 0.37f; });
            hs::ui::KnobControl knob (view.state(), pitchRef, defOf (ModuleType::sample).params[sampleP::pitch]);
            knob.setSize (50, 80);
            const int ctrl = juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::commandModifier | juce::ModifierKeys::ctrlModifier;
            const juce::Point<float> middle { 25.0f, 40.0f };
            knob.refresh (layer().source.params[sampleP::pitch]);
            knob.mouseDown (mouse (knob, middle, middle, ctrl));
            std::set<float> values;
            for (int i = 1; i <= 40; ++i)
            {
                knob.mouseDrag (mouse (knob, middle - juce::Point<float> (0.0f, (float) i), middle, ctrl));
                knob.refresh (layer().source.params[sampleP::pitch]);
                values.insert (pitchNow());
            }
            knob.mouseUp (mouse (knob, middle, middle, ctrl));
            expect (pitchNow() == 5.0f && std::all_of (values.begin(), values.end(), [] (float v) { return v == std::round (v) || v == 0.37f; }),
                    "Ctrl-dragging Pitch goes through whole semitones, 8 pixels each (" + juce::String (pitchNow(), 2) + ")");
            view.state().change (pitchRef, [] (Param& q) { q.value = 1.5f; });
            for (int i = 0; i < 2; ++i)
            {
                knob.refresh (layer().source.params[sampleP::pitch]);
                knob.mouseWheelMove (mouse (knob, middle, middle, juce::ModifierKeys::commandModifier | juce::ModifierKeys::ctrlModifier), { 0.0f, 0.25f, false, false, false });
            }
            expect (pitchNow() == 3.0f, "Ctrl and the wheel: one semitone a notch, from the next whole one (" + juce::String (pitchNow(), 2) + ")");
            view.state().change (pitchRef, [&] (Param& q) { q = pitchBefore; });
            settle();
        }

        const auto zoomAt = wave.pointPosition (100.0, 0.0f);
        juce::MouseWheelDetails wheel { 0.0f, 1.0f, false, false, false };
        wave.mouseWheelMove (mouse (wave, zoomAt, zoomAt), wheel);
        const auto held = wave.pointPosition (100.0, 0.0f);
        const auto pointsNow = drive().env;
        gesture (held, held + juce::Point<float> (-150.0f, 20.0f), juce::ModifierKeys::middleButtonModifier);
        expect (std::abs (wave.pointPosition (100.0, 0.0f).x - (held.x - 150.0f)) < 0.5f && drive().env == pointsNow, "the middle button moves the view with the mouse and nothing else");
        wave.fit();

        // Every source tile lands on what it is dropped on (only Macro 1 did, once).
        bool all = true;
        for (int s = 0; s < numSources; ++s)
            all = all && hs::ui::sourceOf (hs::ui::dragOf (s)) == s;
        expect (all && hs::ui::sourceOf ("something else") == -1, "all six modulation tiles can be dropped");

        // The strip: fades, trim. The second layer has a flat pitch, so its times are the file's own.
        view.state().selectLayer (1);
        settle();
        using Handle = WaveEditor::Handle;
        const auto second1 = [&] { return p->getPatch()->layers[1].source; };
        const auto pull = [&] (Handle h, float dx, float dy, int button = juce::ModifierKeys::leftButtonModifier)
        {
            const auto from = wave.handlePosition (h), end = from + juce::Point<float> (dx, dy);
            wave.mouseDown (mouse (wave, from, from, button));
            wave.mouseDrag (mouse (wave, end, from, button));
            wave.mouseUp (mouse (wave, end, from, button));
            settle();
        };
        const float oneMs = wave.pointPosition (1.0, 0.0f).x - wave.pointPosition (0.0, 0.0f).x;
        pull (Handle::fadeIn, oneMs * 30.0f, 0.0f);
        expect (std::abs (second1().params[sampleP::fadeIn].value - 30.0f) < 7.0f, "the left square pulls out a fade in (" + juce::String (second1().params[sampleP::fadeIn].value, 1) + " ms)");
        pull (Handle::fadeOut, oneMs * -50.0f, 0.0f);
        expect (std::abs (second1().params[sampleP::fadeOut].value - 50.0f) < 7.0f, "the right one a fade out (" + juce::String (second1().params[sampleP::fadeOut].value, 1) + " ms)");
        pull (Handle::fadeOut, 0.0f, 40.0f, juce::ModifierKeys::rightButtonModifier);
        expect (second1().params[sampleP::fadeOutCurve].value > 0.3f, "right-dragging a square bends its fade");
        const auto endBefore = wave.handlePosition (Handle::end);
        pull (Handle::start, oneMs * 40.0f, 0.0f);
        expect (std::abs (second1().params[sampleP::start].value - 20.0f) < 1.0f && std::abs (wave.handlePosition (Handle::end).x - endBefore.x) < 1.5f,
                "the start bracket trims, and the file stays still under it (" + juce::String (second1().params[sampleP::start].value, 1) + " %)");
        saveSnapshot (*editor, folder.getChildFile ("hitstack-trim.png"));
        for (int i = 0; i < 4; ++i)
            p->undo();

        // The same place with an ADSR: a square for each part, and the end of the note.
        {
            const auto original1 = second1();
            view.state().setChoice (original1.id, sampleP::amp, 1);
            settle();
            wave.fit();
            settle();
            const float ms1 = wave.pointPosition (1.0, 0.0f).x - wave.pointPosition (0.0, 0.0f).x;
            pull (Handle::attack, ms1 * 40.0f, 0.0f);
            const auto now = [&] (int i) { return second1().params[(size_t) i].value; };
            expect (std::abs (now (sampleP::attack) - 40.0f) < 10.0f, "ADSR: the first square is the attack (" + juce::String (now (sampleP::attack), 1) + " ms)");
            pull (Handle::decay, ms1 * -60.0f, 90.0f);
            expect (std::abs (now (sampleP::decay) - 90.0f) < 2.0f && now (sampleP::sustain) < 75.0f && now (sampleP::sustain) > 20.0f,
                    "the one over the waveform is decay and sustain (" + juce::String (now (sampleP::decay), 1) + " ms, " + juce::String (now (sampleP::sustain), 0) + " %)");
            pull (Handle::gate, ms1 * -50.0f, 0.0f);
            expect (std::abs (p->gateMs.load() - 200.0f) < 2.0f, "the flag is the end of the note (" + juce::String (p->gateMs.load(), 1) + " ms)");
            pull (Handle::release, ms1 * 30.0f, 0.0f);
            expect (std::abs (now (sampleP::release) - 110.0f) < 10.0f, "the last square is the release (" + juce::String (now (sampleP::release), 1) + " ms)");
            pull (Handle::decay, 0.0f, 40.0f, juce::ModifierKeys::rightButtonModifier);
            expect (now (sampleP::decayCurve) > 0.6f, "right-dragging one bends its part");
            const double end = p->gateMs.load() + now (sampleP::release);
            expect (view.state().audibleMs < end + 3.0, "the picture ends with the release (" + juce::String (view.state().audibleMs, 1) + " of " + juce::String (end, 1) + " ms)");
            expect (second1().params[sampleP::fadeIn].value == original1.params[sampleP::fadeIn].value, "the fades are kept for later");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-adsr.png"));

            // Length: turning it on Tape picks a mode that has one.
            view.state().change ({ original1.id, sampleP::length }, [] (Param& q) { q.value = 200.0f; });
            settle();
            expect (second1().choices[sampleP::stretch] == 1, "turning Length switches Tape to Clean");
            view.state().setChoice (original1.id, sampleP::amp, 0);
            settle();
            wave.fit();
            settle();
            const float shown = (wave.handlePosition (Handle::end).x - wave.handlePosition (Handle::start).x) / (wave.pointPosition (1.0, 0.0f).x - wave.pointPosition (0.0, 0.0f).x);
            const auto& file = *p->getPatch()->layers[1].sample;
            expect (std::abs (shown - 2000.0 * file.length() / file.sampleRate) < 12.0, "and the end bracket sits where the stretched sound ends (" + juce::String (shown, 0) + " ms)");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-stretch.png"));

            p->edit ([&] (Patch& q) { q.layers[1].source = original1; });
            p->gateMs = 250.0f;
            settle();
        }

        // Chaos: a click on its tile opens the eight variants and the sequence.
        {
            using hs::ui::ChaosPanel;
            auto& panel = view.chaosPanel();
            view.state().openChaos (true);
            p->edit ([] (Patch& q)
            {
                juce::Random fixed (12);
                q.chaos = Chaos::random (fixed);
                q.layers[0].source.params[sampleP::pitch].mod[sourceChaos1] = 0.05f;
                q.layers[0].effects[0].params[distP::drive].mod[sourceChaos2] = 0.3f;
            });
            view.state().selectLayer (0);
            settle();
            wave.fit();
            settle();
            const auto on = [&] (juce::Point<float> from, juce::Point<float> until, int button = juce::ModifierKeys::leftButtonModifier)
            {
                panel.mouseDown (mouse (panel, from, from, button));
                if (from != until)
                    panel.mouseDrag (mouse (panel, until, from, button));
                panel.mouseUp (mouse (panel, until, from, button));
                settle();
            };
            const auto chaos = [&] { return p->getPatch()->chaos; };
            expect (panel.isVisible() && wave.getBottom() <= panel.getY() && wave.getHeight() > 150, "the chaos panel opens under a smaller waveform");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-chaos.png"));
            on (panel.stepPosition (5, 4), panel.stepPosition (5, 4));
            expect (chaos().steps[5] == 4, "a click sets a bar");
            on (panel.stepPosition (8, 1), panel.stepPosition (12, 1));
            const auto painted = chaos().steps;
            expect (std::all_of (painted.begin() + 8, painted.begin() + 13, [] (auto v) { return v == 1; }), "dragging across paints them all");
            p->undo();
            expect (chaos().steps[5] == 4 && ! std::all_of (chaos().steps.begin() + 8, chaos().steps.begin() + 13, [] (auto v) { return v == 1; }), "in one undo step");
            settle();
            const auto old = chaos().steps;
            on (panel.stepPosition (20, 0), panel.stepPosition (20, 0), juce::ModifierKeys::rightButtonModifier);
            expect (chaos().steps[20] != old[20] && chaos().steps[20] != old[19] && chaos().steps[20] != old[21], "right-click picks another variant that isn't next door");
            panel.showPage (2);
            on (panel.stepPosition (0, 5), panel.stepPosition (0, 5));
            expect (chaos().steps[64] == 5, "pages: the third one starts at bar 65");
            panel.showPage (0);
            on (panel.valuePosition (2, 1, 0.0f), panel.valuePosition (2, 1, -0.5f));
            expect (std::abs (chaos().values[2][1] + 0.5f) < 0.02f, "a variant's value can be dragged (" + juce::String (chaos().values[2][1], 2) + ")");
            const auto before3 = view.state().preview;
            on (panel.numberPosition (3), panel.numberPosition (3));
            expect (p->viewVariant.load() == 3 && view.state().preview != nullptr && view.state().preview != before3 && view.state().preview->left != before3->left, "a click on a number shows that variant's sound");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-chaos2.png"));

            // While the song plays the page turns by itself, and the bar that was used lights up.
            Song song;
            p->setPlayHead (&song);
            song.playing = true;
            song.beat = 40.0;
            play (*p, 512, { { 0, 60, 100 } });
            view.update();
            expect (panel.shownPage() == 1 && p->engine.chaos.step.load() == 40 && p->engine.chaos.usedStep.load() == 40, "while the song plays the page with its place is shown");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-chaos3.png"));
            song.playing = false;
            play (*p, 48000, {});
            p->setPlayHead (nullptr);

            // Assigned by hand: small steps, in semitones.
            {
                const hs::ui::ParamRef pitchRef { layer().source.id, sampleP::pitch };
                const auto& d = defOf (ModuleType::sample).params[sampleP::pitch];
                view.state().assign (pitchRef, sourceChaos2);
                expect (std::abs (d.rangeToUnits (layer().source.params[sampleP::pitch].mod[sourceChaos2]) - 2.0f) < 0.001f, "chaos dropped on the pitch starts at two semitones either way");
                view.state().change (pitchRef, [] (Param& q) { q.mod[sourceChaos2] = 0.0f; });
                settle();
            }

            const auto files = view.wavButton().makeFiles ({}, true);
            bool there = files.size() == Chaos::variants;
            for (auto& f : files)
                there = there && f.existsAsFile();
            expect (there && files[0].getFileName().endsWith (" v1.wav"), "all eight as WAVs at once (" + (files.isEmpty() ? juce::String() : files[0].getFileName()) + " ...)");
            for (auto& f : files)
                f.deleteFile();
            view.state().openChaos (false);
            settle();
            expect (! panel.isVisible() && wave.getHeight() > 300, "and closes again");
            p->edit ([] (Patch& q) { for (int i = 0; i < 3; ++i) q.addLayer (kick()); });
            settle();
            saveSnapshot (*editor, folder.getChildFile ("hitstack-layers.png"));
            p->undo();
            p->viewVariant = 0;
            p->edit ([] (Patch& q)
            {
                q.layers[0].source.params[sampleP::pitch].mod[sourceChaos1] = 0.0f;
                q.layers[0].effects[0].params[distP::drive].mod[sourceChaos2] = 0.0f;
            });
            settle();
            wave.fit();
        }

        // The WAV to drag out is what Play plays, to the bit.
        {
            auto& out = view.wavButton();
            juce::StringArray dragged;
            out.dragFiles = [&] (const juce::StringArray& paths) { dragged.addArray (paths); };
            p->apvts.getParameter ("out")->setValueNotifyingHost (p->apvts.getParameter ("out")->convertTo0to1 (-3.0f));
            out.mouseDown (mouse (out, {}, {}));
            out.mouseUp (mouse (out, {}, {}));
            expect (dragged.isEmpty(), "a click on Drag WAV writes nothing");
            const auto file = out.makeFile ({});
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (file.createInputStream().release(), true));
            bool same = reader != nullptr && reader->usesFloatingPointData && reader->sampleRate == sr;
            if (same)
            {
                Buffer content (2, (int) reader->lengthInSamples);
                reader->read (&content, 0, content.getNumSamples(), 0, true, true);
                auto player = make();
                juce::MemoryBlock state;
                p->getStateInformation (state);
                player->setStateInformation (state.getData(), (int) state.getSize());
                player->audition();
                const auto heard = play (*player, content.getNumSamples() + 4800, {});
                float most = 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < heard.getNumSamples(); ++i)
                        most = std::max (most, std::abs (heard.getSample (ch, i) - (i < content.getNumSamples() ? content.getSample (ch, i) : 0.0f)));
                same = content.getNumSamples() > 1000 && most < 2.0e-5f;
                expect (same, "the WAV is the sound of the Play button (" + file.getFileName() + ", " + juce::String (content.getNumSamples()) + " samples, off by " + juce::String (juce::Decibels::gainToDecibels (most, -200.0f), 0) + " dB)");
            }
            else
                expect (false, "the WAV can be read");
            expect (out.makeFile ({}) == file, "dragging it again gives the same file");
            p->edit ([] (Patch& q) { q.layers[0].volume = -2.0f; });
            const auto second = out.makeFile ({});
            expect (second != file && second.existsAsFile() && file.existsAsFile(), "a changed sound gets a new one, the old one stays");
            file.deleteFile();
            second.deleteFile();
            p->undo();
            p->apvts.getParameter ("out")->setValueNotifyingHost (p->apvts.getParameter ("out")->convertTo0to1 (0.0f));
        }
        view.state().selectLayer (0);
        settle();

        // Draw...: the big display becomes the distortion's curve.
        const auto shaper = layer().effects[2].id;
        view.state().draw (shaper);
        settle();
        const auto pointsBefore = layer().effects[2].shape.size();
        const auto curveAt = wave.curvePosition (0.6f, 0.2f);
        wave.mouseDown (mouse (wave, curveAt, curveAt));
        wave.mouseUp (mouse (wave, curveAt, curveAt));
        const auto shape = layer().effects[2].shape;
        expect (shape.size() == pointsBefore + 1 && std::any_of (shape.begin(), shape.end(), [] (auto& q) { return std::abs (q.x - 0.6f) < 0.01f && std::abs (q.y - 0.2f) < 0.01f; }),
                "drawing the shaper's curve in the big display");
        settle();
        gesture (wave.curvePosition (0.25f, 0.95f), wave.curvePosition (0.75f, 0.05f), juce::ModifierKeys::rightButtonModifier);
        const int inFrame = wave.numSelected();
        gesture (wave.curvePosition (0.6f, 0.2f), wave.curvePosition (0.65f, 0.25f), juce::ModifierKeys::leftButtonModifier);
        const auto shifted = layer().effects[2].shape;
        bool together = inFrame > 0 && shifted.size() == shape.size();
        for (size_t i = 0; together && i < shape.size(); ++i)
            if (shape[i].x > 0.25f && shape[i].x < 0.75f)
                together = std::abs (shifted[i].x - shape[i].x - 0.05f) < 0.01f && std::abs (shifted[i].y - shape[i].y - 0.05f) < 0.01f;
        expect (together, "a drawn curve's points can be moved together too");
        saveSnapshot (*editor, folder.getChildFile ("hitstack-draw.png"));
        view.state().draw (0);

        // An EQ opens there as three points.
        {
            juce::uint32 id = 0;
            p->edit ([&] (Patch& patch) { id = patch.addEffect (0, 99, ModuleType::eq).id; });
            expect (defOf (ModuleType::eq).params[eqP::lowFreq].text (199.769f) == "200 Hz" && defOf (ModuleType::sample).params[sampleP::delay].text (123.456f) == "123 ms",
                    "numbers fit their boxes");
            view.state().draw (id);
            settle();
            const auto eq = [&] { return *p->getPatch()->find (id); };
            const auto value = [&] (int i) { return eq().params[(size_t) i].value; };
            const auto is = [&] (int i, float wanted) { return std::abs (value (i) / wanted - 1.0f) < 0.02f; };
            gesture (wave.eqPosition (100.0f, 0.0f), wave.eqPosition (200.0f, 9.0f), juce::ModifierKeys::leftButtonModifier);
            gesture (wave.eqPosition (800.0f, 0.0f), wave.eqPosition (3000.0f, -12.0f), juce::ModifierKeys::leftButtonModifier);
            gesture (wave.eqPosition (8000.0f, 0.0f), wave.eqPosition (15.0f, 6.0f), juce::ModifierKeys::leftButtonModifier);
            expect (is (eqP::lowFreq, 200.0f) && is (eqP::lowGain, 9.0f) && is (eqP::midFreq, 3000.0f) && is (eqP::midGain, -12.0f)
                    && value (eqP::highFreq) == 1000.0f && is (eqP::highGain, 6.0f), "an EQ's three points set frequency and gain, within the knobs' ranges");
            const auto bell = wave.eqPosition (3000.0f, -12.0f);
            juce::MouseWheelDetails notch { 0.0f, 0.5f, false, false, false };
            wave.mouseWheelMove (mouse (wave, bell, bell), notch);
            settle();
            expect (value (eqP::midQ) > 1.4f, "the wheel makes the middle one narrower (Q " + juce::String (value (eqP::midQ), 2) + ")");
            wave.mouseMove (mouse (wave, bell, bell, 0));
            saveSnapshot (*editor, folder.getChildFile ("hitstack-eq.png"));
            gesture (bell, bell, juce::ModifierKeys::rightButtonModifier);
            expect (value (eqP::midGain) == 0.0f && is (eqP::midFreq, 3000.0f), "right-click takes a point back to 0 dB");
            p->undo();
            expect (is (eqP::midGain, -12.0f), "in one undo step");
            view.state().draw (0);
            p->edit ([&] (Patch& patch) { std::erase_if (patch.layers[0].effects, [id] (auto& m) { return m.id == id; }); });
            settle();
        }

        p->edit ([] (Patch& patch)
        {
            auto& q = patch.layers[0].effects[0].params[distP::drive];
            q.env.points = { { 0.0f, 0.05f, -0.5f }, { 45.0f, 0.7f, 0.4f }, { 140.0f, 0.15f }, { 260.0f, -0.5f } };
            q.env.range = 0.5f;
            q.mod[sourceVelocity] = 0.2f;
            q.mod[0] = -0.1f;
            patch.macroNames[0] = "Punch";
            patch.layers[0].effects[0].params[distP::mix].mod[0] = 0.3f;
        });
        view.state().select ({ p->getPatch()->layers[0].effects[0].id, distP::drive });
        p->apvts.getParameter ("macro1")->setValueNotifyingHost (0.35f);
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-layer1.png"));
        timePainting (wave, "the waveform");
        timePainting (view.chainView(), "the blocks");
        {
            p->edit ([] (Patch& q) { q.layers.clear(); fillLongPatch (q); });
            view.state().selectLayer (0);
            settle();
            wave.fit();
            settle();
            timePainting (wave, "four seconds");
            saveSnapshot (*editor, folder.getChildFile ("hitstack-long.png"));
            p->edit ([] (Patch& q) { q.layers[0].effects[2].params[distP::drive].value = 30.0f; q.layers[0].effects[7].params[ringP::mix].value = 20.0f; });
            view.update();
            const int seen = p->engine.previewCount();
            while (p->engine.previewCount() < seen + 4)
                juce::Thread::sleep (1);
            view.update();
            saveSnapshot (*editor, folder.getChildFile ("hitstack-drawing.png"));
            p->undo();
            p->undo();
            settle();
            view.state().selectLayer (0);
            settle();
            wave.fit();
        }
        view.state().selectLayer (1);
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-layer2.png"));
        view.state().selectLayer (-1);
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-sum.png"));

        // FM: the menu under its title says whose sound it listens to.
        view.state().selectLayer (0);
        settle();
        {
            const auto fm = std::find_if (layer().effects.begin(), layer().effects.end(), [] (auto& m) { return m.type == ModuleType::fm; })->id;
            const auto menuOf = [&]
            {
                for (auto* c : view.chainView().block (fm)->getChildren())
                    if (auto* box = dynamic_cast<juce::ComboBox*> (c))
                        return box;
                return (juce::ComboBox*) nullptr;
            };
            const auto source = [&] { return p->getPatch()->find (fm)->listensTo; };
            const auto wired = source();
            expect (menuOf()->getNumItems() == 3 + numWaves - 1 && menuOf()->getText().startsWith ("3 "), "FM offers Self and the other layers (" + menuOf()->getText() + ")");
            menuOf()->setSelectedId (1, juce::sendNotificationSync);
            settle();
            const bool self = source() == 0;
            menuOf()->setSelectedId (2, juce::sendNotificationSync);
            settle();
            expect (self && source() == p->getPatch()->layers[1].source.id, "its menu sets the source");
            p->edit ([] (Patch& patch) { patch.layers.erase (patch.layers.begin() + 1); });
            settle();
            expect (menuOf()->getNumItems() == 2 + numWaves - 1 && menuOf()->getText() == "(layer is gone)", "a source that is gone is named as such");
            p->undo();
            p->undo();
            p->undo();
            settle();
            expect (source() == wired, "undo brings it back");
            const int layers = (int) p->getPatch()->layers.size();
            menuOf()->setSelectedId (1000 + (int) Wave::triangle, juce::sendNotificationSync);
            settle();
            const auto& made = p->getPatch()->layers.back();
            expect ((int) p->getPatch()->layers.size() == layers + 1 && made.mute && made.sample->wave == Wave::triangle && source() == made.source.id && view.state().layer == 0
                    && menuOf()->getText().contains ("Triangle"), "New wave adds a muted layer and listens to it");
            p->undo();
            settle();
            expect ((int) p->getPatch()->layers.size() == layers && source() == wired, "in one step");
        }

        // A wave: its own block, its own menu, its picture on the strip.
        {
            Wave got = Wave::none;
            hs::ui::WaveMenu menu ([&] (Wave w) { got = w; });
            menu.setLookAndFeel (&view.getLookAndFeel());
            bool every = true;
            for (int i = 1; i < numWaves; ++i)
            {
                menu.tile ((Wave) i)->onClick();
                every = every && got == (Wave) i;
            }
            expect (every, "every wave has its tile");
            saveSnapshot (menu, folder.getChildFile ("hitstack-waves.png"), 2.0f);
            menu.setLookAndFeel (nullptr);

            view.state().addWave (Wave::saw, -1);
            settle();
            const int fresh = view.state().layer;
            const auto wave4 = [&] { return p->getPatch()->layers[(size_t) fresh]; };
            auto* block = view.chainView().block (wave4().source.id);
            juce::ComboBox* box = nullptr;
            for (auto* c : block->getChildren())
                if (auto* b = dynamic_cast<juce::ComboBox*> (c))
                    box = b;
            const auto length = wave4().sample->length();
            const bool saw = box != nullptr && box->getText() == "Saw" && block->showsWave();
            view.waveEditor().fit();
            settle();
            saveSnapshot (*editor, folder.getChildFile ("hitstack-wave.png"));
            box->setSelectedId ((int) Wave::pink, juce::sendNotificationSync);
            settle();
            expect (saw && wave4().sample->wave == Wave::pink && wave4().sample->length() == length, "a wave's block switches it");
            view.state().addWave (Wave::sine, 1);
            settle();
            const auto id = p->getPatch()->layers[1].source.id;
            const bool replaced = view.chainView().block (id) != nullptr && view.chainView().block (id)->showsWave() && p->getPatch()->layers[1].sample->wave == Wave::sine;
            p->undo();
            settle();
            expect (replaced && ! view.chainView().block (id)->showsWave(), "a sample can be replaced by a wave and comes back with undo");
            p->undo();
            p->undo();
            view.state().selectLayer (0);
            settle();
        }

        // Blocks: move the first effect behind the second, remove, undo.
        const auto first = layer().effects[0].id, second = layer().effects[1].id;
        auto* block = view.chainView().block (first);
        auto* other = view.chainView().block (second);
        const auto grab = juce::Point<float> (80.0f, 10.0f);
        const auto target = block->getLocalPoint (other, juce::Point<float> ((float) other->getWidth() - 10.0f, 10.0f));
        block->mouseDown (mouse (*block, grab, grab));
        block->mouseDrag (mouse (*block, target, grab));
        block->mouseUp (mouse (*block, target, grab));
        settle();
        expect (layer().effects[0].id == second && layer().effects[1].id == first, "dragging a block's header changes the order");
        p->edit ([] (Patch& patch) { patch.layers.clear(); });
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-nolayers.png"));
        expect (view.state().layer == -1, "removing every layer leaves the editor usable");
        p->undo();
        settle();
        p->edit ([] (Patch& patch)
        {
            for (int t : { 3, 4, 5, 6, 7, 1, 8, 9, 10 })
                patch.addEffect (0, 99, (ModuleType) t);
            for (int i = 0; i < 4; ++i)
                patch.addLayer (kick());
        });
        settle();
        auto& chain = view.chainView();
        auto* lastBlock = chain.block (layer().effects.back().id);
        expect (chain.scrollRange() > 0.0 && lastBlock->getX() > chain.getWidth(), "a long chain scrolls");
        chain.scrollTo (300.0);
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-full.png"));
        chain.scrollTo (1.0e6);
        expect (lastBlock->getRight() <= chain.getWidth(), "to its last block");
        p->undo();
        settle();
        editor->setSize (HitStackMainView::baseWidth * 6 / 10, HitStackMainView::baseHeight * 6 / 10);
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-small.png"));
    }

    // Hosts close the editor with its window: opened again, it shows what it showed.
    // The Loop button, its panel, the lane above the waveform and what is drawn for later rounds.
    void testLoopPanel (const juce::File& folder)
    {
        std::cout << "Loop panel" << std::endl;
        using Handle = WaveEditor::Handle;
        auto p = make (true);
        p->edit ([] (Patch& patch)
        {
            patch.addLayer (kick());
            patch.addLayer (sine (103.7, 38400));
            patch.layers[0].source.params[sampleP::pitch].env = { { { 0.0f, 0.5f, -0.4f }, { 120.0f, 0.0f }, { 400.0f, -0.2f } }, 0.25f, true };
            patch.addEffect (0, 0, ModuleType::reverb).params[revP::mix].value = 20.0f;
        });
        std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
        auto& view = static_cast<HitStackEditor*> (editor.get())->mainView();
        auto& wave = view.waveEditor();
        auto& panel = view.loopPanel();
        const auto settle = [&] { view.update(); p->engine.waitUntilIdle (20000); view.update(); };
        const auto layer = [&] (int i = 0) { return p->getPatch()->layers[(size_t) i]; };
        const auto value = [&] (int i, int q) { return layer (i).source.params[(size_t) q].value; };
        const auto button = [&] () -> juce::Button&
        {
            for (auto* c : view.chainView().block (layer (view.state().layer).source.id)->getChildren())
                if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && b->getButtonText() == "Loop")
                    return *b;
            jassertfalse;
            return panel.close;
        };
        const auto drag = [&] (juce::Point<float> from, juce::Point<float> to)
        {
            wave.mouseMove (mouse (wave, from, from));
            wave.mouseDown (mouse (wave, from, from));
            wave.mouseDrag (mouse (wave, (from + to) * 0.5f, from));
            wave.mouseDrag (mouse (wave, to, from));
            wave.mouseUp (mouse (wave, to, from));
        };
        view.state().selectLayer (0);
        settle();
        const int high = wave.getHeight();
        button().onClick();
        settle();
        expect (layer().source.choices[sampleP::loop] == loopFull && panel.isVisible() && wave.getHeight() < high && panel.getY() >= wave.getBottom(), "the button switches the loop on and opens the panel");
        expect (value (0, sampleP::loopStart) == 0.0f && std::abs (value (0, sampleP::loopLength) - 400.0f) < 0.1f && p->viewGate() > 1000.0, "all of the sample goes round, and the example note is long enough to see it ("
                + juce::String (p->viewGate(), 0) + " ms)");
        expect (wave.pointPosition (1000.0, 0.0f).x < (float) wave.getWidth(), "which is all in view");
        saveSnapshot (*editor, folder.getChildFile ("hitstack-loop.png"));
        const auto rounds = view.state().preview->traces.turns.size();
        expect (rounds >= 1, "the picture knows its rounds (" + juce::String (rounds) + ")");

        // Sustain keeps what was set by hand; from untouched values it takes the middle.
        drag (wave.handlePosition (Handle::loopEnd), wave.handlePosition (Handle::loopEnd) - juce::Point<float> (60.0f, 0.0f));
        settle();
        const float shorter = value (0, sampleP::loopLength);
        expect (shorter < 390.0f && shorter > 100.0f && value (0, sampleP::loopStart) == 0.0f, "its end can be dragged (" + juce::String (shorter, 1) + " ms)");
        drag (wave.handlePosition (Handle::loopStart), wave.handlePosition (Handle::loopStart) + juce::Point<float> (60.0f, 0.0f));
        settle();
        const float from = value (0, sampleP::loopStart), length = value (0, sampleP::loopLength);
        expect (from > 3.0f && std::abs (from * 4.0f + length - shorter) < 0.5f, "its start as well, the end stays (" + juce::String (from, 1) + " %, " + juce::String (length, 1) + " ms)");
        drag (wave.handlePosition (Handle::loopBar), wave.handlePosition (Handle::loopBar) - juce::Point<float> (300.0f, 0.0f));
        settle();
        expect (value (0, sampleP::loopStart) == 0.0f && std::abs (value (0, sampleP::loopLength) - length) < 0.1f, "and the bar moves it as a whole");
        p->undo();
        settle();
        expect (value (0, sampleP::loopStart) == from, "in one undo step");
        panel.mode.onChange (loopSustain);
        settle();
        expect (layer().source.choices[sampleP::loop] == loopSustain && value (0, sampleP::loopLength) == length, "Sustain keeps the region");
        saveSnapshot (*editor, folder.getChildFile ("hitstack-loop-sustain.png"));

        // The other layer: straight to Sustain with a seam found on the way.
        view.state().selectLayer (1);
        settle();
        expect (panel.mode.getSelected() == loopOff && panel.isVisible(), "the panel follows the layer");
        panel.mode.onChange (loopSustain);
        settle();
        const double cycles = value (1, sampleP::loopLength) * 0.1037;
        expect (std::abs (cycles - std::round (cycles)) < 0.02 && std::abs (value (1, sampleP::loopStart) - 40.0f) < 0.1f, "Sustain takes the middle and whole cycles (" + juce::String (cycles, 3) + ")");
        view.state().change ({ layer (1).source.id, sampleP::loopLength }, [] (Param& q) { q.value = 253.0f; });
        settle();
        panel.seam.onClick();
        settle();
        const double again = value (1, sampleP::loopLength) * 0.1037;
        expect (std::abs (again - std::round (again)) < 0.02 && std::abs (value (1, sampleP::loopLength) - 253.0f) < 10.0f, "Find seam does that again (" + juce::String (again, 3) + ")");
        view.state().setChoice (layer (1).source.id, sampleP::loopSync, 4);
        view.state().change ({ layer (1).source.id, sampleP::loopLength }, [] (Param& q) { q.env = { { { 0.0f, 0.0f }, { 1200.0f, -0.3f } }, 1.0f, true }; });
        view.state().select ({ layer (1).source.id, sampleP::loopLength });
        settle();
        wave.fit();
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-loop-sync.png"));

        // A tone, and the panel's own ways out.
        view.state().setChoice (layer (1).source.id, sampleP::loopSync, 0);
        view.state().change ({ layer (1).source.id, sampleP::loopLength }, [] (Param& q) { q.value = 4.0f; q.env = {}; });
        settle();
        saveSnapshot (*editor, folder.getChildFile ("hitstack-loop-tone.png"));
        panel.close.onClick();
        settle();
        expect (! panel.isVisible() && layer (1).loops(), "x closes the panel, the loop stays");
        button().onClick();
        settle();
        expect (panel.isVisible() && layer (1).loops(), "the button opens it again");
        button().onClick();
        settle();
        expect (! panel.isVisible() && ! layer (1).loops() && value (1, sampleP::loopLength) == 4.0f, "and switches the loop off, the values stay for next time");
        view.state().openLoop (true);
        view.state().openChaos (true);
        settle();
        expect (! panel.isVisible() && view.chaosPanel().isVisible(), "one panel at a time");

        // Backwards the same part goes round.
        view.state().selectLayer (0);
        settle();
        const float before = value (0, sampleP::loopStart), part = value (0, sampleP::loopLength) / 4.0f;
        for (auto* c : view.chainView().block (layer().source.id)->getChildren())
            if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && b->getButtonText() == "Reverse")
                b->onClick();
        settle();
        expect (std::abs (value (0, sampleP::loopStart) - before - part) < 0.01f, "Reverse keeps the loop on its part of the file");
        view.state().selectLayer (-1);
        view.state().openLoop (true);
        settle();
        expect (! panel.isVisible(), "the sum has none");
        juce::MemoryBlock state;
        p->getStateInformation (state);
        auto q = make();
        q->setStateInformation (state.getData(), (int) state.getSize());
        expect (q->getPatch()->layers[0].source.choices[sampleP::loop] == loopSustain && q->getPatch()->layers[0].source.params[sampleP::loopLength].value == value (0, sampleP::loopLength), "projects keep it");
    }

    void testKeptView()
    {
        std::cout << "Kept view" << std::endl;
        auto p = make (true);
        p->edit ([] (Patch& patch)
        {
            fillRichPatch (patch);
            for (int i = 0; i < 9; ++i)
                patch.addEffect (0, 99, ModuleType::filter);
        });
        std::unique_ptr<juce::AudioProcessorEditor> editor;
        HitStackMainView* view = nullptr;
        const auto settle = [&] (HitStackProcessor& h) { view->update(); h.engine.waitUntilIdle (20000); view->update(); };
        const auto open = [&] (HitStackProcessor& h)
        {
            editor.reset (h.createEditor());
            view = &static_cast<HitStackEditor*> (editor.get())->mainView();
            settle (h);
        };
        const auto zoom = [&] (float amount, double ms)
        {
            const auto at = view->waveEditor().pointPosition (ms, 0.0f);
            view->waveEditor().mouseWheelMove (mouse (view->waveEditor(), at, at), { 0.0f, amount, false, false, false });
        };
        const auto span = [&] { return std::make_pair (view->waveEditor().pointPosition (0.0, 0.0f).x, view->waveEditor().pointPosition (100.0, 0.0f).x); };

        open (*p);
        const auto whole = span();
        zoom (1.5f, 60.0);
        const auto first = span();
        view->state().selectLayer (1);
        settle (*p);
        zoom (0.7f, 20.0);
        const auto second = span();
        view->state().selectLayer (0);
        settle (*p);
        const bool layers = first != whole && second != first && span() == first;
        view->state().selectLayer (1);
        settle (*p);
        expect (layers && span() == second, "each layer keeps its zoom");

        view->state().selectLayer (0);
        const auto drive = p->getPatch()->layers[0].effects[0].id;
        view->state().select ({ drive, distP::bias });
        settle (*p);
        view->chainView().scrollTo (300.0);
        view->state().openChaos (true);
        settle (*p);
        const auto same = [&] { return span() == first && view->state().layer == 0 && view->state().selected == hs::ui::ParamRef { drive, distP::bias }
                                    && std::abs (view->chainView().scrolled() - 300.0) < 0.01 && view->state().chaosOpen; };
        const bool before = same();
        editor = nullptr;
        open (*p);
        expect (before && same(), "a window that is opened again shows the same part, control, blocks and panel");

        juce::MemoryBlock saved;
        p->getStateInformation (saved);
        editor = nullptr;
        auto q = make (true);
        q->setStateInformation (saved.getData(), (int) saved.getSize());
        open (*q);
        expect (same(), "so does a project that is opened again");
        view->waveEditor().fit();
        editor = nullptr;
        open (*q);
        const auto fitted = span();
        q->setStateInformation (saved.getData(), (int) saved.getSize());
        settle (*q);
        expect (fitted == whole && same(), "Fit forgets the zoom, and a project loaded under an open window brings its own");
        view->state().selectLayer (1);
        settle (*q);
        expect (span() == second, "with the zoom of its other layers");
        q->edit ([] (Patch& patch) { patch.layers.clear(); });
        settle (*q);
        editor = nullptr;
        open (*q);
        editor = nullptr;
        expect (q->editorView().zooms.empty(), "layers that are gone are forgotten");
    }

    // `--window <seconds>`: the real editor in a real window with sound running, to be used by hand or by xdotool.
    // Prints every change of the patch, so a script can see what a real mouse does.
    void showWindow (double seconds)
    {
        struct Watcher : juce::Timer
        {
            HitStackProcessor& p;
            HitStackEditor& e;
            juce::uint32 end;
            PatchPtr last;
            Watcher (HitStackProcessor& a, HitStackEditor& b, juce::uint32 ms) : p (a), e (b), end (juce::Time::getMillisecondCounter() + ms) { startTimer (15); }
            void timerCallback() override
            {
                if (juce::Time::getMillisecondCounter() > end)
                    juce::MessageManager::getInstance()->stopDispatchLoop();
                const auto now = p.getPatch();
                if (now == last)
                    return;
                last = now;
                const auto ref = e.mainView().state().selected;
                if (const auto* m = now->find (ref.module))
                {
                    const auto& q = m->params[(size_t) ref.param];
                    std::cout << m->def().name << "/" << m->def().params[(size_t) ref.param].name << " = " << q.value << "  points " << q.env.points.size() << "  mods";
                    for (float a : q.mod)
                        std::cout << " " << a;
                    std::cout << std::endl;
                }
            }
        };
        auto p = make (true);
        p->edit (fillRichPatch);
        std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
        editor->setTopLeftPosition (0, 0);
        editor->addToDesktop (0);
        editor->setVisible (true);
        std::atomic<bool> stop { false };
        std::thread audio ([&]
        {
            Buffer block (2, 480);
            for (int i = 0; ! stop; ++i)
            {
                juce::MidiBuffer midi;
                if (i % 50 == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
                p->processBlock (block, midi);
                juce::Thread::sleep (10);
            }
        });
        Watcher watcher (*p, static_cast<HitStackEditor&> (*editor), (juce::uint32) (seconds * 1000.0));
        juce::MessageManager::getInstance()->runDispatchLoop();
        stop = true;
        audio.join();
    }

    // The patch of a real session that pushed the CPU to 100 %: a long allpass chain and a reverb, notes that overlap,
    // and a knob being turned all the time.
    void fillHeavyPatch (Patch& p)
    {
        for (int l = 0; l < 2; ++l)
        {
            p.addLayer (l == 0 ? makeSample (19200, [r = std::make_shared<juce::Random> (3)] (int, int i) { return (r->nextFloat() - 0.5f) * std::exp (-(float) i / 5000.0f); }) : noise (24000));
            if (l == 1)
                continue;
            p.addEffect (0, 99, ModuleType::compressor);
            p.addEffect (0, 99, ModuleType::distortion).params[distP::drive].value = 24.0f;
            p.addEffect (0, 99, ModuleType::eq).params[eqP::lowGain].value = -18.0f;
            p.addEffect (0, 99, ModuleType::control).params[ctrlP::volume].env.points = { { 0.0f, 0.0f }, { 66.0f, 0.05f }, { 317.0f, -1.0f } };
            auto& a = p.addEffect (0, 99, ModuleType::allpass);
            a.params[apP::stages].value = 128.0f;
            a.params[apP::pinch].value = 9.0f;
            a.params[apP::freq].env.points = { { 0.0f, 0.1f }, { 200.0f, 0.0f } };
            p.addEffect (0, 99, ModuleType::reverb);
        }
    }

    void benchmarkHeavy()
    {
        std::cout << "Heavy patch, notes every 176 ms" << std::endl;
        {
            Patch patch;
            fillHeavyPatch (patch);
            const juce::ScopedNoDenormals none;
            for (int only = -1; only < (int) patch.layers[0].effects.size(); ++only)
            {
                auto part = patch;
                part.layers.pop_back();
                for (int i = 0; i < (int) part.layers[0].effects.size(); ++i)
                    part.layers[0].effects[(size_t) i].on = only < 0 || i == only;
                HitRenderer r (part, sr);
                HitKey key;
                key.note = 60;
                r.start (key.input (part));
                std::vector<float> a (4096), b (4096);
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                int length = 0;
                while (! r.finished())
                {
                    r.render (a.data(), b.data(), 4096);
                    length += 4096;
                }
                const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
                std::cout << "  " << (only < 0 ? "whole layer" : part.layers[0].effects[(size_t) only].def().name) << ": " << juce::String (length / sr, 2) << " s of sound in "
                          << juce::String (ms, 1) << " ms (" << juce::String (ms / (length / sr) / 10.0, 2) << " % of a core)" << std::endl;
            }
        }
        for (int mode = 0; mode < 4; ++mode)
        {
            auto p = make (true);
            p->engine.setRepeatsNeeded (2);
            p->engine.setLoadLimit (0.5f);
            p->edit (fillHeavyPatch);
            std::atomic<bool> stop { false };
            std::vector<double> times;
            std::atomic<int> live { 0 };
            std::thread audio ([&]
            {
                Buffer block (2, 480);
                auto next = std::chrono::steady_clock::now();
                for (int i = 0; ! stop; ++i)
                {
                    juce::MidiBuffer midi;
                    if (i * 480 % 8448 < 480)
                        midi.addEvent (juce::MidiMessage::noteOn (1, mode == 1 ? 48 + i / 17 % 24 : 60, (juce::uint8) 100), 0);
                    if (mode == 3)
                        p->apvts.getParameter ("macro1")->setValueNotifyingHost ((float) (i % 100) / 100.0f);
                    const auto t0 = juce::Time::getHighResolutionTicks();
                    p->processBlock (block, midi);
                    times.push_back (juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0) / 0.01 * 100.0);
                    live = std::max (live.load(), p->engine.stats().liveVoices);
                    next += std::chrono::milliseconds (10);
                    std::this_thread::sleep_until (next);
                }
            });
            if (mode == 3)
                p->edit ([] (Patch& patch) { patch.layers[0].effects[1].params[distP::drive].mod[0] = 0.2f; });
            const auto end = juce::Time::getMillisecondCounter() + 8000;
            int previews = p->engine.previewCount(), steps = 0;
            double editing = 0.0;
            for (int i = 0; juce::Time::getMillisecondCounter() < end; ++i)
            {
                if (mode == 2)
                {
                    const auto t0 = juce::Time::getMillisecondCounterHiRes();
                    p->edit ([i] (Patch& patch) { patch.layers[0].effects[3].params[ctrlP::volume].value = -6.0f + (float) (i % 100) * 0.05f; }, "drag");
                    p->engine.requestPreview (p->getPatch(), 0, p->viewHit(), 400.0);
                    editing += juce::Time::getMillisecondCounterHiRes() - t0;
                    ++steps;
                }
                juce::Thread::sleep (16);
            }
            stop = true;
            audio.join();
            auto sorted = times;
            std::sort (sorted.begin(), sorted.end());
            double sum = 0.0;
            int late = 0;
            for (double t : times)
            {
                sum += t;
                late += t > 100.0 ? 1 : 0;
            }
            const char* names[] { "same note          ", "24 different notes ", "turning a knob     ", "moving a macro     " };
            std::cout << "  " << names[mode] << ": audio thread " << juce::String (sum / (double) times.size(), 1) << " %, 99 % of blocks under " << juce::String (sorted[sorted.size() * 99 / 100], 0)
                      << " %, worst " << juce::String (sorted.back(), 0) << " %, " << late << " of " << times.size() << " too late, up to " << live.load() << " live voices";
            if (mode == 2)
                std::cout << ", picture " << juce::String ((p->engine.previewCount() - previews) / 8.0, 1) << " per second, one step " << juce::String (editing / steps, 2) << " ms";
            std::cout << std::endl;
        }
    }

    // What instances cost in memory: malloc'd bytes, not what the system happens to keep around.
   #if JUCE_LINUX
    double megabytes() { const auto m = mallinfo2(); return (double) (m.uordblks + m.hblkhd) / 1048576.0; }
   #else
    double megabytes() { return 0.0; }
   #endif

    void benchmarkMemory()
    {
        std::cout << "Memory per instance, MB" << std::endl;
        make (true);   // tables and the like, once per process
        const auto measure = [] (const char* what, const std::function<void (Patch&)>& fill, int notes)
        {
            const double before = megabytes();
            std::vector<std::unique_ptr<HitStackProcessor>> many;
            for (int i = 0; i < 4; ++i)
            {
                auto& p = *many.emplace_back (make (true));
                p.engine.setTrimming (true);
                p.edit (fill);
            }
            const double idle = (megabytes() - before) / 4.0;
            for (auto& p : many)
                for (int n = 0; n < notes; ++n)
                    for (int twice = 0; twice < 2; ++twice)
                        play (*p, 480, { { 0, 60 + n, 100 } });
            for (auto& p : many)
            {
                play (*p, 480000, {});
                p->engine.waitUntilIdle (120000);
                juce::Thread::sleep (30);
            }
            const double full = (megabytes() - before) / 4.0;
            std::cout << "  " << what << ": " << juce::String (idle, 1) << " with the patch loaded, " << juce::String (full, 1) << " with its hits rendered ("
                      << many[0]->engine.stats().stored << " hits, " << juce::String ((double) many[0]->engine.stats().bytes / 1048576.0, 1) << " MB)" << std::endl;
        };
        // Twenty instances of different one-shots with eight variants each, two notes each.
        {
            const double before = megabytes();
            std::vector<std::unique_ptr<HitStackProcessor>> many;
            for (int i = 0; i < 20; ++i)
            {
                many.push_back (make (true));
                many.back()->engine.setTrimming (true);
                many.back()->edit ([&] (Patch& p) { fillHatPatch (p); p.layers[0].source.params[sampleP::length].value = 100.0f + (float) i; });
                for (int n = 0; n < 4; ++n)
                    play (*many.back(), 24000, { { 0, 60 + n % 2, 100 } });
            }
            for (auto& p : many)
            {
                play (*p, 480000, {});
                p->engine.waitUntilIdle (120000);
            }
            std::cout << "  twenty instances, 2 notes x 8 variants each: " << juce::String (megabytes() - before, 1) << " MB together, renders "
                      << juce::String ((double) many[0]->engine.memoryOfAll() / 1048576.0, 1) << " MB" << std::endl;
        }
        measure ("empty                   ", [] (Patch&) {}, 0);
        measure ("hi-hat, chaos           ", fillHatPatch, 1);
        measure ("hi-hat, chaos, 24 notes ", fillHatPatch, 24);
        measure ("4 s, eight blocks       ", fillLongPatch, 1);
        measure ("4 s, chaos              ", [] (Patch& p) { fillLongPatch (p); p.layers[0].effects[2].params[distP::drive].mod[sourceChaos1] = 0.1f; }, 1);
    }

    // The picture of a long sound from every sample, every second and every fourth one.
    void benchmarkStrides()
    {
        for (int kind = 0; kind < 3; ++kind)
        {
            Patch patch;
            fillLongPatch (patch);
            if (kind == 1)
                patch.layers[0].effects.clear();
            if (kind == 2)
            {
                patch.layers[0].effects.clear();
                auto& f = patch.addEffect (0, 0, ModuleType::filter);
                f.choices[filtP::shape] = 2;
                f.params[filtP::cutoff].value = 9000.0f;
            }
            PreviewJob job;
            job.patch = std::make_shared<const Patch> (patch);
            job.layer = 0;
            job.input = HitKey {}.input (patch);
            job.visibleMs = 4000.0;
            PreviewMaker exact;
            exact.begin (job, sr, false);
            while (! exact.step (1000.0)) {}
            const auto real = exact.picture();
            for (int n : { 1, 2, 4 })
            {
                PreviewMaker m;
                m.maxStride = n;
                m.begin (job, sr, true);
                while (! m.step (1000.0)) {}
                m.begin (job, sr, true);
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                while (! m.step (1000.0)) {}
                const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
                const auto p = m.picture();
                double error = 0.0, whole = 0.0;
                for (size_t c = 0; c < 1000; ++c)
                {
                    const size_t from = c * 192, to = from + 192;
                    float a = 0.0f, b = 0.0f;
                    for (size_t i = from; i < to; ++i)
                    {
                        a = std::max (a, i < real->left.size() ? std::abs (real->left[i]) : 0.0f);
                        b = std::max (b, i < p->left.size() ? std::abs (p->left[i]) : 0.0f);
                    }
                    error += std::abs (a - b);
                    whole += a;
                }
                std::cout << "  sound " << kind << ", one of " << m.stride() << ": " << juce::String (ms, 1) << " ms, columns off by " << juce::String (100.0 * error / whole, 1) << " %" << std::endl;
            }
        }
    }

    void benchmarkPicture()
    {
        benchmarkStrides();
        Patch patch;
        fillLongPatch (patch);
        const juce::ScopedNoDenormals none;
        std::vector<float> x (4096), y (4096);
        std::cout << "Four seconds of sound" << std::endl;
        for (int only = -2; only < 9; ++only)
        {
            auto part = patch;
            for (int i = 0; i < 8; ++i)
                part.layers[0].effects[(size_t) i].on = only == -1 || only == 8 || i == only;
            if (only == 8)
                for (auto& m : part.layers[0].effects)
                    m.params[0].env = { { { 0.0f, 0.0f, 0.3f }, { 500.0f, 0.1f }, { 4000.0f, 0.0f } }, 1.0f, true };
            HitRenderer r (part, sr, 0);
            HitKey key;
            double ms = 1.0e9;
            int length = 0;
            for (int times = 0; times < 3; ++times)
            {
                r.start (key.input (part));
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                for (length = 0; ! r.finished(); length += 4096)
                    r.render (x.data(), y.data(), 4096);
                ms = std::min (ms, juce::Time::getMillisecondCounterHiRes() - t0);
            }
            if (only >= -1)
            {
                HitRenderer rough (part, sr, 0, true);
                rough.start (key.input (part));
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                while (! rough.finished())
                    rough.render (x.data(), y.data(), 4096);
                std::cout << "  draft " << juce::String (juce::Time::getMillisecondCounterHiRes() - t0, 1) << " ms,";
            }
            std::cout << "  " << (only == -2 ? "sample alone" : only == -1 ? "everything" : only == 8 ? "everything, eight envelopes" : part.layers[0].effects[(size_t) only].def().name) << ": " << juce::String (ms, 1) << " ms for " << juce::String (length / sr, 1) << " s" << std::endl;
        }
    }

    void benchmarkTurning()
    {
       #if ! JUCE_WINDOWS
        std::cout << "Hi-hat in sixteenths at 120 BPM while a knob is turned for 6 s (all in % of one core)" << std::endl;
        {
            Patch patch;
            fillHatPatch (patch);
            const juce::ScopedNoDenormals none;
            for (int only = -1; only < 5; ++only)
            {
                auto part = patch;
                for (int i = 0; i < 5; ++i)
                    part.layers[0].effects[(size_t) i].on = only < 0 || i == only;
                double ms = 0.0;
                int length = 0;
                HitRenderer r (part, sr);
                HitKey key;
                std::vector<float> x (4096), y (4096);
                for (int times = 0; times < 20; ++times)
                {
                    r.start (key.input (part));
                    const auto t0 = juce::Time::getMillisecondCounterHiRes();
                    for (length = 0; ! r.finished(); length += 4096)
                        r.render (x.data(), y.data(), 4096);
                    ms += (juce::Time::getMillisecondCounterHiRes() - t0) / 20.0;
                }
                std::cout << "  " << (only < 0 ? "whole hit" : part.layers[0].effects[(size_t) only].def().name) << ": " << juce::String (length / sr, 2) << " s in " << juce::String (ms, 2) << " ms" << std::endl;
            }
        }
        for (int block : { 0, 2, 4 })
        {
            auto p = make (true);
            p->edit (fillHatPatch);
            const auto picture = [&]
            {
                const int count = p->engine.previewCount();
                p->engine.requestPreview (p->getPatch(), 0, p->viewHit(), 1.0e9);
                p->engine.waitUntilIdle (5000);
                return p->engine.previewCount() - count;
            };
            picture();
            const auto cpuNow = [] { timespec t; clock_gettime (CLOCK_PROCESS_CPUTIME_ID, &t); return (double) t.tv_sec * 1000.0 + 1.0e-6 * (double) t.tv_nsec; };
            double spent = 0.0;
            for (int i = 0; i < 30; ++i)
            {
                p->edit ([&, b = (size_t) block] (Patch& patch) { patch.layers[0].effects[b].params[block == 4 ? (size_t) ctrlP::pan : 0].value = 10.0f + (float) i * 0.1f; }, "drag");
                const double t0 = cpuNow();
                picture();
                if (i >= 5)
                    spent += (cpuNow() - t0) / 25.0;
            }
            std::cout << "  a picture while block " << block + 1 << " is turned: " << juce::String (spent, 2) << " ms" << std::endl;
        }
        const auto cpu = [] (clockid_t c) { timespec t; clock_gettime (c, &t); return (double) t.tv_sec + 1.0e-9 * (double) t.tv_nsec; };
        for (int longSound = 0; longSound < 2; ++longSound)
        {
        if (longSound == 1)
            std::cout << "The same with four seconds through eight blocks" << std::endl;
        const std::pair<const char*, int> cases[] { { "nothing turned    ", -1 }, { "random velocities ", -2 }, { "velocity pattern  ", -3 }, { "Pan (last block)  ", 4 }, { "Drive (middle)    ", 2 }, { "Erode (first)     ", 0 }, { "Erode, song stopped", 10 } };
        for (auto& [name, which] : cases)
        {
            const int block = which % 10;
            const bool stopped = which == 10;
            Song song;
            auto p = make (true);
            p->engine.setRepeatsNeeded (2);
            p->engine.setLoadLimit (0.5f);
            p->setPlayHead (&song);
            p->edit (longSound == 1 ? fillLongPatch : fillHatPatch);
            if (longSound == 1 && block <= -2)
                continue;
            if (block <= -2)
                p->edit ([] (Patch& patch) { patch.layers[0].effects[0].params[erodeP::amount].mod[sourceVelocity] = 0.3f; });
            std::atomic<bool> stop { false }, counting { false };
            double audioCpu = 0.0;
            std::vector<double> times;
            std::thread audio ([&]
            {
                Buffer buffer (2, 480);
                juce::Random random (3);
                song.playing = ! stopped;
                auto next = std::chrono::steady_clock::now();
                for (int i = 0; ! stop; ++i)
                {
                    song.beat = i * 0.02;
                    juce::MidiBuffer midi;
                    if (const int at = i * 480 % 6000; at < 480 && ! stopped)
                        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) (longSound == 1 ? (i * 480 / 6000 % 16 == 0 ? 100 : 0) : block == -2 ? 1 + random.nextInt (127) : block == -3 ? 60 + 20 * (i * 480 / 6000 % 4) : 100)), 0);
                    const auto c0 = cpu (CLOCK_THREAD_CPUTIME_ID);
                    p->processBlock (buffer, midi);
                    const double spent = cpu (CLOCK_THREAD_CPUTIME_ID) - c0;
                    if (counting)
                    {
                        audioCpu += spent;
                        times.push_back (spent / 0.01 * 100.0);
                    }
                    next += std::chrono::milliseconds (10);
                    std::this_thread::sleep_until (next);
                }
            });
            juce::Thread::sleep (3000);
            const double process0 = cpu (CLOCK_PROCESS_CPUTIME_ID), mine0 = cpu (CLOCK_THREAD_CPUTIME_ID);
            const int pictures0 = p->engine.previewCount(), passes0 = p->engine.previewPasses();
            counting = true;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            for (int i = 0; juce::Time::getMillisecondCounterHiRes() - t0 < 6000.0; ++i)
            {
                if (block >= 0)
                {
                    p->edit ([&, b = (size_t) block] (Patch& patch)
                    {
                        const int param = longSound == 0 && block == 4 ? (int) ctrlP::pan : 0;
                        patch.layers[0].effects[b].params[(size_t) param].value = 10.0f + 8.0f * std::sin ((float) i * 0.1f);
                    }, "drag");
                    p->engine.requestPreview (p->getPatch(), 0, p->viewHit(), longSound == 1 ? 4500.0 : 210.0);
                }
                juce::Thread::sleep (16);
            }
            counting = false;
            const double seconds = (juce::Time::getMillisecondCounterHiRes() - t0) * 0.001;
            const double mine = cpu (CLOCK_THREAD_CPUTIME_ID) - mine0, all = cpu (CLOCK_PROCESS_CPUTIME_ID) - process0;
            stop = true;
            audio.join();
            p->setPlayHead (nullptr);
            std::sort (times.begin(), times.end());
            const auto percent = [seconds] (double s) { return juce::String (100.0 * s / seconds, 1); };
            std::cout << "  " << name << ": all " << percent (all) << " = audio " << percent (audioCpu) << " (99 % of blocks under " << juce::String (times[times.size() * 99 / 100], 1) << ") + background "
                      << percent (all - audioCpu - mine) << " + editing " << percent (mine) << "; " << juce::String ((p->engine.previewCount() - pictures0) / seconds, 0) << " pictures/s, whole sound " << juce::String ((p->engine.previewPasses() - passes0) / seconds, 1) << " times/s" << std::endl;
        }
        }
       #endif
    }

    void benchmark()
    {
        std::cout << "CPU (one core, 48 kHz, 256-sample blocks)" << std::endl;
        const auto measure = [] (HitStackProcessor& p, const char* what, int notes)
        {
            constexpr int blocks = 1500;
            Buffer block (2, 256);
            double worst = 0.0;
            const auto t0 = juce::Time::getHighResolutionTicks();
            for (int b = 0; b < blocks; ++b)
            {
                juce::MidiBuffer midi;
                if (b % 94 == 0)
                    for (int n = 0; n < notes; ++n)
                        midi.addEvent (juce::MidiMessage::noteOn (1, 60 + n, (juce::uint8) 100), 0);
                const auto t = juce::Time::getHighResolutionTicks();
                p.processBlock (block, midi);
                worst = std::max (worst, juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t));
            }
            const double spent = juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);
            std::cout << "  " << what << ": " << juce::String (100.0 * spent / (blocks * 256 / sr), 3) << " %, worst block "
                      << juce::String (100.0 * worst / (256 / sr), 1) << " %" << std::endl;
        };
        {
            auto p = make (false);
            p->edit (fillRichPatch);
            measure (*p, "rich patch, always live   ", 1);
        }
        for (float stages : { 30.0f, 128.0f })
        {
            auto p = make (false);
            p->edit ([=] (Patch& patch) { patch.addLayer (kick()); patch.addEffect (0, 0, ModuleType::allpass).params[apP::stages].value = stages; });
            measure (*p, stages > 100.0f ? "Allpass, 128 stages       " : "Allpass, 30 stages        ", 1);
        }
        const char* modes[] { "Tape, +5 st               ", "Clean, 150 %, +5 st       ", "Smooth, 150 %, +5 st      ", "Grains short, 150 %, +5 st", "Grains long, 150 %, +5 st " };
        for (int mode = 0; mode < 5; ++mode)
        {
            auto p = make (false);
            p->edit ([=] (Patch& patch)
            {
                auto& s = patch.addLayer (noise (48000)).source;
                s.choices[sampleP::stretch] = mode;
                s.params[sampleP::length].value = 150.0f;
                s.params[sampleP::pitch].value = 5.0f;
            });
            measure (*p, modes[mode], 1);
        }
        for (auto t : { ModuleType::ringMod, ModuleType::erode })
        {
            auto p = make (false);
            p->edit ([=] (Patch& patch) { patch.addLayer (kick()); patch.addEffect (0, 0, t); });
            measure (*p, t == ModuleType::erode ? "Erode                     " : "Ring Mod                  ", 1);
        }
        {
            auto p = make (true);
            p->edit (fillRichPatch);
            Buffer block (2, 256);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            p->processBlock (block, midi);
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            p->engine.waitUntilIdle (10000);
            std::cout << "  one background render took about " << juce::String (juce::Time::getMillisecondCounterHiRes() - t0, 1) << " ms" << std::endl;
            measure (*p, "rich patch, stored        ", 1);
        }
        {
            auto p = make (true);
            p->edit ([] (Patch& patch) { patch.addLayer (kick()); });
            measure (*p, "one plain sample, stored  ", 1);
        }
        {
            auto p = make (false);
            p->edit (fillRichPatch);
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            for (int i = 0; i < 100; ++i)
                p->edit ([i] (Patch& patch) { patch.layers[0].source.params[0].value = (float) i * 0.1f; }, "x");
            std::cout << "  one knob step (message thread): " << juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 100.0, 2) << " ms" << std::endl;
        }
    }
}

int main (int argc, char* argv[])
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const juce::StringArray args (argv + 1, argc - 1);

    if (args.contains ("--stress"))   // the threading test alone, for a thread-sanitizer build
    {
        testLoadLimit();
        testStress();
        return failures == 0 ? 0 : 1;
    }

    if (args.contains ("--looping"))
    {
        testLooping();
        benchLooping();
        return failures;
    }
    if (args.contains ("--bench-memory"))
    {
        benchmarkMemory();
        return 0;
    }
    if (args.contains ("--bench-picture"))
    {
        benchmarkPicture();
        return 0;
    }
    if (args.contains ("--bench-turn"))
    {
        benchmarkTurning();
        return 0;
    }
    if (args.contains ("--bench-heavy"))
    {
        benchmarkHeavy();
        return 0;
    }

    if (args.contains ("--bench"))
    {
        benchmark();
        return 0;
    }

    if (const int at = args.indexOf ("--window"); at >= 0)
    {
        showWindow (args[at + 1].getDoubleValue());
        return 0;
    }

    if (const int at = args.indexOf ("--fuzz"); at >= 0)
    {
        testExtremes (args[at + 1].getIntValue(), args[at + 2].getIntValue());
        return failures == 0 ? 0 : 1;
    }

    if (args.contains ("--loop-gui"))
    {
        testLoopPanel (juce::File::getCurrentWorkingDirectory());
        return failures;
    }
    if (args.contains ("--gui-only"))
    {
        testGui (juce::File::getCurrentWorkingDirectory());
        testLoopPanel (juce::File::getCurrentWorkingDirectory());
        testKeptView();
        return failures == 0 ? 0 : 1;
    }

    testPlayback();
    testEnvelopes();
    testSamplePart();
    testStretch();
    testAdsr();
    testChaos();
    testMemory();
    testTurning();
    testEffects();
    testCreative();
    testListening();
    testWaves();
    testLooping();
    testMovingMacros();
    testMidi();
    testState();
    testExtremes();
    testLoadLimit();
    testStress();

    if (! args.contains ("--no-gui"))
    {
        const int snapshotIndex = args.indexOf ("--snapshot");
        testGui (snapshotIndex >= 0 && snapshotIndex + 1 < args.size() ? juce::File (args[snapshotIndex + 1])
                                                                       : juce::File::getCurrentWorkingDirectory());
        testLoopPanel (juce::File::getCurrentWorkingDirectory());
        testKeptView();
    }

    std::cout << (failures == 0 ? "All tests passed" : juce::String (failures) + " test(s) failed") << std::endl;
    return failures == 0 ? 0 : 1;
}
