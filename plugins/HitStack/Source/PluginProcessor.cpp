#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
    constexpr int maxHistory = 200;

    juce::String dbText (float v, int) { return (v > 0.0f ? "+" : "") + juce::String (v, 1) + " dB"; }
    juce::String percentText (float v, int) { return juce::String (juce::roundToInt (v)) + " %"; }
    juce::String msText (float v, int) { return juce::String (v, v < 100.0f ? 1 : 0) + " ms"; }

    // Parameter IDs are saved in projects: never rename or remove them, add new ones at the end.
    juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        using Range = juce::NormalisableRange<float>;
        using Attributes = juce::AudioParameterFloatAttributes;
        juce::AudioProcessorValueTreeState::ParameterLayout layout;

        for (int i = 1; i <= hs::numMacros; ++i)
            layout.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID ("macro" + juce::String (i), 1), "Macro " + juce::String (i), Range (0.0f, 100.0f), 0.0f,
                Attributes().withStringFromValueFunction (percentText)));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID ("out", 1), "Output", Range (-36.0f, 12.0f), 0.0f, Attributes().withStringFromValueFunction (dbText)));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID ("vel_level", 1), "Velocity to Level", Range (0.0f, 100.0f), 50.0f,
            Attributes().withStringFromValueFunction (percentText)));
        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID ("voices", 1), "Voices", juce::StringArray { "Poly", "Mono" }, 0));
        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID ("trigger", 1), "Trigger", juce::StringArray { "One-shot", "Gate" }, 0));
        Range release (1.0f, 2000.0f);
        release.setSkewForCentre (100.0f);
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID ("release", 1), "Gate Release", release, 50.0f, Attributes().withStringFromValueFunction (msText)));
        return layout;
    }
}

HitStackProcessor::HitStackProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "HITSTACK", createLayout())
{
    for (int i = 0; i < hs::numMacros; ++i)
        macroValues[(size_t) i] = apvts.getRawParameterValue ("macro" + juce::String (i + 1));
    outValue      = apvts.getRawParameterValue ("out");
    velocityValue = apvts.getRawParameterValue ("vel_level");
    voicesValue   = apvts.getRawParameterValue ("voices");
    triggerValue  = apvts.getRawParameterValue ("trigger");
    releaseValue  = apvts.getRawParameterValue ("release");
    midiWithAudition.ensureSize (4096);
    auto fresh = std::make_shared<hs::Patch>();
    fresh->chaos = hs::Chaos::random (juce::Random::getSystemRandom());   // two HitStacks don't take the same steps
    setPatch (std::move (fresh));
}

bool HitStackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void HitStackProcessor::prepareToPlay (double sampleRate, int)
{
    engine.prepare (sampleRate);
}

void HitStackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const juce::ScopedNoDenormals noDenormals;

    hs::Engine::Settings settings;
    if (auto* head = getPlayHead())
        if (const auto position = head->getPosition())
        {
            playing = position->getIsPlaying();
            if (const auto tempo = position->getBpm())
                bpm = *tempo;
            if (const auto ppq = position->getPpqPosition())
            {
                settings.playing = playing.load();
                settings.beat = *ppq;
            }
        }

    for (size_t i = 0; i < settings.macros.size(); ++i)
        settings.macros[i] = macroValues[i]->load() * 0.01f;
    settings.outputGain = outValue->load() == 0.0f ? 1.0f : juce::Decibels::decibelsToGain (outValue->load());
    settings.velocityToLevel = velocityValue->load() * 0.01f;
    settings.mono = voicesValue->load() > 0.5f;
    settings.gate = triggerValue->load() > 0.5f;
    settings.releaseMs = releaseValue->load();

    const juce::MidiBuffer* events = &midi;
    const bool pressed = auditionPending.exchange (false);
    if (pressed || auditionLeft >= 0)
    {
        midiWithAudition.clear();
        midiWithAudition.addEvents (midi, 0, buffer.getNumSamples(), 0);
        if (pressed)
        {
            auditionNote = rootNote.load();
            settings.press = auditionNote;
            settings.pressVariant = viewVariant.load();
            auditionLeft = usesKey.load() ? (int) (gateMs.load() * 0.001 * getSampleRate()) : -1;
        }
        if (auditionLeft >= 0 && auditionLeft < buffer.getNumSamples())
        {
            midiWithAudition.addEvent (juce::MidiMessage::noteOff (1, auditionNote), auditionLeft);
            auditionLeft = -1;
        }
        else if (auditionLeft >= 0)
            auditionLeft -= buffer.getNumSamples();
        events = &midiWithAudition;
    }

    engine.process (buffer, *events, settings, bpm.load(), isNonRealtime());
    midi.clear();
}

