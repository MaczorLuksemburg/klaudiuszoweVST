#pragma once

#include "Components.h"

namespace hs::ui
{
    // The little picture in a block: transfer curve, filter response... The distortion's "Draw" curve is edited here.
    class BlockDisplay : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        BlockDisplay (UiState&, juce::uint32 module);
        void refresh (const Module&, const Layer*);
        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;

    private:
        bool drawable() const { return module.type == ModuleType::distortion && module.choices[distP::mode] == dsp::drawShape; }
        juce::Point<float> toScreen (ShapePoint) const;
        ShapePoint fromScreen (juce::Point<float>) const;
        float value (int i) const { return module.params[(size_t) i].value; }

        UiState& ui;
        Module module;
        SamplePtr sample;
        int dragging = -1;
    };

    class ChainView;

    // One block: a header (on/off, drag to move, remove), its choices, its display and its knobs.
    class ModuleBlock : public juce::Component
    {
    public:
        ModuleBlock (UiState&, const Module&, ChainView&);
        void refresh (const Module&, const Layer*);
        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;

        juce::uint32 id() const { return moduleId; }
        static int widthOf (ModuleType);

    private:
        bool isFixed() const { return type == ModuleType::sample || type == ModuleType::output; }
        void showMenu();

        UiState& ui;
        ChainView& chain;
        juce::uint32 moduleId;
        ModuleType type;
        bool on = true, moving = false;
        BlockDisplay display;
        std::vector<std::unique_ptr<Knob>> knobs;
        struct Choice
        {
            std::unique_ptr<juce::ComboBox> box;
            std::unique_ptr<klaud::ChoiceButtons> buttons;
        };
        std::vector<Choice> choices;
        juce::TextButton power { "" }, remove { "x" };
    };

    // The chain of the current layer: Sample, any number of effects in any order, Output.
    class ChainView : public juce::Component
    {
    public:
        explicit ChainView (UiState&);
        void refresh();
        void resized() override;
        void showAddMenu (juce::Component& target, int position);

        // Called by a block while its header is dragged.
        void dragBlock (juce::uint32 id, int screenX);
        void dropBlock (juce::uint32 id);

        ModuleBlock* block (juce::uint32 id);

    private:
        struct AddButton : juce::Button
        {
            explicit AddButton (bool isLarge) : juce::Button ("Add effect"), large (isLarge) {}
            void paintButton (juce::Graphics&, bool, bool) override;
            bool large;
        };

        struct Content : juce::Component
        {
            int marker = -1;
            void paintOverChildren (juce::Graphics&) override;
        };

        void layoutContent();

        UiState& ui;
        juce::Viewport viewport;
        Content content;
        std::unique_ptr<ModuleBlock> source, output;
        std::vector<std::unique_ptr<ModuleBlock>> effects;
        std::vector<std::unique_ptr<AddButton>> between;
        AddButton add { true };
        int layer = -2, dropAt = -1;
    };
}
