#pragma once

#include "Components.h"

namespace hs::ui
{
    class ChainView;

    // One block. Every block has the same size: a title, an optional menu, two or three knobs, up to four value
    // boxes, and behind them a faint picture of what the block does to this very sound (brighter while you turn
    // something). Sample and Control have no picture.
    class ModuleBlock : public juce::Component
    {
    public:
        ModuleBlock (UiState&, const Module&, ChainView&);
        void refresh (const Module&);
        void paint (juce::Graphics&) override;
        void paintOverChildren (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

        juce::uint32 id() const { return module.id; }

    private:
        static constexpr int headerHeight = 26;
        bool isSample() const { return module.type == ModuleType::sample; }
        void paintPicture (juce::Graphics&);
        void showMenu();

        UiState& ui;
        ChainView& chain;
        Module module;
        bool moving = false;
        std::vector<std::unique_ptr<ParamControl>> controls;                    // knobs, then boxes
        std::vector<int> controlParams;
        size_t numKnobs = 0;
        std::vector<std::pair<std::unique_ptr<ChoiceField>, int>> choiceFields;
        std::vector<juce::Component*> fieldOrder;
        std::unique_ptr<juce::ComboBox> menu;
        juce::TextButton remove { "x" };
    };

    // The chain of the current layer, eight equal blocks to a row and a second row when it gets longer, so
    // everything is always in view.
    class ChainView : public juce::Component
    {
    public:
        static constexpr int perRow = 8, gap = 6, blockHeight = 218;

        explicit ChainView (UiState&);
        void refresh();
        int rows() const;
        static int heightFor (int rows) { return rows * blockHeight + (rows - 1) * gap; }
        void resized() override;
        void paintOverChildren (juce::Graphics&) override;
        void showAddMenu (juce::Component& target, int position);

        // Called by a block while its header is dragged.
        void dragBlock (juce::uint32 id, juce::Point<int> screen);
        void dropBlock (juce::uint32 id);

        ModuleBlock* block (juce::uint32 id);

    private:
        // The empty cell after the last block, and the thin zones between blocks that show a plus under the mouse.
        struct AddButton : juce::Button
        {
            explicit AddButton (bool isCell) : juce::Button ("Add effect"), cell (isCell) {}
            void paintButton (juce::Graphics&, bool, bool) override;
            bool cell;
        };

        int firstEffect() const { return source != nullptr ? 1 : 0; }
        int numCells() const { return firstEffect() + (int) effects.size(); }
        bool showsAddCell() const { return (int) effects.size() < maxModules && (numCells() % perRow != 0 || numCells() == 0); }
        juce::Rectangle<int> cell (int index) const;

        UiState& ui;
        std::unique_ptr<ModuleBlock> source;
        std::vector<std::unique_ptr<ModuleBlock>> effects;
        std::vector<std::unique_ptr<AddButton>> between;
        AddButton add { true };
        int layer = -2, dropAt = -1;
    };
}
