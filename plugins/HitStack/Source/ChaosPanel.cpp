#include "ChaosPanel.h"

namespace hs::ui
{
    namespace
    {
        constexpr int leftWidth = 420, topHeight = 30;
        juce::Random& chance() { return juce::Random::getSystemRandom(); }
    }

    ChaosPanel::ChaosPanel (UiState& s) : ui (s)
    {
        for (int i = 0; i < Chaos::maxPages; ++i)
        {
            auto* b = pageButtons.add (new juce::TextButton (juce::String (i + 1)));
            b->setColour (juce::TextButton::buttonOnColourId, colours::mod);
            b->setTooltip ("Page " + juce::String (i + 1));
            b->onClick = [this, i] { followSong.setToggleState (false, juce::dontSendNotification); showPage (i); };
            addChildComponent (b);
        }
        for (int n = 1; n <= Chaos::maxPages; n *= 2)
            pages.addItem (juce::String (n) + (n == 1 ? " page" : " pages"), n);
        pages.setTooltip ("How long the sequence is before it starts again. Pages that are left out keep their bars");
        pages.onChange = [this] { if (const int n = pages.getSelectedId(); n > 0) ui.processor.editSequence ([n] (Chaos& c) { c.pages = n; }); };
        for (int i = 0; i < (int) Chaos::rates().size(); ++i)
            rate.addItem (Chaos::rates()[(size_t) i].name, i + 1);
        rate.setTooltip ("How long one bar of the sequence lasts in the song");
        rate.onChange = [this] { if (const int i = rate.getSelectedId() - 1; i >= 0) ui.processor.editSequence ([i] (Chaos& c) { c.rate = i; }); };

        followSong.setClickingTogglesState (true);
        followSong.setToggleState (true, juce::dontSendNotification);
        followSong.setColour (juce::TextButton::buttonOnColourId, colours::mod);
        followSong.setTooltip ("Turns the page while the song plays");
        newSteps.setTooltip ("A new sequence, on all pages");
        newSteps.onClick = [this] { ui.processor.editSequence ([] (Chaos& c) { c.newSteps (chance()); }); };
        newValues.setTooltip ("New values for all eight variants, spread evenly");
        newValues.onClick = [this] { ui.processor.edit ([] (Patch& p) { p.chaos.newValues (chance()); }); };
        close.setTooltip ("Close (Esc)");
        close.onClick = [this] { ui.openChaos (false); };
        for (auto* c : std::initializer_list<juce::Component*> { &pages, &rate, &followSong, &newSteps, &newValues, &close })
            addAndMakeVisible (c);
        refresh();
    }

    void ChaosPanel::refresh()
    {
        patch = ui.processor.getPatch();
        const auto& c = patch->chaos;
        page = std::min (page, c.pages - 1);
        for (int i = 0; i < pageButtons.size(); ++i)
        {
            pageButtons[i]->setVisible (i < c.pages);
            pageButtons[i]->setToggleState (i == page, juce::dontSendNotification);
        }
        pages.setSelectedId (c.pages, juce::dontSendNotification);
        rate.setSelectedId (c.rate + 1, juce::dontSendNotification);
        used = PatchUsage::of (*patch).chaos;
        repaint();
    }

    void ChaosPanel::showPage (int p)
    {
        page = juce::jlimit (0, patch->chaos.pages - 1, p);
        for (int i = 0; i < pageButtons.size(); ++i)
            pageButtons[i]->setToggleState (i == page, juce::dontSendNotification);
        repaint();
    }

    void ChaosPanel::follow()
    {
        const auto& c = ui.processor.engine.chaos;
        const int step = c.step.load(), hits = c.hits.load();
        const auto now = juce::Time::getMillisecondCounter();
        if (hits != std::exchange (seenHits, hits))
            lit = now;
        else if (step == seenStep && (lit == 0 || now - lit < 400))
            return;
        if (lit != 0 && now - lit >= 400)
            lit = 0;
        seenStep = step;
        if (step >= 0 && followSong.getToggleState() && dragged.part == Part::none && step / Chaos::pageSteps != page)
            showPage (step / Chaos::pageSteps);
        repaint();
    }

