#include "WaveEditor.h"

namespace hs::ui
{
    WaveEditor::WaveEditor (UiState& s) : ui (s) { refresh(); }

    const Layer* WaveEditor::layer() const
    {
        return ui.layer >= 0 && ui.layer < (int) patch->layers.size() ? &patch->layers[(size_t) ui.layer] : nullptr;
    }

    const Param* WaveEditor::param() const
    {
        const auto* m = patch->find (ui.selected.module);
        return m != nullptr ? &m->params[(size_t) ui.selected.param] : nullptr;
    }

    const ParamDef* WaveEditor::def() const
    {
        const auto* m = patch->find (ui.selected.module);
        return m != nullptr ? &m->def().params[(size_t) ui.selected.param] : nullptr;
    }

    const Module* WaveEditor::drawn() const { return ui.drawing != 0 ? patch->find (ui.drawing) : nullptr; }

    void WaveEditor::refresh()
    {
        patch = ui.processor.getPatch();
        delayMs = ui.layerDelayMs();
        measureSpeed();
        setTooltip (isEq() ? "Drag a point: frequency and gain (Shift: whole dB). Mouse wheel: width of the middle one. Right-click or double-click: back to 0 dB"
                    : drawn() != nullptr ? "Click: add a point. Drag: move it. Right-click: remove it. Right-drag: select several to move together"
                                       : "Click: add a point. Drag: move it (sticks to the knob's own value, Alt: freely, Shift: whole steps). Right-click: remove it. Right-drag: select several to move together. "
                                         "Alt-drag: bend the line. Ctrl-drag: start delay. Middle-drag: move the view");
        // A selection belongs to the points it was made on.
        if (! (chosenOf == ui.selected) || chosenDrawing != ui.drawing || chosen.size() != pointValues().size())
        {
            chosenOf = ui.selected;
            chosenDrawing = ui.drawing;
            chosen.assign (pointValues().size(), false);
            if (drag == Drag::group || drag == Drag::marquee)
                drag = Drag::none;
        }
        repaint();
    }

    void WaveEditor::previewChanged()
    {
        if (fitPending && ui.preview != nullptr && ui.preview->complete)
            fit();
        if (checkPending && ui.preview != nullptr && ui.preview->complete)
        {
            checkPending = false;
            if (viewStart >= contentMs())   // nothing of the sound is there any more
                fit();
        }
        repaint();
    }

    juce::uint32 WaveEditor::zoomKey() const
    {
        const auto now = ui.processor.getPatch();
        return ui.layer >= 0 && ui.layer < (int) now->layers.size() ? now->layers[(size_t) ui.layer].source.id : 0;
    }

    void WaveEditor::keepZoom()
    {
        zooms[zoomKey()] = { viewStart, viewEnd };
    }

    void WaveEditor::fitSoon()
    {
        zooms.erase (zoomKey());
        fitPending = true;
        checkPending = false;
    }

    void WaveEditor::showLayer()
    {
        const auto kept = zooms.find (zoomKey());
        fitPending = kept == zooms.end();
        checkPending = ! fitPending;
        if (checkPending)
        {
            viewStart = kept->second.start;
            viewEnd = kept->second.end;
        }
        repaint();
    }

    //==============================================================================
    float WaveEditor::sampleValue (int p) const { return layer()->source.params[(size_t) p].value; }
    ParamRef WaveEditor::sampleParam (int p) const { return { layer()->source.id, p }; }

    void WaveEditor::setSample (int p, float value, const char* gesture)
    {
        const auto& d = defOf (ModuleType::sample).params[(size_t) p];
        ui.change (sampleParam (p), [v = juce::jlimit (d.min, d.max, value)] (Param& q) { q.value = v; }, gesture);
        refresh();
    }

    double WaveEditor::fileMs() const
    {
        const auto* l = layer();
        return l != nullptr && l->sample != nullptr ? l->sample->length() * 1000.0 / l->sample->sampleRate : 0.0;
    }

    double WaveEditor::trimmedBefore() const
    {
        const auto* l = layer();
        if (l == nullptr)
            return 0.0;
        return fileMs() * 0.01 * (l->source.choices[sampleP::reverse] == 1 ? 100.0 - sampleValue (sampleP::end) : sampleValue (sampleP::start));
    }

    double WaveEditor::playedMs() const
    {
        return layer() == nullptr ? 0.0 : fileMs() * 0.01 * std::max (0.0f, sampleValue (sampleP::end) - sampleValue (sampleP::start));
    }

    void WaveEditor::measureSpeed()
    {
        travelled.clear();
        constantSpeed = 1.0;
        const auto* l = layer();
        if (l == nullptr || l->sample == nullptr)
            return;

        // With Tape the pitch sets the speed, otherwise Length does, as it does for waves.
        const bool tape = l->sample->wave == Wave::none && l->source.choices[sampleP::stretch] == 0;
        const auto& d = defOf (ModuleType::sample).params[tape ? sampleP::pitch : sampleP::length];
        const auto& p = l->source.params[tape ? sampleP::pitch : sampleP::length];
        const float base = modulatedNorm (d, p, ui.processor.viewHit().input (*patch).sources);
        const auto speed = [&] (float norm) { return tape ? std::exp2 (d.fromNorm (norm) / 12.0) : 100.0 / d.fromNorm (norm); };
        constantSpeed = speed (base);
        if (! p.env.active())
            return;

        // Up to the end of the file, trimmed or not, so the end handle can be dragged back out.
        const double all = fileMs() - trimmedBefore();
        speedStep = std::max (0.25, all / 4000.0);
        double at = 0.0;
        for (int i = 0; i < 60000 && at < all; ++i)
        {
            travelled.push_back (at);
            at += speedStep * speed (base + p.env.range * p.env.offsetAt ((float) ((i + 0.5) * speedStep)));
        }
        travelled.push_back (at);
    }

    double WaveEditor::travelledAt (double ms) const
    {
        if (travelled.empty() || ms <= 0.0)
            return ms * constantSpeed;
        const double p = ms / speedStep;
        const auto i = (size_t) p;
        return i + 1 >= travelled.size() ? travelled.back() : travelled[i] + (travelled[i + 1] - travelled[i]) * (p - (double) i);
    }

    double WaveEditor::whenTravelled (double file) const
    {
        if (travelled.empty() || file <= 0.0)
            return file / constantSpeed;
        const auto at = std::lower_bound (travelled.begin(), travelled.end(), file);
        if (at == travelled.end())
            return (double) (travelled.size() - 1) * speedStep;
        if (at == travelled.begin())
            return 0.0;
        const double below = *(at - 1);
        return ((double) (at - travelled.begin() - 1) + (file - below) / std::max (1.0e-9, *at - below)) * speedStep;
    }

    //==============================================================================
    double WaveEditor::contentMs() const
    {
        double ms = std::max (50.0, delayMs + ui.audibleMs);
        if (fileMs() > 0.0)
            ms = std::max (ms, delayMs + fileMs() - trimmedBefore());
        if (usesKey())
            ms = std::max (ms, (delayMs + gateMs() + adsr().release) * 1.03);
        else if (const auto* l = layer(); l != nullptr && l->usesKey())
            ms = std::max (ms, (delayMs + gateMs()) * 1.03);
        return ms;
    }

    void WaveEditor::fit()
    {
        fitPending = checkPending = false;
        zooms.erase (zoomKey());
        viewStart = std::min (0.0, delayMs - trimmedBefore());
        viewEnd = contentMs();
        repaint();
    }

