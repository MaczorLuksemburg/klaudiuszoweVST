#include "Patch.h"

#include <cmath>

namespace hs
{
    juce::String sourceName (int source)
    {
        if (source == sourceVelocity) return "Velocity";
        if (source == sourceKey)      return "Key";
        return "Macro " + juce::String (source + 1);
    }

    //==============================================================================
    float ParamDef::toNorm (float v) const
    {
        v = juce::jlimit (min, max, v);
        switch (scale)
        {
            case Scale::log:   return std::log (v / min) / std::log (max / min);
            case Scale::cubic: return std::cbrt ((v - min) / (max - min));
            case Scale::linear: break;
        }
        return (v - min) / (max - min);
    }

    float ParamDef::fromNorm (float n) const
    {
        n = juce::jlimit (0.0f, 1.0f, n);
        switch (scale)
        {
            case Scale::log:   return min * std::exp (n * std::log (max / min));
            case Scale::cubic: return min + (max - min) * n * n * n;
            case Scale::linear: break;
        }
        return min + (max - min) * n;
    }

    juce::String ParamDef::text (float v) const
    {
        const auto sign = [] (float x) { return x > 0.0f ? "+" : ""; };
        switch (unit)
        {
            case Unit::semitones: return sign (v) + juce::String (v, 2) + " st";
            case Unit::dB:        return v <= -59.95f ? juce::String ("-inf") : sign (v) + juce::String (v, 1) + " dB";
            case Unit::percent:   return juce::String (v, std::abs (max - min) <= 100.0f ? 1 : 0) + " %";
            case Unit::ms:        return juce::String (v, v < 10.0f ? 2 : v < 100.0f ? 1 : 0) + " ms";
            case Unit::seconds:   return juce::String (v, 2) + " s";
            case Unit::hz:        return v >= 1000.0f ? juce::String (v / 1000.0f, 2) + " kHz" : juce::String (v, 0) + " Hz";
            case Unit::ratio:     return juce::String (v, 1) + ":1";
            case Unit::pan:       return std::abs (v) < 0.5f ? juce::String ("C")
                                                             : juce::String (std::abs (v), 0) + (v < 0.0f ? " L" : " R");
            case Unit::plain:     break;
        }
        return juce::String (v, 2);
    }

    float ParamDef::parse (const juce::String& s) const
    {
        const auto t = s.trim().toLowerCase();
        if (t.startsWith ("-inf"))
            return min;
        float v = t.getFloatValue();
        if (unit == Unit::hz && t.contains ("k"))
            v *= 1000.0f;
        if (unit == Unit::pan && t.contains ("l"))
            v = -std::abs (v);
        return juce::jlimit (min, max, v);
    }

