#pragma once

#include "Components.h"

namespace hs::ui
{
    // Effects come in families, each with a colour. It is used where effects are told apart: in the menu that adds them
    // and on the small on/off square of a block. Values, envelopes and modulation keep their own three colours.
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

    // The menu that adds an effect: a tile with a picture, name and a few words for each one, by family.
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

        static constexpr int margin = 12, columnGap = 12, tileWidth = 232, tileHeight = 54, tileGap = 5, titleHeight = 24, groupGap = 8;

        // Calls back with every group and every tile, and its place.
        void layOut (const std::function<void (const EffectGroupInfo&, juce::Rectangle<int>)>& title,
                     const std::function<void (ModuleType, juce::Rectangle<int>)>& tile, int* height = nullptr) const;

        std::vector<std::unique_ptr<Tile>> tiles;
    };
}
