#include "Components.h"

namespace hs::ui
{
    const klaud::Palette& palette()
    {
        static const klaud::Palette p = []
        {
            klaud::Palette q;
            q.background   = juce::Colour (0xff121319);
            q.panel        = juce::Colour (0xff1a1c24);
            q.panelOutline = juce::Colour (0xff2b2e3a);
            q.track        = juce::Colour (0xff2d303c);
            q.knobTop      = juce::Colour (0xff3c4050);
            q.knobBottom   = juce::Colour (0xff1d1f28);
            q.accent       = colours::envelope;
            return q;
        }();
        return p;
    }

    juce::Colour moduleColour (ModuleType type)
    {
        switch (type)
        {
            case ModuleType::distortion: return juce::Colour (0xfff07f5a);
            case ModuleType::compressor: return juce::Colour (0xffe3c55b);
            case ModuleType::filter:     return juce::Colour (0xff4fc9c4);
            case ModuleType::eq:         return juce::Colour (0xff7fcf6b);
            case ModuleType::transient:  return juce::Colour (0xffef7fb0);
            case ModuleType::reverb:     return juce::Colour (0xff7c93f5);
            case ModuleType::sample:
            case ModuleType::output:
            case ModuleType::numTypes:   break;
        }
        return colours::wave;
    }

    //==============================================================================
    void UiState::selectLayer (int newLayer)
    {
        const auto patch = processor.getPatch();
        layer = juce::jlimit (-1, (int) patch->layers.size() - 1, newLayer);
        selected = { layer < 0 ? patch->sumOutput.id : patch->layers[(size_t) layer].source.id, 0 };
        ++serial;
    }

    void UiState::select (ParamRef ref)
    {
        if (ref == selected)
            return;
        selected = ref;
        ++serial;
    }

    void UiState::keepSelectionValid()
    {
        const auto patch = processor.getPatch();
        if (layer >= (int) patch->layers.size())
            selectLayer ((int) patch->layers.size() - 1);

        const auto belongs = [&] (const Module& m) { return m.id == selected.module; };
        const auto& effects = patch->effectsOf (layer);
        const bool here = std::any_of (effects.begin(), effects.end(), belongs)
                       || (layer < 0 ? belongs (patch->sumOutput)
                                     : belongs (patch->layers[(size_t) layer].source) || belongs (patch->layers[(size_t) layer].output));
        if (! here)
            selectLayer (layer);
    }

    void UiState::change (ParamRef ref, const std::function<void (Param&)>& f, const juce::String& gesture)
    {
        processor.edit ([&] (Patch& p)
        {
            if (auto* m = p.find (ref.module))
                f (m->params[(size_t) ref.param]);
        }, gesture);
    }

    void UiState::setChoice (juce::uint32 id, int choice, int value)
    {
        processor.edit ([=] (Patch& p)
        {
            if (auto* m = p.find (id))
                m->choices[(size_t) choice] = value;
        });
    }

    bool UiState::isAudioFile (const juce::String& path)
    {
        return juce::File (path).hasFileExtension ("wav;aif;aiff;flac;ogg;mp3");
    }

    void UiState::loadFiles (const juce::StringArray& files, int target)
    {
        int loaded = -1;
        for (auto& f : files)
        {
            if (! isAudioFile (f))
                continue;
            juce::String error;
            const int at = processor.loadSample (juce::File (f), loaded < 0 ? target : -1, error);
            if (at < 0)
            {
                message = error;
                messageTime = juce::Time::getMillisecondCounter();
                break;
            }
            loaded = at;
        }
        if (loaded >= 0)
            selectLayer (loaded);
    }

