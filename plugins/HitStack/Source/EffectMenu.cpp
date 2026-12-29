#include "EffectMenu.h"

namespace hs::ui
{
    const std::vector<EffectGroupInfo>& effectGroups()
    {
        using T = ModuleType;
        static const std::vector<EffectGroupInfo> groups {
            { EffectGroup::distort,  "Distort",  juce::Colour (0xfff27d6b), { T::distortion, T::erode, T::ringMod } },
            { EffectGroup::modulation, "Modulation", juce::Colour (0xffe2e6ee), { T::fm, T::am } },
            { EffectGroup::utility,  "Utility",  juce::Colour (0xff8c97ad), { T::control } },
            { EffectGroup::dynamics, "Dynamics", juce::Colour (0xff93d167), { T::compressor, T::transient } },
            { EffectGroup::tone,     "Tone",     juce::Colour (0xff3fccba), { T::filter, T::eq, T::allpass } },
            { EffectGroup::space,    "Space",    juce::Colour (0xffec86c6), { T::reverb } } };
        return groups;
    }

    juce::Colour groupColour (ModuleType type)
    {
        for (auto& g : effectGroups())
            if (std::find (g.types.begin(), g.types.end(), type) != g.types.end())
                return g.colour;
        return colours::wave;
    }

    //==============================================================================
    void drawEffectIcon (juce::Graphics& g, ModuleType type, juce::Rectangle<float> r, juce::Colour colour)
    {
        constexpr float tau = juce::MathConstants<float>::twoPi;
        const auto X = [r] (float x) { return r.getX() + x * r.getWidth(); };
        const auto Y = [r] (float y) { return r.getCentreY() - y * r.getHeight() * 0.5f; };   // -1..1
        const auto line = [&] (auto&& f, float alpha = 1.0f, float width = 1.8f)
        {
            juce::Path p;
            const int n = juce::roundToInt (r.getWidth() * 2.0f);
            for (int i = 0; i <= n; ++i)
            {
                const float x = (float) i / (float) n;
                i == 0 ? p.startNewSubPath (X (x), Y (f (x))) : p.lineTo (X (x), Y (f (x)));
            }
            g.setColour (colour.withMultipliedAlpha (alpha));
            g.strokePath (p, juce::PathStrokeType (width, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            return p;
        };
        // The same with the area down to `base` filled.
        const auto filled = [&] (auto&& f, float base)
        {
            auto p = line (f);
            p.lineTo (r.getRight(), Y (base));
            p.lineTo (r.getX(), Y (base));
            p.closeSubPath();
            g.setColour (colour.withMultipliedAlpha (0.22f));
            g.fillPath (p);
        };

        switch (type)
        {
            case ModuleType::distortion:   // a sine and what clipping leaves of it
                line ([] (float x) { return std::sin (tau * 1.5f * x); }, 0.35f, 1.2f);
                line ([] (float x) { return juce::jlimit (-0.55f, 0.55f, 1.8f * std::sin (tau * 1.5f * x)); });
                break;
            case ModuleType::erode:        // a sine with grit on it
                line ([] (float x)
                {
                    const auto grain = (juce::uint32) (x * 34.0f + 1.0f) * 2654435761u;
                    return 0.62f * std::sin (tau * x) + 0.5f * ((float) (grain >> 24) / 255.0f - 0.5f);
                }, 1.0f, 1.5f);
                break;
            case ModuleType::ringMod:      // fast wave inside a slow one
                line ([] (float x) { return 0.95f * std::sin (tau * 0.5f * 2.0f * x); }, 0.35f, 1.2f);
                line ([] (float x) { return -0.95f * std::sin (tau * 0.5f * 2.0f * x); }, 0.35f, 1.2f);
                line ([] (float x) { return 0.95f * std::sin (tau * x) * std::sin (tau * 9.0f * x); }, 1.0f, 1.4f);
                break;
            case ModuleType::fm:           // one wave, dense and wide in turn
                line ([] (float x) { return 0.85f * std::sin (tau * (4.5f * x + 0.55f * std::sin (tau * 1.5f * x))); }, 1.0f, 1.6f);
                break;
            case ModuleType::am:           // a fast wave that swells
                line ([] (float x) { return 0.25f + 0.7f * std::sin (tau * (x - 0.25f)) * 0.5f + 0.35f; }, 0.35f, 1.2f);
                line ([] (float x) { return (0.6f + 0.35f * std::sin (tau * (x - 0.25f))) * std::sin (tau * 9.0f * x); }, 1.0f, 1.4f);
                break;
            case ModuleType::compressor:   // the knee: in across, out up
                line ([] (float x) { return 2.0f * x - 1.0f; }, 0.35f, 1.2f);
                filled ([] (float x) { return x < 0.5f ? 2.0f * x - 1.0f : (x - 0.5f) * 0.5f; }, -1.0f);
                break;
            case ModuleType::transient:    // a spike and its body
                filled ([] (float x) { return -0.9f + (x < 0.12f ? x / 0.12f * 1.85f : 1.35f * std::exp (-(x - 0.12f) * 22.0f) + 0.5f * std::exp (-(x - 0.12f) * 1.8f)); }, -0.9f);
                break;
            case ModuleType::filter:       // low-pass with some resonance
                filled ([] (float x) { const float w = std::pow (2.0f, (x - 0.62f) * 8.0f), d = 1.0f - w * w;
                                       return juce::jlimit (-0.95f, 1.0f, 0.1f + 0.095f * juce::Decibels::gainToDecibels (1.0f / std::sqrt (d * d + 0.16f * w * w))); }, -0.95f);
                break;
            case ModuleType::eq:           // a cut, a bell
                line ([] (float) { return 0.0f; }, 0.35f, 1.2f);
                filled ([] (float x) { const auto bell = [x] (float at, float w) { return std::exp (-(x - at) * (x - at) / w); };
                                       return 0.85f * bell (0.68f, 0.012f) - 0.75f * bell (0.24f, 0.01f); }, 0.0f);
                break;
            case ModuleType::allpass:      // a click smeared into a falling chirp
                line ([] (float x) { return 0.95f * std::pow (1.0f - x, 0.6f) * std::sin (tau * 7.0f * std::pow (x, 0.45f)); }, 1.0f, 1.5f);
                break;
            case ModuleType::reverb:       // the hit and its reflections
                for (int i = 0; i < 11; ++i)
                {
                    const float x = (float) i / 10.0f, h = i == 0 ? 1.0f : 0.78f * std::exp (-x * 2.4f) * (i % 2 == 0 ? 0.78f : 1.0f);
                    const auto bar = juce::Rectangle<float> (2.4f, r.getHeight() * h).withCentre ({ r.getX() + 1.2f + x * (r.getWidth() - 2.4f), r.getCentreY() });
                    g.setColour (colour.withMultipliedAlpha (i == 0 ? 1.0f : 0.8f - 0.45f * x));
                    g.fillRoundedRectangle (bar, 1.2f);
                }
                break;
            case ModuleType::control:      // three faders
                for (int i = 0; i < 3; ++i)
                {
                    const float y = r.getY() + r.getHeight() * (0.14f + 0.36f * (float) i), at = X (i == 0 ? 0.72f : i == 1 ? 0.5f : 0.28f);
                    g.setColour (colour.withMultipliedAlpha (0.35f));
                    g.fillRoundedRectangle (r.getX(), y - 1.0f, r.getWidth(), 2.0f, 1.0f);
                    g.setColour (colour);
                    g.fillEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre ({ at, y }));
                }
                break;
            case ModuleType::sample:
            case ModuleType::numTypes: break;
        }
    }

    juce::Colour waveColour (Wave w)
    {
        return w == Wave::white ? juce::Colour (0xffe2e6ee) : w == Wave::pink ? juce::Colour (0xfff49ac1) : w == Wave::brown ? juce::Colour (0xffc08a5c) : colours::wave;
    }

    void drawWaveIcon (juce::Graphics& g, Wave wave, juce::Rectangle<float> r, juce::Colour colour, float cycles)
    {
        juce::Path p;
        if (isNoise (wave))
        {
            // From a real one: every pixel column a step further, the darker the colour the smaller the steps.
            const auto& noise = Noise::get (wave).left;
            const int step = wave == Wave::white ? 7 : wave == Wave::pink ? 4 : 5, n = juce::roundToInt (r.getWidth());
            float low = 1.0f, high = -1.0f;
            for (int i = 0; i <= n; ++i)
            {
                low = std::min (low, noise[(size_t) (i * step)]);
                high = std::max (high, noise[(size_t) (i * step)]);
            }
            for (int i = 0; i <= n; ++i)
            {
                const juce::Point<float> at (r.getX() + (float) i * r.getWidth() / (float) n, r.getBottom() - (noise[(size_t) (i * step)] - low) / (high - low) * r.getHeight());
                i == 0 ? p.startNewSubPath (at) : p.lineTo (at);
            }
            g.setColour (colour);
            g.strokePath (p, juce::PathStrokeType (1.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            return;
        }
        // Corners where they belong: at every eighth of a cycle or so, and both ends of each jump.
        const auto shape = [wave] (float t)   // t = just before or after an edge as well
        {
            const float x = t - std::floor (t);
            switch (wave)
            {
                case Wave::square:   return x < 0.5f ? 1.0f : -1.0f;
                case Wave::saw:      return x < 0.5f ? 2.0f * x : 2.0f * x - 2.0f;
                case Wave::triangle: return x < 0.25f ? 4.0f * x : x < 0.75f ? 2.0f - 4.0f * x : 4.0f * x - 4.0f;
                case Wave::none: case Wave::sine: case Wave::white: case Wave::pink: case Wave::brown: break;
            }
            return std::sin (juce::MathConstants<float>::twoPi * x);
        };
        const auto add = [&] (float t)
        {
            p.lineTo (r.getX() + t / cycles * r.getWidth(), r.getCentreY() - shape (t) * r.getHeight() * 0.42f);
        };
        p.startNewSubPath (r.getX(), r.getCentreY());
        const int parts = juce::roundToInt (cycles * 32.0f);
        for (int i = 0; i <= parts; ++i)
        {
            const float t = (float) i / 32.0f;
            if (i > 0)
                add (t - 1.0e-4f);
            if (i < parts)
                add (t + 1.0e-4f);
        }
        g.setColour (colour);
        g.strokePath (p, juce::PathStrokeType (1.7f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
    }

    //==============================================================================
    void TileMenu::Tile::paintButton (juce::Graphics& g, bool over, bool down)
    {
        const auto& pal = palette();
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (over ? item.colour.withAlpha (down ? 0.3f : 0.2f) : pal.background.withAlpha (0.55f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (over ? item.colour : pal.panelOutline);
        g.drawRoundedRectangle (r, 5.0f, 1.0f);

        const auto picture = r.removeFromRight (74.0f).reduced (4.0f);
        g.setColour (colours::plot);
        g.fillRoundedRectangle (picture, 4.0f);
        item.draw (g, picture.reduced (8.0f, 5.0f), item.colour);

        g.setColour (pal.text);
        g.setFont (klaud::font (14.5f, true));
        g.drawText (getName(), r.withTrimmedLeft (11.0f), juce::Justification::centredLeft, false);
    }

    TileMenu::TileMenu (std::vector<Group> content, std::function<void (int)> onChosen) : CustomComponent (false), groups (std::move (content))
    {
        for (auto& group : groups)
            for (auto& entry : group.items)
            {
                auto& t = *tiles.emplace_back (std::make_unique<Tile> (entry));
                t.onClick = [this, id = entry.id, onChosen]
                {
                    onChosen (id);
                    triggerMenuItem();
                };
                addAndMakeVisible (t);
            }
        int w = 0, h = 0;
        getIdealSize (w, h);
        setSize (w, h);
    }

    // Two columns of about the same height: a narrow menu has room to the right of the mouse nearly everywhere.
    void TileMenu::layOut (const std::function<void (const Group&, juce::Rectangle<int>)>& title,
                           const std::function<void (int, juce::Rectangle<int>)>& place, int* height) const
    {
        int bottom[] { margin, margin };
        for (auto& g : groups)
        {
            const int x = margin + g.column * (tileWidth + columnGap);
            int& y = bottom[g.column];
            if (y > margin)
                y += groupGap - tileGap;
            title (g, { x, y, tileWidth, titleHeight });
            y += titleHeight;
            for (auto& entry : g.items)
            {
                place (entry.id, { x, y, tileWidth, tileHeight });
                y += tileHeight + tileGap;
            }
        }
        if (height != nullptr)
            *height = std::max (bottom[0], bottom[1]) - tileGap + margin;
    }

    void TileMenu::getIdealSize (int& width, int& height)
    {
        width = 2 * margin + 2 * tileWidth + columnGap;
        layOut ([] (auto&, auto) {}, [] (auto, auto) {}, &height);
    }

    void TileMenu::paint (juce::Graphics& g)
    {
        layOut ([&] (const Group& group, juce::Rectangle<int> r)
        {
            g.setColour (group.colour);
            g.setFont (klaud::font (12.5f, true));
            g.drawText (group.title, r.withTrimmedBottom (3).withTrimmedLeft (2), juce::Justification::centredLeft, false);
        }, [] (auto, auto) {});
    }

    void TileMenu::resized()
    {
        layOut ([] (auto&, auto) {}, [this] (int id, juce::Rectangle<int> r) { tileFor (id)->setBounds (r); });
    }

    juce::Button* TileMenu::tileFor (int id)
    {
        for (auto& t : tiles)
            if (t->item.id == id)
                return t.get();
        return nullptr;
    }

    void TileMenu::show (juce::Component& owner, std::vector<Group> groups, const juce::String& title, std::function<void (int)> onChosen)
    {
        // The choice is acted on after the menu has closed.
        auto chosen = std::make_shared<int> (-1);
        auto content = std::make_unique<TileMenu> (std::move (groups), [chosen] (int id) { *chosen = id; });

        // JUCE would put a menu that doesn't fit below the mouse above it: give it a spot where it does fit.
        const auto mouse = juce::Desktop::getMousePosition();
        auto spot = mouse;
        if (const auto* screen = juce::Desktop::getInstance().getDisplays().getDisplayForPoint (juce::Desktop::getInstance().getMainMouseSource().getScreenPosition()))
        {
            const float scale = juce::Component::getApproximateScaleFactorForComponent (&owner);
            const int bottomMost = screen->userBounds.getSmallestIntegerContainer().getBottom() - juce::roundToInt ((float) (content->getHeight() + 46) * scale);
            spot.y = std::max (screen->userBounds.getSmallestIntegerContainer().getY(), std::min (mouse.y, bottomMost));
        }

        juce::PopupMenu menu;
        menu.setLookAndFeel (&owner.getLookAndFeel());
        menu.addCustomItem (1, std::move (content), nullptr, title);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (owner)
                                                      .withTargetScreenArea (juce::Rectangle<int> (spot.x, spot.y, 1, 1))
                                                      .withDeletionCheck (owner),
                            [chosen, onChosen] (int)
                            {
                                if (*chosen >= 0)
                                    onChosen (*chosen);
                            });
    }

    //==============================================================================
    EffectMenu::EffectMenu (std::function<void (ModuleType)> onChosen) : TileMenu (content(), [onChosen] (int id) { onChosen ((ModuleType) id); }) {}

    std::vector<TileMenu::Group> EffectMenu::content()
    {
        std::vector<Group> all;
        for (auto& g : effectGroups())
        {
            const bool left = g.group == EffectGroup::distort || g.group == EffectGroup::modulation || g.group == EffectGroup::utility;
            auto& group = all.emplace_back (Group { g.name, g.colour, left ? 0 : 1, {} });
            for (auto type : g.types)
                group.items.push_back ({ (int) type, defOf (type).name, g.colour,
                                         [type] (juce::Graphics& gr, juce::Rectangle<float> r, juce::Colour c) { drawEffectIcon (gr, type, r, c); } });
        }
        return all;
    }

    void EffectMenu::show (juce::Component& owner, std::function<void (ModuleType)> onChosen)
    {
        TileMenu::show (owner, content(), "Add an effect", [onChosen] (int id) { onChosen ((ModuleType) id); });
    }

    WaveMenu::WaveMenu (std::function<void (Wave)> onChosen) : TileMenu (content(), [onChosen] (int id) { onChosen ((Wave) id); }) {}

    std::vector<TileMenu::Group> WaveMenu::content()
    {
        std::vector<Group> all { { "Wave", colours::wave, 0, {} }, { "Noise", waveColour (Wave::white), 1, {} } };
        for (int i = 1; i < numWaves; ++i)
        {
            const auto w = (Wave) i;
            all[isNoise (w) ? 1 : 0].items.push_back ({ i, juce::String (waveName (w)).upToFirstOccurrenceOf (" ", false, false), waveColour (w),
                                                        [w] (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c) { drawWaveIcon (g, w, r, c); } });
        }
        return all;
    }

    void WaveMenu::show (juce::Component& owner, const juce::String& title, std::function<void (Wave)> onChosen)
    {
        TileMenu::show (owner, content(), title, [onChosen] (int id) { onChosen ((Wave) id); });
    }
}
