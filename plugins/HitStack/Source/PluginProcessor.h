#pragma once

#include "Engine.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <map>

// The patch (layers, blocks, envelopes) lives next to the host parameters: hosts need a fixed parameter list,
// so automation goes through the four macros, which can be assigned to any knob.
// What the editor was showing. Hosts throw the editor away with its window, so it is kept here, and in the project.
struct EditorView
{
    bool known = false;                   // an editor has been open
    int layer = 0, param = 0;             // -1 = the sum; the selected control
    juce::uint32 module = 0, drawing = 0;
    bool chaosOpen = false, loopOpen = false;
    int chaosPage = 0, shown = 0;         // both, original, wet
    double scroll = 0.0;                  // of the chain
    struct Zoom { double start = 0.0, end = 0.0; bool operator== (const Zoom&) const = default; };
    std::map<juce::uint32, Zoom> zooms;   // ms, by the id of the layer's Sample block (0 = the sum); none = the whole sound
    bool operator== (const EditorView&) const = default;

    juce::ValueTree toTree() const;
    static EditorView fromTree (const juce::ValueTree&);
};

class HitStackProcessor : public juce::AudioProcessor
{
public:
    HitStackProcessor();
    ~HitStackProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    // ---- the patch (message thread) ----------------------------------------------------------
    hs::PatchPtr getPatch() const;
    int patchSerial() const { return serial.load(); }

    // Edits with the same non-empty gesture name in a row are one undo step (a knob drag, a moved point).
    void edit (const std::function<void (hs::Patch&)>& f, const juce::String& gesture = {}) { change (f, gesture, true); }
    void editSequence (const std::function<void (hs::Chaos&)>& f, const juce::String& gesture = {})   // which variant plays when: no render gets old
    { change ([&f] (hs::Patch& p) { f (p.chaos); }, gesture, false); }
    void endGesture() { currentGesture.clear(); }
    bool canUndo() const { return historyIndex > 0; }
    bool canRedo() const { return historyIndex + 1 < (int) history.size(); }
    void undo();
    void redo();

    // Loads a file into a layer, or into a new one when `layer` is -1. Returns the layer, or -1 with an error.
    int loadSample (const juce::File&, int layer, juce::String& error);

    // The hit the editor shows and the Play button plays: root note, velocity 100, macros where they are now.
    hs::HitKey viewHit() const;
    void audition() { auditionPending = true; }
    std::atomic<int> viewVariant { 0 };   // the chaos variant on screen, which Play and the WAV use as well
    // How long that key is held, for layers with an ADSR: the marker over the waveform. Saved with the project.
    std::atomic<float> gateMs { 250.0f };
    double viewGate() const { return usesKey.load() ? (double) gateMs.load() : -1.0; }   // -1 = no layer cares
    juce::AudioBuffer<float> renderForExport (hs::PatchPtr, const hs::HitKey&, double gateMs, const std::atomic<bool>& abort) const;
    double exportRate() const { return engine.getSampleRate(); }
    double currentBpm() const { return bpm.load(); }
    bool isPlaying() const { return playing.load(); }   // the host's transport

    juce::AudioProcessorValueTreeState apvts;
    hs::Engine engine;
    std::atomic<int> uiWidth { 0 };
    EditorView editorView() const;
    void setEditorView (const EditorView&, int loadsSeen);   // ignored when another project has been loaded since
    int projectsLoaded() const { return loads.load(); }   // changes when a host loads a state: the editor shows that one's view

private:
    void setPatch (std::shared_ptr<hs::Patch>);   // clears the history
    void publish (hs::PatchPtr);
    void change (const std::function<void (hs::Patch&)>&, const juce::String& gesture, bool sound);
    juce::uint64 sounds = 0, published = 0;

    mutable std::mutex viewMutex;   // hosts may ask for the state on any thread
    EditorView lastView;
    std::atomic<int> loads { 0 };

    mutable std::mutex patchMutex;
    hs::PatchPtr patch;
    std::atomic<int> serial { 0 };
    std::vector<hs::PatchPtr> history;
    int historyIndex = 0;
    juce::String currentGesture;

    std::array<std::atomic<float>*, hs::numMacros> macroValues {};
    std::atomic<float>* outValue = nullptr;
    std::atomic<float>* velocityValue = nullptr;
    std::atomic<float>* voicesValue = nullptr;
    std::atomic<float>* triggerValue = nullptr;
    std::atomic<float>* releaseValue = nullptr;
    std::atomic<double> bpm { 120.0 };
    std::atomic<bool> playing { false };
    std::atomic<bool> auditionPending { false }, usesKey { false };
    int auditionLeft = -1, auditionNote = 60;   // audio thread: samples until the played key is let go
    std::atomic<int> rootNote { 60 };
    juce::MidiBuffer midiWithAudition;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HitStackProcessor)
};