    void UiState::chooseFile (int target)
    {
        chooser = std::make_unique<juce::FileChooser> ("Load a sample", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");
        const auto flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                         | (target < 0 ? juce::FileBrowserComponent::canSelectMultipleItems : 0);
        chooser->launchAsync (flags, [this, target] (const juce::FileChooser& c)   // the chooser closes with this object
        {
            juce::StringArray paths;
            for (auto& f : c.getResults())
                paths.add (f.getFullPathName());
            loadFiles (paths, target);
        });
    }

    double UiState::layerDelayMs() const
    {
        if (layer < 0)
            return 0.0;
        const auto patch = processor.getPatch();
        if (layer >= (int) patch->layers.size())
            return 0.0;
        const auto& source = patch->layers[(size_t) layer].source;
        const auto& def = source.def().params[sampleP::delay];
        const auto hit = processor.viewHit().input (patch->rootNote);
        return def.fromNorm (modulatedNorm (def, source.params[sampleP::delay], hit.sources))
             + noteValueMs (source.choices[sampleP::sync], hit.bpm);
    }

    //==============================================================================
    void addSourceItems (juce::PopupMenu& menu, UiState& ui, ParamRef ref)
    {
        const auto patch = ui.processor.getPatch();
        const auto* m = patch->find (ref.module);
        if (m == nullptr)
            return;
        for (int s : { (int) sourceVelocity, (int) sourceKey, 0, 1, 2, 3, 4, 5, 6, 7 })
        {
            const bool assigned = m->params[(size_t) ref.param].mod[(size_t) s] != 0.0f;
            const auto name = s < numMacros ? patch->macroNames[(size_t) s] : sourceName (s);
            menu.addItem (name, true, assigned, [&ui, ref, s, assigned]
            {
                ui.select (ref);
                ui.change (ref, [=] (Param& p) { p.mod[(size_t) s] = assigned ? 0.0f : 0.25f; });
            });
        }
    }

    Knob::Knob (UiState& s, ParamRef r, const ParamDef& d, juce::Colour accent) : ui (s), ref (r), def (d)
    {
        slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 15);
        slider.setColour (juce::Slider::rotarySliderFillColourId, accent);
        slider.textFromValueFunction = [this] (double v) { return def.text (def.fromNorm ((float) v)); };
        slider.valueFromTextFunction = [this] (const juce::String& t) { return (double) def.toNorm (def.parse (t)); };
        slider.setRange (0.0, 1.0);
        slider.setDoubleClickReturnValue (true, def.toNorm (def.def));
        slider.setScrollWheelEnabled (false);
        slider.setTooltip (juce::String (def.tip) + (def.envelope ? "\nClick: draw its envelope on the waveform. Right-click: assign velocity or a macro"
                                                                  : "\nRight-click: assign velocity or a macro"));
        slider.onValueChange = [this]
        {
            const float n = (float) slider.getValue();
            const float value = std::abs (n - def.toNorm (def.def)) < 1.0e-6f ? def.def : def.fromNorm (n);
            ui.change (ref, [=] (Param& p) { p.value = value; },
                       "knob" + juce::String (ref.module) + "." + juce::String (ref.param));
        };
        slider.onDragEnd = [this] { ui.processor.endGesture(); };
        addAndMakeVisible (slider);
    }

    void Knob::KnobSlider::mouseDown (const juce::MouseEvent& e)
    {
        owner.ui.select (owner.ref);
        if (e.mods.isPopupMenu())
        {
            owner.showMenu();
            return;
        }
        owner.ui.processor.endGesture();
        juce::Slider::mouseDown (e);
    }

