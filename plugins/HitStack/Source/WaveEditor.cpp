#include "WaveEditor.h"

namespace hs::ui
{
    WaveEditor::WaveEditor (UiState& s) : ui (s)
    {
        viewChoice.setOptions ({ "Both", "Original", "Wet" }, 0);
        viewChoice.setColour (juce::TextButton::buttonOnColourId, colours::wave);
        viewChoice.setTooltip ("Original: the file as it is. Wet: what you hear from this layer");
        viewChoice.onChange = [this] (int) { repaint(); };
        fitButton.setTooltip ("Show the whole sound. Mouse wheel zooms, Shift + wheel scrolls");
        fitButton.onClick = [this] { fit(); };
        addAndMakeVisible (viewChoice);
        addAndMakeVisible (fitButton);
        setTooltip ("Click: add a point. Drag: move it (Shift snaps). Right-click: remove. Alt-drag: bend the line. Ctrl-drag: start delay");
        refresh();
    }

    const Param* WaveEditor::param() const
    {
        const auto* m = patch != nullptr ? patch->find (ref.module) : nullptr;
        return m != nullptr ? &m->params[(size_t) ref.param] : nullptr;
    }

    const ParamDef* WaveEditor::def() const
    {
        const auto* m = patch != nullptr ? patch->find (ref.module) : nullptr;
        return m != nullptr ? &m->def().params[(size_t) ref.param] : nullptr;
    }

    float WaveEditor::baseNorm() const
    {
        return modulatedNorm (*def(), *param(), ui.processor.viewHit().input (patch->rootNote).sources);
    }

    // The points are edited through the depth, so they follow the mouse; near zero that would explode.
    float WaveEditor::usableDepth() const
    {
        const float d = param()->env.depth;
        return std::abs (d) < 0.05f ? 1.0f : d;
    }

    void WaveEditor::refresh()
    {
        patch = ui.processor.getPatch();
        ref = ui.selected;
        delayMs = ui.layerDelayMs();
        if (preview != nullptr && preview->layer != ui.layer)
            preview = nullptr;
        repaint();
    }

    void WaveEditor::setPreview (PreviewPtr p)
    {
        if (p == nullptr || p->layer != ui.layer)
            return;
        preview = std::move (p);
        if (fitPending)
            fit();
        repaint();
    }

    double WaveEditor::contentMs() const
    {
        double ms = 50.0;
        if (ui.layer >= 0 && ui.layer < (int) patch->layers.size())
            if (const auto& s = patch->layers[(size_t) ui.layer].sample)
                ms = std::max (ms, delayMs + s->length() * 1000.0 / s->sampleRate);
        if (preview != nullptr)
        {
            // Up to where it stays below -60 dB.
            size_t end = preview->left.size();
            while (end > 0 && std::abs (preview->left[end - 1]) < 0.001f && std::abs (preview->right[end - 1]) < 0.001f)
                --end;
            ms = std::max (ms, delayMs + (double) end * 1000.0 / preview->sampleRate);
        }
        if (const auto* p = param(); p != nullptr && ! p->env.points.empty())
            ms = std::max (ms, delayMs + p->env.points.back().ms);
        return ms;
    }

    void WaveEditor::fit()
    {
        fitPending = false;
        viewStart = 0.0;
        viewEnd = contentMs() * 1.03;
        repaint();
    }

    void WaveEditor::limitView()
    {
        const double longest = std::max (contentMs() * 1.5, 100.0);
        const double span = juce::jlimit (0.5, longest, viewEnd - viewStart);
        viewStart = juce::jlimit (0.0, longest - span, viewStart);
        viewEnd = viewStart + span;
    }

    float WaveEditor::xOf (double ms) const
    {
        const auto r = plot().reduced (inset, 0.0f);
        return r.getX() + (float) ((ms - viewStart) / (viewEnd - viewStart)) * r.getWidth();
    }

    double WaveEditor::msAt (float x) const
    {
        const auto r = plot().reduced (inset, 0.0f);
        return viewStart + (double) (x - r.getX()) / r.getWidth() * (viewEnd - viewStart);
    }

