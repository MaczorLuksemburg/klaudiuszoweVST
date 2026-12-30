#pragma once

#include "Blocks.h"
#include "ChaosPanel.h"
#include "DragOut.h"
#include "LoopPanel.h"
#include "WaveEditor.h"

// Everything is laid out at a fixed base size and scaled as a whole when the window resizes.
class HitStackMainView : public juce::Component, public juce::DragAndDropContainer, private juce::Timer
{
public:
    static constexpr int baseWidth = 1360, baseHeight = 820;

    HitStackMainView (HitStackProcessor&, klaud::LookAndFeel&);
    ~HitStackMainView() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    void update();      // what the timer does: follow the patch, the selection and finished previews
    hs::ui::UiState& state() { return ui; }
    hs::ui::WaveEditor& waveEditor() { return wave; }
    hs::ui::ChainView& chainView() { return chain; }
    hs::ui::DragOut& wavButton() { return dragOut; }
    hs::ui::ChaosPanel& chaosPanel() { return chaos; }
    hs::ui::LoopPanel& loopPanel() { return loop; }

private:
    void dragOperationEnded (const juce::DragAndDropTarget::SourceDetails&) override
    {
        ui.dropTarget = nullptr;
        chain.repaint();
    }
    void timerCallback() override { update(); }
    void restoreView();
    void keepView();

    // Declared first so the look and feel is in place before any child component is built.
    struct LookAndFeelSetter
    {
        LookAndFeelSetter (juce::Component& c, juce::LookAndFeel& lf) { c.setLookAndFeel (&lf); }
    };

    LookAndFeelSetter lookAndFeelSetter;
    HitStackProcessor& processor;
    hs::ui::UiState ui;
    juce::TextButton play { "Play" }, undo { "Undo" }, redo { "Redo" }, playback { "Playback" };
    hs::ui::DragOut dragOut;
    juce::ComboBox root;
    hs::ui::EditBar bar;
    hs::ui::WaveEditor wave;
    hs::ui::ChaosPanel chaos;
    hs::ui::LoopPanel loop;
    hs::ui::ChainView chain;
    std::vector<std::unique_ptr<hs::ui::LayerStrip>> strips;
    std::vector<std::unique_ptr<hs::ui::SourceTile>> sources;

    int seenPatch = -1, seenSelection = -1, seenLayer = -2, seenPreview = -1, seenLayers = 0, laidOutLayers = 0, seenLoads = 0, seenLength = 0;
    int shown = 0;                 // both, original, wet
    EditorView kept;
    bool restored = false;         // not before that: the empty start would be taken for the user's view
    float seenOut = 1000.0f;
    double seenGate = -1.0;
    juce::uint64 seenSound = 0;
    hs::HitKey seenHit;
    juce::String status;
    juce::TooltipWindow tooltips { this, 800 };
};

class HitStackEditor : public juce::AudioProcessorEditor
{
public:
    explicit HitStackEditor (HitStackProcessor&);
    ~HitStackEditor() override;
    void resized() override;
    HitStackMainView& mainView() { return view; }

private:
    HitStackProcessor& hitStack;
    juce::SharedResourcePointer<hs::ui::InterLook> font;   // before anything that measures text
    klaud::LookAndFeel lookAndFeel { hs::ui::palette() };
    HitStackMainView view;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HitStackEditor)
};
