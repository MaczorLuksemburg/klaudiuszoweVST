#include "Components.h"
#include "EffectMenu.h"

#include <HitStackFonts.h>

namespace hs::ui
{
    const klaud::Palette& palette()
    {
        static const klaud::Palette p = []
        {
            klaud::Palette q;
            q.background   = juce::Colour (0xff17181d);
            q.panel        = juce::Colour (0xff22242b);
            q.panelOutline = juce::Colour (0xff34373f);
            q.track        = juce::Colour (0xff434752);
            q.knobTop      = juce::Colour (0xff3f424d);
            q.knobBottom   = juce::Colour (0xff343741);
            q.text         = juce::Colour (0xffeceef2);
            q.textDim      = juce::Colour (0xffa9adb8);
            q.accent       = colours::wave;
            return q;
        }();
        return p;
    }

    InterLook::InterLook()
        : medium (juce::Typeface::createSystemTypefaceFor (HitStackFonts::InterMedium_otf, HitStackFonts::InterMedium_otfSize)),
          semiBold (juce::Typeface::createSystemTypefaceFor (HitStackFonts::InterSemiBold_otf, HitStackFonts::InterSemiBold_otfSize))
    {
        juce::LookAndFeel::setDefaultLookAndFeel (this);
        juce::Typeface::clearTypefaceCache();
    }

    InterLook::~InterLook()
    {
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
        juce::Typeface::clearTypefaceCache();
    }

    juce::Typeface::Ptr InterLook::getTypefaceForFont (const juce::Font& f)
    {
        if (f.getTypefaceName() == juce::Font::getDefaultSansSerifFontName())
            return f.isBold() ? semiBold : medium;
        return juce::LookAndFeel_V4::getTypefaceForFont (f);
    }

    // No minus sign before the number: getTrailingIntValue() would read it as negative.
    static const juce::String dragPrefix ("hitstack source ");
    juce::var dragOf (int source) { return dragPrefix + juce::String (source); }

    int sourceOf (const juce::var& dragged)
    {
        const auto s = dragged.toString();
        const int source = s.startsWith (dragPrefix) ? s.substring (dragPrefix.length()).getIntValue() : -1;
        return source < numSources ? source : -1;
    }

    //==============================================================================
    float eqResponse (const Module& m, float hz)
    {
        using C = dsp::SvfCoefs;
        const auto v = [&m] (int i) { return m.params[(size_t) i].value; };
        return juce::Decibels::gainToDecibels (C::magnitude (C::lowShelf,  v (eqP::lowFreq),  0.7071f,        v (eqP::lowGain),  48000.0f, hz)
                                             * C::magnitude (C::bell,      v (eqP::midFreq),  v (eqP::midQ),  v (eqP::midGain),  48000.0f, hz)
                                             * C::magnitude (C::highShelf, v (eqP::highFreq), 0.7071f,        v (eqP::highGain), 48000.0f, hz), -90.0f);
    }

    void UiState::selectLayer (int newLayer)
    {
        const auto patch = processor.getPatch();
        layer = juce::jlimit (-1, (int) patch->layers.size() - 1, newLayer);
        selected = {};
        if (layer >= 0)
            selected.module = patch->layers[(size_t) layer].source.id;
        else if (! patch->sumEffects.empty())
            selected = { patch->sumEffects.front().id, patch->sumEffects.front().def().knobs.front() };
        drawing = 0;
        ++serial;
    }

    void UiState::select (ParamRef ref)
    {
        if (ref == selected && drawing == 0)
            return;
        selected = ref;
        drawing = 0;
        ++serial;
    }

    void UiState::draw (juce::uint32 id)
    {
        drawing = id;
        ++serial;
    }

    void UiState::setLoop (LoopMode mode)
    {
        const double bpm = processor.viewHit().input (*processor.getPatch()).bpm;
        const bool wasOff = layer >= 0 && ! processor.getPatch()->layers[(size_t) layer].loops();
        processor.edit ([=, l = layer] (Patch& p)
        {
            if (l >= 0 && l < (int) p.layers.size())
                p.layers[(size_t) l].setLoop (mode, bpm);
        });
        if (wasOff != (mode == loopOff))
            ++lengthSerial;
        if (! wasOff || mode == loopOff || layer < 0)
            return;
        // The example note gets long enough to see and hear it go round.
        const auto patch = processor.getPatch();
        const auto& l = patch->layers[(size_t) layer];
        const auto& p = l.source.params;
        const bool reversed = l.source.choices[sampleP::reverse] == 1;
        const double before = std::abs (p[sampleP::loopStart].value - (reversed ? p[sampleP::end].value : p[sampleP::start].value)) * 0.01 * l.sample->lengthMs();
        const double wanted = layerDelayMs() + before + 2.6 * std::min (l.playedMs() - before, l.loopLengthMs (bpm));
        if (l.loopsByKey() && wanted > processor.gateMs.load())
            processor.gateMs = (float) std::min (8000.0, wanted);
    }

    void UiState::keepSelectionValid()
    {
        const auto patch = processor.getPatch();
        if (layer >= (int) patch->layers.size())
            selectLayer ((int) patch->layers.size() - 1);

        const auto& effects = patch->effectsOf (layer);
        const auto here = [&] (juce::uint32 id)
        {
            return std::any_of (effects.begin(), effects.end(), [id] (auto& m) { return m.id == id; })
                || (layer >= 0 && patch->layers[(size_t) layer].source.id == id);
        };
        if (drawing != 0 && ! here (drawing))
            draw (0);
        if (! here (selected.module) && (selected.module != 0 || ! effects.empty()))
            selectLayer (layer);
    }

    void UiState::setPreview (PreviewPtr p)
    {
        preview = std::move (p);
        audibleMs = 0.0;
        if (preview == nullptr)
            return;
        size_t end = preview->left.size();
        for (size_t bin = preview->peaks.low.size(); bin > 0 && preview->peaks.low[bin - 1] > -0.001f && preview->peaks.high[bin - 1] < 0.001f; --bin)
            end = std::min (end, (bin - 1) * Peaks::size);
        while (end > 0 && std::abs (preview->left[end - 1]) < 0.001f && std::abs (preview->right[end - 1]) < 0.001f)
            --end;
        audibleMs = (double) end * 1000.0 / preview->sampleRate;
    }

