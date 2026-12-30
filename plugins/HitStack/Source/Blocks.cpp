#include "Blocks.h"
#include "EffectMenu.h"

namespace hs::ui
{
    ModuleBlock::ModuleBlock (UiState& s, const Module& m, ChainView& c) : ui (s), chain (c), module (m), forWave (wave() != Wave::none)
    {
        const auto& def = module.def();
        auto fields = def.fields;
        if (forWave)   // where in its cycle it starts, instead of a start in note values
            std::replace_if (fields.begin(), fields.end(), [] (auto& f) { return f.isChoice && f.index == sampleP::sync; }, ModuleDef::Field { false, sampleP::phase });
        for (int p : def.knobs)
        {
            controls.push_back (std::make_unique<KnobControl> (ui, ParamRef { module.id, p }, def.params[(size_t) p]));
            controlParams.push_back (p);
        }
        numKnobs = controls.size();
        for (auto& f : fields)
        {
            if (f.isChoice)
            {
                choiceFields.push_back ({ std::make_unique<ChoiceField> (ui, module.id, f.index, def.choices[(size_t) f.index]), f.index });
                fieldOrder.push_back (choiceFields.back().first.get());
            }
            else
            {
                controls.push_back (std::make_unique<FieldControl> (ui, ParamRef { module.id, f.index }, def.params[(size_t) f.index]));
                controlParams.push_back (f.index);
                fieldOrder.push_back (controls.back().get());
            }
        }
        for (auto& k : controls)     addAndMakeVisible (*k);
        for (auto& f : choiceFields) addAndMakeVisible (*f.first);

        if (forWave)
        {
            menu = std::make_unique<juce::ComboBox>();
            for (int i = 1; i < numWaves; ++i)
            {
                if ((Wave) i == Wave::white)
                    menu->addSeparator();
                menu->addItem (waveName ((Wave) i), i);
            }
            menu->setTooltip ("Which wave this layer makes. Pitch, envelopes and effects stay as they are");
            menu->setColour (juce::ComboBox::backgroundColourId, colours::field.withAlpha (0.58f));
            menu->onChange = [this]
            {
                if (const int id = menu->getSelectedId(); id > 0 && id != (int) wave())
                    ui.processor.edit ([id, module = module.id, root = ui.processor.getPatch()->rootNote] (Patch& p)
                    {
                        for (auto& l : p.layers)
                            if (l.source.id == module && l.sample != nullptr)
                                l.sample = SampleData::generate ((Wave) id, l.sample->lengthMs(), root);
                    });
            };
            addAndMakeVisible (*menu);
        }
        else if (def.menu >= 0)
        {
            menu = std::make_unique<juce::ComboBox>();
            menu->addItemList (def.choices[(size_t) def.menu].options, 1);
            constexpr int drawItem = 100;
            if (module.type == ModuleType::distortion)
                menu->addItem ("Draw...", drawItem);
            menu->setTooltip (module.type == ModuleType::distortion ? "Draw... opens the curve in the big display, Drawn uses it"
                            : isSample() ? "Tape: pitch and length together, no processing. The others change the length on its own.\n"
                                           "Clean keeps attacks sharp, Smooth suits pads and tails, Grains are meant to be heard"
                                         : def.choices[(size_t) def.menu].name);
            menu->setColour (juce::ComboBox::backgroundColourId, colours::field.withAlpha (0.58f));
            menu->onChange = [this]
            {
                const int id = menu->getSelectedId(), which = module.def().menu;
                if (id == drawItem)
                {
                    ui.setChoice (module.id, which, dsp::drawShape);
                    ui.draw (module.id);
                    menu->setSelectedId (dsp::drawShape + 1, juce::dontSendNotification);
                }
                else if (id > 0)
                {
                    ui.setChoice (module.id, which, id - 1);
                    if (ui.drawing == module.id)
                        ui.draw (0);
                }
            };
            addAndMakeVisible (*menu);
        }
        if (module.canListen())
        {
            menu = std::make_unique<juce::ComboBox>();
            menu->setTooltip ("Whose sound moves this one: Self, or another layer. It works with muted layers too, so a sound can be there for this alone.\nNew wave: adds a muted layer with that wave and listens to it");
            menu->setColour (juce::ComboBox::backgroundColourId, colours::field.withAlpha (0.58f));
            menu->onChange = [this]
            {
                if (const int w = menu->getSelectedId() - newWave; w > 0 && w < numWaves)
                    ui.processor.edit ([id = module.id, w] (Patch& p)
                    {
                        if ((int) p.layers.size() >= maxLayers)
                            return;
                        auto& l = p.addWave ((Wave) w);
                        l.mute = true;       // only there for this block
                        l.volume = 0.0f;
                        if (auto* q = p.find (id))
                            q->listensTo = l.source.id;
                    });
                else if (const int i = menu->getSelectedId() - 1; i >= 0 && i < (int) sounds.size())
                    ui.processor.edit ([id = module.id, from = sounds[(size_t) i].first] (Patch& p)
                    {
                        if (auto* q = p.find (id))
                            q->listensTo = from;
                    });
            };
            addAndMakeVisible (*menu);
        }
        if (module.type == ModuleType::eq)
        {
            draw = std::make_unique<juce::TextButton> ("Draw");
            draw->setTooltip ("Opens the curve in the big display: three points to drag");
            draw->setColour (juce::TextButton::buttonColourId, colours::field.withAlpha (0.58f));
            draw->setColour (juce::TextButton::buttonOnColourId, colours::edit);
            draw->setColour (juce::TextButton::textColourOffId, palette().text);
            draw->onClick = [this] { ui.draw (ui.drawing == module.id ? 0 : module.id); };
            addAndMakeVisible (*draw);
        }
        if (isSample())
        {
            backwards = std::make_unique<juce::TextButton> ("Reverse");
            backwards->setTooltip ("Plays it backwards");
            backwards->setColour (juce::TextButton::buttonOnColourId, colours::wave);
            backwards->onClick = [this]
            {
                ui.processor.edit ([id = module.id] (Patch& p)
                {
                    auto& q = *p.find (id);
                    q.choices[sampleP::reverse] = 1 - q.choices[sampleP::reverse];
                    // A loop stays on the same part of the file, so it begins at that part's other end.
                    if (const auto* l = p.layerOf (id); l != nullptr && l->loops() && l->sample != nullptr)
                    {
                        const float part = (float) std::min (l->loopLengthMs (120.0) / l->sample->lengthMs() * 100.0, 100.0);
                        auto& start = q.params[sampleP::loopStart].value;
                        start = juce::jlimit (0.0f, 100.0f, start + (q.choices[sampleP::reverse] == 1 ? part : -part));
                    }
                });
            };
            addAndMakeVisible (*backwards);
            loop = std::make_unique<juce::TextButton> ("Loop");
            loop->setTooltip ("Goes round while the key is held, or a number of times. Opens its settings below the waveform");
            loop->setColour (juce::TextButton::buttonOnColourId, colours::wave);
            loop->onClick = [this]
            {
                const bool on = module.choices[sampleP::loop] != loopOff;
                const bool close = on && ui.loopOpen;
                if (on == close)
                    ui.setLoop (close ? loopOff : loopFull);
                ui.openLoop (! close);
            };
            addAndMakeVisible (*loop);
        }
        else
        {
            remove.setTooltip ("Remove this effect (undo brings it back)");
            remove.onClick = [this]
            {
                ui.processor.edit ([id = module.id, layer = ui.layer] (Patch& p)
                                   { std::erase_if (p.effectsOf (layer), [id] (auto& q) { return q.id == id; }); });
            };
            addAndMakeVisible (remove);
        }
    }