    void WaveEditor::limitView()
    {
        const double low = std::min (0.0, delayMs - trimmedBefore()), high = std::max (contentMs() * 1.5, 100.0);
        const double span = juce::jlimit (0.5, high - low, viewEnd - viewStart);
        viewStart = juce::jlimit (low, high - span, viewStart);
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

    float WaveEditor::yOf (float offset) const
    {
        const auto r = plot().reduced (0.0f, 12.0f);
        return r.getCentreY() - offset * r.getHeight() * 0.5f;
    }

    float WaveEditor::offsetAt (float y) const
    {
        const auto r = plot().reduced (0.0f, 12.0f);
        return juce::jlimit (-1.0f, 1.0f, (r.getCentreY() - y) / (r.getHeight() * 0.5f));
    }

    float WaveEditor::curveX (float x) const { const auto r = curvePlot().reduced (inset, 12.0f); return r.getX() + x * r.getWidth(); }
    float WaveEditor::curveY (float y) const { const auto r = curvePlot().reduced (inset, 12.0f); return r.getBottom() - y * r.getHeight(); }

    ShapePoint WaveEditor::curveAt (juce::Point<float> p) const
    {
        const auto r = curvePlot().reduced (inset, 12.0f);
        return { juce::jlimit (0.0f, 1.0f, (p.x - r.getX()) / r.getWidth()), juce::jlimit (0.0f, 1.0f, (r.getBottom() - p.y) / r.getHeight()) };
    }

    double WaveEditor::gridStep() const
    {
        for (double candidate : { 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0 })
            if (candidate / (viewEnd - viewStart) * plot().getWidth() > 90.0)
                return candidate;
        return 5000.0;
    }

    float WaveEditor::snapped (float offset, const juce::ModifierKeys& mods) const
    {
        if (mods.isAltDown())
            return offset;
        if (! mods.isShiftDown())
            return std::abs (yOf (offset) - yOf (0.0f)) < 7.0f ? 0.0f : offset;
        const auto& d = *def();
        const float range = param()->env.points.empty() ? d.defaultRange() : param()->env.range;
        if (d.unit == Unit::semitones || d.unit == Unit::dB)
            return std::round (d.rangeToUnits (offset * range)) / d.rangeToUnits (range);
        return std::round (offset * 10.0f) / 10.0f;
    }

    //==============================================================================
    void WaveEditor::drawWave (juce::Graphics& g, const float* left, const float* right, const Peaks& peaks, int length, double samplesPerMs,
                               double startMs, juce::Colour colour, bool reversed)
    {
        const auto r = plot();
        const float mid = r.getCentreY(), half = r.getHeight() * 0.5f - 12.0f;
        const double perPixel = (viewEnd - viewStart) * samplesPerMs / r.reduced (inset, 0.0f).getWidth();
        const double first = (msAt (r.getX()) - startMs) * samplesPerMs;
        const auto index = [&] (juce::int64 i) { return (size_t) (reversed ? length - 1 - i : i); };
        g.setColour (colour);

        if (perPixel < 1.0)
        {
            // Zoomed in to single samples: a line with dots.
            juce::Path line;
            const auto from = std::max ((juce::int64) 0, (juce::int64) std::floor (first));
            const auto to = std::min ((juce::int64) length - 1, (juce::int64) std::ceil (first + perPixel * r.getWidth()));
            for (auto i = from; i <= to; ++i)
            {
                const auto p = juce::Point<float> (r.getX() + (float) (((double) i - first) / perPixel),
                                                   mid - juce::jlimit (-1.0f, 1.0f, 0.5f * (left[index (i)] + right[index (i)])) * half);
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
            float low = 0.0f, high = 0.0f;   // filled from the centre line, so slow waves read as well
            if (to - from >= 2 * Peaks::size && ! peaks.low.empty())
            {
                auto a = std::max ((juce::int64) 0, from), b = std::min ((juce::int64) length, to) - 1;
                if (reversed)
                    std::swap (a = length - 1 - a, b = length - 1 - b);
                for (auto bin = (size_t) a / Peaks::size; bin <= std::min ((size_t) b / Peaks::size, peaks.low.size() - 1); ++bin)
                {
                    low = std::min (low, peaks.low[bin]);
                    high = std::max (high, peaks.high[bin]);
                }
            }
            else for (auto i = std::max ((juce::int64) 0, from); i < std::min ((juce::int64) length, to); ++i)
            {
                low = std::min (low, std::min (left[index (i)], right[index (i)]));
                high = std::max (high, std::max (left[index (i)], right[index (i)]));
            }
            low = std::max (-1.0f, low);
            high = std::min (1.0f, high);
            columns.addWithoutMerging ({ r.getX() + x, mid - high * half, step, std::max (1.0f, (high - low) * half) });
        }
        g.fillRectList (columns);
    }

    void WaveEditor::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        const auto r = plot();
        g.setColour (colours::plot);
        g.fillRoundedRectangle (r, 5.0f);

        if (drawn() != nullptr)
        {
            g.fillRoundedRectangle (curvePlot(), 5.0f);
            isEq() ? drawEq (g) : drawCurve (g);
        }

        const double step = gridStep();
        const double firstLine = std::ceil (viewStart / step) * step;
        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (r.toNearestInt());
            g.setColour (juce::Colours::white.withAlpha (0.05f));
            for (double t = firstLine; t < viewEnd; t += step)
                g.fillRect (xOf (t), r.getY(), 1.0f, r.getHeight());

            const auto* l = layer();
            // Behind the sound of a wave the wave itself says nothing: it only shows when asked for.
            if (l != nullptr && l->sample != nullptr && (view == 1 || (view == 0 && l->sample->wave == Wave::none)))
            {
                const auto& s = *l->sample;
                drawWave (g, s.audio.getReadPointer (0), s.audio.getReadPointer (1), s.peaks, s.length(), s.sampleRate * 0.001, delayMs - trimmedBefore(),
                          view == 1 ? colours::wave.withAlpha (0.8f) : juce::Colours::white.withAlpha (0.16f), l->source.choices[sampleP::reverse] == 1);
            }
            if (const auto& p = ui.preview; p != nullptr && p->layer == ui.layer && view != 1 && ! p->left.empty())
                drawWave (g, p->left.data(), p->right.data(), p->peaks, (int) p->left.size(), p->sampleRate * 0.001, delayMs, colours::wave.withAlpha (0.62f), false);

            if (l != nullptr && l->sample != nullptr)
            {
                // What is outside the start and end is dimmed.
                const float from = xOf (delayMs), to = xOf (delayMs + whenTravelled (playedMs()));
                g.setColour (colours::plot.withAlpha (0.6f));
                if (from > r.getX() + inset + 0.5f)
                    g.fillRect (r.withRight (from));
                if (sampleValue (l->source.choices[sampleP::reverse] == 1 ? sampleP::start : sampleP::end) != (l->source.choices[sampleP::reverse] == 1 ? 0.0f : 100.0f)
                    && ui.audibleMs < whenTravelled (playedMs()) + 5.0)
                    g.fillRect (r.withLeft (to));
                usesKey() ? drawAdsr (g) : drawFades (g);
                if (l->usesKey())
                    drawGate (g);
                // Where it turns: fainter the closer together, the lane shows the rest.
                if (const auto* list = turns())
                {
                    float before = xOf (delayMs + loopStartMs());
                    for (auto& t : *list)
                    {
                        const float x = xOf (delayMs + turnMs (t)), alpha = juce::jlimit (0.0f, 0.4f, (x - std::exchange (before, x) - 8.0f) / 100.0f);
                        if (alpha <= 0.0f || x < r.getX() || x > r.getRight())
                            continue;
                        g.setColour (colours::wave.withAlpha (alpha));
                        g.fillRect (x, r.getY(), 1.0f, r.getHeight());
                    }
                }
            }

            if (patch->layers.empty())
            {
                g.setColour (dropping ? pal.text : pal.textDim);
                g.setFont (klaud::font (20.0f));
                g.drawText ("Drop a sample to start", r, juce::Justification::centred, false);
            }
            else if (drawn() == nullptr)
                drawEnvelope (g);
        }

        g.setColour (pal.textDim);
        g.setFont (klaud::font (12.0f));
        for (double t = firstLine; t < viewEnd; t += step)
        {
            const float x = xOf (t);
            if (x > r.getX() + 4.0f && x < r.getRight() - 30.0f)
                g.drawText (std::abs (t) >= 1000.0 && step >= 100.0 ? juce::String (t / 1000.0, 1) + " s" : juce::String (t, step < 1.0 ? 1 : 0) + " ms",
                            juce::Rectangle<float> (std::max (r.getX() + 2.0f, x - 30.0f), r.getBottom() + 2.0f, 60.0f, 14.0f),
                            x - 30.0f < r.getX() + 2.0f ? juce::Justification::centredLeft : juce::Justification::centred, false);
        }

        if (drawn() == nullptr)
        {
            drawStrip (g);
            drawHandleValue (g);
        }
        if (drag == Drag::marquee)
            drawMarquee (g);
        if (dropping)
        {
            g.setColour (colours::wave);
            g.drawRoundedRectangle (r.reduced (1.0f), 5.0f, 2.0f);
        }
    }

    //==============================================================================
    juce::Rectangle<float> WaveEditor::handleArea (Handle h) const
    {
        const auto* l = layer();
        if (l == nullptr || l->sample == nullptr || h == Handle::none)
            return {};
        const float y = 3.0f, size = 12.0f;
        const float start = xOf (delayMs), end = xOf (delayMs + whenTravelled (playedMs()));
        switch (h)   // brackets outside the sound, fade squares inside it, so they never cover each other
        {
            case Handle::start:   return { start - 9.0f, y, 8.0f, size };
            case Handle::end:     return { end + 1.0f, y, 8.0f, size };
            case Handle::fadeIn:  return { std::min (end - size, xOf (delayMs + sampleValue (sampleP::fadeIn))), y, size, size };
            case Handle::fadeOut: return { std::max (start, xOf (delayMs + whenTravelled (std::max (0.0, playedMs() - sampleValue (sampleP::fadeOut)))) - size), y, size, size };
            case Handle::attack:  return { xOf (delayMs + adsr().attack), y, size, size };
            case Handle::release: return { xOf (delayMs + gateMs() + adsr().release), y, size, size };
            case Handle::gate:    return { xOf (delayMs + gateMs()) - 6.0f, y, size, size };
            case Handle::decay:
            {
                const auto a = adsr();
                const auto r = plot().reduced (0.0f, 12.0f);
                return juce::Rectangle<float> (size, size).withCentre ({ xOf (delayMs + a.attack + a.decay), r.getBottom() - a.sustain * r.getHeight() });
            }
            case Handle::loopStart:
            case Handle::loopEnd:
            case Handle::loopBar:
            {
                if (! loops())
                    return {};
                const float from = xOf (delayMs + loopStartMs()), to = std::max (from + 2.0f, xOf (delayMs + loopEndMs())), grip = 8.0f;
                const bool narrow = to - from < 3.0f * grip;   // then they stand outside
                const juce::Rectangle<float> bar (from, trimHeight + 1.0f, to - from, laneHeight - 4.0f);
                return h == Handle::loopBar ? bar : h == Handle::loopStart ? bar.withX (narrow ? from - grip : from).withWidth (grip) : bar.withX (narrow ? to : to - grip).withWidth (grip);
            }
            case Handle::none:    break;
        }
        return {};
    }