    void UiState::change (ParamRef ref, const std::function<void (Param&)>& f, const juce::String& gesture)
    {
        processor.edit ([&] (Patch& p)
        {
            if (auto* m = p.find (ref.module))
            {
                f (m->params[(size_t) ref.param]);
                // Tape has no length of its own: whoever turns the knob wants one that does.
                if (m->type == ModuleType::sample && ref.param == sampleP::length && m->choices[sampleP::stretch] == 0
                    && ! (m->params[(size_t) ref.param] == Module::create (ModuleType::sample, 0).params[(size_t) ref.param]))
                    m->choices[sampleP::stretch] = 1;
            }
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

    void UiState::assign (ParamRef ref, int source)
    {
        select (ref);
        const auto* m = module (ref.module);
        if (m == nullptr)
            return;
        // Something you can hear without being thrown off: an octave for a macro, a little either way for chaos.
        const auto& d = m->def().params[(size_t) ref.param];
        const bool chaos = source >= sourceChaos1;
        const float amount = d.unit == Unit::semitones ? d.unitsToRange (chaos ? 2.0f : 12.0f)
                           : d.unit == Unit::dB && chaos ? d.unitsToRange (3.0f) : chaos ? 0.1f : 0.25f;
        change (ref, [=] (Param& p) { if (p.mod[(size_t) source] == 0.0f) p.mod[(size_t) source] = amount; });
    }

    juce::String UiState::nameOf (int source) const
    {
        return source < numMacros ? processor.getPatch()->macroNames[(size_t) source] : sourceName (source);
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

    void UiState::addWave (Wave wave, int target)
    {
        if (target < 0 && (int) processor.getPatch()->layers.size() >= maxLayers)
            return;
        processor.edit ([=] (Patch& p) { p.addWave (wave, target < (int) p.layers.size() ? target : -1); });
        selectLayer (target < 0 ? (int) processor.getPatch()->layers.size() - 1 : target);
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
        const auto patch = processor.getPatch();
        if (layer < 0 || layer >= (int) patch->layers.size())
            return 0.0;
        const auto& source = patch->layers[(size_t) layer].source;
        const auto& def = source.def().params[sampleP::delay];
        const auto hit = processor.viewHit().input (*patch);
        return def.fromNorm (modulatedNorm (def, source.params[sampleP::delay], hit.sources))
             + noteValueMs (source.choices[sampleP::sync], hit.bpm);
    }

    //==============================================================================
    ParamControl::ParamControl (UiState& s, ParamRef r, const ParamDef& d) : ui (s), ref (r), def (d)
    {
        const juce::String steps = def.unit == Unit::semitones ? "\nCtrl (drag or wheel): whole semitones" : def.unit == Unit::dB ? "\nCtrl (drag or wheel): whole dB" : "";
        setTooltip (juce::String (def.tip) + steps + (def.envelope ? "\nClick to edit its envelope. Double-click resets, Shift is finer, right-click for more"
                                                           : "\nDouble-click resets, Shift is finer, right-click for more"));
    }

    void ParamControl::refresh (const Param& p)
    {
        if (! (p == param))
            param = p;
        repaint();
    }

    float ParamControl::modulation() const
    {
        float sum = 0.0f;
        for (float m : param.mod)
            sum += m;
        return sum;
    }

    void ParamControl::setValue (float v, const juce::String& gesture)
    {
        param.value = juce::jlimit (def.min, def.max, v);
        ui.change (ref, [v = param.value] (Param& p) { p.value = v; }, gesture);
        repaint();
    }

    void ParamControl::mouseDown (const juce::MouseEvent& e)
    {
        ui.select (ref);
        if (e.mods.isPopupMenu())
        {
            showMenu();
            return;
        }
        ui.processor.endGesture();
        dragging = true;
        dragNorm = def.toNorm (param.value);
        lastDrag = e.position;
        if (auto* parent = getParentComponent())
            parent->repaint();
    }

    void ParamControl::mouseDrag (const juce::MouseEvent& e)
    {
        if (! dragging)
            return;
        const auto moved = e.position - lastDrag;
        lastDrag = e.position;
        const auto gesture = "value" + juce::String (ref.module) + "." + juce::String (ref.param);
        if (e.mods.isCommandDown() && hasSteps())
        {
            // Eight pixels a step; the hand's exact place is kept, so slow drags get there too.
            dragNorm = def.toNorm (juce::jlimit (def.min, def.max, def.fromNorm (dragNorm) + (moved.x - moved.y) / 8.0f));
            if (const float whole = juce::jlimit (std::ceil (def.min), std::floor (def.max), std::round (def.fromNorm (dragNorm))); whole != param.value)
                setValue (whole, gesture);
            return;
        }
        dragNorm = juce::jlimit (0.0f, 1.0f, dragNorm + (moved.x - moved.y) / (e.mods.isShiftDown() ? 1600.0f : 200.0f));
        if (moved.x != 0.0f || moved.y != 0.0f)
            setValue (std::abs (dragNorm - def.toNorm (def.def)) < 1.0e-6f ? def.def : def.fromNorm (dragNorm), gesture);
    }

    void ParamControl::mouseUp (const juce::MouseEvent&)
    {
        if (std::exchange (dragging, false))
            ui.processor.endGesture();
        if (auto* parent = getParentComponent())
            parent->repaint();
    }

    void ParamControl::mouseDoubleClick (const juce::MouseEvent&)
    {
        setValue (def.def, {});
        dragNorm = def.toNorm (def.def);
    }

    void ParamControl::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
    {
        if (e.mods.isCommandDown() && hasSteps())
        {
            // One step a notch; touchpads send many small moves instead, which add up.
            const float d = w.isReversed ? -w.deltaY : w.deltaY;
            wheelRest = d * wheelRest < 0.0f ? d : wheelRest + d;
            if (std::abs (wheelRest) < 0.15f)
                return;
            const float now = param.value, whole = wheelRest > 0.0f ? std::floor (now + 1.001f) : std::ceil (now - 1.001f);
            wheelRest = 0.0f;
            setValue (juce::jlimit (def.min, def.max, whole), "wheel" + juce::String (ref.module) + "." + juce::String (ref.param));
            return;
        }
        const float step = (w.isReversed ? -w.deltaY : w.deltaY) * (e.mods.isShiftDown() ? 0.02f : 0.12f);
        setValue (def.fromNorm (def.toNorm (param.value) + step), "wheel" + juce::String (ref.module) + "." + juce::String (ref.param));
    }

    void ParamControl::itemDropped (const SourceDetails& d)
    {
        ui.dropTarget = nullptr;
        ui.assign (ref, sourceOf (d.description));
        repaint();
    }

    void ParamControl::showMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        menu.addItem ("Type a value...", [this] { typeValue(); });
        menu.addItem ("Reset", [this] { setValue (def.def, {}); });
        if (! param.env.points.empty())
            menu.addItem ("Clear envelope", [this] { ui.change (ref, [] (Param& p) { p.env = {}; }); });
        menu.addSectionHeader ("Modulate with");
        for (int s : { (int) sourceChaos1, (int) sourceChaos2, (int) sourceVelocity, (int) sourceKey, 0, 1, 2, 3 })
        {
            const bool assigned = param.mod[(size_t) s] != 0.0f;
            menu.addItem (ui.nameOf (s), true, assigned, [this, s, assigned]
            {
                if (assigned) ui.change (ref, [s] (Param& p) { p.mod[(size_t) s] = 0.0f; });
                else          ui.assign (ref, s);
            });
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition().withDeletionCheck (*this));
    }

    void ParamControl::typeValue()
    {
        editor = std::make_unique<juce::TextEditor>();
        editor->setFont (klaud::font (13.0f));
        editor->setJustification (juce::Justification::centred);
        editor->setColour (juce::TextEditor::backgroundColourId, colours::field);
        editor->setColour (juce::TextEditor::outlineColourId, colours::edit);
        editor->setColour (juce::TextEditor::focusedOutlineColourId, colours::edit);
        editor->setText (def.text (param.value));
        editor->setBounds (getLocalBounds().removeFromBottom (22));
        addAndMakeVisible (*editor);
        editor->grabKeyboardFocus();
        editor->selectAll();
        const auto close = [safe = juce::Component::SafePointer<ParamControl> (this)]
        {
            juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->editor = nullptr; });
        };
        editor->onReturnKey = [this, close] { setValue (def.parse (editor->getText()), {}); close(); };
        editor->onEscapeKey = close;
        editor->onFocusLost = close;
    }

    //==============================================================================
    void drawKnob (juce::Graphics& g, juce::Point<float> c, float radius, float value, float home, float modulation, bool bright)
    {
        constexpr float from = juce::MathConstants<float>::pi * 1.25f, sweep = juce::MathConstants<float>::pi * 1.5f;
        const auto angle = [] (float n) { return from + sweep * juce::jlimit (0.0f, 1.0f, n); };
        const auto arc = [&] (float a, float b, float r, float width, juce::Colour colour)
        {
            juce::Path p;
            p.addCentredArc (c.x, c.y, r, r, 0.0f, angle (std::min (a, b)), angle (std::max (a, b)), true);
            g.setColour (colour);
            g.strokePath (p, juce::PathStrokeType (width, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
        };

        arc (0.0f, 1.0f, radius - 2.0f, 4.0f, palette().track);
        arc (home, value, radius - 2.0f, 4.0f, colours::wave);
        if (modulation != 0.0f)
            arc (value, value + modulation, radius + 2.5f, 2.5f, colours::mod);

        const float body = radius - 7.0f;
        g.setColour (palette().knobTop.brighter (bright ? 0.12f : 0.0f));
        g.fillEllipse (juce::Rectangle<float> (body * 2.0f, body * 2.0f).withCentre (c));
        const float a = angle (value);
        const auto at = [&] (float r) { return c + juce::Point<float> (std::sin (a), -std::cos (a)) * r; };
        g.setColour (palette().text);
        g.drawLine ({ at (body * 0.35f), at (radius - 1.0f) }, 2.5f);
    }

    static float homeOf (const ParamDef& d)
    {
        return d.min < 0.0f && d.max > 0.0f && d.unit != Unit::plain && d.def == 0.0f ? d.toNorm (0.0f) : 0.0f;
    }

    void KnobControl::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().toFloat();
        const bool lit = isMouseOver() || dragging;
        if (isSelected() || isDropTarget())
        {
            g.setColour ((isDropTarget() ? colours::mod : colours::edit).withAlpha (0.18f));
            g.fillRoundedRectangle (r, 6.0f);
        }

        const float radius = std::min (r.getWidth() * 0.5f - 4.0f, (r.getHeight() - 20.0f) * 0.5f);
        drawKnob (g, { r.getCentreX(), radius + 4.0f }, radius, def.toNorm (param.value), homeOf (def), modulation(), lit);

        if (! param.env.points.empty())
        {
            g.setColour (colours::edit.withAlpha (param.env.on ? 1.0f : 0.4f));
            g.fillEllipse (r.getRight() - 11.0f, 4.0f, 7.0f, 7.0f);
        }
        // The name, or the value while the mouse is on it.
        g.setColour (palette().text);
        g.setFont (klaud::font (13.0f));
        g.drawText (lit ? def.text (param.value) : juce::String (def.name), r.withTop (r.getBottom() - 18.0f).expanded (6.0f, 0.0f), juce::Justification::centred, false);
    }

    static void paintField (juce::Graphics& g, juce::Rectangle<float> r, const juce::String& name, const juce::String& value,
                            juce::Colour outline, bool lit)
    {
        g.setColour (colours::field.withAlpha (lit ? 0.75f : 0.58f));
        g.fillRoundedRectangle (r, 4.0f);
        if (! outline.isTransparent())
        {
            g.setColour (outline);
            g.drawRoundedRectangle (r.reduced (0.75f), 4.0f, 1.5f);
        }
        auto t = r.reduced (6.0f, 2.0f);
        g.setColour (palette().textDim);
        g.setFont (klaud::font (11.5f));
        g.drawText (name, t.removeFromTop (t.getHeight() * 0.48f), juce::Justification::centredLeft, false);
        g.setColour (palette().text);
        g.setFont (klaud::font (13.0f));
        g.drawText (value, t, juce::Justification::centredLeft, false);
    }

    void FieldControl::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().toFloat();
        paintField (g, r, def.name, def.text (param.value),
                    isDropTarget() ? colours::mod : isSelected() ? colours::edit : juce::Colour(), isMouseOver() || dragging);
        if (! param.env.points.empty())
        {
            g.setColour (colours::edit.withAlpha (param.env.on ? 1.0f : 0.4f));
            g.fillEllipse (r.getRight() - 11.0f, 5.0f, 6.0f, 6.0f);
        }
        if (const float m = modulation(); m != 0.0f)
        {
            const float n = def.toNorm (param.value), a = juce::jlimit (0.0f, 1.0f, std::min (n, n + m)), b = juce::jlimit (0.0f, 1.0f, std::max (n, n + m));
            const float w = r.getWidth() - 8.0f;
            g.setColour (colours::mod);
            g.fillRect (r.getX() + 4.0f + a * w, r.getBottom() - 2.5f, std::max (2.0f, (b - a) * w), 2.0f);
        }
    }

    //==============================================================================
    ChoiceField::ChoiceField (UiState& s, juce::uint32 m, int c, const ChoiceDef& d) : ui (s), module (m), choice (c), def (d)
    {
        setTooltip (choice == sampleP::sync && d.options.size() > 2 ? "Start delay as a note value, added to Delay"
                  : d.options.contains ("Follow") ? "Follow: the played note changes the pitch. Fixed: every key sounds the same" : d.name);
    }

    void ChoiceField::paint (juce::Graphics& g)
    {
        paintField (g, getLocalBounds().toFloat(), def.name, def.options[value], juce::Colour(), isMouseOver());
    }

    void ChoiceField::mouseDown (const juce::MouseEvent&)
    {
        if (def.options.size() == 2)
        {
            ui.setChoice (module, choice, 1 - value);
            return;
        }
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        for (int i = 0; i < def.options.size(); ++i)
            menu.addItem (def.options[i], true, i == value, [this, i] { ui.setChoice (module, choice, i); });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withDeletionCheck (*this));
    }