    float WaveEditor::yOf (float norm) const
    {
        const auto r = plot().reduced (0.0f, 8.0f);
        return r.getBottom() - norm * r.getHeight();
    }

    float WaveEditor::normAt (float y) const
    {
        const auto r = plot().reduced (0.0f, 8.0f);
        return juce::jlimit (0.0f, 1.0f, (r.getBottom() - y) / r.getHeight());
    }

    float WaveEditor::snap (float norm, bool on) const
    {
        if (! on)
            return norm;
        const auto& d = *def();
        if (d.unit == Unit::semitones || d.unit == Unit::dB)
            return d.toNorm (std::round (d.fromNorm (norm)));
        return std::round (norm * 20.0f) / 20.0f;
    }

    void WaveEditor::resized()
    {
        auto top = getLocalBounds().removeFromTop (26).withTrimmedBottom (2);
        fitButton.setBounds (top.removeFromRight (44));
        top.removeFromRight (6);
        viewChoice.setBounds (top.removeFromRight (190));
    }

    //==============================================================================
    void WaveEditor::drawWave (juce::Graphics& g, const float* left, const float* right, int length, double samplesPerMs,
                               double startMs, juce::Colour colour)
    {
        const auto r = plot().reduced (inset, 0.0f);
        const float mid = r.getCentreY(), half = r.getHeight() * 0.5f - 8.0f;
        const double perPixel = (viewEnd - viewStart) * samplesPerMs / r.getWidth();
        const double first = (viewStart - startMs) * samplesPerMs;
        g.setColour (colour);

        if (perPixel < 1.0)
        {
            // Zoomed in to single samples: a line with dots.
            juce::Path line;
            const int from = std::max (0, (int) std::floor (first)), to = std::min (length - 1, (int) std::ceil (first + perPixel * r.getWidth()));
            for (int i = from; i <= to; ++i)
            {
                const auto p = juce::Point<float> (r.getX() + (float) ((i - first) / perPixel),
                                                   mid - juce::jlimit (-1.0f, 1.0f, 0.5f * (left[i] + right[i])) * half);
                i == from ? line.startNewSubPath (p) : line.lineTo (p);
                if (perPixel < 0.15)
                    g.fillEllipse (juce::Rectangle<float> (4.0f, 4.0f).withCentre (p));
            }
            g.strokePath (line, juce::PathStrokeType (1.5f));
            return;
        }

        juce::RectangleList<float> columns;
        const float step = 0.5f;
        for (float x = 0.0f; x < r.getWidth(); x += step)
        {
            const auto from = (juce::int64) std::floor (first + x * perPixel);
            const auto to = std::max (from + 1, (juce::int64) std::floor (first + (x + step) * perPixel));
            if (to <= 0 || from >= length)
                continue;
            float low = 1.0f, high = -1.0f;
            for (auto i = std::max ((juce::int64) 0, from); i < std::min ((juce::int64) length, to); ++i)
            {
                low = std::min (low, std::min (left[i], right[i]));
                high = std::max (high, std::max (left[i], right[i]));
            }
            low = juce::jlimit (-1.0f, 0.0f, low);     // filled from the centre line, so slow waves read as well
            high = juce::jlimit (0.0f, 1.0f, high);
            columns.addWithoutMerging ({ r.getX() + x, mid - high * half, step, std::max (1.0f, (high - low) * half) });
        }
        g.fillRectList (columns);
    }

    double WaveEditor::gridStep() const
    {
        for (double candidate : { 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0 })
            if (candidate / (viewEnd - viewStart) * plot().getWidth() > 70.0)
                return candidate;
        return 5000.0;
    }

    void WaveEditor::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto r = plot();

        const bool isSum = ui.layer < 0;
        const Layer* layer = isSum || ui.layer >= (int) patch->layers.size() ? nullptr : &patch->layers[(size_t) ui.layer];
        g.setColour (pal.text);
        g.setFont (klaud::font (14.0f, true));
        g.drawText (isSum ? juce::String ("Sum of all layers")
                          : "Layer " + juce::String (ui.layer + 1) + (layer != nullptr && layer->sample != nullptr ? "   " + layer->sample->name : juce::String()),
                    getLocalBounds().removeFromTop (26).withTrimmedRight (260), juce::Justification::centredLeft, true);