juce::AudioProcessorEditor* HitStackProcessor::createEditor()
{
    return new HitStackEditor (*this);
}

//==============================================================================
hs::PatchPtr HitStackProcessor::getPatch() const
{
    const std::lock_guard lock (patchMutex);
    return patch;
}

void HitStackProcessor::publish (hs::PatchPtr p)
{
    {
        const std::lock_guard lock (patchMutex);
        patch = p;
    }
    engine.chaos.set (p->chaos);
    rootNote = p->rootNote;
    usesKey = std::any_of (p->layers.begin(), p->layers.end(), [] (auto& l) { return l.usesKey(); });
    if (std::exchange (published, p->sound) != p->sound)
        engine.setPatch (std::move (p));
    ++serial;
}

void HitStackProcessor::setPatch (std::shared_ptr<hs::Patch> p)
{
    p->sound = ++sounds;
    history = { p };
    historyIndex = 0;
    currentGesture.clear();
    publish (std::move (p));
}

void HitStackProcessor::change (const std::function<void (hs::Patch&)>& f, const juce::String& gesture, bool sound)
{
    auto next = std::make_shared<hs::Patch> (*getPatch());
    f (*next);
    if (sound)
        next->sound = ++sounds;

    if (gesture.isNotEmpty() && gesture == currentGesture)
        history[(size_t) historyIndex] = next;
    else
    {
        history.resize ((size_t) historyIndex + 1);
        history.push_back (next);
        if ((int) history.size() > maxHistory)
            history.erase (history.begin());
        historyIndex = (int) history.size() - 1;
        currentGesture = gesture;
        updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
    }
    publish (std::move (next));
}

void HitStackProcessor::undo()
{
    if (! canUndo())
        return;
    currentGesture.clear();
    publish (history[(size_t) --historyIndex]);
}

void HitStackProcessor::redo()
{
    if (! canRedo())
        return;
    currentGesture.clear();
    publish (history[(size_t) ++historyIndex]);
}

int HitStackProcessor::loadSample (const juce::File& file, int layer, juce::String& error)
{
    if (layer < 0 && (int) getPatch()->layers.size() >= hs::maxLayers)
    {
        error = "All " + juce::String (hs::maxLayers) + " layers are in use";
        return -1;
    }
    auto sample = hs::SampleData::fromFile (file, error);
    if (sample == nullptr)
        return -1;

    int result = layer;
    edit ([&] (hs::Patch& p)
    {
        if (layer >= 0 && layer < (int) p.layers.size())
        {
            p.layers[(size_t) layer].sample = sample;
            p.layers[(size_t) layer].missingFile.clear();
            return;
        }
        p.addLayer (sample);
        result = (int) p.layers.size() - 1;
    });
    return result;
}

hs::HitKey HitStackProcessor::viewHit() const
{
    hs::HitKey k;
    k.note = (juce::uint8) getPatch()->rootNote;
    k.velocity = (juce::uint8) juce::roundToInt (99.0f / 126.0f * (float) (hs::HitKey::velocitySteps - 1));
    k.bpm = (float) bpm.load();
    k.variant = (juce::uint8) viewVariant.load();
    for (size_t i = 0; i < k.macros.size(); ++i)
        k.macros[i] = (juce::uint8) juce::roundToInt (macroValues[i]->load() * 2.55f);
    return k;
}

juce::AudioBuffer<float> HitStackProcessor::renderForExport (hs::PatchPtr p, const hs::HitKey& hit, double gate, const std::atomic<bool>& abort) const
{
    auto out = hs::Engine::renderWhole (*p, hit, gate, exportRate(), abort);
    const float velocity = 1.0f - velocityValue->load() * 0.01f * (1.0f - 100.0f / 127.0f);
    out.applyGain (velocity * (outValue->load() == 0.0f ? 1.0f : juce::Decibels::decibelsToGain (outValue->load())));
    return out;
}

