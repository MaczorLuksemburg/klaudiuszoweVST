#pragma once

#include "Components.h"

namespace hs::ui
{
    // Effects come in families, each with a colour. It is used where effects are told apart: in the menu that adds them
    // and on a block's picture and on/off square. Values, envelopes and modulation keep their own three colours.
    enum class EffectGroup { distort, modulation, dynamics, tone, space, utility };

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

    // One and a half cycles of a wave, or a stretch of noise.
    void drawWaveIcon (juce::Graphics&, Wave, juce::Rectangle<float>, juce::Colour, float cycles = 1.5f);
    juce::Colour waveColour (Wave);

    // A menu of small tiles in two columns, each with a name and a picture, under coloured titles.
    class TileMenu : public juce::PopupMenu::CustomComponent
    {
    public:
        struct Item { int id; juce::String name; juce::Colour colour; std::function<void (juce::Graphics&, juce::Rectangle<float>, juce::Colour)> draw; };
        struct Group { juce::String title; juce::Colour colour; int column; std::vector<Item> items; };

        TileMenu (std::vector<Group>, std::function<void (int)> onChosen);

        void getIdealSize (int& width, int& height) override;
        void paint (juce::Graphics&) override;
        void resized() override;
        juce::Button* tileFor (int id);

        // Opens with its top left corner at the mouse. Where the screen ends it slides back just enough to fit.
        static void show (juce::Component& owner, std::vector<Group>, const juce::String& title, std::function<void (int)> onChosen);

    private:
        struct Tile : juce::Button
        {
            explicit Tile (const Item& i) : juce::Button (i.name), item (i) {}
            void paintButton (juce::Graphics&, bool over, bool down) override;
            Item item;
        };

        static constexpr int margin = 10, columnGap = 10, tileWidth = 196, tileHeight = 36, tileGap = 4, titleHeight = 20, groupGap = 7;

        // Calls back with every group and every tile, and its place.
        void layOut (const std::function<void (const Group&, juce::Rectangle<int>)>& title,
                     const std::function<void (int id, juce::Rectangle<int>)>& tile, int* height = nullptr) const;

        std::vector<Group> groups;
        std::vector<std::unique_ptr<Tile>> tiles;
    };

    // The effects by family.
    struct EffectMenu : TileMenu
    {
        explicit EffectMenu (std::function<void (ModuleType)> onChosen);
        juce::Button* tile (ModuleType t) { return tileFor ((int) t); }
        static std::vector<Group> content();
        static void show (juce::Component& owner, std::function<void (ModuleType)> onChosen);
    };

    // Waves on the left, noise on the right.
    struct WaveMenu : TileMenu
    {
        explicit WaveMenu (std::function<void (Wave)> onChosen);
        juce::Button* tile (Wave w) { return tileFor ((int) w); }
        static std::vector<Group> content();
        static void show (juce::Component& owner, const juce::String& title, std::function<void (Wave)> onChosen);
    };
}