    //==============================================================================
    void ChaosPanel::resized()
    {
        newValues.setBounds (leftWidth - 62, 5, 50, 22);
        auto r = getLocalBounds().withTrimmedLeft (leftWidth).reduced (10, 5).withHeight (22);
        close.setBounds (r.removeFromRight (22));
        r.removeFromRight (8);
        newSteps.setBounds (r.removeFromRight (50));
        r.removeFromRight (6);
        followSong.setBounds (r.removeFromRight (62));
        r.removeFromLeft (84);
        rate.setBounds (r.removeFromLeft (72));
        r.removeFromLeft (6);
        pages.setBounds (r.removeFromLeft (92));
        r.removeFromLeft (92);
        for (auto* b : pageButtons)
        {
            b->setBounds (r.removeFromLeft (23));
            r.removeFromLeft (3);
        }
    }

    juce::Rectangle<float> ChaosPanel::cell (int v) const
    {
        const float width = (float) (leftWidth - 24) / (float) Chaos::variants;
        return { 12.0f + (float) v * width, (float) topHeight + 2.0f, width - 6.0f, (float) (height - topHeight) - 10.0f };
    }

    juce::Rectangle<float> ChaosPanel::valueBar (int v, int source) const
    {
        const auto r = cell (v).withTrimmedTop (numberHeight + 5.0f);
        const float half = (r.getWidth() - 3.0f) * 0.5f;
        return r.withX (r.getX() + (float) source * (half + 3.0f)).withWidth (half);
    }

    juce::Rectangle<float> ChaosPanel::stepsArea() const
    {
        return getLocalBounds().toFloat().withTrimmedLeft ((float) leftWidth + 10.0f).withTrimmedRight (10.0f).withTrimmedTop ((float) topHeight + 2.0f).withTrimmedBottom (20.0f);
    }

    juce::Rectangle<float> ChaosPanel::column (int i) const
    {
        const auto r = stepsArea();
        const float width = r.getWidth() / (float) Chaos::pageSteps;
        return r.withX (r.getX() + (float) i * width).withWidth (width);
    }

    int ChaosPanel::variantAt (float y) const
    {
        const auto r = stepsArea();
        return juce::jlimit (0, Chaos::variants - 1, (int) ((r.getBottom() - y) / r.getHeight() * (float) Chaos::variants));
    }

    juce::Point<float> ChaosPanel::stepPosition (int c, int variant) const
    {
        const auto r = column (c);
        return { r.getCentreX(), r.getBottom() - ((float) variant + 0.5f) / (float) Chaos::variants * r.getHeight() };
    }

    juce::Point<float> ChaosPanel::valuePosition (int v, int source, float value) const
    {
        const auto r = valueBar (v, source);
        return { r.getCentreX(), r.getCentreY() - value * r.getHeight() * 0.5f };
    }

    ChaosPanel::Place ChaosPanel::placeAt (juce::Point<float> p) const
    {
        for (int v = 0; v < Chaos::variants; ++v)
        {
            if (cell (v).withHeight (numberHeight).contains (p))
                return { Part::number, v, 0 };
            for (int s = 0; s < Chaos::sources; ++s)
                if (valueBar (v, s).expanded (1.5f, 2.0f).contains (p))
                    return { Part::value, v, s };
        }
        const auto r = stepsArea();
        if (r.contains (p))
            return { Part::step, juce::jlimit (0, Chaos::pageSteps - 1, (int) ((p.x - r.getX()) / r.getWidth() * (float) Chaos::pageSteps)), 0 };
        return {};
    }

