#pragma once

#include "Components.h"

namespace hs::ui
{
    // Effects come in families, each with a colour. It is used where effects are told apart: in the menu that adds them
    // and on a block's picture and on/off square. Values, envelopes and modulation keep their own three colours.
    enum class EffectGroup { distort, dynamics, tone, space, utility };

    struct EffectGroupInfo
    {
        EffectGroup group;
        const char* name;
        juce::Colour colour;
        std::vector<ModuleType> types;
    };

    const std::vector<EffectGroupInfo>& effectGroups();
    juce::Colour groupColour (ModuleType);

    // What the effect does, drawn small.
    void drawEffectIcon (juce::Graphics&, ModuleType, juce::Rectangle<float>, juce::Colour);

    // The menu that adds an effect: a small tile with the name and a picture for each one, by family.
    class EffectMenu : public juce::PopupMenu::CustomComponent
    {
    public:
        explicit EffectMenu (std::function<void (ModuleType)> onChosen);

        void getIdealSize (int& width, int& height) override;
        void paint (juce::Graphics&) override;
        void resized() override;
        juce::Button* tile (ModuleType);

        // Opens with its top left corner at the mouse. Where the screen ends it slides back just enough to fit.
        static void show (juce::Component& owner, std::function<void (ModuleType)> onChosen);

    private:
        struct Tile : juce::Button
        {
            Tile (ModuleType, juce::Colour);
            void paintButton (juce::Graphics&, bool over, bool down) override;
            ModuleType type;
            juce::Colour colour;
        };

        static constexpr int margin = 10, columnGap = 10, tileWidth = 196, tileHeight = 36, tileGap = 4, titleHeight = 20, groupGap = 7;

        // Calls back with every group and every tile, and its place.
        void layOut (const std::function<void (const EffectGroupInfo&, juce::Rectangle<int>)>& title,
                     const std::function<void (ModuleType, juce::Rectangle<int>)>& tile, int* height = nullptr) const;

        std::vector<std::unique_ptr<Tile>> tiles;
    };
}
