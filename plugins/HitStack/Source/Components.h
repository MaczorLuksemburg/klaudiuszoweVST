#pragma once

#include "KlaudChoiceButtons.h"
#include "KlaudLookAndFeel.h"
#include "PluginProcessor.h"

namespace hs::ui
{
    const klaud::Palette& palette();

    // Three colours with a meaning, nothing else: blue is sound and values, violet is what you are editing,
    // amber is modulation.
    namespace colours
    {
        const juce::Colour wave  { 0xff5ab4f0 };
        const juce::Colour edit  { 0xffa08cff };
        const juce::Colour mod   { 0xfff0b35a };
        const juce::Colour plot  { 0xff0f1014 };   // waveform area
        const juce::Colour field { 0xff14151a };   // value boxes
    }

    // What an EQ block does to a frequency with its knobs as they are, in dB.
    float eqResponse (const Module&, float hz);

    // Inter, built into the plugin. JUCE's default on Windows is Verdana: too wide for small boxes. It is set as the
    // default look's typeface, so everything that asks for the default font (the shared look included) gets it.
    class InterLook : public juce::LookAndFeel_V4
    {
    public:
        InterLook();
        ~InterLook() override;
        juce::Typeface::Ptr getTypefaceForFont (const juce::Font&) override;

    private:
        juce::Typeface::Ptr medium, semiBold;
    };

    struct ParamRef
    {
        juce::uint32 module = 0;
        int param = 0;
        bool operator== (const ParamRef&) const = default;
    };

    // What the editor's parts share: the current layer and control, and one way to change the patch.
    class UiState
    {
    public:
        explicit UiState (HitStackProcessor& p) : processor (p) {}

        HitStackProcessor& processor;
        int layer = -1;                  // -1 = the sum
        ParamRef selected;               // its envelope is on the waveform
        juce::uint32 drawing = 0;        // the block whose curve is open in the big display (distortion, EQ), 0 = none
        juce::String message;            // shown in the header for a while (load errors)
        juce::uint32 messageTime = 0;
        PreviewPtr preview;
        double audibleMs = 0.0;          // length of the preview above -60 dB

        void selectLayer (int newLayer);
        void select (ParamRef);
        void draw (juce::uint32 module);
        void openChaos (bool shouldBeOpen) { chaosOpen = shouldBeOpen; loopOpen = loopOpen && ! chaosOpen; ++serial; }   // one panel at a time
        void openLoop (bool shouldBeOpen)  { loopOpen = shouldBeOpen; chaosOpen = chaosOpen && ! loopOpen; ++serial; }
        void setLoop (LoopMode);         // of the current layer
        void showVariant (int v) { processor.viewVariant = v; ++serial; }
        bool chaosOpen = false;          // the eight variants and their sequence, below the waveform
        int lengthSerial = 0;            // a loop went on or off: the sound has another length, so show all of it again
        bool loopOpen = false;           // the loop of the current layer, in the same place
        void keepSelectionValid();       // after undo, removed blocks...
        void setPreview (PreviewPtr);
        int selectionSerial() const { return serial; }

        // The control a tile is being held over. One for the whole editor: a fast mouse can skip a control's exit message.
        const void* dropTarget = nullptr;

        const Module* module (juce::uint32 id) const { return processor.getPatch()->find (id); }
        void change (ParamRef, const std::function<void (Param&)>&, const juce::String& gesture = {});
        void setChoice (juce::uint32 module, int choice, int value);
        void assign (ParamRef, int source);
        juce::String nameOf (int source) const;
        void loadFiles (const juce::StringArray&, int layer);   // -1 = new layers
        void chooseFile (int layer);
        void addWave (Wave, int layer);                         // -1 = a new layer
        double layerDelayMs() const;

        static bool isAudioFile (const juce::String& path);

    private:
        int serial = 0;
        std::unique_ptr<juce::FileChooser> chooser;
    };

    // Dragged from a source tile onto a control.
    juce::var dragOf (int source);
    int sourceOf (const juce::var& dragged);   // -1 = something else

    //==============================================================================
    // Anything that edits one parameter: drag changes it, a click opens its envelope, right-click has the rest.
    class ParamControl : public juce::Component, public juce::SettableTooltipClient, public juce::DragAndDropTarget
    {
    public:
        ParamControl (UiState&, ParamRef, const ParamDef&);

        void refresh (const Param&);
        bool isBusy() const { return dragging; }
        void setValue (float natural, const juce::String& gesture);

        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

        bool isInterestedInDragSource (const SourceDetails& d) override { return sourceOf (d.description) >= 0; }
        void itemDragEnter (const SourceDetails&) override { ui.dropTarget = this; repaint(); }
        void itemDragExit (const SourceDetails&) override  { if (isDropTarget()) ui.dropTarget = nullptr; repaint(); }
        void itemDropped (const SourceDetails&) override;