    //==============================================================================
    double WaveEditor::loopFrom() const
    {
        const auto& l = *layer();
        const double at = sampleValue (sampleP::loopStart) * 0.01 * fileMs(), before = trimmedBefore();
        return juce::jlimit (0.0, playedMs(), (l.source.choices[sampleP::reverse] == 1 ? fileMs() - at : at) - before);
    }

    double WaveEditor::loopFileMs() const { return layer()->loopLengthMs (ui.processor.viewHit().input (*patch).bpm); }
    double WaveEditor::loopStartMs() const { return whenTravelled (loopFrom()); }

    double WaveEditor::loopEndMs() const
    {
        if (synced())
            return loopStartMs() + noteValueMs (layer()->source.choices[sampleP::loopSync], ui.processor.viewHit().input (*patch).bpm);
        return whenTravelled (std::min (playedMs(), loopFrom() + loopFileMs()));
    }

    void WaveEditor::setLoop (double from, double length, const char* gesture)
    {
        const double at = trimmedBefore() + from;
        const float percent = (float) ((layer()->source.choices[sampleP::reverse] == 1 ? fileMs() - at : at) / fileMs() * 100.0);
        if (! synced())
            setSample (sampleP::loopLength, (float) length, gesture);
        setSample (sampleP::loopStart, percent, gesture);
    }

    const std::vector<TimeMap::Turn>* WaveEditor::turns() const
    {
        const auto& p = ui.preview;
        return loops() && p != nullptr && p->layer == ui.layer && ! p->traces.turns.empty() ? &p->traces.turns : nullptr;
    }

    double WaveEditor::turnMs (const TimeMap::Turn& t) const { return (double) t.at * 1000.0 / ui.preview->sampleRate; }

    void WaveEditor::drawLane (juce::Graphics& g)
    {
        const auto bar = handleArea (Handle::loopBar);
        const bool ends = ! synced();
        const auto lit = [this] (Handle h) { return h == hoverHandle || (h == handle && drag == Drag::handle); };

        // The rounds as they are played.
        if (const auto* list = turns())
        {
            g.setColour (colours::wave.withAlpha (0.16f));
            const float gap = list->size() < 2 || xOf (turnMs ((*list)[1])) - xOf (turnMs ((*list)[0])) > 6.0f ? 1.0f : 0.0f;
            const double size = loopEndMs() - loopStartMs();
            for (size_t i = 0; i < list->size(); ++i)
            {
                const float from = xOf (delayMs + turnMs ((*list)[i]));
                const float to = xOf (delayMs + (i + 1 < list->size() ? turnMs ((*list)[i + 1]) : std::min (turnMs ((*list)[i]) + size, ui.audibleMs)));
                g.fillRect (juce::Rectangle<float>::leftTopRightBottom (from + gap, bar.getY(), std::max (from + gap, to), bar.getBottom()));
            }
        }
        g.setColour (colours::wave.withAlpha (lit (Handle::loopBar) ? 0.6f : 0.4f));
        g.fillRect (bar);
        for (auto h : { Handle::loopStart, Handle::loopEnd })
            if (ends || h == Handle::loopStart)
            {
                g.setColour (lit (h) ? palette().text : colours::wave);
                g.fillRect (h == Handle::loopStart ? handleArea (h).withLeft (handleArea (h).getX()).withWidth (4.0f) : handleArea (h).withTrimmedLeft (4.0f));
            }
    }

    Adsr WaveEditor::adsr() const
    {
        return { sampleValue (sampleP::attack), sampleValue (sampleP::decay), sampleValue (sampleP::sustain) * 0.01f, std::max (1.0f, sampleValue (sampleP::release)),
                 sampleValue (sampleP::attackCurve), sampleValue (sampleP::decayCurve), sampleValue (sampleP::releaseCurve) };
    }

    std::vector<WaveEditor::Handle> WaveEditor::handles() const
    {
        std::vector<Handle> h;
        if (usesKey())
            h = { Handle::decay, Handle::attack, Handle::release, Handle::gate, Handle::start, Handle::end };
        else
            h = { Handle::fadeIn, Handle::fadeOut, Handle::start, Handle::end };
        if (const auto* l = layer(); l != nullptr && l->usesKey() && ! usesKey())
            h.insert (h.begin() + 2, Handle::gate);
        if (loops())
        {
            h.push_back (Handle::loopStart);
            if (! synced())
                h.push_back (Handle::loopEnd);
            h.push_back (Handle::loopBar);
        }
        return h;
    }

    int WaveEditor::curveOf (Handle h)
    {
        switch (h)
        {
            case Handle::fadeIn:  return sampleP::fadeInCurve;
            case Handle::fadeOut: return sampleP::fadeOutCurve;
            case Handle::attack:  return sampleP::attackCurve;
            case Handle::decay:   return sampleP::decayCurve;
            case Handle::release: return sampleP::releaseCurve;
            case Handle::none: case Handle::start: case Handle::end: case Handle::gate:
            case Handle::loopStart: case Handle::loopEnd: case Handle::loopBar: break;
        }
        return -1;
    }

    void WaveEditor::drawStrip (juce::Graphics& g)
    {
        const auto strip = getLocalBounds().toFloat().withHeight (stripHeight());
        const auto* l = layer();
        if (l == nullptr || l->sample == nullptr)
            return;
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (strip.toNearestInt());

        const float start = xOf (delayMs), end = xOf (delayMs + whenTravelled (playedMs()));
        g.setColour (palette().panel);
        g.fillRoundedRectangle (juce::Rectangle<float>::leftTopRightBottom (start, 6.0f, end, 12.0f), 3.0f);

        if (loops())
            drawLane (g);
        for (auto h : handles())
        {
            if (h == Handle::decay || h >= Handle::loopStart)
                continue;   // it is in the plot, or in the lane
            const auto a = handleArea (h);
            const bool lit = h == hoverHandle || (h == handle && (drag == Drag::handle || drag == Drag::handleBend));
            g.setColour (lit ? palette().text : h == Handle::start || h == Handle::end ? palette().textDim : colours::wave);
            if (h == Handle::gate)
            {
                // The end of the note: a flag pointing down onto its line.
                juce::Path flag;
                flag.addTriangle (a.getTopLeft(), a.getTopRight(), { a.getCentreX(), a.getBottom() + 2.0f });
                g.fillPath (flag);
            }
            else if (curveOf (h) >= 0)
                g.fillRect (a);
            else
            {
                const bool left = h == Handle::start;
                g.fillRect (left ? a.getRight() - 2.5f : a.getX(), a.getY(), 2.5f, a.getHeight());
                g.fillRect (a.getX(), a.getY(), a.getWidth(), 2.5f);
            }
        }
    }

    void WaveEditor::drawFades (juce::Graphics& g)
    {
        const auto r = plot().reduced (0.0f, 12.0f);
        const auto one = [&] (double from, double to, float curve, bool in)
        {
            if (to - from < 1.0e-3)
                return;
            juce::Path line, shade;
            constexpr int steps = 48;
            for (int i = 0; i <= steps; ++i)
            {
                const float t = (float) i / steps, level = bend (in ? t : 1.0f - t, curve);
                const juce::Point<float> p { xOf (from + (to - from) * t), r.getBottom() - level * r.getHeight() };
                i == 0 ? line.startNewSubPath (p) : line.lineTo (p);
            }
            shade = line;
            shade.lineTo (xOf (in ? from : to), plot().getY());
            shade.closeSubPath();
            g.setColour (colours::plot.withAlpha (0.35f));
            g.fillPath (shade);
            g.setColour (colours::wave.withAlpha (0.9f));
            g.strokePath (line, juce::PathStrokeType (1.5f));
        };
        const double end = whenTravelled (playedMs());
        one (delayMs, delayMs + std::min (end, (double) sampleValue (sampleP::fadeIn)), sampleValue (sampleP::fadeInCurve), true);
        one (delayMs + whenTravelled (std::max (0.0, playedMs() - sampleValue (sampleP::fadeOut))), delayMs + end, sampleValue (sampleP::fadeOutCurve), false);
    }