    void ModuleBlock::refresh (const Module& m)
    {
        module = m;
        for (size_t i = 0; i < controls.size(); ++i)
            controls[i]->refresh (m.params[(size_t) controlParams[i]]);
        for (auto& [field, choice] : choiceFields)
            field->refresh (m.choices[(size_t) choice]);
        if (module.canListen())
            refreshSounds();
        else if (forWave)
            menu->setSelectedId ((int) wave(), juce::dontSendNotification);
        else if (menu != nullptr)
            menu->setSelectedItemIndex (m.choices[(size_t) m.def().menu], juce::dontSendNotification);
        if (backwards != nullptr)
        {
            backwards->setToggleState (m.choices[sampleP::reverse] == 1, juce::dontSendNotification);
            loop->setToggleState (m.choices[sampleP::loop] != loopOff, juce::dontSendNotification);
        }
        if (draw != nullptr)
            draw->setToggleState (ui.drawing == module.id, juce::dontSendNotification);
        repaint();
    }

    Wave ModuleBlock::wave() const
    {
        if (isSample())
            for (auto& l : ui.processor.getPatch()->layers)
                if (l.source.id == module.id && l.sample != nullptr)
                    return l.sample->wave;
        return Wave::none;
    }

    void ModuleBlock::refreshSounds()
    {
        const auto patch = ui.processor.getPatch();
        std::vector<std::pair<juce::uint32, juce::String>> now { { 0, "Self" } };
        for (int i = 0; i < (int) patch->layers.size(); ++i)
            if (const auto& l = patch->layers[(size_t) i]; i != ui.layer && l.sample != nullptr)
                now.push_back ({ l.source.id, juce::String (i + 1) + "  " + l.sample->name });
        if (now != sounds)
        {
            sounds = std::move (now);
            menu->clear (juce::dontSendNotification);
            for (int i = 0; i < (int) sounds.size(); ++i)
                menu->addItem (sounds[(size_t) i].second, i + 1);
            juce::PopupMenu waves;
            for (int i = 1; i < numWaves; ++i)
                waves.addItem (newWave + i, waveName ((Wave) i));
            menu->addSeparator();
            menu->getRootMenu()->addSubMenu ("New wave", waves, (int) patch->layers.size() < maxLayers);
        }
        const auto chosen = std::find_if (sounds.begin(), sounds.end(), [this] (auto& s) { return s.first == module.listensTo; });
        if (chosen != sounds.end())
            menu->setSelectedId ((int) (chosen - sounds.begin()) + 1, juce::dontSendNotification);
        else
        {
            menu->setSelectedId (0, juce::dontSendNotification);
            menu->setText ("(layer is gone)", juce::dontSendNotification);
        }
    }