    //==============================================================================
    void ChaosPanel::paint (juce::Graphics& g)
    {
        g.setColour (palette().panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        g.setColour (palette().panelOutline);
        g.fillRect ((float) leftWidth - 1.0f, 8.0f, 1.0f, (float) height - 16.0f);
        g.setFont (klaud::font (14.5f, true));
        g.setColour (colours::mod);
        g.drawText ("Eight variants", 12, 5, 150, 22, juce::Justification::centredLeft, false);
        g.drawText ("Sequence", leftWidth + 10, 5, 90, 22, juce::Justification::centredLeft, false);

        const auto& c = patch->chaos;
        const double bars = c.length() * c.stepBeats() / 4.0;
        g.setColour (palette().textDim);
        g.setFont (klaud::font (13.0f));
        g.drawText ("= " + juce::String (juce::roundToInt (bars)) + " bars", rate.getRight() + 6 + 92 + 10, 5, 84, 22, juce::Justification::centredLeft, false);
        if (! used)
            g.drawText ("drag Chaos 1 or 2 onto a control", 96, 5, leftWidth - 96 - 66, 22, juce::Justification::centred, true);
        paintVariants (g);
        paintSteps (g);
    }

    void ChaosPanel::paintVariants (juce::Graphics& g)
    {
        const auto& pal = palette();
        const int shown = ui.processor.viewVariant.load(), playing = lit != 0 ? ui.processor.engine.chaos.usedVariant.load() : -1;
        for (int v = 0; v < Chaos::variants; ++v)
        {
            const auto number = cell (v).withHeight (numberHeight);
            const bool over = hover == Place { Part::number, v, 0 };
            g.setColour (v == shown ? colours::wave : over ? pal.track : colours::field);
            g.fillRoundedRectangle (number, 4.0f);
            if (v == playing)
            {
                g.setColour (colours::mod);
                g.drawRoundedRectangle (number.reduced (0.75f), 4.0f, 1.5f);
            }
            g.setColour (v == shown ? pal.background : pal.text);
            g.setFont (klaud::font (13.5f, true));
            g.drawText (juce::String (v + 1), number, juce::Justification::centred, false);

            for (int s = 0; s < Chaos::sources; ++s)
            {
                const auto r = valueBar (v, s);
                const Place here { Part::value, v, s };
                const bool busy = hover == here || dragged == here;
                const float value = patch->chaos.values[(size_t) v][(size_t) s], y = valuePosition (v, s, value).y;
                g.setColour (colours::field);
                g.fillRoundedRectangle (r, 2.0f);
                g.setColour (colours::mod.withAlpha (busy ? 1.0f : v == shown ? 0.85f : 0.45f));
                g.fillRect (juce::Rectangle<float>::leftTopRightBottom (r.getX(), std::min (y, r.getCentreY()) - 0.5f, r.getRight(), std::max (y, r.getCentreY()) + 0.5f));
                g.setColour (pal.text.withAlpha (0.35f));
                g.fillRect (r.getX(), r.getCentreY() - 0.5f, r.getWidth(), 1.0f);
            }
        }
        const auto over = dragged.part == Part::value ? dragged : hover;
        if (over.part == Part::value)
        {
            const float value = patch->chaos.values[(size_t) over.index][(size_t) over.source];
            const auto text = "Chaos " + juce::String (over.source + 1) + (value > 0.0f ? " +" : " ") + juce::String (juce::roundToInt (value * 100.0f)) + " %";
            const auto bar = valueBar (over.index, over.source);
            const auto box = juce::Rectangle<float> (104.0f, 20.0f).withCentre ({ bar.getCentreX(), value > 0.0f ? bar.getBottom() - 14.0f : bar.getY() + 14.0f })
                                 .constrainedWithin (getLocalBounds().toFloat().withWidth ((float) leftWidth).reduced (6.0f));
            g.setColour (pal.background.withAlpha (0.92f));
            g.fillRoundedRectangle (box, 4.0f);
            g.setColour (pal.text);
            g.setFont (klaud::font (12.5f));
            g.drawText (text, box, juce::Justification::centred, false);
        }
    }

    void ChaosPanel::paintSteps (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto& c = patch->chaos;
        const int shown = ui.processor.viewVariant.load(), first = page * Chaos::pageSteps;
        const int now = ui.processor.engine.chaos.step.load(), last = lit != 0 ? ui.processor.engine.chaos.usedStep.load() : -1;
        const double perBar = 4.0 / c.stepBeats();
        g.setFont (klaud::font (12.0f));
        for (int i = 0; i < Chaos::pageSteps; ++i)
        {
            const auto r = column (i);
            const auto inner = r.reduced (1.0f, 0.0f);
            g.setColour (first + i == now ? pal.track : (i / 4) % 2 == 0 ? colours::field : colours::field.brighter (0.05f));
            g.fillRect (inner);

            const int v = c.steps[(size_t) (first + i)];
            const auto bar = inner.withTop (r.getBottom() - (float) (v + 1) / (float) Chaos::variants * r.getHeight());
            const bool over = (hover.part == Part::step && hover.index == i) || (dragged.part == Part::step && lastColumn == i);
            g.setColour (first + i == last ? pal.text : v == shown ? colours::wave.withAlpha (over ? 1.0f : 0.85f) : colours::mod.withAlpha (over ? 0.8f : 0.5f));
            g.fillRoundedRectangle (bar, 2.0f);
            g.setColour (first + i == last || v == shown ? pal.background : pal.text);
            g.drawText (juce::String (v + 1), bar.withHeight (std::min (15.0f, bar.getHeight())), juce::Justification::centred, false);

            if (const double at = (double) (first + i) / perBar; at == std::floor (at))
            {
                g.setColour (pal.textDim);
                g.drawText (juce::String ((int) at + 1), juce::Rectangle<float> (r.getX(), r.getBottom() + 3.0f, r.getWidth(), 14.0f), juce::Justification::centred, false);
            }
        }
    }

    //==============================================================================
    void ChaosPanel::setStep (int c, int variant)
    {
        const auto at = (size_t) (page * Chaos::pageSteps + c);
        if (ui.processor.getPatch()->chaos.steps[at] == variant)
            return;
        ui.processor.editSequence ([=] (Chaos& q) { q.steps[at] = (juce::uint8) variant; }, "sequence");
        refresh();
    }

    void ChaosPanel::mouseDown (const juce::MouseEvent& e)
    {
        ui.processor.endGesture();
        dragged = placeAt (e.position);
        lastColumn = -1;
        if (dragged.part == Part::number)
        {
            ui.showVariant (dragged.index);
            if (! ui.processor.isPlaying())
                ui.processor.audition();
        }
        else if (dragged.part == Part::step && e.mods.isPopupMenu())
        {
            // Another one, that isn't next door either.
            const auto& steps = patch->chaos.steps;
            const int at = page * Chaos::pageSteps + dragged.index, n = patch->chaos.length();
            const int now = steps[(size_t) at], before = steps[(size_t) ((at + n - 1) % n)], after = steps[(size_t) ((at + 1) % n)];
            int v = now;
            while (v == now || v == before || v == after)
                v = chance().nextInt (Chaos::variants);
            setStep (dragged.index, v);
            ui.processor.endGesture();
            dragged = {};
        }
        else if (dragged.part == Part::value && e.mods.isPopupMenu())
            dragged = {};
        else
            mouseDrag (e);
        repaint();
    }

    void ChaosPanel::mouseDrag (const juce::MouseEvent& e)
    {
        if (dragged.part == Part::value)
        {
            const auto r = valueBar (dragged.index, dragged.source);
            float value = juce::jlimit (-1.0f, 1.0f, (r.getCentreY() - e.position.y) / (r.getHeight() * 0.5f));
            if (std::abs (value) < 0.05f && ! e.mods.isAltDown())
                value = 0.0f;
            ui.processor.edit ([=, v = (size_t) dragged.index, s = (size_t) dragged.source] (Patch& p) { p.chaos.values[v][s] = value; }, "chaos value");
            refresh();
        }
        else if (dragged.part == Part::step)
        {
            const auto r = stepsArea();
            const int to = juce::jlimit (0, Chaos::pageSteps - 1, (int) ((e.position.x - r.getX()) / r.getWidth() * (float) Chaos::pageSteps));
            const int from = lastColumn < 0 ? to : lastColumn, variant = variantAt (e.position.y);
            for (int i = std::min (from, to); i <= std::max (from, to); ++i)   // a fast mouse skips columns
                if (i != from || from == to)
                    setStep (i, variant);
            lastColumn = to;
            repaint();
        }
    }

    void ChaosPanel::mouseUp (const juce::MouseEvent&)
    {
        ui.processor.endGesture();
        dragged = {};
        repaint();
    }

    void ChaosPanel::mouseMove (const juce::MouseEvent& e)
    {
        const auto now = placeAt (e.position);
        if (now == hover)
            return;
        hover = now;
        setTooltip (hover.part == Part::number ? "Shows and plays this variant. The waveform, Play and Drag WAV use the blue one"
                  : hover.part == Part::value  ? "What Chaos " + juce::String (hover.source + 1) + " is in this variant: up or down from the knob. Changes it everywhere it plays"
                  : hover.part == Part::step   ? juce::String ("Drag up or down: which variant plays here. Right-click: another one. More hits within one bar take the bars after it")
                                               : juce::String());
        repaint();
    }

    void ChaosPanel::mouseExit (const juce::MouseEvent&)
    {
        hover = {};
        repaint();
    }
}