    // The ADSR as it plays with the example note: the level over the waveform, and a dashed line where the key is let go.
    void WaveEditor::drawAdsr (juce::Graphics& g)
    {
        const auto r = plot().reduced (0.0f, 12.0f);
        const auto a = adsr();
        const double gate = gateMs(), end = gate + a.release;
        const float let = a.held ((float) gate);
        const auto level = [&] (double t) { return t < gate ? a.held ((float) t) : a.releasing (let, (float) (t - gate)); };

        std::vector<double> times;
        for (float x = std::max (r.getX(), xOf (delayMs)); x <= std::min (r.getRight(), xOf (delayMs + end)); x += 1.0f)
            times.push_back (std::max (0.0, msAt (x) - delayMs));
        for (double corner : { 0.0, (double) a.attack, (double) (a.attack + a.decay), gate, end })   // exact, not at the nearest pixel
            if (corner <= end)
                times.push_back (corner);
        std::sort (times.begin(), times.end());

        juce::Path line;
        bool begun = false;
        for (double t : times)
        {
            const juce::Point<float> p { xOf (delayMs + t), r.getBottom() - level (t) * r.getHeight() };
            begun ? line.lineTo (p) : line.startNewSubPath (p);
            begun = true;
        }
        auto shade = line;
        shade.lineTo (std::max (xOf (delayMs + end), plot().getRight()), r.getBottom());
        shade.lineTo (std::max (xOf (delayMs + end), plot().getRight()), plot().getY());
        shade.lineTo (xOf (delayMs), plot().getY());
        shade.closeSubPath();
        g.setColour (colours::plot.withAlpha (0.35f));
        g.fillPath (shade);

        g.setColour (colours::wave.withAlpha (0.9f));
        g.strokePath (line, juce::PathStrokeType (1.5f));

        const bool lit = hoverHandle == Handle::decay || (handle == Handle::decay && (drag == Drag::handle || drag == Drag::handleBend));
        g.setColour (colours::plot);
        g.fillRect (handleArea (Handle::decay).expanded (1.5f));
        g.setColour (lit ? palette().text : colours::wave);
        g.fillRect (handleArea (Handle::decay));
    }

    // Where the key of the example note is let go.
    void WaveEditor::drawGate (juce::Graphics& g)
    {
        const float x = xOf (delayMs + gateMs()), dashes[] { 4.0f, 4.0f };
        g.setColour (palette().textDim);
        g.drawDashedLine ({ x, plot().getY(), x, plot().getBottom() }, dashes, 2, 1.0f);
    }

    void WaveEditor::drawHandleValue (juce::Graphics& g)
    {
        const auto h = drag == Drag::handle || drag == Drag::handleBend ? handle : drag == Drag::none ? hoverHandle : Handle::none;
        const auto* l = layer();
        if (h == Handle::none || l == nullptr || l->sample == nullptr)
            return;
        if (const auto used = handles(); std::find (used.begin(), used.end(), h) == used.end())
            return;
        const auto value = [this] (int p)
        {
            const auto& d = defOf (ModuleType::sample).params[(size_t) p];
            return juce::String (d.name) + " " + d.text (sampleValue (p));
        };
        juce::String text;
        switch (h)
        {
            case Handle::start:   text = value (sampleP::start); break;
            case Handle::end:     text = value (sampleP::end); break;
            case Handle::fadeIn:  text = value (sampleP::fadeIn); break;
            case Handle::fadeOut: text = value (sampleP::fadeOut); break;
            case Handle::attack:  text = value (sampleP::attack); break;
            case Handle::decay:   text = value (sampleP::decay) + "   " + value (sampleP::sustain); break;
            case Handle::release: text = value (sampleP::release); break;
            case Handle::gate:    text = "Key held " + juce::String (juce::roundToInt (ui.processor.gateMs.load())) + " ms, for Play, WAV and this picture"; break;
            case Handle::loopStart: text = value (sampleP::loopStart); break;
            case Handle::loopEnd:   text = value (sampleP::loopLength); break;
            case Handle::loopBar:   text = value (sampleP::loopStart) + (synced() ? juce::String() : "   " + value (sampleP::loopLength)); break;
            case Handle::none:    break;
        }
        const auto font = klaud::font (13.0f);
        const float w = juce::GlyphArrangement::getStringWidth (font, text) + 16.0f;
        const auto a = handleArea (h);
        const auto box = juce::Rectangle<float> (w, 24.0f).withCentre ({ a.getCentreX(), a.getBottom() + 22.0f }).constrainedWithin (plot().reduced (4.0f));
        g.setColour (palette().panel);
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour (palette().text);
        g.setFont (font);
        g.drawText (text, box, juce::Justification::centred, false);
    }

    WaveEditor::Handle WaveEditor::handleAt (juce::Point<float> p) const
    {
        if (drawn() != nullptr)
            return Handle::none;
        for (auto h : handles())
            if (h == Handle::decay ? handleArea (h).expanded (2.0f).contains (p) : h >= Handle::loopStart ? handleArea (h).expanded (1.0f, 2.0f).contains (p)
                                   : p.y < trimHeight && handleArea (h).expanded (2.0f, 4.0f).contains (p))
                return h;
        return Handle::none;
    }

    //==============================================================================
    void WaveEditor::drawEnvelope (juce::Graphics& g)
    {
        const auto* d = def();
        const auto* p = param();
        const auto r = plot();
        const auto hint = [&] (const juce::String& text)
        {
            g.setFont (klaud::font (13.0f));
            const float w = juce::GlyphArrangement::getStringWidth (klaud::font (13.0f), text) + 20.0f;
            const auto box = juce::Rectangle<float> (r.getCentreX() - w * 0.5f, r.getY() + 8.0f, w, 24.0f);
            g.setColour (colours::plot.withAlpha (0.8f));
            g.fillRoundedRectangle (box, 5.0f);
            g.setColour (palette().text.withAlpha (0.75f));
            g.drawText (text, box, juce::Justification::centred, false);
        };
        if (d == nullptr || p == nullptr)
            return;
        if (! d->envelope)
        {
            hint (juce::String (d->name) + " is set once per hit, so it has no envelope");
            return;
        }

        const auto& env = p->env;
        const bool empty = env.points.empty();
        const float dashes[] { 5.0f, 5.0f };
        juce::Path middle, dashed;
        middle.startNewSubPath (r.getX(), yOf (0.0f));
        middle.lineTo (r.getRight(), yOf (0.0f));
        juce::PathStrokeType (1.2f).createDashedStroke (dashed, middle, dashes, 2);
        const bool atZero = (drag == Drag::point || drag == Drag::group) && dragIndex >= 0 && dragIndex < (int) env.points.size()
                         && std::abs (env.points[(size_t) dragIndex].offset) < 1.0e-6f;
        g.setColour (colours::edit.withAlpha (atZero ? 1.0f : empty ? 0.7f : 0.4f));   // lights up when a point sits on it
        g.fillPath (dashed);
        if (empty)
        {
            hint ("Click the waveform to draw an envelope for " + juce::String (d->name));
            return;
        }

        const float alpha = env.on ? 1.0f : 0.35f, startX = xOf (delayMs);
        juce::Path line;
        bool open = false;
        const auto visit = [&] (double ms)
        {
            const juce::Point<float> at { std::max (startX, xOf (ms)), yOf (env.offsetAt ((float) (ms - delayMs))) };
            open ? line.lineTo (at) : line.startNewSubPath (at);
            open = true;
        };
        size_t next = 0;
        const float left = std::max (r.getX(), startX);
        while (next < env.points.size() && delayMs + env.points[next].ms < msAt (left))
            ++next;
        for (float x = left; x <= r.getRight(); x += 1.0f)
        {
            // Corners and steps are drawn at their exact time, not at the nearest pixel.
            while (next < env.points.size() && xOf (delayMs + env.points[next].ms) <= x)
            {
                const double at = delayMs + env.points[next].ms;
                if (next > 0)
                    visit (at - 1.0e-4 * std::max (1.0, std::abs (at)));
                visit (at);
                ++next;
            }
            visit (msAt (x));
        }
        // With a loop that takes the envelopes along: what comes after the loop only plays once it is over, and every
        // round repeats what is in it.
        if (loops() && layer()->source.choices[sampleP::loop] == loopFull)
        {
            const float to = xOf (delayMs + loopEndMs());
            {
                juce::Graphics::ScopedSaveState inside (g);
                g.reduceClipRegion (r.withRight (to).toNearestInt());
                g.setColour (colours::edit.withAlpha (alpha));
                g.strokePath (line, juce::PathStrokeType (2.2f, juce::PathStrokeType::curved));
            }
            {
                juce::Graphics::ScopedSaveState beyond (g);
                g.reduceClipRegion (r.withLeft (to).toNearestInt());
                g.setColour (colours::edit.withAlpha (alpha * 0.28f));
                g.strokePath (line, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved));
            }
            if (const auto* list = turns(); list != nullptr && (loopEndMs() - loopStartMs()) / (viewEnd - viewStart) * r.getWidth() > 4.0)
            {
                juce::Path rounds;
                bool drawing = false;
                const double rate = ui.preview->sampleRate * 0.001;
                size_t turn = 0;
                for (float x = std::max (r.getX(), xOf (delayMs + turnMs (list->front()))); x <= std::min (r.getRight(), xOf (delayMs + ui.audibleMs)); x += 1.0f)
                {
                    const double t = msAt (x) - delayMs;
                    const auto before = turn;
                    while (turn + 1 < list->size() && turnMs ((*list)[turn + 1]) <= t)
                        ++turn;
                    const juce::Point<float> at { x, yOf (env.offsetAt ((float) (t - (double) (*list)[turn].back / rate))) };
                    ! std::exchange (drawing, true) || turn != before ? rounds.startNewSubPath (at) : rounds.lineTo (at);
                }
                g.setColour (colours::edit.withAlpha (alpha * 0.6f));
                g.strokePath (rounds, juce::PathStrokeType (1.6f));
            }
        }
        else
        {
            g.setColour (colours::edit.withAlpha (alpha));
            g.strokePath (line, juce::PathStrokeType (2.2f, juce::PathStrokeType::curved));
        }