//==============================================================================
juce::ValueTree EditorView::toTree() const
{
    juce::ValueTree t ("VIEW");
    t.setProperty ("layer", layer, nullptr);
    t.setProperty ("param", param, nullptr);
    t.setProperty ("module", (juce::int64) module, nullptr);
    t.setProperty ("drawing", (juce::int64) drawing, nullptr);
    t.setProperty ("chaos", chaosOpen, nullptr);
    t.setProperty ("loop", loopOpen, nullptr);
    t.setProperty ("page", chaosPage, nullptr);
    t.setProperty ("shown", shown, nullptr);
    t.setProperty ("scroll", scroll, nullptr);
    for (auto& [id, z] : zooms)
    {
        juce::ValueTree zt ("ZOOM");
        zt.setProperty ("of", (juce::int64) id, nullptr);
        zt.setProperty ("start", z.start, nullptr);
        zt.setProperty ("end", z.end, nullptr);
        t.appendChild (zt, nullptr);
    }
    return t;
}

EditorView EditorView::fromTree (const juce::ValueTree& t)
{
    EditorView v;
    if (! t.isValid())
        return v;
    const auto number = [] (const juce::var& x) { const double d = x; return std::isfinite (d) ? juce::jlimit (-1.0e7, 1.0e7, d) : 0.0; };
    v.known = true;
    v.layer = t["layer"];
    v.param = t["param"];
    v.module = (juce::uint32) (juce::int64) t["module"];
    v.drawing = (juce::uint32) (juce::int64) t["drawing"];
    v.chaosOpen = t["chaos"];
    v.loopOpen = t["loop"];
    v.chaosPage = juce::jlimit (0, hs::Chaos::maxPages - 1, (int) t["page"]);
    v.shown = juce::jlimit (0, 2, (int) t["shown"]);
    v.scroll = number (t["scroll"]);
    for (auto z : t)
        if (const Zoom zoom { number (z["start"]), number (z["end"]) }; z.hasType ("ZOOM") && zoom.end - zoom.start >= 0.5)
            v.zooms[(juce::uint32) (juce::int64) z["of"]] = zoom;
    return v;
}

EditorView HitStackProcessor::editorView() const
{
    const std::lock_guard hold (viewMutex);
    return lastView;
}

void HitStackProcessor::setEditorView (const EditorView& v, int loadsSeen)
{
    const std::lock_guard hold (viewMutex);
    if (loadsSeen == loads.load())
        lastView = v;
}

void HitStackProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.removeChild (state.getChildWithName ("PATCH"), nullptr);
    state.removeChild (state.getChildWithName ("VIEW"), nullptr);
    if (const auto v = editorView(); v.known)
        state.appendChild (v.toTree(), nullptr);
    state.setProperty ("uiWidth", uiWidth.load(), nullptr);
    state.setProperty ("gateMs", gateMs.load(), nullptr);
    state.setProperty ("variant", viewVariant.load(), nullptr);
    state.appendChild (getPatch()->toTree(), nullptr);
    juce::MemoryOutputStream stream (destData, false);
    state.writeToStream (stream);   // binary: the samples are inside
}

void HitStackProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto state = juce::ValueTree::readFromData (data, (size_t) juce::jmax (0, sizeInBytes));
    if (! state.hasType (apvts.state.getType()))
        return;

    const auto patchTree = state.getChildWithName ("PATCH");
    uiWidth = (int) state["uiWidth"];
    viewVariant = juce::jlimit (0, hs::Chaos::variants - 1, (int) state["variant"]);
    gateMs = juce::jlimit (1.0f, 20000.0f, (float) state.getProperty ("gateMs", 250.0f));
    auto loaded = std::make_shared<hs::Patch> (hs::Patch::fromTree (patchTree));
    state.removeChild (patchTree, nullptr);
    auto view = EditorView::fromTree (state.getChildWithName ("VIEW"));
    state.removeChild (state.getChildWithName ("VIEW"), nullptr);
    apvts.replaceState (state);
    setPatch (std::move (loaded));
    const std::lock_guard hold (viewMutex);
    lastView = std::move (view);
    ++loads;
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new HitStackProcessor();
}