    //==============================================================================
    void AmountBar::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        juce::Path shape;
        shape.addRoundedRectangle (r, 4.0f);
        g.setColour (colours::field);
        g.fillPath (shape);
        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (shape);
            const float w = std::min (1.0f, std::abs (amount)) * r.getWidth();
            const auto fill = amount < 0.0f ? r.withLeft (r.getRight() - w) : r.withWidth (w);
            g.setColour (colour.withAlpha (isMouseOverOrDragging() ? 0.55f : 0.42f));
            g.fillRect (fill);
            g.setColour (colour);
            if (w > 0.0f)
                g.fillRect (amount < 0.0f ? fill.withWidth (1.5f) : fill.withLeft (fill.getRight() - 1.5f));
        }
        g.setColour (palette().panelOutline.brighter (isMouseOverOrDragging() ? 0.4f : 0.1f));
        g.strokePath (shape, juce::PathStrokeType (1.0f));
        if (text)
        {
            g.setColour (palette().text);
            g.setFont (klaud::font (12.5f));
            g.drawFittedText (text(), getLocalBounds().reduced (5, 0), juce::Justification::centred, 1, 0.8f);
        }
    }

    void AmountBar::mouseDown (const juce::MouseEvent& e)
    {
        dragAmount = amount;
        lastX = e.position.x;
    }

    void AmountBar::mouseDrag (const juce::MouseEvent& e)
    {
        dragAmount = juce::jlimit (bipolar ? -1.0f : 0.0f, 1.0f, dragAmount + (e.position.x - lastX) / (float) getWidth() * (e.mods.isShiftDown() ? 0.15f : 1.0f));
        lastX = e.position.x;
        const float next = std::round (dragAmount * 200.0f) / 200.0f;
        if (next != amount)
        {
            setAmount (next);
            if (onChange)
                onChange (next);
        }
    }

    void AmountBar::mouseUp (const juce::MouseEvent&)
    {
        if (onEnd)
            onEnd();
    }

    //==============================================================================
    namespace
    {
        // Where an amount sits on its bar. Pitch reaches 96 semitones, and it is the first few that matter.
        float barOf (const ParamDef& d, float amount) { return d.unit == Unit::semitones ? std::cbrt (amount) : amount; }
        float amountOf (const ParamDef& d, float bar)
        {
            if (d.unit != Unit::semitones)
                return bar;
            const float whole = d.rangeToUnits (1.0f);
            return std::round (bar * bar * bar * whole * 20.0f) / 20.0f / whole;
        }
    }

    EditBar::EditBar (UiState& s) : ui (s)
    {
        view.setOptions ({ "Both", "Original", "Wet" }, 0);
        view.setColour (juce::TextButton::buttonOnColourId, colours::wave);
        view.setTooltip ("Original: the file as it is. Wet: what you hear from this layer");
        fit.setTooltip ("Show the whole sound. Mouse wheel zooms, Shift + wheel scrolls");
        onButton.setTooltip ("Switches this envelope off without losing it");
        onButton.setColour (juce::TextButton::buttonOnColourId, colours::edit);
        clearButton.setTooltip ("Removes the envelope's points (undo brings them back)");
        assignButton.setTooltip ("Lets a macro, chaos, the velocity or the pitch move this control. You can also drag a tile from below onto it");
        assignButton.setColour (juce::TextButton::textColourOffId, colours::mod);
        for (auto* c : std::initializer_list<juce::Component*> { &view, &fit, &onButton, &clearButton, &assignButton, &doneButton, &resetButton, &range })
            addAndMakeVisible (c);

        range.colour = colours::edit;
        range.bipolar = false;
        range.setTooltip ("How far the top and bottom of the display are from the knob. Drag, or double-click for a list. The drawing stays where it is");
        range.text = [this]
        {
            const auto* m = ui.module (shown.module);
            return m == nullptr ? juce::String() : "Range " + m->def().params[(size_t) shown.param].rangeText (m->params[(size_t) shown.param].env.range);
        };
        range.onChange = [this] (float a)
        {
            const auto* m = ui.module (shown.module);
            if (m == nullptr)
                return;
            const auto& d = m->def().params[(size_t) shown.param];
            const bool whole = d.unit == Unit::semitones || d.unit == Unit::dB;
            const float units = d.rangeToUnits (a), next = d.unitsToRange (std::max (whole ? 1.0f : d.unit == Unit::hz ? 0.1f : 1.0f,
                                                                                       whole ? std::round (units) : units));
            ui.change (shown, [next] (Param& p) { p.env.range = next; }, "range");
        };
        range.onEnd = [this] { ui.processor.endGesture(); };
        range.onReset = [this] { showRangeMenu(); };

        onButton.onClick = [this] { ui.change (shown, [] (Param& p) { p.env.on = ! p.env.on; }); };
        clearButton.onClick = [this] { ui.change (shown, [] (Param& p) { p.env = {}; }); };
        doneButton.onClick = [this] { ui.draw (0); };
        resetButton.onClick = [this]
        {
            ui.processor.edit ([id = ui.drawing] (Patch& p)
            {
                auto* m = p.find (id);
                if (m == nullptr)
                    return;
                if (m->type == ModuleType::eq)   // the knobs only: envelopes and modulation stay
                    for (size_t i = 0; i < m->def().params.size(); ++i)
                        m->params[i].value = m->def().params[i].def;
                else
                    m->shape = { { 0.0f, 0.0f }, { 1.0f, 1.0f } };
            });
        };
        assignButton.onClick = [this]
        {
            juce::PopupMenu menu;
            menu.setLookAndFeel (&getLookAndFeel());
            const auto* m = ui.module (shown.module);
            for (int src : { (int) sourceChaos1, (int) sourceChaos2, (int) sourceVelocity, (int) sourceKey, 0, 1, 2, 3 })
                if (m != nullptr && m->params[(size_t) shown.param].mod[(size_t) src] == 0.0f)
                    menu.addItem (ui.nameOf (src), [this, src] { ui.assign (shown, src); });
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (assignButton).withDeletionCheck (*this));
        };
        refresh();
    }

    void EditBar::showRangeMenu()
    {
        const auto* m = ui.module (shown.module);
        if (m == nullptr)
            return;
        const auto& d = m->def().params[(size_t) shown.param];
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        for (float units : d.rangePresets())
        {
            const float r = d.unitsToRange (units);
            menu.addItem (d.rangeText (r), true, std::abs (r - m->params[(size_t) shown.param].env.range) < 0.002f,
                          [this, r] { ui.change (shown, [r] (Param& p) { p.env.range = r; }); });
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (range).withDeletionCheck (*this));
    }

    void EditBar::refresh()
    {
        const auto patch = ui.processor.getPatch();
        const bool drawing = ui.drawing != 0;
        const auto* m = patch->find (drawing ? ui.drawing : ui.selected.module);
        const bool sameControl = shown == ui.selected;
        shown = ui.selected;
        doneButton.setVisible (drawing);
        resetButton.setVisible (drawing);
        view.setVisible (! drawing);
        fit.setVisible (! drawing);

        std::vector<int> sources;
        bool envelope = false;
        title = value = {};
        if (m != nullptr && drawing)
        {
            const bool eq = m->type == ModuleType::eq;
            title = juce::String (m->def().name) + (eq ? " / Curve" : " / Drawn curve");
            value = eq ? "mouse wheel: width of the middle point" : "left is quiet, right is loud";
        }
        else if (m != nullptr)
        {
            const auto& def = m->def().params[(size_t) shown.param];
            const auto& p = m->params[(size_t) shown.param];
            const auto* l = patch->layerOf (ui.selected.module);
            title = juce::String (l != nullptr && l->sample->wave != Wave::none ? waveName (l->sample->wave) : m->def().name) + " / " + def.name;
            value = def.text (p.value);
            envelope = def.envelope && ! p.env.points.empty();
            onButton.setToggleState (p.env.on, juce::dontSendNotification);
            range.setAmount (p.env.range);
            range.repaint();
            for (int s = 0; s < numSources; ++s)
                if (p.mod[(size_t) s] != 0.0f)
                    sources.push_back (s);
        }
        for (auto* c : std::initializer_list<juce::Component*> { &onButton, &range, &clearButton })
            c->setVisible (envelope);
        assignButton.setVisible (m != nullptr && ! drawing && (int) sources.size() < numSources);

        // One bar per source; left alone while one is being dragged (its amount may pass through zero).
        const bool busy = sameControl && std::any_of (bars.begin(), bars.end(), [] (auto& b) { return b->isMouseButtonDown(); });
        bool same = sameControl && bars.size() == sources.size();
        for (size_t i = 0; same && i < bars.size(); ++i)
            same = bars[i]->source == sources[i];
        if (! same && ! busy)
        {
            bars.clear();
            for (int s : sources)
            {
                auto b = std::make_unique<SourceBar>();
                b->source = s;
                b->setTooltip ("How far this source moves the control. Shift is finer, double-click removes it");
                b->text = [this, s, bar = b.get()]
                {
                    if (const auto* shownModule = ui.module (shown.module))
                        if (const auto& d = shownModule->def().params[(size_t) shown.param]; d.unit == Unit::semitones || d.unit == Unit::dB)
                        {
                            const float units = d.rangeToUnits (shownModule->params[(size_t) shown.param].mod[(size_t) s]);
                            const bool whole = std::abs (units - std::round (units)) < 0.005f;
                            return ui.nameOf (s) + (s >= sourceChaos1 && units >= 0.0f ? juce::String (juce::CharPointer_UTF8 (" \xc2\xb1")) : juce::String (units > 0.0f ? " +" : " "))
                                 + (whole ? juce::String (juce::roundToInt (units)) : juce::String (units, std::abs (units) < 10.0f ? 2 : 1)) + (d.unit == Unit::dB ? " dB" : " st");
                        }
                    const int percent = juce::roundToInt (bar->getAmount() * 100.0f);
                    return ui.nameOf (s) + (percent > 0 ? " +" : " ") + juce::String (percent) + " %";
                };
                b->onChange = [this, s] (float a)
                {
                    if (const auto* shownModule = ui.module (shown.module))
                        ui.change (shown, [s, amount = amountOf (shownModule->def().params[(size_t) shown.param], a)] (Param& p) { p.mod[(size_t) s] = amount; }, "mod" + juce::String (s));
                };
                b->onEnd = [this] { ui.processor.endGesture(); };
                b->onReset = [this, s] { ui.change (shown, [s] (Param& p) { p.mod[(size_t) s] = 0.0f; }); };
                addAndMakeVisible (*b);
                bars.push_back (std::move (b));
            }
        }
        if (m != nullptr && ! drawing)
            for (auto& b : bars)
            {
                b->setAmount (barOf (m->def().params[(size_t) shown.param], m->params[(size_t) shown.param].mod[(size_t) b->source]));
                b->repaint();
            }
        resized();
        repaint();
    }

    void EditBar::resized()
    {
        auto r = getLocalBounds();
        doneButton.setBounds (r.withLeft (r.getRight() - 64));
        resetButton.setBounds (r.withLeft (r.getRight() - 134).withWidth (64));
        fit.setBounds (r.removeFromRight (42));
        r.removeFromRight (6);
        view.setBounds (r.removeFromRight (190));
        r.removeFromRight (18);

        r.removeFromLeft (270);
        if (onButton.isVisible())
        {
            onButton.setBounds (r.removeFromLeft (78));
            r.removeFromLeft (5);
            range.setBounds (r.removeFromLeft (118));
            r.removeFromLeft (5);
            clearButton.setBounds (r.removeFromLeft (52));
            r.removeFromLeft (18);
        }
        const int plus = assignButton.isVisible() ? 104 : 0;
        const int width = bars.empty() ? 0 : std::min (132, (r.getWidth() - plus) / (int) bars.size() - 5);
        for (auto& b : bars)
        {
            b->setBounds (r.removeFromLeft (width));
            r.removeFromLeft (5);
        }
        assignButton.setBounds (r.removeFromLeft (plus));
    }

    void EditBar::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().withWidth (264);
        const auto bold = klaud::font (15.0f, true);
        g.setColour (ui.drawing != 0 ? colours::edit : palette().text);
        g.setFont (bold);
        g.drawText (title, r, juce::Justification::centredLeft, true);
        const int used = juce::roundToInt (juce::GlyphArrangement::getStringWidth (bold, title)) + 12;
        g.setColour (palette().textDim);
        g.setFont (klaud::font (13.5f));
        g.drawText (value, getLocalBounds().withTrimmedLeft (used).withWidth (ui.drawing != 0 ? 260 : std::max (0, 266 - used)), juce::Justification::centredLeft, false);
    }

    //==============================================================================
    LayerStrip::LayerStrip (UiState& s, int i) : ui (s), index (i)
    {
        level.colour = colours::wave;
        level.bipolar = false;
        for (auto* c : std::initializer_list<juce::Component*> { &mute, &solo, &remove, &level })
            addChildComponent (c);
        mute.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffe0705a));
        solo.setColour (juce::TextButton::buttonOnColourId, colours::mod);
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

        const auto toDb = [] (float a, float low, float high) { return std::round ((low + a * (high - low)) * 10.0f) / 10.0f; };
        const auto dbText = [] (float db) { return db <= -59.95f ? juce::String ("-inf") : (db > 0.0f ? "+" : "") + juce::String (db, 1) + " dB"; };
        if (index >= 0)
        {
            level.setTooltip ("Level of this layer. Double-click resets. For a level that moves, add a Control block");
            level.text = [this, dbText]
            {
                const auto patch = ui.processor.getPatch();
                return index < (int) patch->layers.size() ? dbText (patch->layers[(size_t) index].volume) : juce::String();
            };
            level.onChange = [this, toDb] (float a)
            { ui.processor.edit ([this, db = toDb (a, -60.0f, 12.0f)] (Patch& p) { p.layers[(size_t) index].volume = db; }, "level" + juce::String (index)); };
            level.onReset = [this] { ui.processor.edit ([this] (Patch& p) { p.layers[(size_t) index].volume = 0.0f; }); };
            level.onEnd = [this] { ui.processor.endGesture(); };
        }
        else
        {
            auto* out = ui.processor.apvts.getParameter ("out");
            level.setTooltip ("Output level, applied after the render. Double-click resets");
            level.text = [this, dbText] { return dbText (ui.processor.apvts.getRawParameterValue ("out")->load()); };
            level.onChange = [out] (float a) { out->setValueNotifyingHost (a); };
            level.onReset = [out] { out->setValueNotifyingHost (out->getDefaultValue()); };
        }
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
        level.setVisible (isLayer || kind == Kind::sum);
        setVisible (kind != Kind::empty);

        if (isLayer)
        {
            const auto& l = patch->layers[(size_t) index];
            level.setAmount ((l.volume + 60.0f) / 72.0f);
            mute.setToggleState (l.mute, juce::dontSendNotification);
            solo.setToggleState (l.solo, juce::dontSendNotification);
            name = l.sample != nullptr ? l.sample->name : "Missing: " + l.missingFile.fromLastOccurrenceOf ("/", false, false).fromLastOccurrenceOf ("\\", false, false);
            if (l.sample != sample)
            {
                sample = l.sample;
                peaks.clear();
                if (sample != nullptr && sample->wave == Wave::none)
                {
                    constexpr int columns = 120;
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
            if (kind == Kind::sum)
                level.setAmount (ui.processor.apvts.getParameter ("out")->getValue());
        }
        level.repaint();
        setTooltip (kind == Kind::next  ? "Drop WAV, FLAC, MP3, OGG or AIFF files here, or click to choose.\nRight-click: a sine, triangle, square, saw or noise, as long as the longest layer"
                  : kind == Kind::layer ? "Click to edit, drop a file to replace the sample, right-click to replace it with a wave"
                  : kind == Kind::sum   ? "Effects and level for all layers together" : "");
        repaint();
    }

    void LayerStrip::resized()
    {
        auto r = getLocalBounds().reduced (4, 4);
        remove.setBounds (r.removeFromRight (20));
        r.removeFromRight (3);
        solo.setBounds (r.removeFromRight (20));
        r.removeFromRight (3);
        mute.setBounds (r.removeFromRight (20));
        r.removeFromRight (6);
        level.setBounds (index < 0 ? getLocalBounds().reduced (4, 4).removeFromRight (100) : r.removeFromRight (74));
    }

    void LayerStrip::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        const bool current = ui.layer == index && kind != Kind::next;
        auto r = getLocalBounds().reduced (10, 0);

        if (kind == Kind::next)
        {
            juce::Path outline, dashed;
            outline.addRoundedRectangle (area, 5.0f);
            const float dashes[] { 4.0f, 4.0f };
            juce::PathStrokeType (1.0f).createDashedStroke (dashed, outline, dashes, 2);
            const bool lit = dropping || isMouseOver();
            g.setColour (lit ? colours::wave : pal.track);
            g.fillPath (dashed);
            g.setColour (lit ? pal.text : pal.textDim);
            g.setFont (klaud::font (13.0f));
            g.drawText ("+  Drop a sample, right-click for a wave", r, juce::Justification::centred, true);
            return;
        }

        g.setColour (current ? pal.panel.brighter (0.08f) : pal.panel);
        g.fillRoundedRectangle (area, 5.0f);
        g.setColour (dropping || current ? colours::wave : pal.panelOutline);
        g.drawRoundedRectangle (area, 5.0f, 1.0f);

        g.setFont (klaud::font (13.5f, current));
        g.setColour (current ? pal.text : pal.text.withAlpha (0.8f));
        if (kind == Kind::sum)
        {
            const auto count = ui.processor.getPatch()->sumEffects.size();
            g.drawText ("Sum", r.removeFromLeft (44), juce::Justification::centredLeft, false);
            g.setColour (pal.textDim);
            g.setFont (klaud::font (13.0f));
            g.drawText (count == 0 ? juce::String ("all layers together") : juce::String (count) + (count == 1 ? " effect" : " effects") + " on all layers",
                        r, juce::Justification::centredLeft, true);
            return;
        }

        r.removeFromRight (154);
        g.drawText (juce::String (index + 1), r.removeFromLeft (16), juce::Justification::centredLeft, false);
        g.drawText (name, r.removeFromLeft (116), juce::Justification::centredLeft, true);
        r.removeFromLeft (6);
        if (sample != nullptr && sample->wave != Wave::none)
        {
            drawWaveIcon (g, sample->wave, r.toFloat().withSizeKeepingCentre (std::min (150.0f, (float) r.getWidth()), (float) getHeight() - 12.0f),
                          waveColour (sample->wave).withAlpha (mute.getToggleState() ? 0.25f : current ? 0.95f : 0.6f), 4.0f);
            return;
        }
        if (peaks.empty() || r.getWidth() < 10)
            return;
        g.setColour (colours::wave.withAlpha (mute.getToggleState() ? 0.2f : current ? 0.85f : 0.5f));
        const float w = (float) r.getWidth() / (float) peaks.size(), half = (float) getHeight() * 0.5f - 5.0f;
        for (size_t i = 0; i < peaks.size(); ++i)
        {
            const float h = std::max (0.5f, std::min (1.0f, peaks[i]) * half);
            g.fillRect ((float) r.getX() + (float) i * w, (float) getHeight() * 0.5f - h, w, h * 2.0f);
        }
    }

    void LayerStrip::mouseDown (const juce::MouseEvent& e)
    {
        if (e.mods.isPopupMenu() && (kind == Kind::next || kind == Kind::layer))
            WaveMenu::show (*this, kind == Kind::next ? "New wave" : "Replace with a wave",
                            [&state = ui, target = kind == Kind::next ? -1 : index] (Wave w) { state.addWave (w, target); });
        else if (kind == Kind::next)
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
    void SourceTile::MacroKnob::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().toFloat();
        const float radius = std::min (r.getWidth() * 0.5f - 6.0f, (r.getHeight() - 18.0f) * 0.5f);
        drawKnob (g, { r.getCentreX(), radius + 2.0f }, radius, (float) valueToProportionOfLength (getValue()), 0.0f, 0.0f, isMouseOverOrDragging());
        g.setColour (palette().textDim);
        g.setFont (klaud::font (13.0f));
        g.drawText (juce::String (juce::roundToInt (getValue())) + " %", r.withTop (r.getBottom() - 16.0f), juce::Justification::centred, false);
    }

    SourceTile::SourceTile (UiState& s, int src) : ui (s), source (src)
    {
        setTooltip (juce::String (source < numMacros ? "Automate the knob from the DAW; hits follow it while they sound. "
                                 : source == sourceVelocity ? "How hard the note is played. "
                                 : source >= sourceChaos1 ? "Eight fixed values that take turns, so the sound never comes twice in a row. Click to open them and their sequence. " : "The played note, up to two octaves either side of the root. ")
                    + "Drag the title onto a control to assign it" + (source < numMacros ? ", double-click it to rename" : ""));
        setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        if (source < numMacros)
        {
            knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            knob.setTooltip (getTooltip());
            addAndMakeVisible (knob);
            attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (ui.processor.apvts, "macro" + juce::String (source + 1), knob);
            nameEditor.setFont (klaud::font (13.5f, true));
            nameEditor.setJustificationType (juce::Justification::centred);
            nameEditor.setBorderSize ({});
            nameEditor.setEditable (false, false);
            nameEditor.onEditorHide = [this] { nameEditor.setVisible (false); };
            nameEditor.onTextChange = [this]
            {
                auto text = nameEditor.getText().trim();
                if (text.isEmpty())
                    text = sourceName (source);
                ui.processor.edit ([this, text] (Patch& p) { p.macroNames[(size_t) source] = text; });
            };
            addChildComponent (nameEditor);
        }
        refresh();
    }

    void SourceTile::refresh()
    {
        targets = 0;
        const auto patch = ui.processor.getPatch();
        const auto count = [this] (const Module& m)
        {
            for (auto& p : m.params)
                targets += p.mod[(size_t) source] != 0.0f ? 1 : 0;
        };
        for (auto& l : patch->layers)
        {
            count (l.source);
            for (auto& m : l.effects)
                count (m);
        }
        for (auto& m : patch->sumEffects)
            count (m);
        repaint();
    }

    void SourceTile::resized()
    {
        auto r = getLocalBounds().reduced (4);
        nameEditor.setBounds (r.removeFromTop (22));
        r.removeFromBottom (20);
        knob.setBounds (r);
    }

    void SourceTile::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (pal.panel);
        g.fillRoundedRectangle (r, 6.0f);
        g.setColour (isMouseOver() || (source >= sourceChaos1 && ui.chaosOpen) ? colours::mod : pal.panelOutline);
        g.drawRoundedRectangle (r, 6.0f, 1.0f);
        g.setColour (targets > 0 ? colours::mod : pal.text);
        g.setFont (klaud::font (13.5f, true));
        if (! nameEditor.isVisible())
            g.drawFittedText (ui.nameOf (source), getLocalBounds().reduced (5, 0).withTrimmedTop (4).withHeight (22), juce::Justification::centred, 1, 0.75f);
        g.setColour (pal.textDim);
        g.setFont (klaud::font (12.0f));
        g.drawText (targets == 0 ? juce::String ("drag me") : juce::String (targets) + (targets == 1 ? " target" : " targets"),
                    getLocalBounds().removeFromBottom (24), juce::Justification::centred, false);

        if (source < numMacros)
            return;
        const auto box = r.withTrimmedTop (32.0f).withTrimmedBottom (32.0f).reduced (12.0f, 0.0f);
        g.setColour (colours::mod.withAlpha (0.8f));
        if (source >= sourceChaos1)
        {
            const auto patch = ui.processor.getPatch();
            const float w = box.getWidth() / (float) Chaos::variants, middle = box.getCentreY();
            for (int v = 0; v < Chaos::variants; ++v)
            {
                const float h = patch->chaos.values[(size_t) v][(size_t) (source - sourceChaos1)] * box.getHeight() * 0.5f;
                g.setColour (v == ui.processor.viewVariant.load() ? colours::wave : colours::mod.withAlpha (0.8f));
                g.fillRoundedRectangle (juce::Rectangle<float>::leftTopRightBottom (box.getX() + (float) v * w + 1.5f, std::min (middle, middle - h) - 1.0f,
                                                                                    box.getX() + (float) (v + 1) * w - 1.5f, std::max (middle, middle - h) + 1.0f), 1.5f);
            }
            return;
        }
        if (source == sourceVelocity)
            for (int i = 0; i < 6; ++i)
            {
                const float h = box.getHeight() * (0.2f + 0.16f * (float) i), w = box.getWidth() / 6.0f;
                g.fillRoundedRectangle (box.getX() + (float) i * w + 1.5f, box.getBottom() - h, w - 3.0f, h, 1.5f);
            }
        else
            for (int i = 0; i < 5; ++i)
            {
                const float w = box.getWidth() / 5.0f;
                g.drawRoundedRectangle (box.getX() + (float) i * w + 1.0f, box.getY() + 6.0f, w - 2.0f, box.getHeight() - 10.0f, 2.0f, 1.2f);
                if (i == 0 || i == 1 || i == 3)
                    g.fillRect (box.getX() + (float) (i + 1) * w - w * 0.28f, box.getY() + 6.0f, w * 0.56f, box.getHeight() * 0.45f);
            }
    }

    void SourceTile::mouseDrag (const juce::MouseEvent& e)
    {
        auto* container = juce::DragAndDropContainer::findParentDragContainerFor (this);
        if (container == nullptr || container->isDragAndDropActive() || e.getDistanceFromDragStart() < 5)
            return;
        juce::Image image (juce::Image::ARGB, 180, 48, true);
        {
            juce::Graphics g (image);
            g.addTransform (juce::AffineTransform::scale (2.0f));
            g.setColour (colours::mod);
            g.fillRoundedRectangle (0.0f, 0.0f, 90.0f, 24.0f, 5.0f);
            g.setColour (juce::Colour (0xff2a1c05));
            g.setFont (klaud::font (13.0f, true));
            g.drawFittedText (ui.nameOf (source), 4, 0, 82, 24, juce::Justification::centred, 1, 0.75f);
        }
        container->startDragging (dragOf (source), this, juce::ScaledImage (image, 2.0), false);   // inside the editor, whatever the host does with windows
    }

    void SourceTile::mouseUp (const juce::MouseEvent& e)
    {
        if (source >= sourceChaos1 && e.getDistanceFromDragStart() < 5 && e.getNumberOfClicks() < 2)
            ui.openChaos (! ui.chaosOpen);
    }

    void SourceTile::mouseDoubleClick (const juce::MouseEvent& e)
    {
        if (source >= numMacros || e.y > 28)
            return;
        nameEditor.setText (ui.nameOf (source), juce::dontSendNotification);
        nameEditor.setVisible (true);
        nameEditor.showEditor();
    }

    //==============================================================================
    PlaybackPanel::PlaybackPanel (HitStackProcessor& p)
    {
        voices.attach (*p.apvts.getParameter ("voices"));
        trigger.attach (*p.apvts.getParameter ("trigger"));
        for (auto* c : { &voices, &trigger })
        {
            c->setColour (juce::TextButton::buttonOnColourId, colours::wave);
            addAndMakeVisible (c);
        }
        const std::pair<juce::Slider*, const char*> sliders[] { { &velocity, "vel_level" }, { &release, "release" } };
        for (auto& [slider, id] : sliders)
        {
            slider->setSliderStyle (juce::Slider::LinearHorizontal);
            slider->setTextBoxStyle (juce::Slider::TextBoxRight, false, 62, 22);
            slider->setColour (juce::Slider::trackColourId, colours::wave);
            addAndMakeVisible (slider);
            attachments.push_back (std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (p.apvts, id, *slider));
        }
        setSize (330, 164);
    }

    void PlaybackPanel::paint (juce::Graphics& g)
    {
        g.setColour (palette().text);
        g.setFont (klaud::font (13.0f));
        const char* names[] { "Voices", "Notes", "Gate release", "Velocity > level" };
        for (int i = 0; i < 4; ++i)
            g.drawText (names[i], 8, 8 + i * 38, 110, 28, juce::Justification::centredLeft, false);
    }

    void PlaybackPanel::resized()
    {
        juce::Component* rows[] { &voices, &trigger, &release, &velocity };
        for (int i = 0; i < 4; ++i)
            rows[i]->setBounds (120, 8 + i * 38, getWidth() - 128, 28);
    }
}