        // The scale: how far from the knob the edges are.
        g.setFont (klaud::font (12.0f));
        const auto edge = d->rangeText (env.range).substring (1);
        for (const auto& [offset, text] : { std::pair<float, juce::String> { 1.0f, "+" + edge }, { 0.0f, "knob" }, { -1.0f, "-" + edge } })
        {
            const float w = juce::GlyphArrangement::getStringWidth (klaud::font (12.0f), text) + 10.0f;
            const auto box = juce::Rectangle<float> (r.getRight() - w - 4.0f, yOf (offset) - (offset == 0.0f ? 19.0f : 8.0f), w, 16.0f);
            g.setColour (colours::plot.withAlpha (0.8f));
            g.fillRoundedRectangle (box, 3.0f);
            g.setColour (palette().textDim);
            g.drawText (text, box, juce::Justification::centred, false);
        }

        const float base = modulatedNorm (*d, *p, ui.processor.viewHit().input (*patch).sources);
        for (int i = 0; i < (int) env.points.size(); ++i)
        {
            const auto& q = env.points[(size_t) i];
            const auto centre = juce::Point<float> (xOf (delayMs + q.ms), yOf (q.offset));
            const bool lit = i == hover || ((drag == Drag::point || drag == Drag::group) && i == dragIndex);
            const float size = lit ? 13.0f : 10.0f;
            if (isChosen (i))
            {
                g.setColour (palette().text);
                g.fillEllipse (juce::Rectangle<float> (size + 7.0f, size + 7.0f).withCentre (centre));
            }
            g.setColour (colours::plot);
            g.fillEllipse (juce::Rectangle<float> (size + 3.0f, size + 3.0f).withCentre (centre));
            g.setColour (colours::edit.withAlpha (alpha));
            g.fillEllipse (juce::Rectangle<float> (size, size).withCentre (centre));
            if (! lit)
                continue;

            const float n = base + env.range * q.offset;
            const auto text = d->text (d->fromNorm (n)) + "  at " + juce::String (q.ms, q.ms < 100.0f ? 2 : 1) + " ms"
                            + (n > 1.0001f || n < -0.0001f ? "  (limit)" : "");
            const float w = juce::GlyphArrangement::getStringWidth (klaud::font (13.0f), text) + 16.0f;
            auto box = juce::Rectangle<float> (w, 24.0f).withCentre ({ centre.x, centre.y - 26.0f }).constrainedWithin (r.reduced (4.0f));
            if (box.expanded (2.0f).contains (centre))
                box.translate (0.0f, 42.0f);
            g.setColour (palette().panel);
            g.fillRoundedRectangle (box, 5.0f);
            g.setColour (palette().text);
            g.setFont (klaud::font (13.0f));
            g.drawText (text, box, juce::Justification::centred, false);
        }
        if (! env.on)
            hint ("Envelope is off");
    }

    void WaveEditor::drawCurve (juce::Graphics& g)
    {
        const auto& shape = drawn()->shape;
        g.setColour (juce::Colours::white.withAlpha (0.05f));
        for (float n : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
        {
            g.fillRect (curveX (n), curveY (1.0f), 1.0f, curveY (0.0f) - curveY (1.0f));
            g.fillRect (curveX (0.0f), curveY (n), curveX (1.0f) - curveX (0.0f), 1.0f);
        }
        g.setColour (juce::Colours::white.withAlpha (0.16f));
        g.drawLine (curveX (0.0f), curveY (0.0f), curveX (1.0f), curveY (1.0f), 1.0f);

        juce::Path line;
        line.startNewSubPath (curveX (0.0f), curveY (shape.front().x <= 0.0f ? shape.front().y : 0.0f));
        for (auto& p : shape)
            line.lineTo (curveX (p.x), curveY (p.y));
        line.lineTo (curveX (1.0f), curveY (shape.back().y));
        auto fill = line;
        fill.lineTo (curveX (1.0f), curveY (0.0f));
        fill.lineTo (curveX (0.0f), curveY (0.0f));
        fill.closeSubPath();
        g.setColour (colours::edit.withAlpha (0.1f));
        g.fillPath (fill);
        g.setColour (colours::edit);
        g.strokePath (line, juce::PathStrokeType (2.2f));
        for (int i = 0; i < (int) shape.size(); ++i)
        {
            const float size = i == hover || i == dragIndex ? 13.0f : 10.0f;
            const juce::Point<float> centre { curveX (shape[(size_t) i].x), curveY (shape[(size_t) i].y) };
            if (isChosen (i))
            {
                g.setColour (palette().text);
                g.fillEllipse (juce::Rectangle<float> (size + 7.0f, size + 7.0f).withCentre (centre));
                g.setColour (colours::plot);
                g.fillEllipse (juce::Rectangle<float> (size + 3.0f, size + 3.0f).withCentre (centre));
            }
            g.setColour (colours::edit);
            g.fillEllipse (juce::Rectangle<float> (size, size).withCentre (centre));
        }
        g.setColour (palette().textDim);
        g.setFont (klaud::font (12.0f));
        const auto r = curvePlot();
        g.drawText ("quiet in", juce::Rectangle<float> (r.getX() + inset, r.getBottom() + 2.0f, 80.0f, 14.0f), juce::Justification::centredLeft, false);
        g.drawText ("loud in", juce::Rectangle<float> (r.getRight() - inset - 80.0f, r.getBottom() + 2.0f, 80.0f, 14.0f), juce::Justification::centredRight, false);
    }

    //==============================================================================
    const std::array<WaveEditor::Band, 3>& WaveEditor::eqBands()
    {
        static const std::array<Band, 3> bands { { { "Low", eqP::lowFreq, eqP::lowGain }, { "Mid", eqP::midFreq, eqP::midGain }, { "High", eqP::highFreq, eqP::highGain } } };
        return bands;
    }

    juce::Point<float> WaveEditor::bandPosition (int band) const
    {
        const auto& b = eqBands()[(size_t) band];
        const auto* m = drawn();
        return eqPosition (m->params[(size_t) b.freq].value, m->params[(size_t) b.gain].value);
    }

    int WaveEditor::bandAt (juce::Point<float> at) const
    {
        int best = -1;
        float distance = 16.0f;
        for (int i = 0; i < 3; ++i)
            if (const float away = bandPosition (i).getDistanceFrom (at); away < distance)
            {
                distance = away;
                best = i;
            }
        return best;
    }

    void WaveEditor::setBand (int band, float hz, float gain, const juce::String& gesture)
    {
        ui.processor.edit ([=, id = ui.drawing] (Patch& p)
        {
            auto* m = p.find (id);
            if (m == nullptr)
                return;
            const auto& b = eqBands()[(size_t) band];
            const auto set = [m] (int i, float v) { const auto& d = m->def().params[(size_t) i]; m->params[(size_t) i].value = juce::jlimit (d.min, d.max, v); };
            set (b.freq, hz);
            set (b.gain, gain);
        }, gesture);
        refresh();
    }

    void WaveEditor::drawEq (juce::Graphics& g)
    {
        const auto r = curvePlot();
        const auto& m = *drawn();
        g.setFont (klaud::font (12.0f));
        for (int decade : { 10, 100, 1000, 10000 })
            for (int i = 1; i < 10; ++i)
            {
                const int hz = decade * i;
                if (hz < 20 || hz > 20000)
                    continue;
                const float x = curveX (eqX ((float) hz));
                g.setColour (juce::Colours::white.withAlpha (i == 1 ? 0.1f : 0.035f));
                g.fillRect (x, r.getY(), 1.0f, r.getHeight());
                if (i == 1 || hz == 20 || hz == 20000)
                {
                    g.setColour (palette().textDim);
                    g.drawText (hz >= 1000 ? juce::String (hz / 1000) + " kHz" : juce::String (hz) + " Hz",
                                juce::Rectangle<float> (60.0f, 14.0f).withCentre ({ juce::jlimit (r.getX() + 32.0f, r.getRight() - 32.0f, x), r.getBottom() + 9.0f }),
                                hz == 20 ? juce::Justification::centredLeft : hz == 20000 ? juce::Justification::centredRight : juce::Justification::centred, false);
                }
            }
        for (int gain : { -24, -12, 0, 12, 24 })
        {
            const float y = curveY (eqY ((float) gain));
            g.setColour (juce::Colours::white.withAlpha (gain == 0 ? 0.2f : 0.05f));
            g.fillRect (r.getX(), y, r.getWidth(), 1.0f);
            g.setColour (palette().textDim.withMultipliedAlpha (0.8f));
            g.drawText ((gain > 0 ? "+" : "") + juce::String (gain), juce::Rectangle<float> (r.getRight() - 40.0f, y - 14.0f, 34.0f, 13.0f), juce::Justification::centredRight, false);
        }

        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (r.toNearestInt());
            juce::Path line;
            const float left = curveX (0.0f), width = curveX (1.0f) - left, base = curveY (eqY (0.0f));
            for (float x = 0.0f; x <= width; x += 1.0f)
            {
                const juce::Point<float> q { left + x, curveY (eqY (eqResponse (m, eqHz (x / width)))) };
                x == 0.0f ? line.startNewSubPath (q) : line.lineTo (q);
            }
            auto fill = line;
            fill.lineTo (left + width, base);
            fill.lineTo (left, base);
            fill.closeSubPath();
            g.setColour (colours::edit.withAlpha (0.14f));
            g.fillPath (fill);
            g.setColour (colours::edit);
            g.strokePath (line, juce::PathStrokeType (2.2f, juce::PathStrokeType::curved));
        }

        for (int i = 0; i < 3; ++i)
        {
            const auto& b = eqBands()[(size_t) i];
            const auto at = bandPosition (i);
            const bool lit = i == hover || (drag == Drag::eqPoint && i == dragIndex);
            const float size = lit ? 16.0f : 13.0f;
            g.setColour (colours::plot);
            g.fillEllipse (juce::Rectangle<float> (size + 4.0f, size + 4.0f).withCentre (at));
            g.setColour (lit ? palette().text : colours::edit);
            g.fillEllipse (juce::Rectangle<float> (size, size).withCentre (at));

            // The name, and the numbers while the mouse is on it.
            juce::String text (b.name);
            if (lit)
            {
                text << "   " << m.def().params[(size_t) b.freq].text (m.params[(size_t) b.freq].value) << "   " << m.def().params[(size_t) b.gain].text (m.params[(size_t) b.gain].value);
                if (b.freq == eqP::midFreq)
                    text << "   Q " << m.def().params[(size_t) eqP::midQ].text (m.params[(size_t) eqP::midQ].value);
            }
            const auto font = klaud::font (13.0f, true);
            const float wide = juce::GlyphArrangement::getStringWidth (font, text) + 14.0f;
            // On the side away from the 0 dB line, so it doesn't cover the curve.
            const bool below = m.params[(size_t) b.gain].value < 0.0f ? at.y + 36.0f < r.getBottom() : at.y - 36.0f < r.getY();
            const float y = below ? at.y + 15.0f : at.y - 35.0f;
            const juce::Rectangle<float> label (juce::jlimit (r.getX() + 4.0f, std::max (r.getX() + 4.0f, r.getRight() - wide - 4.0f), at.x - wide * 0.5f), y, wide, 20.0f);
            if (lit)
            {
                g.setColour (palette().panel);
                g.fillRoundedRectangle (label, 4.0f);
            }
            g.setColour (lit ? palette().text : palette().textDim);
            g.setFont (font);
            g.drawText (text, label, juce::Justification::centred, false);
        }
    }

    //==============================================================================
    int WaveEditor::pointAt (juce::Point<float> at) const
    {
        const auto* p = param();
        if (p == nullptr || def() == nullptr || ! def()->envelope)
            return -1;
        int best = -1;
        float distance = 12.0f;
        for (int i = 0; i < (int) p->env.points.size(); ++i)
        {
            const auto& q = p->env.points[(size_t) i];
            const float away = juce::Point<float> (xOf (delayMs + q.ms), yOf (q.offset)).getDistanceFrom (at);
            if (away < distance)
            {
                distance = away;
                best = i;
            }
        }
        return best;
    }

    int WaveEditor::curvePointAt (juce::Point<float> at) const
    {
        const auto& shape = drawn()->shape;
        for (int i = 0; i < (int) shape.size(); ++i)
            if (juce::Point<float> (curveX (shape[(size_t) i].x), curveY (shape[(size_t) i].y)).getDistanceFrom (at) < 12.0f)
                return i;
        return -1;
    }

    void WaveEditor::editCurve (const std::function<void (std::vector<ShapePoint>&)>& f, const juce::String& gesture)
    {
        ui.processor.edit ([&, id = ui.drawing] (Patch& p) { if (auto* m = p.find (id)) f (m->shape); }, gesture);
        refresh();
    }

    //==============================================================================
    std::vector<juce::Point<float>> WaveEditor::pointValues() const
    {
        std::vector<juce::Point<float>> v;
        if (const auto* m = drawn())
            for (auto& q : m->shape)
                v.emplace_back (q.x, q.y);
        else if (const auto* p = param(); p != nullptr && def() != nullptr && def()->envelope)
            for (auto& q : p->env.points)
                v.emplace_back (q.ms, q.offset);
        return v;
    }

    std::vector<juce::Point<float>> WaveEditor::pointsOnScreen() const
    {
        auto v = pointValues();
        for (auto& q : v)
            q = drawn() != nullptr ? juce::Point<float> (curveX (q.x), curveY (q.y)) : juce::Point<float> (xOf (delayMs + q.x), yOf (q.y));
        return v;
    }

    void WaveEditor::setPointValues (const std::vector<juce::Point<float>>& v)
    {
        if (drawn() != nullptr)
            editCurve ([&] (auto& s)
            {
                for (size_t i = 0; i < std::min (s.size(), v.size()); ++i)
                    s[i] = { v[i].x, v[i].y };
            }, "points");
        else
            ui.change (ui.selected, [&] (Param& q)
            {
                for (size_t i = 0; i < std::min (q.env.points.size(), v.size()); ++i)
                {
                    q.env.points[i].ms = v[i].x;
                    q.env.points[i].offset = v[i].y;
                }
            }, "points");
        refresh();
    }

    void WaveEditor::removePoints (const std::vector<bool>& which)
    {
        const auto removeFrom = [&] (auto& list)
        {
            for (size_t i = list.size(); i-- > 0;)
                if (i < which.size() && which[i])
                    list.erase (list.begin() + (int) i);
        };
        if (const auto* m = drawn())
        {
            if ((int) m->shape.size() - (int) std::count (which.begin(), which.end(), true) >= 2)   // a curve needs two
                editCurve (removeFrom, {});
        }
        else
            ui.change (ui.selected, [&] (Param& q)
            {
                removeFrom (q.env.points);
                if (q.env.points.empty())
                    q.env = {};
            });
        hover = -1;
        refresh();
    }

    bool WaveEditor::deleteSelected()
    {
        if (numSelected() == 0)
            return false;
        removePoints (chosen);
        return true;
    }

    // Every selected point moves by the same amount, as far as the edges and the points left out allow.
    void WaveEditor::dragGroup (const juce::MouseEvent& e)
    {
        if (dragIndex < 0 || dragIndex >= (int) groupStart.size() || chosen.size() != groupStart.size())
            return;
        const bool curve = drawn() != nullptr;
        const auto grabbed = groupStart[(size_t) dragIndex];
        const float unbounded = std::numeric_limits<float>::max(), bottom = curve ? 0.0f : -1.0f;
        float dx, dy;
        if (curve)
        {
            const auto r = curvePlot().reduced (inset, 12.0f);
            dx = (float) e.getDistanceFromDragStartX() / r.getWidth();
            dy = (float) -e.getDistanceFromDragStartY() / r.getHeight();
        }
        else
        {
            dx = (float) (msAt (e.position.x) - msAt (e.position.x - (float) e.getDistanceFromDragStartX()));
            const float to = grabbed.y + offsetAt (yOf (0.0f) + (float) e.getDistanceFromDragStartY());
            dy = snapped (juce::jlimit (-1.0f, 1.0f, to), e.mods) - grabbed.y;
        }

        float left = -unbounded, right = unbounded, down = -unbounded, up = unbounded;
        const int n = (int) groupStart.size();
        for (int i = 0; i < n; ++i)
        {
            if (! isChosen (i))
                continue;
            const auto q = groupStart[(size_t) i];
            const float low = i > 0 ? (isChosen (i - 1) ? -unbounded : groupStart[(size_t) i - 1].x) : 0.0f;
            const float high = i + 1 < n ? (isChosen (i + 1) ? unbounded : groupStart[(size_t) i + 1].x) : curve ? 1.0f : unbounded;
            left = std::max (left, low == -unbounded ? low : low - q.x);
            right = std::min (right, high == unbounded ? high : high - q.x);
            down = std::max (down, bottom - q.y);
            up = std::min (up, 1.0f - q.y);
        }
        dx = juce::jlimit (left, std::max (left, right), dx);
        dy = juce::jlimit (down, std::max (down, up), dy);
        auto next = groupStart;
        for (int i = 0; i < n; ++i)
            if (isChosen (i))
                next[(size_t) i] += { dx, dy };
        setPointValues (next);
    }

    void WaveEditor::drawMarquee (juce::Graphics& g)
    {
        if (! moved)
            return;
        const auto box = juce::Rectangle<float> (marqueeFrom, marqueeTo).getIntersection (drawn() != nullptr ? curvePlot() : plot());
        g.setColour (colours::edit.withAlpha (0.16f));
        g.fillRect (box);
        g.setColour (colours::edit);
        g.drawRect (box, 1.0f);
    }

    void WaveEditor::mouseMove (const juce::MouseEvent& e)
    {
        const int now = isEq() ? bandAt (e.position) : drawn() != nullptr ? curvePointAt (e.position) : pointAt (e.position);
        const auto h = handleAt (e.position);
        if (now != hover || h != hoverHandle)
        {
            hover = now;
            hoverHandle = h;
            repaint();
        }
        setMouseCursor (h == Handle::decay || h == Handle::loopBar ? juce::MouseCursor::DraggingHandCursor
                      : h != Handle::none ? juce::MouseCursor::LeftRightResizeCursor
                      : ! (drawn() != nullptr ? curvePlot() : plot()).contains (e.position) ? juce::MouseCursor::NormalCursor
                      : now >= 0 ? juce::MouseCursor::DraggingHandCursor
                      : isEq() ? juce::MouseCursor::NormalCursor
                      : drawn() == nullptr && e.mods.isCtrlDown() && ui.layer >= 0 ? juce::MouseCursor::LeftRightResizeCursor
                      : drawn() == nullptr && e.mods.isAltDown() ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::CrosshairCursor);
    }

    void WaveEditor::mouseExit (const juce::MouseEvent&)
    {
        hover = -1;
        hoverHandle = Handle::none;
        repaint();
    }

    void WaveEditor::mouseDown (const juce::MouseEvent& e)
    {
        drag = Drag::none;
        dragIndex = -1;
        moved = false;
        ui.processor.endGesture();

        if (e.mods.isMiddleButtonDown())
        {
            if (! patch->layers.empty() && e.position.x >= plot().getX())
            {
                drag = Drag::pan;
                dragViewStart = viewStart;
                setMouseCursor (juce::MouseCursor::DraggingHandCursor);
            }
            return;
        }
        // Right button: a click removes a point, a drag frames several. Which one it is shows when it is let go.
        const auto startMarquee = [&] (int hit)
        {
            drag = Drag::marquee;
            dragIndex = hit;
            marqueeFrom = marqueeTo = e.position;
        };
        // Left button with a selection: on one of its points it moves them all, anywhere else it lets go of them.
        const auto usesSelection = [&] (int hit)
        {
            if (numSelected() == 0)
                return false;
            if (isChosen (hit))
            {
                drag = Drag::group;
                dragIndex = hit;
                groupStart = pointValues();
                return true;
            }
            std::fill (chosen.begin(), chosen.end(), false);
            repaint();
            return hit < 0;
        };

        if (isEq())
        {
            const int band = curvePlot().contains (e.position) ? bandAt (e.position) : -1;
            if (band < 0)
                return;
            const auto& b = eqBands()[(size_t) band];
            const float hz = drawn()->params[(size_t) b.freq].value;
            if (e.mods.isPopupMenu())
            {
                setBand (band, hz, 0.0f, {});
                return;
            }
            drag = Drag::eqPoint;
            dragIndex = band;
            dragStartValue = eqX (hz);
            dragStartGain = drawn()->params[(size_t) b.gain].value;
            repaint();
            return;
        }

        if (drawn() != nullptr)
        {
            if (! curvePlot().contains (e.position))
                return;
            const int hit = curvePointAt (e.position);
            if (e.mods.isPopupMenu())
            {
                startMarquee (hit);
                return;
            }
            if (usesSelection (hit))
                return;
            drag = Drag::curvePoint;
            dragIndex = hit;
            if (hit < 0)
                editCurve ([this, at = curveAt (e.position)] (auto& s)
                {
                    const auto place = std::find_if (s.begin(), s.end(), [&] (auto& q) { return q.x > at.x; });
                    dragIndex = (int) std::distance (s.begin(), place);
                    s.insert (place, at);
                }, "shape");
            return;
        }

        if (patch->layers.empty())
        {
            ui.chooseFile (-1);
            return;
        }

        handle = handleAt (e.position);
        if (handle != Handle::none)
        {
            if (e.mods.isPopupMenu() && curveOf (handle) < 0)
                return;
            drag = e.mods.isPopupMenu() ? Drag::handleBend : Drag::handle;
            dragStartValue = drag == Drag::handleBend ? sampleValue (curveOf (handle))
                                                      : (float) trimmedBefore();
            dragViewStart = viewStart;
            if (loops())
            {
                dragLoopFrom = loopFrom();
                dragLoopLength = std::min (loopFileMs(), playedMs() - dragLoopFrom);
            }
            return;
        }
        if (! plot().contains (e.position))
            return;

        if (e.mods.isCtrlDown() && ! e.mods.isPopupMenu())
        {
            if (ui.layer >= 0)
            {
                drag = Drag::delay;
                dragStartValue = sampleValue (sampleP::delay);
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
            startMarquee (hit);
            return;
        }

        const float ms = (float) std::max (0.0, msAt (e.position.x) - delayMs);
        if (e.mods.isAltDown() && hit < 0)
        {
            for (int i = 0; i + 1 < (int) p->env.points.size(); ++i)
                if (ms >= p->env.points[(size_t) i].ms && ms < p->env.points[(size_t) i + 1].ms)
                {
                    drag = Drag::bend;
                    dragIndex = i;
                    dragStartValue = p->env.points[(size_t) i].curve;
                }
            return;
        }

        if (usesSelection (hit))
            return;

        drag = Drag::point;
        if (hit >= 0)
        {
            dragIndex = hit;
            return;
        }

        const float offset = snapped (offsetAt (e.position.y), e.mods);
        const float end = (float) std::max (contentMs() - delayMs, (double) ms + 1.0);
        ui.change (ui.selected, [&] (Param& q)
        {
            auto& points = q.env.points;
            if (points.empty())   // starts and ends on the knob's own value
            {
                points = { { 0.0f, 0.0f }, { end, 0.0f } };
                q.env.range = d->defaultRange();
            }
            const auto at = std::find_if (points.begin(), points.end(), [ms] (auto& o) { return o.ms > ms; });
            dragIndex = (int) std::distance (points.begin(), at);
            points.insert (at, { ms, offset });
            q.env.on = true;
        }, "point");
        refresh();
    }

    void WaveEditor::mouseDrag (const juce::MouseEvent& e)
    {
        moved = moved || e.getDistanceFromDragStart() > 2;
        const double perPixel = (viewEnd - viewStart) / plot().reduced (inset, 0.0f).getWidth();
        const double ms = msAt (e.position.x) - delayMs;

        switch (drag)
        {
            case Drag::none:
                return;

            case Drag::pan:
            {
                const double span = viewEnd - viewStart;
                viewStart = dragViewStart - e.getDistanceFromDragStartX() * perPixel;
                viewEnd = viewStart + span;
                limitView();
                keepZoom();
                repaint();
                return;
            }

            case Drag::marquee:
            {
                marqueeTo = e.position;
                if (moved)
                {
                    const auto box = juce::Rectangle<float> (marqueeFrom, marqueeTo).expanded (1.0f);
                    const auto at = pointsOnScreen();
                    chosen.assign (at.size(), false);
                    for (size_t i = 0; i < at.size(); ++i)
                        chosen[i] = box.contains (at[i]);
                }
                repaint();
                return;
            }

            case Drag::group:
                dragGroup (e);
                return;

            case Drag::eqPoint:
            {
                if (! isEq() || ! moved)
                    return;
                const float x = dragStartValue + (float) e.getDistanceFromDragStartX() / (curveX (1.0f) - curveX (0.0f));
                const float perDb = curveY (eqY (0.0f)) - curveY (eqY (1.0f));
                float gain = dragStartGain - (float) e.getDistanceFromDragStartY() / perDb;
                if (e.mods.isShiftDown() || std::abs (gain) < 0.25f)   // 0 dB is easy to hit
                    gain = std::round (gain);
                setBand (dragIndex, eqHz (x), gain, "eq");
                return;
            }

            case Drag::curvePoint:
            {
                auto at = curveAt (e.position);
                editCurve ([&] (auto& s)
                {
                    const auto i = (size_t) dragIndex;
                    if (i >= s.size()) return;
                    if (i > 0)            at.x = std::max (at.x, s[i - 1].x);
                    if (i + 1 < s.size()) at.x = std::min (at.x, s[i + 1].x);
                    s[i] = at;
                }, "shape");
                return;
            }

            case Drag::delay:
                setSample (sampleP::delay, dragStartValue + (float) (e.getDistanceFromDragStartX() * perPixel), "delay");
                return;

            case Drag::handleBend:
                setSample (curveOf (handle),
                           juce::jlimit (-1.0f, 1.0f, dragStartValue + (float) e.getDistanceFromDragStartY() * 0.012f), "fade shape");
                return;

            case Drag::handle:
            {
                const bool reversed = layer()->source.choices[sampleP::reverse] == 1;
                const double file = fileMs(), before = trimmedBefore(), shortest = std::min (1.0, file);
                if (handle == Handle::fadeIn)
                    setSample (sampleP::fadeIn, (float) juce::jlimit (0.0, whenTravelled (playedMs()), ms), "fade");
                else if (handle == Handle::fadeOut)
                    setSample (sampleP::fadeOut, (float) juce::jlimit (0.0, playedMs(), playedMs() - travelledAt (std::max (0.0, ms))), "fade");
                else if (handle == Handle::attack)
                    setSample (sampleP::attack, (float) ms, "attack");
                else if (handle == Handle::release)
                    setSample (sampleP::release, (float) (ms - gateMs()), "release");
                else if (handle == Handle::gate)
                {
                    ui.processor.gateMs = (float) juce::jlimit (1.0, 10000.0, ms + delayMs);
                    repaint();
                }
                else if (handle == Handle::decay)
                {
                    const auto r = plot().reduced (0.0f, 12.0f);
                    setSample (sampleP::decay, (float) ms - sampleValue (sampleP::attack), "decay");
                    setSample (sampleP::sustain, 100.0f * (r.getBottom() - e.position.y) / r.getHeight(), "decay");
                }
                else if (handle >= Handle::loopStart)
                {
                    if (! moved)
                        return;
                    // The file runs under the mouse at the speed it is played.
                    const double all = playedMs(), least = std::min (1.0, all), grabbed = ms - e.getDistanceFromDragStartX() * perPixel;
                    const double by = travelledAt (std::max (0.0, ms)) - travelledAt (std::max (0.0, grabbed));
                    if (handle == Handle::loopEnd)
                        setSample (sampleP::loopLength, (float) juce::jlimit (least, std::max (least, all - dragLoopFrom), dragLoopLength + by), "loop");
                    else if (handle == Handle::loopStart && ! synced())
                    {
                        const double from = juce::jlimit (0.0, std::max (0.0, dragLoopFrom + dragLoopLength - least), dragLoopFrom + by);
                        setLoop (from, dragLoopFrom + dragLoopLength - from, "loop");
                    }
                    else
                        setLoop (juce::jlimit (0.0, std::max (0.0, all - (synced() ? least : dragLoopLength)), dragLoopFrom + by), dragLoopLength, "loop");
                }
                else if (handle == Handle::end)
                {
                    const double stop = juce::jlimit (before + shortest, file, before + travelledAt (std::max (0.0, ms)));
                    const float percent = (float) (stop / file * 100.0);
                    setSample (reversed ? sampleP::start : sampleP::end, reversed ? 100.0f - percent : percent, "trim");
                }
                else
                {
                    // The file stays still on screen and the start moves over it.
                    const double stop = before + playedMs(), speed = constantSpeed;
                    const double startNow = juce::jlimit (0.0, stop - shortest, (double) dragStartValue + e.getDistanceFromDragStartX() * perPixel * speed);
                    const double span = viewEnd - viewStart;
                    const float percent = (float) (startNow / file * 100.0);
                    setSample (reversed ? sampleP::end : sampleP::start, reversed ? 100.0f - percent : percent, "trim");
                    viewStart = dragViewStart - (startNow - dragStartValue) / speed;
                    viewEnd = viewStart + span;
                    if (zooms.contains (zoomKey()))
                        keepZoom();
                }
                return;
            }

            case Drag::bend:
            case Drag::point:
                break;
        }

        const auto* p = param();
        if (p == nullptr || dragIndex < 0 || dragIndex >= (int) p->env.points.size())
            return;
        if (drag == Drag::bend)
        {
            const float direction = p->env.points[(size_t) dragIndex + 1].offset > p->env.points[(size_t) dragIndex].offset ? 1.0f : -1.0f;
            const float curve = juce::jlimit (-1.0f, 1.0f, dragStartValue + direction * (float) e.getDistanceFromDragStartY() * 0.006f);
            ui.change (ui.selected, [=, i = (size_t) dragIndex] (Param& q) { q.env.points[i].curve = curve; }, "curve");
        }
        else
        {
            const float offset = snapped (offsetAt (e.position.y), e.mods);
            float at = (float) std::max (0.0, ms);
            const auto& points = p->env.points;
            if (dragIndex > 0)
                at = std::max (at, points[(size_t) dragIndex - 1].ms);
            if (dragIndex + 1 < (int) points.size())
                at = std::min (at, points[(size_t) dragIndex + 1].ms);
            ui.change (ui.selected, [=, i = (size_t) dragIndex] (Param& q) { q.env.points[i].ms = at; q.env.points[i].offset = offset; }, "point");
        }
        refresh();
    }

    void WaveEditor::mouseUp (const juce::MouseEvent&)
    {
        ui.processor.endGesture();
        if (drag == Drag::pan)
            setMouseCursor (juce::MouseCursor::CrosshairCursor);
        if (drag == Drag::marquee && ! moved)
        {
            if (dragIndex >= 0)
            {
                // On a selected point: all of them. On another one: that one.
                auto which = std::vector<bool> (pointValues().size(), false);
                if (dragIndex < (int) which.size())
                    which[(size_t) dragIndex] = true;
                removePoints (isChosen (dragIndex) ? chosen : which);
            }
            else
                std::fill (chosen.begin(), chosen.end(), false);
        }
        if (drag == Drag::handleBend && ! moved)
        {
            const int p = curveOf (handle);
            juce::PopupMenu menu;
            menu.setLookAndFeel (&getLookAndFeel());
            for (const auto& [name, value] : { std::pair<const char*, float> { "Straight", 0.0f }, { "Soft", -0.35f }, { "Fast", -0.8f }, { "Slow", 0.35f }, { "Very slow", 0.8f } })
                menu.addItem (name, true, sampleValue (p) == value, [this, p, value] { setSample (p, value, ""); });
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition().withDeletionCheck (*this));
        }
        drag = Drag::none;
        dragIndex = -1;
        repaint();
    }

    void WaveEditor::mouseDoubleClick (const juce::MouseEvent& e)
    {
        if (isEq())
        {
            if (const int band = bandAt (e.position); band >= 0)
                setBand (band, drawn()->params[(size_t) eqBands()[(size_t) band].freq].value, 0.0f, {});
            return;
        }
        switch (handleAt (e.position))
        {
            case Handle::fadeIn:  setSample (sampleP::fadeIn, 0.0f, ""); break;
            case Handle::fadeOut: setSample (sampleP::fadeOut, 0.0f, ""); break;
            case Handle::start:
            case Handle::end:     setSample (sampleP::start, 0.0f, "whole file"); setSample (sampleP::end, 100.0f, "whole file"); ui.processor.endGesture(); fit(); break;
            case Handle::attack:  setSample (sampleP::attack, 0.0f, ""); break;
            case Handle::decay:   setSample (sampleP::sustain, 100.0f, ""); break;
            case Handle::release: setSample (sampleP::release, defOf (ModuleType::sample).params[sampleP::release].def, ""); break;
            case Handle::gate:    ui.processor.gateMs = 250.0f; repaint(); break;
            case Handle::loopStart: case Handle::loopEnd: case Handle::loopBar:   // all of it
                setLoop (0.0, playedMs(), "whole loop");
                ui.processor.endGesture();
                break;
            case Handle::none:    break;
        }
    }

    void WaveEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        if (isEq() && curvePlot().contains (e.position))
        {
            const auto& d = drawn()->def().params[(size_t) eqP::midQ];
            const float q = d.fromNorm (d.toNorm (drawn()->params[(size_t) eqP::midQ].value) + wheel.deltaY * (e.mods.isShiftDown() ? 0.05f : 0.2f));
            ui.change ({ ui.drawing, eqP::midQ }, [q] (Param& p) { p.value = q; }, "eq width");
            refresh();
            return;
        }
        if (! plot().expanded (0.0f, stripHeight()).contains (e.position))
            return;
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
        keepZoom();
        fitPending = false;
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
