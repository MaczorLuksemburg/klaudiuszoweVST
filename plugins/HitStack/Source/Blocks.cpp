#include "Blocks.h"

namespace hs::ui
{
    namespace
    {
        constexpr int gapWidth = 18, addWidth = 96, headerHeight = 26;
    }

    //==============================================================================
    BlockDisplay::BlockDisplay (UiState& s, juce::uint32 id) : ui (s), module (*s.module (id)) {}

    void BlockDisplay::refresh (const Module& m, const Layer* layer)
    {
        module = m;
        sample = layer != nullptr && m.type == ModuleType::sample ? layer->sample : nullptr;
        setTooltip (drawable() ? "Click: add a point. Drag: move it. Right-click: remove. Left is quiet, right is loud" : "");
        repaint();
    }

    juce::Point<float> BlockDisplay::toScreen (ShapePoint p) const
    {
        const auto r = getLocalBounds().toFloat().reduced (5.0f);
        return { r.getX() + p.x * r.getWidth(), r.getBottom() - p.y * r.getHeight() };
    }

    ShapePoint BlockDisplay::fromScreen (juce::Point<float> p) const
    {
        const auto r = getLocalBounds().toFloat().reduced (5.0f);
        return { juce::jlimit (0.0f, 1.0f, (p.x - r.getX()) / r.getWidth()), juce::jlimit (0.0f, 1.0f, (r.getBottom() - p.y) / r.getHeight()) };
    }