        g.setColour (juce::Colour (0xff0d0e13));
        g.fillRoundedRectangle (r, 5.0f);

        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (r.toNearestInt());

            // Time grid.
            const double stepMs = gridStep();
            for (double t = std::ceil (viewStart / stepMs) * stepMs; t < viewEnd; t += stepMs)
            {
                g.setColour (juce::Colours::white.withAlpha (0.045f));
                g.fillRect (xOf (t), r.getY(), 1.0f, r.getHeight());
            }
            g.fillRect (r.getX(), r.getCentreY(), r.getWidth(), 1.0f);

            const int view = viewChoice.getSelected();
            if (layer != nullptr && layer->sample != nullptr && view != 2)
            {
                const auto& s = *layer->sample;
                const auto& start = layer->source.params[sampleP::start];
                const int skip = juce::jlimit (0, s.length() - 1, juce::roundToInt (start.value * 0.01 * s.length()));
                drawWave (g, s.audio.getReadPointer (0) + skip, s.audio.getReadPointer (1) + skip, s.length() - skip, s.sampleRate * 0.001, delayMs,
                          view == 1 ? colours::wave.withAlpha (0.8f) : pal.textDim.withAlpha (0.38f));
            }
            if (preview != nullptr && view != 1 && ! preview->left.empty())
                drawWave (g, preview->left.data(), preview->right.data(), (int) preview->left.size(), preview->sampleRate * 0.001, delayMs,
                          colours::wave.withAlpha (view == 0 ? 0.62f : 0.8f));

            if (delayMs > 0.0)
            {
                g.setColour (juce::Colours::black.withAlpha (0.35f));
                g.fillRect (r.withRight (xOf (delayMs)));
                g.setColour (colours::wave.withAlpha (0.7f));
                g.fillRect (xOf (delayMs), r.getY(), 1.0f, r.getHeight());
            }

            if (patch->layers.empty())
            {
                g.setColour (dropping ? pal.text : pal.textDim);
                g.setFont (klaud::font (18.0f));
                g.drawText ("Drop a sample to start", r, juce::Justification::centred, false);
            }
            else
                drawEnvelope (g);