    void Knob::showMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        menu.addSectionHeader ("Assign to");
        addSourceItems (menu, ui, ref);
        menu.addSeparator();
        menu.addItem ("Reset knob", [this] { slider.setValue (def.toNorm (def.def)); ui.processor.endGesture(); });
        if (hasEnvelope)
            menu.addItem ("Clear envelope", [this] { ui.change (ref, [] (Param& p) { p.env = {}; }); });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition().withDeletionCheck (*this));
    }

    void Knob::refresh (const Param& p)
    {
        slider.setValue (def.toNorm (p.value), juce::dontSendNotification);
        hasEnvelope = def.envelope && ! p.env.points.empty();
        envelopeOn = p.env.on;
        hasMod = std::any_of (p.mod.begin(), p.mod.end(), [] (float m) { return m != 0.0f; });
        repaint();
    }

    void Knob::resized()
    {
        slider.setBounds (getLocalBounds().withTrimmedTop (13));
        slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, getWidth(), 15);
    }

    void Knob::paint (juce::Graphics& g)
    {
        const bool chosen = ui.selected == ref;
        if (chosen)
        {
            g.setColour (colours::envelope.withAlpha (0.13f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);
        }
        g.setColour (chosen ? palette().text : palette().textDim);
        g.setFont (klaud::font (11.0f));
        g.drawText (def.name, getLocalBounds().removeFromTop (14), juce::Justification::centred, false);
    }

    void Knob::paintOverChildren (juce::Graphics& g)
    {
        float x = (float) getWidth() - 9.0f;
        const auto dot = [&] (juce::Colour c)
        {
            g.setColour (c);
            g.fillEllipse (x, 16.0f, 5.0f, 5.0f);
            x -= 7.0f;
        };
        if (hasEnvelope)
            dot (colours::envelope.withAlpha (envelopeOn ? 1.0f : 0.4f));
        if (hasMod)
            dot (colours::macro);
    }

    //==============================================================================
    EnvelopeBar::EnvelopeBar (UiState& s) : ui (s)
    {
        for (auto* b : { &onButton, &clearButton, &assignButton })
            addAndMakeVisible (b);
        onButton.setTooltip ("Switches this envelope off without losing it");
        clearButton.setTooltip ("Removes the envelope's points (undo brings them back)");
        assignButton.setTooltip ("Lets velocity, the played key or a macro move this knob");
        onButton.setColour (juce::TextButton::buttonOnColourId, colours::envelope);

        depth.setSliderStyle (juce::Slider::LinearBar);
        depth.setRange (-100.0, 100.0, 1.0);
        depth.setDoubleClickReturnValue (true, 100.0);
        depth.textFromValueFunction = [] (double v) { return "Depth " + juce::String (juce::roundToInt (v)) + " %"; };
        depth.valueFromTextFunction = [] (const juce::String& t) { return t.retainCharacters ("-0123456789").getDoubleValue(); };
        depth.setTooltip ("How strongly the drawn envelope is applied; negative turns it upside down. The points stay as drawn");
        depth.setScrollWheelEnabled (false);
        depth.onValueChange = [this]
        { ui.change (shown, [d = (float) depth.getValue() * 0.01f] (Param& p) { p.env.depth = d; }, "depth"); };
        depth.onDragStart = depth.onDragEnd = [this] { ui.processor.endGesture(); };
        addAndMakeVisible (depth);

        onButton.onClick = [this] { ui.change (shown, [] (Param& p) { p.env.on = ! p.env.on; }); };
        clearButton.onClick = [this] { ui.change (shown, [] (Param& p) { p.env = {}; }); };
        assignButton.onClick = [this]
        {
            juce::PopupMenu menu;
            menu.setLookAndFeel (&getLookAndFeel());
            addSourceItems (menu, ui, shown);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (assignButton).withDeletionCheck (*this));
        };
        refresh();
    }

    void EnvelopeBar::refresh()
    {
        const auto patch = ui.processor.getPatch();
        const auto* m = patch->find (ui.selected.module);
        if (m == nullptr)
            return;
        const auto& def = m->def().params[(size_t) ui.selected.param];
        const auto& p = m->params[(size_t) ui.selected.param];
        const bool sameKnob = shown == ui.selected;
        shown = ui.selected;
        title = juce::String (m->def().name) + " / " + def.name;
        value = def.text (p.value);

        const bool drawn = def.envelope && ! p.env.points.empty();
        onButton.setToggleState (drawn && p.env.on, juce::dontSendNotification);
        for (auto* c : std::initializer_list<juce::Component*> { &onButton, &depth, &clearButton })
            c->setVisible (drawn);
        depth.setValue (p.env.depth * 100.0, juce::dontSendNotification);
        depth.updateText();

        // One bar per assigned source; left alone while one is being dragged.
        std::vector<int> sources;
        for (int s = 0; s < numSources; ++s)
            if (p.mod[(size_t) s] != 0.0f)
                sources.push_back (s);
        const bool dragging = sameKnob && std::any_of (bars.begin(), bars.end(), [] (auto& b) { return b->isMouseButtonDown(); });
        bool same = bars.size() == sources.size();
        for (size_t i = 0; same && i < bars.size(); ++i)
            same = bars[i]->source == sources[i];

        if ((! same || ! sameKnob) && ! dragging)
        {
            bars.clear();
            for (int s : sources)
            {
                auto b = std::make_unique<SourceBar>();
                b->source = s;
                b->setSliderStyle (juce::Slider::LinearBar);
                b->setRange (-100.0, 100.0, 0.5);
                b->setColour (juce::Slider::trackColourId, colours::macro);
                b->setDoubleClickReturnValue (true, 0.0);
                b->setScrollWheelEnabled (false);
                b->setTooltip ("How far this source moves the knob, in % of its travel. Double-click removes it");
                b->valueFromTextFunction = [] (const juce::String& t)
                { return t.fromLastOccurrenceOf (" ", false, false).isEmpty() ? 0.0 : t.trimCharactersAtEnd ("% ").fromLastOccurrenceOf (" ", false, false).getDoubleValue(); };
                b->textFromValueFunction = [this, s] (double v)
                {
                    const auto names = ui.processor.getPatch()->macroNames;
                    return (s < numMacros ? names[(size_t) s] : sourceName (s)) + (v > 0.0 ? " +" : " ") + juce::String (juce::roundToInt (v)) + " %";
                };
                b->onValueChange = [this, s, bar = b.get()]
                { ui.change (shown, [=, v = (float) bar->getValue() * 0.01f] (Param& q) { q.mod[(size_t) s] = v; }, "mod" + juce::String (s)); };
                b->onDragStart = b->onDragEnd = [this] { ui.processor.endGesture(); };
                addAndMakeVisible (*b);
                b->sendLookAndFeelChange();
                bars.push_back (std::move (b));
            }
        }
        for (auto& b : bars)
        {
            b->setValue (p.mod[(size_t) b->source] * 100.0, juce::dontSendNotification);
            b->updateText();
        }
        resized();
        repaint();
    }

    void EnvelopeBar::resized()
    {
        auto r = getLocalBounds().reduced (0, 3);
        r.removeFromLeft (250);
        onButton.setBounds (r.removeFromLeft (76));
        r.removeFromLeft (6);
        depth.setBounds (r.removeFromLeft (104));
        r.removeFromLeft (6);
        clearButton.setBounds (r.removeFromLeft (52));
        r.removeFromLeft (24);

        assignButton.setBounds (r.removeFromRight (76));
        r.removeFromRight (6);
        const int width = bars.empty() ? 0 : std::min (128, r.getWidth() / (int) bars.size() - 6);
        for (auto it = bars.rbegin(); it != bars.rend(); ++it)
        {
            (*it)->setBounds (r.removeFromRight (width));
            r.removeFromRight (6);
        }
    }

    void EnvelopeBar::paint (juce::Graphics& g)
    {
        auto r = getLocalBounds().withWidth (246);
        g.setColour (colours::envelope);
        g.setFont (klaud::font (14.0f, true));
        g.drawText (title, r, juce::Justification::centredLeft, true);
        const int used = juce::roundToInt (juce::GlyphArrangement::getStringWidth (klaud::font (14.0f, true), title)) + 10;
        g.setColour (palette().text);
        g.setFont (klaud::font (13.0f));
        g.drawText (value, r.withTrimmedLeft (used), juce::Justification::centredLeft, true);
    }

    //==============================================================================
    LayerStrip::LayerStrip (UiState& s, int i) : ui (s), index (i)
    {
        for (auto* b : { &mute, &solo, &remove })
            addChildComponent (b);
        mute.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xfff07f5a));
        solo.setColour (juce::TextButton::buttonOnColourId, colours::macro);
        mute.setTooltip ("Mute");
        solo.setTooltip ("Solo");
        remove.setTooltip ("Remove this layer (undo brings it back)");
        mute.onClick = [this] { ui.processor.edit ([this] (Patch& p) { auto& l = p.layers[(size_t) index]; l.mute = ! l.mute; }); };
        solo.onClick = [this] { ui.processor.edit ([this] (Patch& p) { auto& l = p.layers[(size_t) index]; l.solo = ! l.solo; }); };
        remove.onClick = [this]
        {
            const int current = ui.layer;
            ui.processor.edit ([this] (Patch& p) { p.layers.erase (p.layers.begin() + index); });
            ui.selectLayer (current > index ? current - 1 : current);
        };
        refresh();
    }

    void LayerStrip::refresh()
    {
        const auto patch = ui.processor.getPatch();
        const int count = (int) patch->layers.size();
        kind = index < 0 ? Kind::sum : index < count ? Kind::layer : index == count ? Kind::next : Kind::empty;
        const bool isLayer = kind == Kind::layer;
        for (auto* b : { &mute, &solo, &remove })
            b->setVisible (isLayer);

        if (isLayer)
        {
            const auto& l = patch->layers[(size_t) index];
            mute.setToggleState (l.mute, juce::dontSendNotification);
            solo.setToggleState (l.solo, juce::dontSendNotification);
            name = l.sample != nullptr ? l.sample->name : "Missing: " + l.missingFile.fromLastOccurrenceOf ("/", false, false).fromLastOccurrenceOf ("\\", false, false);
            if (l.sample != sample)
            {
                sample = l.sample;
                peaks.clear();
                if (sample != nullptr)
                {
                    constexpr int columns = 160;
                    for (int c = 0; c < columns; ++c)
                    {
                        const int from = (int) ((juce::int64) sample->length() * c / columns);
                        const int to = std::max (from + 1, (int) ((juce::int64) sample->length() * (c + 1) / columns));
                        peaks.push_back (from < sample->length() ? sample->audio.getMagnitude (from, std::min (to, sample->length()) - from) : 0.0f);
                    }
                }
            }
        }
        else
        {
            sample = nullptr;
            peaks.clear();
        }
        setTooltip (kind == Kind::next  ? "Drop WAV, FLAC, MP3, OGG or AIFF files here, or click to choose"
                  : kind == Kind::layer ? "Click to edit, drop a file to replace the sample"
                  : kind == Kind::sum   ? "Effects and level for all layers together" : "");
        repaint();
    }

    void LayerStrip::resized()
    {
        auto r = getLocalBounds().reduced (6, 6);
        remove.setBounds (r.removeFromRight (22));
        r.removeFromRight (4);
        solo.setBounds (r.removeFromRight (22));
        r.removeFromRight (4);
        mute.setBounds (r.removeFromRight (22));
    }

    void LayerStrip::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        const bool current = ui.layer == index && (kind == Kind::layer || kind == Kind::sum);
        auto r = getLocalBounds().reduced (10, 0);

        if (kind == Kind::empty || kind == Kind::next)
        {
            juce::Path outline, dashed;
            outline.addRoundedRectangle (area, 4.0f);
            const float dashes[] { 4.0f, 4.0f };
            juce::PathStrokeType (1.0f).createDashedStroke (dashed, outline, dashes, 2);
            const bool ready = kind == Kind::next;
            g.setColour (dropping ? colours::wave : pal.panelOutline.brighter (ready ? 0.3f : 0.0f));
            g.fillPath (dashed);
            if (ready)
            {
                g.setColour (dropping || isMouseOver() ? pal.text : pal.textDim);
                g.setFont (klaud::font (12.5f));
                g.drawText (dropping ? "Drop to add a layer" : "+  Drop a sample here, or click to choose", r, juce::Justification::centred, true);
            }
            return;
        }

        g.setColour (current ? pal.panel.brighter (0.1f) : pal.panel);
        g.fillRoundedRectangle (area, 4.0f);
        g.setColour (dropping ? colours::wave : current ? colours::wave.withAlpha (0.7f) : pal.panelOutline);
        g.drawRoundedRectangle (area, 4.0f, 1.0f);

        g.setFont (klaud::font (13.0f, current));
        g.setColour (current ? pal.text : pal.text.withAlpha (0.75f));
        if (kind == Kind::sum)
        {
            const auto count = ui.processor.getPatch()->sumEffects.size();
            g.drawText ("Sum", r.removeFromLeft (44), juce::Justification::centredLeft, false);
            g.setColour (pal.textDim);
            g.setFont (klaud::font (12.0f));
            g.drawText (count == 0 ? juce::String ("effects on all layers together") : juce::String (count) + (count == 1 ? " effect" : " effects") + " on all layers together",
                        r, juce::Justification::centredLeft, true);
            return;
        }

        r.removeFromRight (82);
        g.drawText (juce::String (index + 1), r.removeFromLeft (16), juce::Justification::centredLeft, false);
        g.drawText (name, r.removeFromLeft (150), juce::Justification::centredLeft, true);
        r.removeFromLeft (8);
        if (peaks.empty() || r.getWidth() < 10)
            return;
        g.setColour (colours::wave.withAlpha (mute.getToggleState() ? 0.2f : current ? 0.85f : 0.5f));
        const float w = (float) r.getWidth() / (float) peaks.size(), half = (float) getHeight() * 0.5f - 6.0f;
        for (size_t i = 0; i < peaks.size(); ++i)
        {
            const float h = std::max (0.5f, std::min (1.0f, peaks[i]) * half);
            g.fillRect ((float) r.getX() + (float) i * w, (float) getHeight() * 0.5f - h, w, h * 2.0f);
        }
    }

    void LayerStrip::mouseDown (const juce::MouseEvent&)
    {
        if (kind == Kind::next)
            ui.chooseFile (-1);
        else if (kind != Kind::empty)
            ui.selectLayer (index);
    }

    bool LayerStrip::isInterestedInFileDrag (const juce::StringArray& files)
    {
        return (kind == Kind::layer || kind == Kind::next)
            && std::any_of (files.begin(), files.end(), [] (auto& f) { return UiState::isAudioFile (f); });
    }

    void LayerStrip::filesDropped (const juce::StringArray& files, int, int)
    {
        dropping = false;
        ui.loadFiles (files, kind == Kind::layer ? index : -1);
    }

    //==============================================================================
    MacroPanel::MacroPanel (UiState& s) : ui (s)
    {
        auto& state = ui.processor.apvts;
        const auto setUp = [&] (juce::Slider& k, const juce::String& id, juce::Colour colour, const juce::String& tip)
        {
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 15);
            k.setColour (juce::Slider::rotarySliderFillColourId, colour);
            k.setTooltip (tip);
            addAndMakeVisible (k);
            attachments.push_back (std::make_unique<Attachment> (state, id, k));
        };
        const auto setUpLabel = [this] (juce::Label& l, const juce::String& text)
        {
            l.setText (text, juce::dontSendNotification);
            l.setFont (klaud::font (11.0f));
            l.setColour (juce::Label::textColourId, palette().textDim);
            l.setJustificationType (juce::Justification::centred);
            l.setBorderSize ({});
            l.setMinimumHorizontalScale (0.8f);
            addAndMakeVisible (l);
        };

        for (size_t i = 0; i < macros.size(); ++i)
        {
            setUp (macros[i], "macro" + juce::String (i + 1), colours::macro,
                   "Automate this from the DAW. Right-click any knob to assign it. Read at the start of each hit");
            setUpLabel (names[i], {});
            names[i].setEditable (false, true);
            names[i].setTooltip ("Double-click to rename");
            names[i].onTextChange = [this, i]
            {
                auto text = names[i].getText().trim();
                if (text.isEmpty())
                    text = sourceName ((int) i);
                ui.processor.edit ([=] (Patch& p) { p.macroNames[i] = text; });
            };
        }

        setUp (velocity, "vel_level", colours::wave, "How much velocity changes the level. Costs nothing: applied after the render");
        setUp (release, "release", colours::wave, "Fade after note-off in Gate mode");
        setUp (out, "out", colours::wave, "Output level, applied after the render");
        setUpLabel (velocityLabel, "Vel > Level");
        setUpLabel (releaseLabel, "Release");
        setUpLabel (outLabel, "Output");

        voices.attach (*state.getParameter ("voices"));
        trigger.attach (*state.getParameter ("trigger"));
        voices.setTooltip ("Mono: a new hit cuts the one before");
        trigger.setTooltip ("One-shot plays to the end; Gate stops when the note does");
        for (auto* c : { &voices, &trigger })
        {
            c->setColour (juce::TextButton::buttonOnColourId, colours::wave);
            addAndMakeVisible (c);
        }
        refresh();
    }

    void MacroPanel::refresh()
    {
        const auto patch = ui.processor.getPatch();
        for (size_t i = 0; i < names.size(); ++i)
            if (! names[i].isBeingEdited())
                names[i].setText (patch->macroNames[i], juce::dontSendNotification);
        release.setEnabled (trigger.getSelected() == 1);
        release.setAlpha (release.isEnabled() ? 1.0f : 0.4f);
    }

    void MacroPanel::paint (juce::Graphics& g)
    {
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (palette().panel);
        g.fillRoundedRectangle (area, 6.0f);
        g.setColour (palette().panelOutline);
        g.drawRoundedRectangle (area, 6.0f, 1.0f);
        g.fillRect (getWidth() - 196, 12, 1, getHeight() - 24);
    }

    void MacroPanel::resized()
    {
        auto r = getLocalBounds().reduced (8, 7);
        auto right = r.removeFromRight (180);
        r.removeFromRight (16);

        const int rowHeight = r.getHeight() / 2, cell = r.getWidth() / 4;
        for (int i = 0; i < numMacros; ++i)
        {
            auto c = juce::Rectangle<int> (r.getX() + (i % 4) * cell, r.getY() + (i / 4) * rowHeight, cell, rowHeight).reduced (2, 1);
            names[(size_t) i].setBounds (c.removeFromTop (13));
            macros[(size_t) i].setBounds (c);
        }

        auto knobs = right.removeFromTop (rowHeight + 2);
        const int third = knobs.getWidth() / 3;
        juce::Slider* sliders[] { &velocity, &release, &out };
        juce::Label* labels[] { &velocityLabel, &releaseLabel, &outLabel };
        for (int i = 0; i < 3; ++i)
        {
            auto c = knobs.removeFromLeft (third).reduced (1, 1);
            labels[i]->setBounds (c.removeFromTop (13));
            sliders[i]->setBounds (c);
        }
        right.removeFromTop (8);
        voices.setBounds (right.removeFromTop (26));
        right.removeFromTop (8);
        trigger.setBounds (right.removeFromTop (26));
    }
}
