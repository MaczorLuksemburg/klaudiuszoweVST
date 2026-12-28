#include "EffectMenu.h"

namespace hs::ui
{
    const std::vector<EffectGroupInfo>& effectGroups()
    {
        using T = ModuleType;
        static const std::vector<EffectGroupInfo> groups {
            { EffectGroup::distort,  "Distort",  juce::Colour (0xfff27d6b), { T::distortion, T::erode, T::ringMod } },
            { EffectGroup::dynamics, "Dynamics", juce::Colour (0xff93d167), { T::compressor, T::transient } },
            { EffectGroup::tone,     "Tone",     juce::Colour (0xff3fccba), { T::filter, T::eq, T::allpass } },
            { EffectGroup::space,    "Space",    juce::Colour (0xffec86c6), { T::reverb } },
            { EffectGroup::utility,  "Utility",  juce::Colour (0xffb4bccb), { T::control } } };
        return groups;
    }

    juce::Colour groupColour (ModuleType type)
    {
        for (auto& g : effectGroups())
            if (std::find (g.types.begin(), g.types.end(), type) != g.types.end())
                return g.colour;
        return colours::wave;
    }

    static const char* fewWords (ModuleType type)
    {
        switch (type)
        {
            case ModuleType::distortion: return "Soft, hard, fold or drawn";
            case ModuleType::erode:      return "Digital grit and noise";
            case ModuleType::ringMod:    return "Bells, metal, robots";
            case ModuleType::compressor: return "Evens out, adds punch";
            case ModuleType::transient:  return "Attack and body, up or down";
            case ModuleType::filter:     return "Low, high, band, notch";
            case ModuleType::eq:         return "Low, mid and high";
            case ModuleType::allpass:    return "Zaps and laser kicks";
            case ModuleType::reverb:     return "Room around the hit";
            case ModuleType::control:    return "Volume, pan, width";
            case ModuleType::sample:
            case ModuleType::numTypes:   break;
        }
        return "";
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

    //==============================================================================
    EffectMenu::Tile::Tile (ModuleType t, juce::Colour c) : juce::Button (defOf (t).name), type (t), colour (c) {}

    void EffectMenu::Tile::paintButton (juce::Graphics& g, bool over, bool down)
    {
        const auto& pal = palette();
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (over ? colour.withAlpha (down ? 0.3f : 0.2f).overlaidWith (juce::Colours::transparentBlack) : pal.background.withAlpha (0.55f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (over ? colour : pal.panelOutline);
        g.drawRoundedRectangle (r, 5.0f, 1.0f);

        const auto picture = r.removeFromLeft (76.0f).reduced (6.0f);
        g.setColour (colours::plot);
        g.fillRoundedRectangle (picture, 4.0f);
        drawEffectIcon (g, type, picture.reduced (8.0f, 8.0f), colour);

        r = r.withTrimmedLeft (5.0f).withTrimmedRight (6.0f).withSizeKeepingCentre (r.getWidth() - 11.0f, 36.0f);
        g.setColour (pal.text);
        g.setFont (klaud::font (14.5f, true));
        g.drawText (getName(), r.removeFromTop (19.0f), juce::Justification::centredLeft, false);
        g.setColour (over ? pal.text : pal.textDim);
        g.setFont (klaud::font (12.0f));
        g.drawFittedText (fewWords (type), r.toNearestInt(), juce::Justification::centredLeft, 1, 0.85f);
    }

    EffectMenu::EffectMenu (std::function<void (ModuleType)> onChosen) : CustomComponent (false)
    {
        for (auto& group : effectGroups())
            for (auto type : group.types)
            {
                auto& t = *tiles.emplace_back (std::make_unique<Tile> (type, group.colour));
                t.onClick = [this, type, onChosen]
                {
                    onChosen (type);
                    triggerMenuItem();
                };
                addAndMakeVisible (t);
            }
        int w = 0, h = 0;
        getIdealSize (w, h);
        setSize (w, h);
    }

    // Two columns of about the same height: a narrow menu has room to the right of the mouse nearly everywhere.
    void EffectMenu::layOut (const std::function<void (const EffectGroupInfo&, juce::Rectangle<int>)>& title,
                             const std::function<void (ModuleType, juce::Rectangle<int>)>& place, int* height) const
    {
        int bottom[] { margin, margin };
        for (auto& g : effectGroups())
        {
            const int column = g.group == EffectGroup::distort || g.group == EffectGroup::dynamics ? 0 : 1;
            const int x = margin + column * (tileWidth + columnGap);
            int& y = bottom[column];
            if (y > margin)
                y += groupGap - tileGap;
            title (g, { x, y, tileWidth, titleHeight });
            y += titleHeight;
            for (auto t : g.types)
            {
                place (t, { x, y, tileWidth, tileHeight });
                y += tileHeight + tileGap;
            }
        }
        if (height != nullptr)
            *height = std::max (bottom[0], bottom[1]) - tileGap + margin;
    }

    void EffectMenu::getIdealSize (int& width, int& height)
    {
        width = 2 * margin + 2 * tileWidth + columnGap;
        layOut ([] (auto&, auto) {}, [] (auto, auto) {}, &height);
    }

    void EffectMenu::paint (juce::Graphics& g)
    {
        layOut ([&] (const EffectGroupInfo& group, juce::Rectangle<int> r)
        {
            g.setColour (group.colour);
            g.setFont (klaud::font (12.5f, true));
            g.drawText (group.name, r.withTrimmedBottom (4), juce::Justification::centredLeft, false);
        }, [] (auto, auto) {});
    }

    void EffectMenu::resized()
    {
        layOut ([] (auto&, auto) {}, [this] (ModuleType type, juce::Rectangle<int> r) { tile (type)->setBounds (r); });
    }

    juce::Button* EffectMenu::tile (ModuleType type)
    {
        for (auto& t : tiles)
            if (t->type == type)
                return t.get();
        return nullptr;
    }

    void EffectMenu::show (juce::Component& owner, std::function<void (ModuleType)> onChosen)
    {
        // The choice is acted on after the menu has closed.
        auto chosen = std::make_shared<ModuleType> (ModuleType::numTypes);
        auto content = std::make_unique<EffectMenu> ([chosen] (ModuleType t) { *chosen = t; });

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
        menu.addCustomItem (1, std::move (content), nullptr, "Add an effect");
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (owner)
                                                      .withTargetScreenArea (juce::Rectangle<int> (spot.x, spot.y, 1, 1))
                                                      .withDeletionCheck (owner),
                            [chosen, onChosen] (int)
                            {
                                if (*chosen != ModuleType::numTypes)
                                    onChosen (*chosen);
                            });
    }
}