    //==============================================================================
    void ModuleBlock::paintPicture (juce::Graphics& g)
    {
        const bool busy = std::any_of (controls.begin(), controls.end(), [] (auto& k) { return k->isBusy(); });
        const auto tint = groupColour (module.type);   // the family's colour: which kind of effect this is, at a glance
        const float strength = module.canListen() ? 0.5f : 1.0f;   // light grey behind white text has to stand back
        const auto lineColour = tint.withAlpha ((busy ? 0.95f : 0.6f) * strength);
        const auto fillColour = tint.withAlpha ((busy ? 0.24f : 0.14f) * strength);
        // Below the title and the menu, so those stay a section of their own.
        const auto area = getLocalBounds().toFloat().reduced (1.0f).withTrimmedTop ((float) pictureTop());
        g.reduceClipRegion (area.toNearestInt());

        // y in 0..1 over x in 0..1, filled down to `floor`
        const auto curve = [&] (const std::function<float (float)>& f, float floor)
        {
            juce::Path line;
            const auto yAt = [&] (float v) { return area.getBottom() - juce::jlimit (0.0f, 1.0f, v) * area.getHeight(); };
            for (float x = 0.0f; x <= area.getWidth(); x += 1.0f)
            {
                const juce::Point<float> p { area.getX() + x, yAt (f (x / area.getWidth())) };
                x == 0.0f ? line.startNewSubPath (p) : line.lineTo (p);
            }
            auto fill = line;
            fill.lineTo (area.getRight(), yAt (floor));
            fill.lineTo (area.getX(), yAt (floor));
            fill.closeSubPath();
            g.setColour (fillColour);
            g.fillPath (fill);
            g.setColour (lineColour);
            g.strokePath (line, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        };
        const auto value = [this] (int i) { return module.params[(size_t) i].value; };
        const auto hz = [] (float x) { return 20.0f * std::pow (1000.0f, x); };
        const float zero = 80.5f / area.getHeight();   // a flat 0 dB line runs between the knobs' names and the boxes
        const auto db = [] (float gain) { return juce::Decibels::gainToDecibels (gain, -90.0f); };

        // What the block did to the sound on screen, over its audible length.
        const std::vector<float>* trace = nullptr;
        size_t used = 0;
        if (ui.preview != nullptr && ui.preview->layer == ui.layer)
            if (const auto found = ui.preview->traces.values.find (module.id); found != ui.preview->traces.values.end() && ! found->second.empty())
            {
                trace = &found->second;
                used = juce::jlimit ((size_t) 1, trace->size(), (size_t) (ui.audibleMs * 0.001 * ui.preview->sampleRate / 64.0));
            }
        const auto traced = [&] (float x) { return (*trace)[std::min (used - 1, (size_t) (x * (float) used))]; };

        switch (module.type)
        {
            case ModuleType::distortion:
            {
                const float drive = dsp::dbToGain (value (distP::drive)), bias = value (distP::bias) * 0.01f;
                const int mode = module.choices[distP::mode];
                std::vector<float> table;
                if (mode == dsp::drawShape)
                    for (int i = 0; i <= 1024; ++i)
                    {
                        const float x = (float) i / 1024.0f;
                        const auto& s = module.shape;
                        float y = s.back().y;
                        if (x <= s.front().x)
                            y = s.front().x <= 0.0f ? s.front().y : s.front().y * x / s.front().x;
                        else
                            for (size_t k = 1; k < s.size(); ++k)
                                if (x <= s[k].x)
                                {
                                    const float w = s[k].x - s[k - 1].x;
                                    y = w <= 0.0f ? s[k].y : s[k - 1].y + (s[k].y - s[k - 1].y) * (x - s[k - 1].x) / w;
                                    break;
                                }
                        table.push_back (y);
                    }
                curve ([&] (float x) { return 0.5f + 0.4f * juce::jlimit (-1.0f, 1.0f, dsp::waveshape (mode, (x * 2.0f - 1.0f) * drive + bias, table.data())); }, 0.0f);
                break;
            }
            case ModuleType::filter:
            {
                using C = dsp::SvfCoefs;
                const auto type = (C::Type) (module.choices[filtP::shape] / 2);
                const float q = dsp::filterQ (value (filtP::resonance)), cutoff = value (filtP::cutoff);
                const bool steep = module.choices[filtP::shape] % 2 == 1;
                curve ([=] (float x)
                {
                    float m = C::magnitude (type, cutoff, q, 0.0f, 48000.0f, hz (x));
                    if (steep)
                        m *= C::magnitude (type, cutoff, 0.7071f, 0.0f, 48000.0f, hz (x));
                    return 0.62f + db (m) / 70.0f;
                }, 0.0f);
                break;
            }
            case ModuleType::eq:
                curve ([&] (float x) { return zero + eqResponse (module, hz (x)) / 60.0f; }, zero);
                break;
            case ModuleType::compressor:   // gain reduction over the hit, hanging from the top: 24 dB to the bottom
                if (trace != nullptr)
                    curve ([&] (float x) { return 0.94f + traced (x) / 26.0f; }, 0.94f);
                break;
            case ModuleType::transient:    // gain over the hit around the middle
                if (trace != nullptr)
                    curve ([&] (float x) { return zero + traced (x) / 36.0f; }, zero);
                break;
            case ModuleType::reverb:       // its own level over the hit, 60 dB high
                if (trace != nullptr)
                    curve ([&] (float x) { return 0.9f + db (traced (x)) / 66.0f; }, 0.0f);
                break;
            case ModuleType::ringMod:      // the wave the sound is multiplied by; faster is denser
            {
                const float cycles = 1.0f + 5.0f * module.def().params[ringP::freq].toNorm (value (ringP::freq));
                const float am = value (ringP::carrier) * 0.01f, start = value (ringP::phase) / 360.0f;
                const int wave = module.choices[ringP::shape];
                curve ([=] (float x)
                {
                    const float t = x * cycles + start, u = t - std::floor (t);
                    const float c = wave == 0 ? std::sin (juce::MathConstants<float>::twoPi * u) : wave == 2 ? (u < 0.5f ? 1.0f : -1.0f)
                                  : u < 0.25f ? 4.0f * u : u < 0.75f ? 2.0f - 4.0f * u : 4.0f * u - 4.0f;
                    return 0.5f + 0.4f * (c + am * (0.5f - 0.5f * c));
                }, 0.5f);
                break;
            }
            case ModuleType::allpass:      // how late each frequency comes out: 1 ms near the bottom, 1 s at the top
            {
                const float centre = value (apP::freq), pinch = value (apP::pinch), count = value (apP::stages);
                curve ([=] (float x)
                {
                    const float w = hz (x) / centre, d = 1.0f - w * w, k = w / pinch;
                    const float seconds = count * (1.0f + w * w) / pinch / (d * d + k * k) / (juce::MathConstants<float>::pi * centre);
                    return 0.06f + 0.84f * std::log (1.0f + seconds * 1000.0f) / std::log (1001.0f);
                }, 0.0f);
                break;
            }
            case ModuleType::erode:        // the band of noise (or the sine), as high as the amount
            {
                const bool sine = module.choices[erodeP::mode] == 2;
                const float centre = value (erodeP::freq), q = sine ? 40.0f : 12.0f * std::pow (0.025f, value (erodeP::width) * 0.01f);
                const float high = std::sqrt (value (erodeP::amount) * 0.01f);
                curve ([=] (float x)
                {
                    using C = dsp::SvfCoefs;
                    const float shape = juce::jlimit (0.0f, 1.0f, 1.0f + db (C::magnitude (C::bandPass, centre, q, 0.0f, 48000.0f, hz (x))) / 30.0f);
                    const auto grain = (juce::uint32) (x * 80.0f) * 2654435761u;
                    return 0.06f + 0.84f * high * shape * (sine ? 1.0f : 1.0f - 0.35f * (float) (grain >> 24) / 255.0f);
                }, 0.0f);
                break;
            }
            case ModuleType::fm:           // a wave that is pushed together and pulled apart as loud as the source is
            {
                const float depth = module.def().params[fmP::depth].toNorm (value (fmP::depth));
                curve ([&] (float x)
                {
                    const float loud = trace != nullptr ? std::min (1.0f, traced (x)) : 1.0f;
                    return 0.5f + 0.36f * std::sin (juce::MathConstants<float>::twoPi * (6.0f * x + 1.6f * depth * std::sqrt (loud) * std::sin (juce::MathConstants<float>::twoPi * 3.0f * x)));
                }, 0.5f);
                break;
            }
            case ModuleType::am:           // a fast wave as high as what it is multiplied by
            {
                const float keep = value (amP::carrier) * 0.01f;
                curve ([&] (float x)
                {
                    const float m = trace != nullptr ? std::min (1.0f, traced (x)) : 0.5f + 0.5f * std::sin (juce::MathConstants<float>::twoPi * x);
                    return 0.5f + 0.4f * (m + keep * (0.5f - 0.5f * m)) * std::sin (juce::MathConstants<float>::twoPi * 18.0f * x);
                }, 0.5f);
                break;
            }
            case ModuleType::sample:
            case ModuleType::control:
            case ModuleType::numTypes: break;
        }
    }

    void ModuleBlock::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        juce::Path shape;
        shape.addRoundedRectangle (area, 6.0f);
        g.setColour (pal.panel.brighter (moving ? 0.1f : 0.0f));
        g.fillPath (shape);
        if (module.on)
        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (shape);
            paintPicture (g);
        }
        const bool active = (ui.drawing != 0 ? ui.drawing : ui.selected.module) == module.id;
        g.setColour (moving ? pal.text : active ? colours::edit : pal.panelOutline);
        g.drawRoundedRectangle (area, 6.0f, 1.0f);

