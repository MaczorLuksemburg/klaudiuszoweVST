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
        bool showsWave() const { return forWave; }     // a wave has other controls than a file

    private:
        static constexpr int headerHeight = 26;
        Wave wave() const;                       // Sample only: what this layer generates, none = a file
        bool isSample() const { return module.type == ModuleType::sample; }
        int pictureTop() const { return headerHeight + (menu != nullptr || draw != nullptr ? 29 : 0); }
        void paintPicture (juce::Graphics&);
        void showMenu();

        UiState& ui;
        ChainView& chain;
        Module module;
        bool moving = false;
        const bool forWave;
        std::vector<std::unique_ptr<ParamControl>> controls;                    // knobs, then boxes
        std::vector<int> controlParams;
        size_t numKnobs = 0;
        std::vector<std::pair<std::unique_ptr<ChoiceField>, int>> choiceFields;
        std::vector<juce::Component*> fieldOrder;
        std::unique_ptr<juce::ComboBox> menu;     // FM and AM: whose sound they listen to. A wave: which one
        static constexpr int newWave = 1000;      // the ids of "New wave" in FM's and AM's menu start here
        std::vector<std::pair<juce::uint32, juce::String>> sounds;   // what that menu offers
        void refreshSounds();
        std::unique_ptr<juce::TextButton> draw;   // EQ: opens its curve in the big display
        juce::TextButton remove { "x" };
        std::unique_ptr<juce::TextButton> backwards, loop;   // Sample only
    };

    // The chain of the current layer in one row, eight blocks wide. Longer chains scroll: the bar below (its room is
    // always kept, so nothing jumps), and the mouse wheel anywhere but on a control.
    class ChainView : public juce::Component, private juce::ScrollBar::Listener
    {
    public:
        static constexpr int perRow = 8, gap = 6, blockHeight = 218, scrollHeight = 12;
        static constexpr int height = blockHeight + scrollHeight;

        explicit ChainView (UiState&);
        void refresh();
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        void scrollTo (double position);
        double scrolled() const { return offset; }
        double scrollRange() const { return std::max (0.0, contentWidth() - getWidth()); }
        void resized() override;
        void paintOverChildren (juce::Graphics&) override;
        void showAddMenu (int position);                // at the mouse
        void showAddMenuAfter (juce::uint32 id);
        void addEffect (ModuleType, int position);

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
        bool showsAddCell() const { return (int) effects.size() < maxModules; }
        float step() const { return (float) (getWidth() + gap) / (float) perRow; }
        double contentWidth() const { return (double) (step() * (float) (numCells() + (showsAddCell() ? 1 : 0))) - gap; }
        juce::Rectangle<int> cell (int index) const;
        void reveal (juce::uint32 id);
        void scrollBarMoved (juce::ScrollBar*, double start) override { scrollTo (start); }

        UiState& ui;
        std::unique_ptr<ModuleBlock> source;
        std::vector<std::unique_ptr<ModuleBlock>> effects;
        std::vector<std::unique_ptr<AddButton>> between;
        AddButton add { true };
        juce::ScrollBar bar { false };
        double offset = 0.0;
        juce::uint32 added = 0;
        int layer = -2, dropAt = -1;
    };
}