    void BlockDisplay::paint (juce::Graphics& g)
    {
        const auto colour = moduleColour (module.type).withMultipliedAlpha (module.on ? 1.0f : 0.35f);
        const auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff0d0e13));
        g.fillRoundedRectangle (r, 4.0f);
        const auto area = r.reduced (5.0f);
        const juce::PathStrokeType stroke (1.8f, juce::PathStrokeType::curved);

        // y in 0..1 over x in 0..1
        const auto plot = [&] (const std::function<float (float)>& f, bool fill = true)
        {
            juce::Path line;
            for (float x = 0.0f; x <= area.getWidth(); x += 1.0f)
            {
                const float y = area.getBottom() - juce::jlimit (0.0f, 1.0f, f (x / area.getWidth())) * area.getHeight();
                x == 0.0f ? line.startNewSubPath (area.getX(), y) : line.lineTo (area.getX() + x, y);
            }
            g.setColour (colour);
            g.strokePath (line, stroke);
            if (fill)
            {
                line.lineTo (area.getRight(), area.getBottom());
                line.lineTo (area.getX(), area.getBottom());
                line.closeSubPath();
                g.setColour (colour.withMultipliedAlpha (0.12f));
                g.fillPath (line);
            }
        };
        const auto faint = juce::Colours::white.withAlpha (0.07f);
        const auto hz = [] (float x) { return 20.0f * std::pow (1000.0f, x); };
        const auto responseY = [] (float gain) { return 0.5f + juce::Decibels::gainToDecibels (gain, -60.0f) / 60.0f; };   // +-30 dB

        switch (module.type)
        {
            case ModuleType::distortion:
            {
                if (drawable())
                {
                    g.setColour (faint);
                    g.drawLine ({ area.getBottomLeft(), area.getTopRight() }, 1.0f);
                    juce::Path line;
                    line.startNewSubPath (toScreen ({ 0.0f, module.shape.front().x <= 0.0f ? module.shape.front().y : 0.0f }));
                    for (auto& p : module.shape)
                        line.lineTo (toScreen (p));
                    line.lineTo (toScreen ({ 1.0f, module.shape.back().y }));
                    g.setColour (colour);
                    g.strokePath (line, juce::PathStrokeType (1.8f));
                    for (auto& p : module.shape)
                        g.fillEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre (toScreen (p)));
                    break;
                }
                g.setColour (faint);
                g.fillRect (area.getX(), area.getCentreY(), area.getWidth(), 1.0f);
                g.fillRect (area.getCentreX(), area.getY(), 1.0f, area.getHeight());
                const float drive = dsp::dbToGain (value (distP::drive)), bias = value (distP::bias) * 0.01f;
                const int mode = module.choices[distP::mode];
                plot ([=] (float x) { return 0.5f + 0.46f * juce::jlimit (-1.0f, 1.0f, dsp::waveshape (mode, (x * 2.0f - 1.0f) * drive + bias, nullptr)); }, false);
                break;
            }
            case ModuleType::compressor:
                g.setColour (faint);
                g.drawLine ({ area.getBottomLeft(), area.getTopRight() }, 1.0f);
                plot ([this] (float x)
                {
                    const float in = -60.0f + 60.0f * x;
                    return (in + dsp::compressorGain (in, value (compP::threshold), value (compP::ratio)) + value (compP::makeup) + 60.0f) / 60.0f;
                });
                break;
            case ModuleType::filter:
            {
                using C = dsp::SvfCoefs;
                const auto type = (C::Type) module.choices[filtP::type];
                const float q = dsp::filterQ (value (filtP::resonance)), cutoff = value (filtP::cutoff);
                const bool steep = module.choices[filtP::slope] == 1;
                plot ([=] (float x)
                {
                    float m = C::magnitude (type, cutoff, q, 0.0f, 48000.0f, hz (x));
                    if (steep)
                        m *= C::magnitude (type, cutoff, 0.7071f, 0.0f, 48000.0f, hz (x));
                    return responseY (m) + 0.12f;
                });
                break;
            }
            case ModuleType::eq:
                g.setColour (faint);
                g.fillRect (area.getX(), area.getCentreY(), area.getWidth(), 1.0f);
                plot ([=, this] (float x)
                {
                    using C = dsp::SvfCoefs;
                    using namespace eqP;
                    return responseY (C::magnitude (C::lowShelf, value (lowFreq), 0.7071f, value (lowGain), 48000.0f, hz (x))
                                      * C::magnitude (C::bell, value (midFreq), value (midQ), value (midGain), 48000.0f, hz (x))
                                      * C::magnitude (C::highShelf, value (highFreq), 0.7071f, value (highGain), 48000.0f, hz (x)));
                });
                break;
            case ModuleType::transient:
            {
                const auto shape = [this] (float x, float attack, float sustain)
                {
                    const float edge = 0.12f + 0.1f * std::log2 (value (transP::speed)) / 6.0f;
                    const float level = x < 0.04f ? x / 0.04f : std::exp (-(x - 0.04f) * 3.2f);
                    const float a = juce::jlimit (0.0f, 1.0f, 1.0f - (x - edge) / 0.08f);
                    return 0.42f * level * dsp::dbToGain (0.07f * (attack * a + sustain * (1.0f - a)));
                };
                g.setColour (juce::Colours::white.withAlpha (0.2f));
                juce::Path dry;
                for (float x = 0.0f; x <= area.getWidth(); x += 1.0f)
                {
                    const float y = area.getBottom() - shape (x / area.getWidth(), 0.0f, 0.0f) * area.getHeight();
                    x == 0.0f ? dry.startNewSubPath (area.getX(), y) : dry.lineTo (area.getX() + x, y);
                }
                g.strokePath (dry, juce::PathStrokeType (1.0f));
                plot ([&] (float x) { return shape (x, value (transP::attack), value (transP::sustain)); });
                break;
            }
            case ModuleType::reverb:
            {
                const float decay = value (revP::decay), pre = value (revP::preDelay) * 0.001f, window = 3.0f;
                juce::Random random (4);
                g.setColour (colour);
                const float level = std::min (1.0f, value (revP::mix) * 0.02f);
                for (float x = 0.0f; x < area.getWidth(); x += 3.0f)
                {
                    const float t = x / area.getWidth() * window - pre;
                    if (t < 0.0f)
                        continue;
                    const float h = juce::jlimit (0.0f, 1.0f, 1.0f - t / decay) * (0.65f + 0.35f * random.nextFloat()) * (0.25f + 0.75f * level);
                    g.fillRect (area.getX() + x, area.getBottom() - std::max (1.0f, h * area.getHeight()), 1.6f, std::max (1.0f, h * area.getHeight()));
                }
                break;
            }
            case ModuleType::sample:
            {
                if (sample == nullptr)
                    break;
                const int columns = (int) area.getWidth();
                const float from = value (sampleP::start) * 0.01f, to = value (sampleP::end) * 0.01f;
                const bool reversed = module.choices[sampleP::reverse] == 1;
                for (int c = 0; c < columns; ++c)
                {
                    const float x = (float) c / (float) columns;
                    const int a = (int) (x * (float) sample->length()), b = std::min (sample->length(), a + sample->length() / columns + 1);
                    const float h = std::max (0.5f, std::min (1.0f, a < b ? sample->audio.getMagnitude (a, b - a) : 0.0f) * area.getHeight() * 0.5f);
                    g.setColour (x >= from && x < to ? colour : juce::Colours::white.withAlpha (0.15f));
                    g.fillRect (reversed ? area.getRight() - (float) c - 1.0f : area.getX() + (float) c, area.getCentreY() - h, 1.0f, h * 2.0f);
                }
                break;
            }
            case ModuleType::output:
            {
                // Where the sound sits between the speakers, and how wide.
                g.setColour (faint);
                g.fillRect (area.getCentreX(), area.getY(), 1.0f, area.getHeight());
                const float w = area.getWidth() * 0.5f, centre = area.getCentreX() + value (outP::pan) * 0.01f * w * 0.9f;
                const float width = std::max (3.0f, value (outP::width) * 0.01f * w * 0.55f);
                const float height = juce::jlimit (0.04f, 1.0f, (value (outP::volume) + 60.0f) / 72.0f) * area.getHeight();
                g.setColour (colour.withMultipliedAlpha (0.8f));
                g.fillRoundedRectangle (juce::Rectangle<float> (width, height).withCentre ({ centre, area.getBottom() - height * 0.5f }).getIntersection (area), 2.0f);
                break;
            }
            case ModuleType::numTypes: break;
        }
    }

    void BlockDisplay::mouseDown (const juce::MouseEvent& e)
    {
        dragging = -1;
        if (! drawable())
            return;
        ui.processor.endGesture();
        int hit = -1;
        for (int i = 0; i < (int) module.shape.size(); ++i)
            if (toScreen (module.shape[(size_t) i]).getDistanceFrom (e.position) < 9.0f)
                hit = i;

        if (e.mods.isPopupMenu())
        {
            if (hit >= 0 && module.shape.size() > 2)
                ui.processor.edit ([id = module.id, hit] (Patch& p) { auto& s = p.find (id)->shape; s.erase (s.begin() + hit); });
            return;
        }
        if (hit < 0)
        {
            const auto point = fromScreen (e.position);
            hit = 0;
            while (hit < (int) module.shape.size() && module.shape[(size_t) hit].x < point.x)
                ++hit;
            module.shape.insert (module.shape.begin() + hit, point);
            ui.processor.edit ([id = module.id, shape = module.shape] (Patch& p) { p.find (id)->shape = shape; }, "shape");
        }
        dragging = hit;
        repaint();
    }

    void BlockDisplay::mouseDrag (const juce::MouseEvent& e)
    {
        if (dragging < 0 || dragging >= (int) module.shape.size())
            return;
        auto point = fromScreen (e.position);
        if (dragging > 0)
            point.x = std::max (point.x, module.shape[(size_t) dragging - 1].x);
        if (dragging + 1 < (int) module.shape.size())
            point.x = std::min (point.x, module.shape[(size_t) dragging + 1].x);
        module.shape[(size_t) dragging] = point;
        ui.processor.edit ([id = module.id, shape = module.shape] (Patch& p) { p.find (id)->shape = shape; }, "shape");
        repaint();
    }

    void BlockDisplay::mouseUp (const juce::MouseEvent&)
    {
        dragging = -1;
        ui.processor.endGesture();
    }

    //==============================================================================
    int ModuleBlock::widthOf (ModuleType type)
    {
        if (type == ModuleType::output)
            return 138;
        return std::max (200, defOf (type).columns * 62 + 16);
    }

    ModuleBlock::ModuleBlock (UiState& s, const Module& m, ChainView& c)
        : ui (s), chain (c), moduleId (m.id), type (m.type), display (s, m.id)
    {
        const auto colour = moduleColour (type);
        setColour (juce::TextButton::buttonOnColourId, colour);   // menus and segments take it from here
        addAndMakeVisible (display);

        const auto& def = defOf (type);
        for (int i = 0; i < (int) def.params.size(); ++i)
        {
            knobs.push_back (std::make_unique<Knob> (ui, ParamRef { moduleId, i }, def.params[(size_t) i], colour));
            addAndMakeVisible (*knobs.back());
        }

        for (int i = 0; i < (int) def.choices.size(); ++i)
        {
            const auto& cd = def.choices[(size_t) i];
            Choice choice;
            const auto apply = [this, i] (int v) { ui.setChoice (moduleId, i, v); };
            if (cd.options.size() <= 3)
            {
                choice.buttons = std::make_unique<klaud::ChoiceButtons>();
                choice.buttons->setOptions (cd.options, cd.def);
                choice.buttons->setColour (juce::TextButton::buttonOnColourId, colour);
                choice.buttons->setTooltip (cd.name);
                choice.buttons->onChange = apply;
                addAndMakeVisible (*choice.buttons);
            }
            else
            {
                choice.box = std::make_unique<juce::ComboBox>();
                choice.box->addItemList (cd.options, 1);
                choice.box->setTooltip (cd.name);
                choice.box->onChange = [apply, box = choice.box.get()] { apply (box->getSelectedItemIndex()); };
                addAndMakeVisible (*choice.box);
            }
            choices.push_back (std::move (choice));
        }

        if (! isFixed())
        {
            power.setColour (juce::TextButton::buttonOnColourId, colour);
            power.setTooltip ("On / off");
            power.onClick = [this] { ui.processor.edit ([id = moduleId] (Patch& p) { auto* q = p.find (id); q->on = ! q->on; }); };
            remove.setTooltip ("Remove this effect (undo brings it back)");
            remove.onClick = [this]
            {
                ui.processor.edit ([id = moduleId, layer = ui.layer] (Patch& p)
                                   { std::erase_if (p.effectsOf (layer), [id] (auto& q) { return q.id == id; }); });
            };
            addAndMakeVisible (power);
            addAndMakeVisible (remove);
        }
    }

    void ModuleBlock::refresh (const Module& m, const Layer* layer)
    {
        on = m.on;
        power.setToggleState (on, juce::dontSendNotification);
        for (size_t i = 0; i < knobs.size(); ++i)
        {
            knobs[i]->refresh (m.params[i]);
            knobs[i]->setAlpha (on ? 1.0f : 0.45f);
        }
        for (size_t i = 0; i < choices.size(); ++i)
        {
            if (choices[i].box != nullptr)
                choices[i].box->setSelectedItemIndex (m.choices[i], juce::dontSendNotification);
            else
                choices[i].buttons->setSelected (m.choices[i]);
        }
        display.refresh (m, layer);
        repaint();
    }

    void ModuleBlock::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        const auto colour = moduleColour (type);
        g.setColour (moving ? pal.panel.brighter (0.12f) : pal.panel);
        g.fillRoundedRectangle (area, 6.0f);
        g.setColour (moving ? colour : pal.panelOutline);
        g.drawRoundedRectangle (area, 6.0f, 1.0f);
        g.setColour (colour.withAlpha (on ? 0.9f : 0.3f));
        g.fillRect (12.0f, 0.0f, (float) getWidth() - 24.0f, 2.0f);

        g.setColour (on ? pal.text : pal.textDim);
        g.setFont (klaud::font (13.5f, true));
        g.drawText (defOf (type).name, isFixed() ? 10 : 30, 4, getWidth() - 60, headerHeight - 4, juce::Justification::centredLeft, true);
    }

    void ModuleBlock::resized()
    {
        auto r = getLocalBounds().reduced (8, 0).withTrimmedBottom (4);
        auto header = r.removeFromTop (headerHeight).withTrimmedTop (4);
        power.setBounds (header.removeFromLeft (16).withSizeKeepingCentre (12, 12));
        remove.setBounds (header.removeFromRight (18).withSizeKeepingCentre (18, 18));
        r.removeFromTop (2);

        const auto& def = defOf (type);
        const int columns = def.columns, rows = ((int) knobs.size() + columns - 1) / columns;
        auto knobArea = r.removeFromBottom (rows * 74);
        if (! choices.empty())
        {
            auto row = r.removeFromTop (22);
            const int gap = 5, total = row.getWidth() - gap * ((int) choices.size() - 1);
            // Room by the number and length of the options.
            std::vector<int> weights;
            int sum = 0;
            for (auto& c : def.choices)
            {
                int w = 12;
                if (c.options.size() <= 3)
                    for (auto& o : c.options)
                        w += 8 + 6 * o.length();
                else
                    w = 74;
                weights.push_back (w);
                sum += w;
            }
            for (size_t i = 0; i < choices.size(); ++i)
            {
                auto cell = i + 1 == choices.size() ? row : row.removeFromLeft (total * weights[i] / sum);
                row.removeFromLeft (gap);
                if (choices[i].box != nullptr) choices[i].box->setBounds (cell);
                else                           choices[i].buttons->setBounds (cell);
            }
            r.removeFromTop (5);
        }
        display.setBounds (r.withTrimmedBottom (4));

        // The last row is centred when it isn't full.
        const int cell = knobArea.getWidth() / columns;
        for (int i = 0; i < (int) knobs.size(); ++i)
        {
            const int row = i / columns, inRow = std::min (columns, (int) knobs.size() - row * columns);
            const int left = knobArea.getX() + (knobArea.getWidth() - inRow * cell) / 2;
            knobs[(size_t) i]->setBounds (juce::Rectangle<int> (left + (i % columns) * cell, knobArea.getY() + row * 74, cell, 73).reduced (1, 0));
        }
    }

    void ModuleBlock::showMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        menu.addItem ("Duplicate", (int) ui.processor.getPatch()->effectsOf (ui.layer).size() < maxModules, false, [this]
        {
            ui.processor.edit ([id = moduleId, layer = ui.layer] (Patch& p)
            {
                auto& list = p.effectsOf (layer);
                const auto at = std::find_if (list.begin(), list.end(), [id] (auto& m) { return m.id == id; });
                if (at == list.end())
                    return;
                auto copy = *at;
                copy.id = p.nextId++;
                list.insert (at + 1, std::move (copy));
            });
        });
        menu.addItem ("Reset", [this]
        {
            ui.processor.edit ([id = moduleId] (Patch& p) { auto* m = p.find (id); *m = Module::create (m->type, id); });
        });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition().withDeletionCheck (*this));
    }

    void ModuleBlock::mouseDown (const juce::MouseEvent& e)
    {
        if (! isFixed() && e.mods.isPopupMenu())
            showMenu();
        else
            moving = ! isFixed() && e.y < headerHeight;
    }

    void ModuleBlock::mouseDrag (const juce::MouseEvent& e)
    {
        if (moving && e.getDistanceFromDragStart() > 4)
        {
            chain.dragBlock (moduleId, e.getScreenX());
            repaint();
        }
    }

    void ModuleBlock::mouseUp (const juce::MouseEvent&)
    {
        if (std::exchange (moving, false))
            chain.dropBlock (moduleId);
        repaint();
    }

    //==============================================================================
    void ChainView::AddButton::paintButton (juce::Graphics& g, bool over, bool)
    {
        const auto& pal = palette();
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        if (large)
        {
            juce::Path outline, dashed;
            outline.addRoundedRectangle (r, 6.0f);
            const float dashes[] { 4.0f, 4.0f };
            juce::PathStrokeType (1.0f).createDashedStroke (dashed, outline, dashes, 2);
            g.setColour (pal.panelOutline.brighter (over ? 0.8f : 0.3f));
            g.fillPath (dashed);
        }
        const auto centre = r.getCentre().translated (0.0f, large ? -8.0f : 0.0f);
        const float size = large ? 11.0f : 5.0f;
        g.setColour (over ? pal.text : pal.textDim.withAlpha (large ? 1.0f : 0.6f));
        g.fillRect (juce::Rectangle<float> (size * 2.0f, large ? 2.0f : 1.4f).withCentre (centre));
        g.fillRect (juce::Rectangle<float> (large ? 2.0f : 1.4f, size * 2.0f).withCentre (centre));
        if (large)
        {
            g.setFont (klaud::font (12.0f));
            g.drawText ("Add effect", r.withTop (centre.y + 16.0f).withHeight (16.0f), juce::Justification::centred, false);
        }
    }

    void ChainView::Content::paintOverChildren (juce::Graphics& g)
    {
        if (marker >= 0)
        {
            g.setColour (colours::envelope);
            g.fillRoundedRectangle ((float) marker - 1.5f, 4.0f, 3.0f, (float) getHeight() - 8.0f, 1.5f);
        }
    }

    ChainView::ChainView (UiState& s) : ui (s)
    {
        viewport.setViewedComponent (&content, false);
        viewport.setScrollBarsShown (false, true);
        viewport.setScrollBarThickness (8);
        addAndMakeVisible (viewport);
        content.addAndMakeVisible (add);
        add.setTooltip ("Effects run left to right, and the same one can be used several times");
        add.onClick = [this] { showAddMenu (add, (int) effects.size()); };
        refresh();
    }

    void ChainView::showAddMenu (juce::Component& target, int position)
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        const bool room = (int) effects.size() < maxModules;
        for (int t = (int) ModuleType::distortion; t < (int) ModuleType::numTypes; ++t)
            menu.addItem (defOf ((ModuleType) t).name, room, false, [this, t, position]
            {
                juce::uint32 id = 0;
                ui.processor.edit ([&] (Patch& p) { id = p.addEffect (ui.layer, position, (ModuleType) t).id; });
                ui.select ({ id, 0 });
            });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target).withDeletionCheck (*this));
    }

    ModuleBlock* ChainView::block (juce::uint32 id)
    {
        if (source != nullptr && source->id() == id) return source.get();
        if (output != nullptr && output->id() == id) return output.get();
        for (auto& e : effects)
            if (e->id() == id) return e.get();
        return nullptr;
    }

    void ChainView::refresh()
    {
        const auto patch = ui.processor.getPatch();
        const bool newLayer = std::exchange (layer, ui.layer) != ui.layer;
        const Layer* current = layer >= 0 && layer < (int) patch->layers.size() ? &patch->layers[(size_t) layer] : nullptr;
        const auto& outputModule = current != nullptr ? current->output : patch->sumOutput;
        const auto& list = current != nullptr ? current->effects : patch->sumEffects;

        const auto pin = [this] (std::unique_ptr<ModuleBlock>& b, const Module* m)
        {
            if (m == nullptr)
                b = nullptr;
            else if (b == nullptr || b->id() != m->id)
            {
                b = std::make_unique<ModuleBlock> (ui, *m, *this);
                addAndMakeVisible (*b);
                b->sendLookAndFeelChange();   // text boxes made before a block had a parent take the plugin's look
            }
        };
        pin (source, current != nullptr ? &current->source : nullptr);
        pin (output, &outputModule);

        // Blocks are kept when they only move, so a drag or an open menu survives.
        bool changed = effects.size() != list.size();
        for (size_t i = 0; ! changed && i < list.size(); ++i)
            changed = effects[i]->id() != list[i].id;
        if (changed)
        {
            std::vector<std::unique_ptr<ModuleBlock>> next;
            for (auto& m : list)
            {
                const auto old = std::find_if (effects.begin(), effects.end(), [&m] (auto& b) { return b != nullptr && b->id() == m.id; });
                next.push_back (old != effects.end() ? std::move (*old) : std::make_unique<ModuleBlock> (ui, m, *this));
                content.addAndMakeVisible (*next.back());
                next.back()->sendLookAndFeelChange();
            }
            effects = std::move (next);
            between.clear();
            for (int i = 0; i < (int) effects.size(); ++i)
            {
                between.push_back (std::make_unique<AddButton> (false));
                between.back()->setTooltip ("Insert an effect here");
                between.back()->onClick = [this, i] { showAddMenu (*between[(size_t) i], i); };
                content.addAndMakeVisible (*between.back());
            }
        }

        if (source != nullptr)
            source->refresh (current->source, current);
        output->refresh (outputModule, current);
        for (size_t i = 0; i < effects.size(); ++i)
            effects[i]->refresh (list[i], current);
        if (changed || newLayer)
            resized();
        if (newLayer)
            viewport.setViewPosition (0, 0);
    }

    void ChainView::resized()
    {
        auto r = getLocalBounds();
        const int height = r.getHeight() - 10;   // the scroll bar's row
        if (source != nullptr)
            source->setBounds (r.removeFromLeft (ModuleBlock::widthOf (ModuleType::sample)).withHeight (height));
        if (output != nullptr)
            output->setBounds (r.removeFromRight (ModuleBlock::widthOf (ModuleType::output)).withHeight (height));
        r.removeFromRight (6);
        viewport.setBounds (r);
        layoutContent();
    }

    void ChainView::layoutContent()
    {
        const int height = getHeight() - 10;
        int x = 0;
        for (size_t i = 0; i < effects.size(); ++i)
        {
            between[i]->setBounds (x, height / 2 - 20, gapWidth, 40);
            x += gapWidth;
            const auto* m = ui.module (effects[i]->id());
            const int w = ModuleBlock::widthOf (m != nullptr ? m->type : ModuleType::distortion);
            effects[i]->setBounds (x, 0, w, height);
            x += w;
        }
        x += 8;
        add.setBounds (x, 0, addWidth, height);
        content.setSize (std::max (x + addWidth, viewport.getWidth()), height);
    }

    void ChainView::dragBlock (juce::uint32, int screenX)
    {
        const int x = content.getLocalPoint (nullptr, juce::Point<int> (screenX, 0)).x;
        dropAt = 0;
        for (auto& e : effects)
            if (x > e->getBounds().getCentreX())
                ++dropAt;
        content.marker = dropAt < (int) between.size() ? between[(size_t) dropAt]->getBounds().getCentreX() : add.getX() - 4;
        content.repaint();
        const int inView = viewport.getLocalPoint (nullptr, juce::Point<int> (screenX, 0)).x;
        viewport.autoScroll (inView, viewport.getHeight() / 2, 40, 12);
    }

    void ChainView::dropBlock (juce::uint32 id)
    {
        content.marker = -1;
        content.repaint();
        const int target = std::exchange (dropAt, -1);
        if (target < 0)
            return;
        int from = -1;
        for (int i = 0; i < (int) effects.size(); ++i)
            if (effects[(size_t) i]->id() == id)
                from = i;
        if (from < 0 || target == from || target == from + 1)
            return;
        ui.processor.edit ([=, l = ui.layer] (Patch& p)
        {
            auto& list = p.effectsOf (l);
            auto moved = std::move (list[(size_t) from]);
            list.erase (list.begin() + from);
            list.insert (list.begin() + (target > from ? target - 1 : target), std::move (moved));
        });
    }
}