        auto header = getLocalBounds().reduced (9, 0).withHeight (headerHeight).toFloat();
        if (! isSample())
        {
            const auto led = header.removeFromLeft (10.0f).withSizeKeepingCentre (10.0f, 10.0f);
            g.setColour (module.on ? groupColour (module.type) : pal.track);
            g.fillRoundedRectangle (led, 2.5f);
            header.removeFromLeft (7.0f);
        }
        g.setColour (pal.text);
        g.setFont (klaud::font (14.5f, true));
        g.drawText (forWave ? "Wave" : module.def().name, header, juce::Justification::centredLeft, false);
        remove.setAlpha (isMouseOver (true) ? 1.0f : 0.0f);
    }

    void ModuleBlock::paintOverChildren (juce::Graphics& g)
    {
        if (module.on)
            return;
        g.setColour (palette().panel.withAlpha (0.62f));
        g.fillRoundedRectangle (getLocalBounds().toFloat().withTrimmedTop ((float) headerHeight).reduced (1.0f), 6.0f);
    }

    void ModuleBlock::resized()
    {
        auto r = getLocalBounds();
        remove.setBounds (r.getRight() - 24, 4, 19, 19);
        if (backwards != nullptr)
        {
            backwards->setBounds (r.getRight() - 63, 4, 56, 19);
            loop->setBounds (r.getRight() - 105, 4, 39, 19);
        }
        r = r.withTrimmedTop (headerHeight + 1).reduced (7, 0).withTrimmedBottom (7);
        auto menuRow = r.removeFromTop (24);
        if (menu != nullptr)
            menu->setBounds (menuRow);
        if (draw != nullptr)
            draw->setBounds (menuRow);

        constexpr int fieldHeight = 34, fieldGap = 4;
        const int rows = ((int) fieldOrder.size() + 1) / 2;
        auto fieldArea = r.removeFromBottom (2 * fieldHeight + fieldGap);
        if (rows < 2)
            fieldArea.removeFromTop (fieldHeight + fieldGap);

        // The knobs sit in the same place and have the same size in every block, menu or not.
        const auto knobs = juce::Rectangle<int>::leftTopRightBottom (r.getX(), r.getY() + 4, r.getRight(),
                                                                     getHeight() - 7 - 2 * fieldHeight - fieldGap - 4);
        const int width = knobs.getWidth() / (int) numKnobs;
        for (size_t i = 0; i < numKnobs; ++i)
            controls[i]->setBounds (knobs.withX (knobs.getX() + (int) i * width).withWidth (width).reduced (numKnobs > 2 ? 0 : 2, 0));

        const int half = (fieldArea.getWidth() - fieldGap) / 2;
        for (int i = 0; i < (int) fieldOrder.size(); ++i)
            fieldOrder[(size_t) i]->setBounds (fieldArea.getX() + (i % 2) * (half + fieldGap), fieldArea.getY() + (i / 2) * (fieldHeight + fieldGap), half, fieldHeight);
    }

    void ModuleBlock::showMenu()
    {
        juce::PopupMenu m;
        m.setLookAndFeel (&getLookAndFeel());
        const bool room = (int) ui.processor.getPatch()->effectsOf (ui.layer).size() < maxModules;
        m.addItem ("Duplicate", room, false, [this]
        {
            ui.processor.edit ([id = module.id, layer = ui.layer] (Patch& p)
            {
                auto& list = p.effectsOf (layer);
                const auto at = std::find_if (list.begin(), list.end(), [id] (auto& q) { return q.id == id; });
                if (at == list.end())
                    return;
                auto copy = *at;
                copy.id = p.nextId++;
                list.insert (at + 1, std::move (copy));
            });
        });
        m.addItem ("Reset", [this]
        {
            ui.processor.edit ([id = module.id] (Patch& p) { auto* q = p.find (id); *q = Module::create (q->type, id); });
        });
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition().withDeletionCheck (*this));
    }

    void ModuleBlock::mouseDown (const juce::MouseEvent& e)
    {
        moving = false;
        if (e.mods.isPopupMenu() && (isSample() || e.y >= headerHeight))
            chain.showAddMenuAfter (module.id);
        if (isSample() || e.y >= headerHeight)
            return;
        if (e.mods.isPopupMenu())
            showMenu();
        else if (e.x < 24)
            ui.processor.edit ([id = module.id] (Patch& p) { auto* q = p.find (id); q->on = ! q->on; });
        else
        {
            moving = true;
            beginDragAutoRepeat (30);   // keeps scrolling at the edge
        }
    }

    void ModuleBlock::mouseDrag (const juce::MouseEvent& e)
    {
        if (moving && e.getDistanceFromDragStart() > 4)
        {
            chain.dragBlock (module.id, e.getScreenPosition());
            repaint();
        }
    }

    void ModuleBlock::mouseUp (const juce::MouseEvent&)
    {
        if (std::exchange (moving, false))
            chain.dropBlock (module.id);
        repaint();
    }

    //==============================================================================
    void ChainView::AddButton::paintButton (juce::Graphics& g, bool over, bool)
    {
        const auto& pal = palette();
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        const auto c = r.getCentre();
        const auto plus = [&] (float size, float width)
        {
            g.fillRect (juce::Rectangle<float> (size * 2.0f, width).withCentre (c));
            g.fillRect (juce::Rectangle<float> (width, size * 2.0f).withCentre (c));
        };
        if (cell)
        {
            juce::Path outline, dashed;
            outline.addRoundedRectangle (r, 6.0f);
            const float dashes[] { 5.0f, 5.0f };
            juce::PathStrokeType (1.2f).createDashedStroke (dashed, outline, dashes, 2);
            g.setColour (over ? colours::wave : pal.track);
            g.fillPath (dashed);
            g.setColour (over ? pal.text : pal.textDim);
            plus (13.0f, 2.0f);
        }
        else if (over)
        {
            g.setColour (colours::wave);
            g.fillRect (c.x - 1.0f, r.getY(), 2.0f, r.getHeight());
            g.fillEllipse (juce::Rectangle<float> (16.0f, 16.0f).withCentre (c));
            g.setColour (pal.background);
            plus (4.5f, 2.0f);
        }
    }

    ChainView::ChainView (UiState& s) : ui (s)
    {
        addAndMakeVisible (add);
        addChildComponent (bar);
        bar.setAutoHide (false);
        bar.addListener (this);
        bar.setColour (juce::ScrollBar::thumbColourId, palette().track.brighter (0.25f));
        add.setTooltip ("Add an effect. They run left to right, and the same one can be used several times");
        add.onClick = [this] { showAddMenu ((int) effects.size()); };
        refresh();
    }

    void ChainView::showAddMenu (int position)
    {
        if ((int) effects.size() < maxModules)
            EffectMenu::show (*this, [this, position] (ModuleType t) { addEffect (t, position); });
    }

    void ChainView::showAddMenuAfter (juce::uint32 id)
    {
        int position = 0;   // after the sample
        for (int i = 0; i < (int) effects.size(); ++i)
            if (effects[(size_t) i]->id() == id)
                position = i + 1;
        showAddMenu (position);
    }

    void ChainView::addEffect (ModuleType type, int position)
    {
        juce::uint32 id = 0;
        ui.processor.edit ([&] (Patch& p) { id = p.addEffect (ui.layer, position, type).id; });
        added = id;
        ui.select ({ id, defOf (type).knobs.front() });
    }

    ModuleBlock* ChainView::block (juce::uint32 id)
    {
        if (source != nullptr && source->id() == id) return source.get();
        for (auto& e : effects)
            if (e->id() == id) return e.get();
        return nullptr;
    }

    void ChainView::refresh()
    {
        const auto patch = ui.processor.getPatch();
        if (std::exchange (layer, ui.layer) != ui.layer)
            offset = 0.0;
        const Layer* current = layer >= 0 && layer < (int) patch->layers.size() ? &patch->layers[(size_t) layer] : nullptr;
        const auto& list = current != nullptr ? current->effects : patch->sumEffects;

        const auto make = [this] (const Module& m)
        {
            auto b = std::make_unique<ModuleBlock> (ui, m, *this);
            addAndMakeVisible (*b);
            b->sendLookAndFeelChange();   // menus made before the block had a parent take the plugin's look
            return b;
        };
        if (current == nullptr)
            source = nullptr;
        else if (source == nullptr || source->id() != current->source.id || source->showsWave() != (current->sample != nullptr && current->sample->wave != Wave::none))
            source = make (current->source);

        // Blocks are kept when they only move, so a drag or an open menu survives.
        bool changed = effects.size() != list.size();
        for (size_t i = 0; ! changed && i < list.size(); ++i)
            changed = effects[i]->id() != list[i].id;
        if (changed || between.size() != list.size() + 1)
        {
            std::vector<std::unique_ptr<ModuleBlock>> next;
            for (auto& m : list)
            {
                const auto old = std::find_if (effects.begin(), effects.end(), [&m] (auto& b) { return b != nullptr && b->id() == m.id; });
                next.push_back (old != effects.end() ? std::move (*old) : make (m));
            }
            effects = std::move (next);
            between.clear();
            for (int i = 0; i <= (int) effects.size(); ++i)
            {
                between.push_back (std::make_unique<AddButton> (false));
                between.back()->setTooltip ("Insert an effect here");
                between.back()->onClick = [this, i] { showAddMenu (i); };
                addAndMakeVisible (*between.back());
            }
        }

        if (source != nullptr)
            source->refresh (current->source);
        for (size_t i = 0; i < effects.size(); ++i)
            effects[i]->refresh (list[i]);
        resized();
        if (added != 0 && block (added) != nullptr)
            reveal (std::exchange (added, 0));
    }

    juce::Rectangle<int> ChainView::cell (int index) const
    {
        const int x = juce::roundToInt ((float) index * step() - (float) offset), right = juce::roundToInt ((float) (index + 1) * step() - (float) offset) - gap;
        return { x, 0, right - x, blockHeight };
    }

    void ChainView::scrollTo (double position)
    {
        const double next = juce::jlimit (0.0, scrollRange(), position);
        if (next != offset)
        {
            offset = next;
            resized();
        }
    }

    void ChainView::reveal (juce::uint32 id)
    {
        if (const auto* b = block (id))
            scrollTo (b->getX() < 0 ? offset + b->getX() : offset + std::max (0, b->getRight() - getWidth()));
    }

    void ChainView::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w)
    {
        scrollTo (offset - (std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY) * (w.isReversed ? -1.0f : 1.0f) * step() * 2.0f);
    }

    void ChainView::resized()
    {
        offset = juce::jlimit (0.0, scrollRange(), offset);
        bar.setBounds (0, blockHeight + 3, getWidth(), scrollHeight - 4);
        bar.setVisible (scrollRange() > 0.5);
        bar.setRangeLimits (0.0, contentWidth(), juce::dontSendNotification);
        bar.setCurrentRange (offset, getWidth(), juce::dontSendNotification);
        if (source != nullptr)
            source->setBounds (cell (0));
        for (int i = 0; i < (int) effects.size(); ++i)
            effects[(size_t) i]->setBounds (cell (firstEffect() + i));

        add.setVisible (showsAddCell());
        add.setBounds (cell (numCells()));

        const bool room = (int) effects.size() < maxModules;
        for (int i = 0; i < (int) between.size(); ++i)
        {
            const int at = firstEffect() + i;
            const auto c = cell (at);
            const auto zone = juce::Rectangle<int> (c.getX() - gap / 2 - 8, 40, 16, blockHeight - 80);
            between[(size_t) i]->setBounds (zone);
            between[(size_t) i]->setVisible (room && i < (int) effects.size() && zone.getX() >= 0 && zone.getRight() <= getWidth());
            between[(size_t) i]->toFront (false);
        }
    }

    void ChainView::paintOverChildren (juce::Graphics& g)
    {
        if (dropAt < 0)
            return;
        const int at = firstEffect() + dropAt;
        const bool last = dropAt == (int) effects.size();
        const auto c = last ? cell (at - 1) : cell (at);
        g.setColour (colours::wave);
        g.fillRoundedRectangle ((float) juce::jlimit (0, getWidth() - 4, last ? c.getRight() + 1 : c.getX() - 5), (float) c.getY(), 4.0f, (float) c.getHeight(), 2.0f);
    }

    void ChainView::dragBlock (juce::uint32, juce::Point<int> screen)
    {
        const auto p = getLocalPoint (nullptr, screen);
        if (p.x < 24)
            scrollTo (offset - 14.0);
        else if (p.x > getWidth() - 24)
            scrollTo (offset + 14.0);
        dropAt = 0;
        for (auto& e : effects)
            if (p.x > e->getBounds().getCentreX())
                ++dropAt;
        repaint();
    }

    void ChainView::dropBlock (juce::uint32 id)
    {
        const int target = std::exchange (dropAt, -1);
        repaint();
        int from = -1;
        for (int i = 0; i < (int) effects.size(); ++i)
            if (effects[(size_t) i]->id() == id)
                from = i;
        if (target < 0 || from < 0 || target == from || target == from + 1)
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