            g.setColour (pal.textDim);
            g.setFont (klaud::font (11.0f));
            if (const auto* d = def(); d != nullptr && d->envelope && ! patch->layers.empty())
                for (float n : { 1.0f, 0.5f, 0.0f })
                {
                    const auto text = d->text (d->fromNorm (n));
                    const float w = juce::GlyphArrangement::getStringWidth (klaud::font (11.0f), text) + 8.0f;
                    const auto box = juce::Rectangle<float> (r.getRight() - w - 4.0f, yOf (n) - 7.0f, w, 14.0f);
                    g.setColour (juce::Colour (0xff0d0e13).withAlpha (0.75f));
                    g.fillRoundedRectangle (box, 3.0f);
                    g.setColour (pal.textDim);
                    g.drawText (text, box, juce::Justification::centred, false);
                }
        }

        // Time labels.
        {
            g.setColour (pal.textDim);
            g.setFont (klaud::font (11.0f));
            const double stepMs = gridStep();
            for (double t = std::ceil (viewStart / stepMs) * stepMs; t < viewEnd; t += stepMs)
            {
                const float x = xOf (t);
                if (x < r.getRight() - 30.0f)
                    g.drawText (t >= 1000.0 && stepMs >= 100.0 ? juce::String (t / 1000.0, 1) + " s" : juce::String (t, stepMs < 1.0 ? 1 : 0) + " ms",
                                juce::Rectangle<float> (x + (x < r.getX() + 20.0f ? 0.0f : -30.0f), r.getBottom() + 2.0f, 60.0f, 14.0f),
                                x < r.getX() + 20.0f ? juce::Justification::centredLeft : juce::Justification::centred, false);
            }
        }

        g.setColour (dropping ? colours::wave : pal.panelOutline);
        g.drawRoundedRectangle (r.reduced (0.5f), 5.0f, 1.0f);
    }

    void WaveEditor::drawEnvelope (juce::Graphics& g)
    {
        const auto* d = def();
        const auto* p = param();
        if (d == nullptr || p == nullptr)
            return;
        const auto r = plot();

        const auto hint = [&] (const juce::String& text)
        {
            g.setColour (palette().text.withAlpha (0.55f));
            g.setFont (klaud::font (12.5f));
            g.drawText (text, r.withTrimmedRight (84.0f).withHeight (26.0f), juce::Justification::centredRight, false);
        };
        if (! d->envelope)
        {
            hint (juce::String (d->name) + " is set once per hit, so it has no envelope");
            return;
        }

        const float base = baseNorm();
        const auto& env = p->env;
        const float dashes[] { 5.0f, 4.0f };
        if (env.points.empty())
        {
            juce::Path line, dashed;
            line.startNewSubPath (r.getX(), yOf (juce::jlimit (0.0f, 1.0f, base)));
            line.lineTo (r.getRight(), yOf (juce::jlimit (0.0f, 1.0f, base)));
            juce::PathStrokeType (1.5f).createDashedStroke (dashed, line, dashes, 2);
            g.setColour (colours::envelope.withAlpha (0.75f));
            g.fillPath (dashed);
            hint ("Click the waveform to draw an envelope for " + juce::String (d->name));
            return;
        }

        // Where the knob is: the envelope is an offset from this line.
        g.setColour (colours::envelope.withAlpha (0.25f));
        g.fillRect (r.getX(), yOf (juce::jlimit (0.0f, 1.0f, base)), r.getWidth(), 1.0f);

        const float alpha = env.on ? 1.0f : 0.35f;
        const auto raw = [&] (double ms) { return base + env.depth * env.offsetAt ((float) (ms - delayMs)); };
        juce::Path inside, outside, area;
        bool insideOpen = false, outsideOpen = false;
        const float startX = std::max (r.getX(), xOf (delayMs));
        area.startNewSubPath (startX, r.getBottom());
        const auto visit = [&] (double ms)
        {
            const float n = raw (ms), x = std::max (startX, xOf (ms)), y = yOf (juce::jlimit (0.0f, 1.0f, n));
            const bool over = n > 1.0001f || n < -0.0001f;
            auto& now = over ? outside : inside;
            bool& open = over ? outsideOpen : insideOpen;
            bool& other = over ? insideOpen : outsideOpen;
            if (other)
                (over ? inside : outside).lineTo (x, y);
            other = false;
            open ? now.lineTo (x, y) : now.startNewSubPath (x, y);
            open = true;
            area.lineTo (x, y);
        };
        size_t next = 0;
        while (next < env.points.size() && delayMs + env.points[next].ms < msAt (startX))
            ++next;
        for (float x = startX; x <= r.getRight(); x += 1.0f)
        {
            // Corners and steps are drawn at their exact time, not at the nearest pixel.
            while (next < env.points.size() && xOf (delayMs + env.points[next].ms) <= x)
            {
                const double at = delayMs + env.points[next].ms;
                if (at > viewStart)
                    visit (at - 1.0e-4 * std::max (1.0, at));
                visit (at);
                ++next;
            }
            visit (msAt (x));
        }
        area.lineTo (r.getRight(), r.getBottom());
        area.closeSubPath();
        g.setColour (colours::envelope.withAlpha (0.08f * alpha));
        g.fillPath (area);

        g.setColour (colours::envelope.withAlpha (alpha));
        g.strokePath (inside, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        juce::Path dashed;
        juce::PathStrokeType (2.0f).createDashedStroke (dashed, outside, dashes, 2);
        g.fillPath (dashed);

        for (int i = 0; i < (int) env.points.size(); ++i)
        {
            const auto& q = env.points[(size_t) i];
            const float n = base + usableDepth() * q.offset;
            const auto centre = juce::Point<float> (xOf (delayMs + q.ms), yOf (juce::jlimit (0.0f, 1.0f, n)));
            const bool lit = i == hover || (drag == Drag::point && i == dragIndex);
            const auto dot = juce::Rectangle<float> (lit ? 11.0f : 8.0f, lit ? 11.0f : 8.0f).withCentre (centre);
            const bool limited = n > 1.0001f || n < -0.0001f;
            g.setColour (limited ? juce::Colour (0xff0d0e13) : colours::envelope.withAlpha (alpha));
            g.fillEllipse (dot);
            g.setColour (limited ? colours::envelope.withAlpha (alpha) : juce::Colour (0xff0d0e13));
            g.drawEllipse (dot, 1.5f);

            if (lit)
            {
                const auto text = d->text (d->fromNorm (n)) + "  at " + juce::String (q.ms, q.ms < 100.0f ? 2 : 1) + " ms" + (limited ? "  (at the limit)" : "");
                const float w = juce::GlyphArrangement::getStringWidth (klaud::font (12.0f), text) + 14.0f;
                auto box = juce::Rectangle<float> (w, 20.0f).withCentre ({ centre.x, centre.y - 20.0f }).constrainedWithin (r.reduced (4.0f));
                if (box.contains (centre))
                    box.translate (0.0f, 34.0f);
                g.setColour (palette().panel.withAlpha (0.95f));
                g.fillRoundedRectangle (box, 4.0f);
                g.setColour (palette().text);
                g.setFont (klaud::font (12.0f));
                g.drawText (text, box, juce::Justification::centred, false);
            }
        }
        if (! env.on)
            hint ("Envelope is off");
    }

    //==============================================================================
    int WaveEditor::pointAt (juce::Point<float> at) const
    {
        const auto* p = param();
        if (p == nullptr || def() == nullptr || ! def()->envelope)
            return -1;
        const float base = baseNorm(), depth = usableDepth();
        int best = -1;
        float distance = 10.0f;
        for (int i = 0; i < (int) p->env.points.size(); ++i)
        {
            const auto& q = p->env.points[(size_t) i];
            const auto centre = juce::Point<float> (xOf (delayMs + q.ms), yOf (juce::jlimit (0.0f, 1.0f, base + depth * q.offset)));
            if (centre.getDistanceFrom (at) < distance)
            {
                distance = centre.getDistanceFrom (at);
                best = i;
            }
        }
        return best;
    }

    void WaveEditor::mouseMove (const juce::MouseEvent& e)
    {
        const int now = pointAt (e.position);
        if (now != hover)
        {
            hover = now;
            repaint();
        }
        setMouseCursor (! plot().contains (e.position) ? juce::MouseCursor::NormalCursor
                      : e.mods.isCtrlDown() && ui.layer >= 0 ? juce::MouseCursor::LeftRightResizeCursor
                      : e.mods.isAltDown() ? juce::MouseCursor::UpDownResizeCursor
                      : now >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::CrosshairCursor);
    }

    void WaveEditor::mouseExit (const juce::MouseEvent&)
    {
        hover = -1;
        repaint();
    }

    void WaveEditor::mouseDown (const juce::MouseEvent& e)
    {
        drag = Drag::none;
        if (patch->layers.empty())
        {
            ui.chooseFile (-1);
            return;
        }
        if (! plot().contains (e.position))
            return;
        ui.processor.endGesture();

        if (e.mods.isCtrlDown() && ! e.mods.isPopupMenu())
        {
            if (ui.layer >= 0)
            {
                drag = Drag::delay;
                dragStartValue = patch->layers[(size_t) ui.layer].source.params[sampleP::delay].value;
            }
            return;
        }

        const auto* d = def();
        const auto* p = param();
        if (d == nullptr || p == nullptr || ! d->envelope)
            return;
        const int hit = pointAt (e.position);

        if (e.mods.isPopupMenu())
        {
            if (hit >= 0)
                ui.change (ref, [hit] (Param& q)
                {
                    q.env.points.erase (q.env.points.begin() + hit);
                    if (q.env.points.empty())
                        q.env = {};
                });
            hover = -1;
            return;
        }

        const float ms = (float) std::max (0.0, msAt (e.position.x) - delayMs);
        if (e.mods.isAltDown())
        {
            for (int i = 0; i + 1 < (int) p->env.points.size(); ++i)
                if (ms >= p->env.points[(size_t) i].ms && ms < p->env.points[(size_t) i + 1].ms)
                {
                    drag = Drag::curve;
                    dragIndex = i;
                    dragStartValue = p->env.points[(size_t) i].curve;
                }
            return;
        }

        drag = Drag::point;
        if (hit >= 0)
        {
            dragIndex = hit;
            return;
        }

        const float offset = (snap (normAt (e.position.y), e.mods.isShiftDown()) - baseNorm()) / usableDepth();
        const float end = (float) std::max (contentMs() - delayMs, (double) ms + 1.0);
        ui.change (ref, [&] (Param& q)
        {
            auto& points = q.env.points;
            if (points.empty())   // starts and ends on the knob's own value
                points = { { 0.0f, 0.0f }, { end, 0.0f } };
            const auto at = std::find_if (points.begin(), points.end(), [ms] (auto& o) { return o.ms > ms; });
            dragIndex = (int) std::distance (points.begin(), at);
            points.insert (at, { ms, juce::jlimit (-1.0f, 1.0f, offset) });
            q.env.on = true;
        }, "point");
        refresh();
    }

    void WaveEditor::mouseDrag (const juce::MouseEvent& e)
    {
        if (drag == Drag::delay)
        {
            const double perPixel = (viewEnd - viewStart) / plot().reduced (inset, 0.0f).getWidth();
            const float ms = juce::jlimit (0.0f, 2000.0f, dragStartValue + (float) (e.getDistanceFromDragStartX() * perPixel));
            const ParamRef delay { patch->layers[(size_t) ui.layer].source.id, sampleP::delay };
            ui.change (delay, [ms] (Param& q) { q.value = ms; }, "delay");
            refresh();
            return;
        }
        const auto* p = param();
        if (p == nullptr || drag == Drag::none || dragIndex < 0 || dragIndex >= (int) p->env.points.size())
            return;

        if (drag == Drag::curve)
        {
            const auto& a = p->env.points[(size_t) dragIndex];
            const auto& b = p->env.points[(size_t) dragIndex + 1];
            const float direction = (b.offset - a.offset) * usableDepth() > 0.0f ? 1.0f : -1.0f;
            const float curve = juce::jlimit (-1.0f, 1.0f, dragStartValue + direction * (float) e.getDistanceFromDragStartY() * 0.006f);
            ui.change (ref, [=, i = (size_t) dragIndex] (Param& q) { q.env.points[i].curve = curve; }, "curve");
        }
        else
        {
            const float offset = juce::jlimit (-1.0f, 1.0f, (snap (normAt (e.position.y), e.mods.isShiftDown()) - baseNorm()) / usableDepth());
            float ms = (float) std::max (0.0, msAt (e.position.x) - delayMs);
            const auto& points = p->env.points;
            if (dragIndex > 0)
                ms = std::max (ms, points[(size_t) dragIndex - 1].ms);
            if (dragIndex + 1 < (int) points.size())
                ms = std::min (ms, points[(size_t) dragIndex + 1].ms);
            ui.change (ref, [=, i = (size_t) dragIndex] (Param& q) { q.env.points[i].ms = ms; q.env.points[i].offset = offset; }, "point");
        }
        refresh();
    }

    void WaveEditor::mouseUp (const juce::MouseEvent&)
    {
        ui.processor.endGesture();
        drag = Drag::none;
        dragIndex = -1;
        repaint();
    }

    void WaveEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        const double span = viewEnd - viewStart;
        if (e.mods.isShiftDown() || std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
        {
            const float amount = std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
            viewStart -= amount * span * 0.4;
            viewEnd = viewStart + span;
        }
        else
        {
            const double at = msAt (e.position.x), factor = std::pow (0.35, (double) wheel.deltaY);
            viewStart = at - (at - viewStart) * factor;
            viewEnd = viewStart + span * factor;
        }
        limitView();
        repaint();
    }

    bool WaveEditor::isInterestedInFileDrag (const juce::StringArray& files)
    {
        return std::any_of (files.begin(), files.end(), [] (auto& f) { return UiState::isAudioFile (f); });
    }

    void WaveEditor::filesDropped (const juce::StringArray& files, int, int)
    {
        dropping = false;
        ui.loadFiles (files, ui.layer);
        fitSoon();
    }
}