    //==============================================================================
    const ModuleDef& defOf (ModuleType type)
    {
        using S = Scale;
        using U = Unit;
        static const std::array<ModuleDef, (size_t) ModuleType::numTypes> defs
        {{
            { "sample", "Sample", "Where the sound starts: pitch, level into the effects, start delay and trim",
              { { "pitch",   "Pitch",    -48.0f, 48.0f,   0.0f,   S::linear, U::semitones, true,  "Pitch in semitones, resampled: lower is also longer" },
                { "gain",    "Gain",     -48.0f, 24.0f,   0.0f,   S::linear, U::dB,        true,  "Level into the effects (how hard distortion and compressors are hit)" },
                { "delay",   "Delay",      0.0f, 2000.0f, 0.0f,   S::cubic,  U::ms,        false, "Start delay of this layer (added to the note value next to it)" },
                { "start",   "Start",      0.0f, 100.0f,  0.0f,   S::linear, U::percent,   false, "Where in the file playback starts" },
                { "end",     "End",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   false, "Where in the file playback ends" },
                { "fadein",  "Fade In",    0.0f, 500.0f,  0.0f,   S::cubic,  U::ms,        false, "Fade at the start" },
                { "fadeout", "Fade Out",   0.0f, 500.0f,  0.0f,   S::cubic,  U::ms,        false, "Fade before the end point" } },
              { { "reverse",  "Direction", { "Forward", "Reverse" }, 0 },
                { "keytrack", "Pitch follows notes", { "Fixed", "Keys" }, 1 },
                { "sync",     "Delay by note value", { "Free", "+1/64", "+1/32", "+1/16T", "+1/16", "+1/8T", "+1/8", "+1/4" }, 0 } },
              4 },
            { "output", "Output", "Where the sound ends: level, position and width after all effects",
              { { "volume",  "Volume",   -60.0f, 12.0f,   0.0f,   S::linear, U::dB,        true,  "Level after the effects" },
                { "pan",     "Pan",     -100.0f, 100.0f,  0.0f,   S::linear, U::pan,       true,  "Left / right balance" },
                { "width",   "Width",      0.0f, 200.0f,  100.0f, S::linear, U::percent,   true,  "Stereo width: 0 % is mono" } },
              { { "polarity", "Polarity", { "+", "-" }, 0 } },
              2 },
            { "distortion", "Distortion", "Waveshaper, 4x oversampled. Draw mode: make your own curve",
              { { "drive",   "Drive",      0.0f, 48.0f,   12.0f,  S::linear, U::dB,        true,  "Gain into the shaper" },
                { "bias",    "Bias",    -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Pushes the wave off centre: even harmonics" },
                { "lowkeep", "Low Keep",  20.0f, 1000.0f, 20.0f,  S::log,    U::hz,        true,  "Everything below this stays clean (20 Hz = off)" },
                { "tone",    "Tone",     500.0f, 20000.0f, 20000.0f, S::log, U::hz,        true,  "Low-pass after the shaper (20 kHz = off)" },
                { "out",     "Out",      -36.0f, 12.0f,   0.0f,   S::linear, U::dB,        true,  "Level of the distorted signal" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / distorted" } },
              { { "mode", "Shape", { "Soft", "Hard", "Fold", "Draw" }, 0 } },
              3 },
            { "compressor", "Compressor", "Peak compressor. Lookahead costs no latency: the hit is known in advance",
              { { "threshold", "Threshold", -60.0f, 0.0f,  -18.0f, S::linear, U::dB,       true,  "Level where compression starts" },
                { "ratio",   "Ratio",      1.0f, 30.0f,   4.0f,   S::log,    U::ratio,     true,  "How hard it compresses" },
                { "attack",  "Attack",    0.05f, 200.0f,  5.0f,   S::log,    U::ms,        true,  "Longer lets the transient through" },
                { "release", "Release",    2.0f, 1000.0f, 80.0f,  S::log,    U::ms,        true,  "How fast the gain comes back" },
                { "makeup",  "Makeup",     0.0f, 36.0f,   0.0f,   S::linear, U::dB,        true,  "Gain after compression" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / compressed" } },
              { { "lookahead", "Lookahead", { "0 ms", "2 ms", "8 ms" }, 0 } },
              3 },
            { "filter", "Filter", "Sweepable filter, exact to the sample even on fast envelopes",
              { { "cutoff",  "Cutoff",    20.0f, 20000.0f, 2000.0f, S::log,  U::hz,        true,  "Filter frequency" },
                { "reso",    "Reso",       0.0f, 100.0f,  10.0f,  S::linear, U::percent,   true,  "Resonance" },
                { "spread",  "Spread",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Moves left and right apart, up to an octave each way" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / filtered" } },
              { { "type",  "Type",  { "Low-pass", "High-pass", "Band-pass", "Notch" }, 0 },
                { "slope", "Slope", { "12", "24" }, 1 } },
              2 },
            { "eq", "EQ", "Low shelf, bell and high shelf",
              { { "lowfreq",  "Low",      20.0f, 1000.0f, 100.0f, S::log,    U::hz,        true,  "Low shelf frequency" },
                { "lowgain",  "Low Gain", -24.0f, 24.0f,  0.0f,   S::linear, U::dB,        true,  "Low shelf gain" },
                { "midfreq",  "Mid",      50.0f, 15000.0f, 800.0f, S::log,   U::hz,        true,  "Bell frequency" },
                { "midgain",  "Mid Gain", -24.0f, 24.0f,  0.0f,   S::linear, U::dB,        true,  "Bell gain" },
                { "midq",     "Mid Q",     0.2f, 20.0f,   1.0f,   S::log,    U::plain,     true,  "Bell width: higher is narrower" },
                { "highfreq", "High",   1000.0f, 20000.0f, 8000.0f, S::log,  U::hz,        true,  "High shelf frequency" },
                { "highgain", "High Gain", -24.0f, 24.0f, 0.0f,   S::linear, U::dB,        true,  "High shelf gain" } },
              {},
              4 },
            { "transient", "Transient", "Turns the attack and the body up or down, whatever the level",
              { { "attack",  "Attack",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Attack: up to 15 dB either way" },
                { "sustain", "Sustain", -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Body and tail: up to 15 dB either way" },
                { "speed",   "Speed",      2.0f, 100.0f,  15.0f,  S::log,    U::ms,        false, "How long the attack is" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / shaped" } },
              {},
              2 },
            { "reverb", "Reverb", "Dense stereo reverb",
              { { "size",    "Size",       5.0f, 100.0f,  40.0f,  S::linear, U::percent,   false, "Room size" },
                { "decay",   "Decay",      0.1f, 10.0f,   0.8f,   S::log,    U::seconds,   true,  "Time to fall by 60 dB" },
                { "predelay","Pre-delay",  0.0f, 200.0f,  0.0f,   S::cubic,  U::ms,        false, "Gap before the reverb" },
                { "damp",    "Damp",     500.0f, 20000.0f, 7000.0f, S::log,  U::hz,        true,  "Highs above this die faster" },
                { "lowcut",  "Low Cut",   20.0f, 1000.0f, 120.0f, S::log,    U::hz,        true,  "Keeps lows out of the reverb" },
                { "width",   "Width",      0.0f, 150.0f,  100.0f, S::linear, U::percent,   true,  "Stereo width of the reverb" },
                { "mix",     "Mix",        0.0f, 100.0f,  25.0f,  S::linear, U::percent,   true,  "At 50 % dry and reverb are both at full level" } },
              {},
              4 }
        }};
        return defs[(size_t) type];
    }

    //==============================================================================
    static float bend (float x, float curve)
    {
        if (std::abs (curve) < 0.001f)
            return x;
        const float k = curve * 8.0f;
        return (std::exp (k * x) - 1.0f) / (std::exp (k) - 1.0f);
    }

    float Envelope::offsetAt (float ms) const
    {
        if (points.empty())
            return 0.0f;
        if (ms < points.front().ms)
            return points.front().offset;
        for (size_t i = points.size(); i-- > 0;)
        {
            if (ms < points[i].ms)
                continue;
            if (i + 1 == points.size())
                return points[i].offset;
            const auto& a = points[i];
            const auto& b = points[i + 1];
            return a.offset + (b.offset - a.offset) * bend ((ms - a.ms) / (b.ms - a.ms), a.curve);
        }
        return points.front().offset;
    }

    float modulatedNorm (const ParamDef& d, const Param& p, const SourceValues& sources)
    {
        float n = d.toNorm (p.value);
        for (size_t i = 0; i < numSources; ++i)
            n += p.mod[i] * sources[i];
        return n;
    }

    Module Module::create (ModuleType type, juce::uint32 newId)
    {
        Module m;
        m.type = type;
        m.id = newId;
        const auto& d = defOf (type);
        for (size_t i = 0; i < d.params.size(); ++i)
            m.params[i].value = d.params[i].def;
        for (size_t i = 0; i < d.choices.size(); ++i)
            m.choices[i] = d.choices[i].def;
        if (type == ModuleType::distortion)
            m.shape = { { 0.0f, 0.0f }, { 0.35f, 0.7f }, { 1.0f, 1.0f } };
        return m;
    }

    //==============================================================================
    static juce::AudioFormatManager& formats()
    {
        static juce::AudioFormatManager manager;
        static const bool registered = [] { manager.registerBasicFormats(); return true; }();
        juce::ignoreUnused (registered);
        return manager;
    }

    SamplePtr SampleData::fromMemory (const juce::MemoryBlock& bytes, const juce::String& name, const juce::String& path)
    {
        std::unique_ptr<juce::AudioFormatReader> reader (
            formats().createReaderFor (std::make_unique<juce::MemoryInputStream> (bytes, false)));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0 || reader->numChannels == 0)
            return nullptr;

        const int length = (int) juce::jmin ((juce::int64) (maxSeconds * reader->sampleRate), reader->lengthInSamples);
        auto data = std::make_shared<SampleData>();
        data->audio.setSize (2, length);
        data->audio.clear();
        if (! reader->read (&data->audio, 0, length, 0, true, true))
            return nullptr;
        if (reader->numChannels == 1)
            data->audio.copyFrom (1, 0, data->audio, 0, 0, length);

        data->sampleRate = reader->sampleRate;
        data->name = name;
        data->path = path;
        if (bytes.getSize() <= maxEmbeddedBytes)
            data->fileBytes = bytes;
        return data;
    }

    SamplePtr SampleData::fromFile (const juce::File& file, juce::String& error)
    {
        if (file.getSize() > (juce::int64) 512 * 1024 * 1024)
        {
            error = file.getFileName() + " is too big for a one-shot";
            return nullptr;
        }
        juce::MemoryBlock bytes;
        if (! file.loadFileAsData (bytes))
        {
            error = "Can't open " + file.getFileName();
            return nullptr;
        }
        auto data = fromMemory (bytes, file.getFileNameWithoutExtension(), file.getFullPathName());
        if (data == nullptr)
            error = "Can't read " + file.getFileName() + " (WAV, AIFF, FLAC, OGG or MP3)";
        return data;
    }

    //==============================================================================
    Patch::Patch()
    {
        sumOutput = Module::create (ModuleType::output, nextId++);
        for (int i = 0; i < numMacros; ++i)
            macroNames[(size_t) i] = "Macro " + juce::String (i + 1);
    }

    Layer& Patch::addLayer (SamplePtr sample)
    {
        Layer layer;
        layer.sample = std::move (sample);
        layer.source = Module::create (ModuleType::sample, nextId++);
        layer.output = Module::create (ModuleType::output, nextId++);
        layers.push_back (std::move (layer));
        return layers.back();
    }

    std::vector<Module>& Patch::effectsOf (int layer)
    {
        return layer < 0 ? sumEffects : layers[(size_t) layer].effects;
    }

    const std::vector<Module>& Patch::effectsOf (int layer) const
    {
        return layer < 0 ? sumEffects : layers[(size_t) layer].effects;
    }

    Module& Patch::addEffect (int layer, int position, ModuleType type)
    {
        auto& list = effectsOf (layer);
        const auto at = list.begin() + juce::jlimit (0, (int) list.size(), position);
        return *list.insert (at, Module::create (type, nextId++));
    }

    const Module* Patch::find (juce::uint32 moduleId) const
    {
        for (auto& l : layers)
        {
            if (l.source.id == moduleId) return &l.source;
            if (l.output.id == moduleId) return &l.output;
            for (auto& m : l.effects)
                if (m.id == moduleId) return &m;
        }
        for (auto& m : sumEffects)
            if (m.id == moduleId) return &m;
        return sumOutput.id == moduleId ? &sumOutput : nullptr;
    }

    Module* Patch::find (juce::uint32 moduleId)
    {
        return const_cast<Module*> (std::as_const (*this).find (moduleId));
    }

    bool Patch::audible (int index) const
    {
        const auto& l = layers[(size_t) index];
        bool anySolo = false;
        for (auto& other : layers)
            anySolo = anySolo || other.solo;
        return l.sample != nullptr && ! l.mute && (! anySolo || l.solo);
    }

    double noteValueMs (int choice, double bpm)
    {
        static constexpr double beats[] { 0.0, 1.0 / 16.0, 1.0 / 8.0, 1.0 / 6.0, 1.0 / 4.0, 1.0 / 3.0, 1.0 / 2.0, 1.0 };
        return beats[juce::jlimit (0, 7, choice)] * 60000.0 / juce::jmax (20.0, bpm);
    }

    //==============================================================================
    // Saving. Only what differs from the defaults is written; ids below must stay as they are.
    static juce::ValueTree moduleTree (const Module& m)
    {
        const auto& d = m.def();
        juce::ValueTree t ("MODULE");
        t.setProperty ("type", d.id, nullptr);
        t.setProperty ("id", (juce::int64) m.id, nullptr);
        if (! m.on)
            t.setProperty ("on", false, nullptr);
        for (size_t i = 0; i < d.choices.size(); ++i)
            if (m.choices[i] != d.choices[i].def)
                t.setProperty (juce::String ("c_") + d.choices[i].id, m.choices[i], nullptr);

        for (size_t i = 0; i < d.params.size(); ++i)
        {
            const auto& p = m.params[i];
            Param fresh;
            fresh.value = d.params[i].def;
            if (p == fresh)
                continue;

            juce::ValueTree pt ("PARAM");
            pt.setProperty ("id", d.params[i].id, nullptr);
            pt.setProperty ("value", p.value, nullptr);
            for (int s = 0; s < numSources; ++s)
                if (p.mod[(size_t) s] != 0.0f)
                    pt.setProperty ("mod" + juce::String (s), p.mod[(size_t) s], nullptr);
            if (! (p.env == Envelope {}))
            {
                juce::ValueTree e ("ENV");
                e.setProperty ("depth", p.env.depth, nullptr);
                e.setProperty ("on", p.env.on, nullptr);
                for (auto& q : p.env.points)
                {
                    juce::ValueTree pointTree ("P");
                    pointTree.setProperty ("ms", q.ms, nullptr);
                    pointTree.setProperty ("offset", q.offset, nullptr);
                    if (q.curve != 0.0f)
                        pointTree.setProperty ("curve", q.curve, nullptr);
                    e.appendChild (pointTree, nullptr);
                }
                pt.appendChild (e, nullptr);
            }
            t.appendChild (pt, nullptr);
        }

        for (auto& q : m.shape)
        {
            juce::ValueTree s ("SHAPE");
            s.setProperty ("x", q.x, nullptr);
            s.setProperty ("y", q.y, nullptr);
            t.appendChild (s, nullptr);
        }
        return t;
    }

    static float finite (const juce::var& v, float fallback)
    {
        const float f = (float) v;
        return std::isfinite (f) ? f : fallback;
    }

    static bool readModule (const juce::ValueTree& t, Module& out, juce::uint32& nextId)
    {
        const auto type = t["type"].toString();
        int index = -1;
        for (int i = 0; i < (int) ModuleType::numTypes; ++i)
            if (type == defOf ((ModuleType) i).id)
                index = i;
        if (index < 0)
            return false;

        const auto id = (juce::uint32) (juce::int64) t["id"];
        out = Module::create ((ModuleType) index, id);
        nextId = juce::jmax (nextId, id + 1);
        out.on = t.getProperty ("on", true);
        const auto& d = out.def();
        for (size_t i = 0; i < d.choices.size(); ++i)
            out.choices[i] = juce::jlimit (0, d.choices[i].options.size() - 1,
                                           (int) t.getProperty (juce::String ("c_") + d.choices[i].id, d.choices[i].def));

        std::vector<ShapePoint> shape;
        for (auto child : t)
        {
            if (child.hasType ("SHAPE"))
                shape.push_back ({ juce::jlimit (0.0f, 1.0f, finite (child["x"], 0.0f)),
                                   juce::jlimit (0.0f, 1.0f, finite (child["y"], 0.0f)) });
            if (! child.hasType ("PARAM"))
                continue;
            for (size_t i = 0; i < d.params.size(); ++i)
            {
                if (child["id"].toString() != d.params[i].id)
                    continue;
                auto& p = out.params[i];
                p.value = juce::jlimit (d.params[i].min, d.params[i].max, finite (child["value"], d.params[i].def));
                for (int s = 0; s < numSources; ++s)
                    p.mod[(size_t) s] = juce::jlimit (-1.0f, 1.0f, finite (child.getProperty ("mod" + juce::String (s), 0.0f), 0.0f));
                const auto e = child.getChildWithName ("ENV");
                if (e.isValid())
                {
                    p.env.depth = juce::jlimit (-1.0f, 1.0f, finite (e.getProperty ("depth", 1.0f), 1.0f));
                    p.env.on = e.getProperty ("on", true);
                    for (auto q : e)
                        p.env.points.push_back ({ juce::jmax (0.0f, finite (q["ms"], 0.0f)),
                                                  juce::jlimit (-1.0f, 1.0f, finite (q["offset"], 0.0f)),
                                                  juce::jlimit (-1.0f, 1.0f, finite (q.getProperty ("curve", 0.0f), 0.0f)) });
                    std::stable_sort (p.env.points.begin(), p.env.points.end(),
                                      [] (auto& a, auto& b) { return a.ms < b.ms; });
                }
            }
        }
        if (shape.size() >= 2)
        {
            std::stable_sort (shape.begin(), shape.end(), [] (auto& a, auto& b) { return a.x < b.x; });
            out.shape = std::move (shape);
        }
        return true;
    }

    juce::ValueTree Patch::toTree() const
    {
        juce::ValueTree t ("PATCH");
        t.setProperty ("version", 1, nullptr);
        t.setProperty ("root", rootNote, nullptr);
        for (int i = 0; i < numMacros; ++i)
            t.setProperty ("macro" + juce::String (i + 1), macroNames[(size_t) i], nullptr);

        for (auto& l : layers)
        {
            juce::ValueTree lt ("LAYER");
            lt.setProperty ("mute", l.mute, nullptr);
            lt.setProperty ("solo", l.solo, nullptr);
            if (l.sample != nullptr)
            {
                lt.setProperty ("name", l.sample->name, nullptr);
                lt.setProperty ("path", l.sample->path, nullptr);
                if (! l.sample->fileBytes.isEmpty())
                    lt.setProperty ("file", l.sample->fileBytes, nullptr);
            }
            else
                lt.setProperty ("path", l.missingFile, nullptr);
            lt.appendChild (moduleTree (l.source), nullptr);
            lt.appendChild (moduleTree (l.output), nullptr);
            for (auto& m : l.effects)
                lt.appendChild (moduleTree (m), nullptr);
            t.appendChild (lt, nullptr);
        }

        juce::ValueTree sum ("SUM");
        sum.appendChild (moduleTree (sumOutput), nullptr);
        for (auto& m : sumEffects)
            sum.appendChild (moduleTree (m), nullptr);
        t.appendChild (sum, nullptr);
        return t;
    }

    Patch Patch::fromTree (const juce::ValueTree& t)
    {
        Patch p;
        p.rootNote = juce::jlimit (0, 127, (int) t.getProperty ("root", 60));
        for (int i = 0; i < numMacros; ++i)
            p.macroNames[(size_t) i] = t.getProperty ("macro" + juce::String (i + 1), p.macroNames[(size_t) i]).toString();

        for (auto child : t)
        {
            if (child.hasType ("SUM"))
                for (auto mt : child)
                {
                    Module m;
                    if (! readModule (mt, m, p.nextId))
                        continue;
                    if (m.type == ModuleType::output)
                        p.sumOutput = std::move (m);
                    else if (m.type != ModuleType::sample && (int) p.sumEffects.size() < maxModules)
                        p.sumEffects.push_back (std::move (m));
                }

            if (! child.hasType ("LAYER") || (int) p.layers.size() >= maxLayers)
                continue;

            const auto path = child["path"].toString();
            SamplePtr sample;
            if (auto* bytes = child["file"].getBinaryData())
                sample = SampleData::fromMemory (*bytes, child["name"].toString(), path);
            if (sample == nullptr && juce::File::isAbsolutePath (path))
            {
                juce::String error;
                sample = SampleData::fromFile (juce::File (path), error);
            }

            auto& l = p.addLayer (sample);
            if (sample == nullptr)
                l.missingFile = path;
            l.mute = child["mute"];
            l.solo = child["solo"];
            for (auto mt : child)
            {
                Module m;
                if (! readModule (mt, m, p.nextId))
                    continue;
                if (m.type == ModuleType::sample)
                    l.source = std::move (m);
                else if (m.type == ModuleType::output)
                    l.output = std::move (m);
                else if ((int) l.effects.size() < maxModules)
                    l.effects.push_back (std::move (m));
            }
        }
        return p;
    }
}