    protected:
        bool isSelected() const { return ui.selected == ref && ui.drawing == 0; }
        bool isDropTarget() const { return ui.dropTarget == this; }
        float modulation() const;              // sum of all amounts, in knob travel
        void typeValue();
        void showMenu();

        UiState& ui;
        ParamRef ref;
        const ParamDef& def;
        Param param;
        bool dragging = false;
        bool hasSteps() const { return def.unit == Unit::semitones || def.unit == Unit::dB; }   // Ctrl: whole ones
        float dragNorm = 0.0f, wheelRest = 0.0f;
        juce::Point<float> lastDrag;
        std::unique_ptr<juce::TextEditor> editor;
    };

    class KnobControl : public ParamControl
    {
    public:
        using ParamControl::ParamControl;
        void paint (juce::Graphics&) override;
    };

    class FieldControl : public ParamControl
    {
    public:
        using ParamControl::ParamControl;
        void paint (juce::Graphics&) override;
    };

    // A value box for a choice: a click flips between two options or opens the list.
    class ChoiceField : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        ChoiceField (UiState&, juce::uint32 module, int choice, const ChoiceDef&);
        void refresh (int newValue) { value = newValue; repaint(); }
        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

    private:
        UiState& ui;
        juce::uint32 module;
        int choice, value = 0;
        const ChoiceDef& def;
    };

    // Horizontal bar with its text inside, filled like a progress bar. Used for modulation amounts and layer levels.
    class AmountBar : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        std::function<juce::String()> text;
        std::function<void (float)> onChange;      // new position, 0..1 or -1..1
        std::function<void()> onEnd, onReset;
        juce::Colour colour = colours::mod;
        bool bipolar = true;                       // negative amounts fill from the right

        void setAmount (float a) { if (a != amount) { amount = a; repaint(); } }
        float getAmount() const { return amount; }
        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override { if (onReset) onReset(); }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

    private:
        float amount = 0.0f, dragAmount = 0.0f, lastX = 0.0f;
    };

    // One line between the waveform and the blocks: what is being edited, its envelope's range, and what modulates it.
    class EditBar : public juce::Component
    {
    public:
        explicit EditBar (UiState&);
        void refresh();
        void paint (juce::Graphics&) override;
        void resized() override;

        klaud::ChoiceButtons view;                 // both, original, wet
        juce::TextButton fit { "Fit" };

    private:
        void showRangeMenu();

        UiState& ui;
        juce::TextButton onButton { "Envelope" }, clearButton { "Clear" }, assignButton { "+ Modulation" }, doneButton { "Done" }, resetButton { "Reset" };
        AmountBar range;
        struct SourceBar : AmountBar { int source = 0; };
        std::vector<std::unique_ptr<SourceBar>> bars;
        ParamRef shown;
        juce::String title, value;
    };

    // A row for one layer, the slot for the next one, or the sum.
    class LayerStrip : public juce::Component, public juce::FileDragAndDropTarget, public juce::SettableTooltipClient
    {
    public:
        LayerStrip (UiState&, int index);   // -1 = the sum
        void refresh();
        bool isUsed() const { return kind != Kind::empty; }
        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }
        bool isInterestedInFileDrag (const juce::StringArray&) override;
        void fileDragEnter (const juce::StringArray&, int, int) override { dropping = true; repaint(); }
        void fileDragExit (const juce::StringArray&) override            { dropping = false; repaint(); }
        void filesDropped (const juce::StringArray&, int, int) override;

    private:
        enum class Kind { layer, next, empty, sum };
        UiState& ui;
        int index;
        Kind kind = Kind::empty;
        bool dropping = false;
        SamplePtr sample;
        std::vector<float> peaks;              // of a file
        juce::String name;
        AmountBar level;
        juce::TextButton mute { "M" }, solo { "S" }, remove { "x" };
    };

    // The modulation sources: four macros, velocity, pitch and the two chaos values. Drag a tile's title onto any control.
    class SourceTile : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        SourceTile (UiState&, int source);
        void refresh();
        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;

    private:
        struct MacroKnob : juce::Slider { void paint (juce::Graphics&) override; };

        UiState& ui;
        int source, targets = 0;
        MacroKnob knob;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
        juce::Label nameEditor;
    };

    // Rarely changed settings, opened from the header.
    class PlaybackPanel : public juce::Component
    {
    public:
        explicit PlaybackPanel (HitStackProcessor&);
        void paint (juce::Graphics&) override;
        void resized() override;

    private:
        klaud::ChoiceButtons voices, trigger;
        juce::Slider velocity, release;
        std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>> attachments;
    };

    // Shared by the two kinds of knob.
    void drawKnob (juce::Graphics&, juce::Point<float> centre, float radius, float value, float home, float modulation, bool bright);
}
