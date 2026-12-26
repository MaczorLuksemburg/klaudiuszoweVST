#pragma once

#include "KlaudChoiceButtons.h"
#include "KlaudLookAndFeel.h"
#include "PluginProcessor.h"

namespace hs::ui
{
    const klaud::Palette& palette();

    namespace colours
    {
        const juce::Colour wave     { 0xff5ab4f0 };
        const juce::Colour envelope { 0xffb78cff };
        const juce::Colour macro    { 0xfff0b35a };
    }

    juce::Colour moduleColour (ModuleType);

    // Which knob the envelope editor is showing.
    struct ParamRef
    {
        juce::uint32 module = 0;
        int param = 0;
        bool operator== (const ParamRef&) const = default;
    };

    // What the editor's parts share: the current layer and knob, and one way to change the patch.
    class UiState
    {
    public:
        explicit UiState (HitStackProcessor& p) : processor (p) {}

        HitStackProcessor& processor;
        int layer = -1;            // -1 = the sum
        ParamRef selected;
        juce::String message;      // shown in the header for a while (load errors)
        juce::uint32 messageTime = 0;

        void selectLayer (int newLayer);
        void select (ParamRef);
        void keepSelectionValid();                       // after undo, removed blocks...
        int selectionSerial() const { return serial; }

        const Module* module (juce::uint32 id) const { return processor.getPatch()->find (id); }
        void change (ParamRef, const std::function<void (Param&)>&, const juce::String& gesture = {});
        void setChoice (juce::uint32 module, int choice, int value);
        void loadFiles (const juce::StringArray&, int layer);   // -1 = new layers
        void chooseFile (int layer);
        double layerDelayMs() const;

        static bool isAudioFile (const juce::String& path);

    private:
        int serial = 0;
        std::unique_ptr<juce::FileChooser> chooser;
    };

    // A knob of one block. Pressing it opens its envelope; a dot shows when it has one, or is assigned to a source.
    class Knob : public juce::Component
    {
    public:
        Knob (UiState&, ParamRef, const ParamDef&, juce::Colour accent);
        void refresh (const Param&);
        void resized() override;
        void paint (juce::Graphics&) override;
        void paintOverChildren (juce::Graphics&) override;
        void showMenu();

    private:
        struct KnobSlider : juce::Slider
        {
            Knob& owner;
            explicit KnobSlider (Knob& k) : owner (k) {}
            void mouseDown (const juce::MouseEvent&) override;
            void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Slider::mouseDrag (e); }
            void mouseUp (const juce::MouseEvent& e) override   { if (! e.mods.isPopupMenu()) juce::Slider::mouseUp (e); }
        };

        UiState& ui;
        ParamRef ref;
        const ParamDef& def;
        KnobSlider slider { *this };
        bool hasEnvelope = false, envelopeOn = false, hasMod = false;
    };

    // Adds "Assign to" items for every source to a menu.
    void addSourceItems (juce::PopupMenu&, UiState&, ParamRef);

    // One line under the waveform: the selected knob, its envelope's depth, and what modulates it.
    class EnvelopeBar : public juce::Component
    {
    public:
        explicit EnvelopeBar (UiState&);
        void refresh();
        void paint (juce::Graphics&) override;
        void resized() override;

    private:
        struct SourceBar : juce::Slider
        {
            int source = 0;
        };

        UiState& ui;
        juce::TextButton onButton { "Envelope" }, clearButton { "Clear" }, assignButton { "+ Assign" };
        juce::Slider depth;
        std::vector<std::unique_ptr<SourceBar>> bars;
        ParamRef shown;
        juce::String title, value;
    };

    // A row for one layer, an empty slot, or the sum.
    class LayerStrip : public juce::Component, public juce::FileDragAndDropTarget, public juce::SettableTooltipClient
    {
    public:
        LayerStrip (UiState&, int index);   // -1 = the sum
        void refresh();
        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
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
        std::vector<float> peaks;
        juce::String name;
        juce::TextButton mute { "M" }, solo { "S" }, remove { "x" };
    };

    // The eight macros and the settings that apply while playing.
    class MacroPanel : public juce::Component
    {
    public:
        explicit MacroPanel (UiState&);
        void refresh();
        void paint (juce::Graphics&) override;
        void resized() override;

    private:
        using Attachment = juce::AudioProcessorValueTreeState::SliderAttachment;
        UiState& ui;
        std::array<juce::Slider, numMacros> macros;
        std::array<juce::Label, numMacros> names;
        juce::Slider velocity, release, out;
        juce::Label velocityLabel, releaseLabel, outLabel;
        klaud::ChoiceButtons voices, trigger;
        std::vector<std::unique_ptr<Attachment>> attachments;
    };
}
