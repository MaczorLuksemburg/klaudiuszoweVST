#pragma once

#include "Components.h"

namespace hs::ui
{
    // The big display. Usually the waveform with the selected control's envelope on top: the original stays put, the
    // rendered sound follows every change, and the envelope stays exactly where it was drawn, whatever the knob does
    // (its middle line is the knob). The strip above holds the trim handles and those of the level: the two fades, or the
    // ADSR and the end of the example note (dashed line). A layer that loops has a lane of its own below them: the bar is the
    // loop, its later rounds follow fainter. While a block's curve is being
    // drawn (UiState::drawing), the curve takes the left part and the sound it makes stays in view next to it. An EQ
    // opens there as its response with a point for each band.
    class WaveEditor : public juce::Component, public juce::FileDragAndDropTarget, public juce::SettableTooltipClient
    {
    public:
        explicit WaveEditor (UiState&);

        void refresh();                    // patch or selection changed
        void previewChanged();
        void setView (int v) { view = v; repaint(); }
        void fitSoon();                    // the whole sound, as soon as its length is known
        void fit();
        void refit() { fitPending = fitPending || ! zooms.contains (zoomKey()); }   // unless it was zoomed by hand
        // Each layer keeps the part of it that was zoomed into, until the whole sound is asked for again.
        void showLayer();                  // the layer has changed: what was last seen of it
        const std::map<juce::uint32, EditorView::Zoom>& keptZooms() const { return zooms; }
        void setZooms (std::map<juce::uint32, EditorView::Zoom> z) { zooms = std::move (z); showLayer(); }
        bool deleteSelected();             // false = nothing was selected
        int numSelected() const { return (int) std::count (chosen.begin(), chosen.end(), true); }
        double visibleMs() const { return fitPending ? 1000.0 : viewEnd - delayMs; }   // of the sound, from its start

        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;
        void mouseMove (const juce::MouseEvent&) override;
        void mouseExit (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        bool isInterestedInFileDrag (const juce::StringArray&) override;
        void fileDragEnter (const juce::StringArray&, int, int) override { dropping = true; repaint(); }
        void fileDragExit (const juce::StringArray&) override            { dropping = false; repaint(); }
        void filesDropped (const juce::StringArray&, int, int) override;

        enum class Handle { none, start, end, fadeIn, fadeOut, attack, decay, release, gate, loopStart, loopEnd, loopBar };

        // For tests: where things are on screen.
        juce::Point<float> pointPosition (double ms, float offset) const { return { xOf (ms + delayMs), yOf (offset) }; }
        juce::Point<float> handlePosition (Handle h) const { return handleArea (h).getCentre(); }
        juce::Point<float> curvePosition (float x, float y) const { return { curveX (x), curveY (y) }; }
        juce::Point<float> eqPosition (float hz, float gain) const { return { curveX (eqX (hz)), curveY (eqY (gain)) }; }

    private:
        enum class Drag { none, point, bend, delay, handle, handleBend, curvePoint, eqPoint, pan, marquee, group };
        static constexpr float inset = 10.0f, trimHeight = 18.0f, laneHeight = 14.0f, axisHeight = 17.0f;

        bool loops() const { const auto* l = layer(); return l != nullptr && l->sample != nullptr && l->loops(); }
        bool synced() const { return layer()->source.choices[sampleP::loopSync] != 0; }
        float stripHeight() const { return trimHeight + (loops() && drawn() == nullptr ? laneHeight : 0.0f); }
        juce::Rectangle<float> whole() const { return getLocalBounds().toFloat().withTrimmedTop (stripHeight()).withTrimmedBottom (axisHeight); }
        juce::Rectangle<float> curvePlot() const { return whole().withWidth (whole().getHeight() * (isEq() ? 1.9f : 1.5f)); }   // while drawing
        juce::Rectangle<float> plot() const { return drawn() != nullptr ? whole().withLeft (curvePlot().getRight() + 8.0f) : whole(); }
        float xOf (double ms) const;
        double msAt (float x) const;
        float yOf (float offset) const;        // envelope offset -1..1
        float offsetAt (float y) const;
        float curveX (float x) const;          // drawn curve, 0..1 both ways
        float curveY (float y) const;
        ShapePoint curveAt (juce::Point<float>) const;

        const ParamDef* def() const;
        const Param* param() const;
        const Layer* layer() const;
        const Module* drawn() const;

        // An EQ's curve: frequency 20 Hz - 20 kHz over 0..1, 0 dB in the middle.
        struct Band { const char* name; int freq, gain; };
        static const std::array<Band, 3>& eqBands();
        bool isEq() const { const auto* m = drawn(); return m != nullptr && m->type == ModuleType::eq; }
        static float eqX (float hz)   { return std::log (hz / 20.0f) / std::log (1000.0f); }
        static float eqHz (float x)   { return 20.0f * std::pow (1000.0f, x); }
        static float eqY (float gain) { return 0.5f + gain / 56.0f; }
        juce::Point<float> bandPosition (int band) const;
        int bandAt (juce::Point<float>) const;
        void setBand (int band, float hz, float gain, const juce::String& gesture);
        void drawEq (juce::Graphics&);
        int pointAt (juce::Point<float>) const;
        int curvePointAt (juce::Point<float>) const;
        Handle handleAt (juce::Point<float>) const;
        juce::Rectangle<float> handleArea (Handle) const;
        void limitView();
        void keepZoom();                    // after the view was moved by hand
        juce::uint32 zoomKey() const;       // of the current layer
        double contentMs() const;
        double gridStep() const;
        float snapped (float offset, const juce::ModifierKeys&) const;   // Shift: whole units. Near the knob's own value: that. Alt: free

        // The file and the sound you hear run at different speeds when the pitch changes. "Travelled" is how much of
        // the file (in its own ms) has been played at a moment of the sound.
        void measureSpeed();
        double travelledAt (double ms) const;
        double whenTravelled (double fileMs) const;
        double fileMs() const, trimmedBefore() const, playedMs() const;   // in the file's own ms
        ParamRef sampleParam (int p) const;
        void setSample (int p, float value, const char* gesture);
        float sampleValue (int p) const;

        void drawWave (juce::Graphics&, const float* left, const float* right, const Peaks&, int length, double samplesPerMs, double startMs, juce::Colour, bool reversed);
        void drawStrip (juce::Graphics&);
        void drawFades (juce::Graphics&);
        void drawGate (juce::Graphics&);
        void drawLane (juce::Graphics&);
        // The loop: where it begins, in ms of the file from the start point on, and on the time axis (from the layer's start).
        double loopFrom() const, loopFileMs() const, loopStartMs() const, loopEndMs() const;
        void setLoop (double from, double length, const char* gesture);
        const std::vector<TimeMap::Turn>* turns() const;          // of the picture, null = it has none
        double turnMs (const TimeMap::Turn&) const;
        void drawAdsr (juce::Graphics&);
        void drawHandleValue (juce::Graphics&);                   // next to the handle under the mouse
        bool usesKey() const { const auto* l = layer(); return l != nullptr && l->source.choices[sampleP::amp] == 1; }
        Adsr adsr() const;                                        // in ms
        double gateMs() const { return std::max (0.0, ui.processor.viewGate() - delayMs); }   // from the layer's start
        std::vector<Handle> handles() const;                      // the ones in use, topmost first
        static int curveOf (Handle);                              // the shape a right-drag bends, -1 = none
        void drawEnvelope (juce::Graphics&);
        void drawCurve (juce::Graphics&);

        // Points of the envelope, or of the curve while drawing one, in the same terms: right-dragging a frame around
        // some of them selects them, and from then on they move together.
        std::vector<juce::Point<float>> pointsOnScreen() const;
        std::vector<juce::Point<float>> pointValues() const;      // ms and offset, or x and y
        void setPointValues (const std::vector<juce::Point<float>>&);
        void removePoints (const std::vector<bool>&);
        bool isChosen (int i) const { return i >= 0 && i < (int) chosen.size() && chosen[(size_t) i]; }
        void dragGroup (const juce::MouseEvent&);
        void drawMarquee (juce::Graphics&);

        void editCurve (const std::function<void (std::vector<ShapePoint>&)>&, const juce::String& gesture);

        UiState& ui;
        PatchPtr patch;
        double delayMs = 0.0, viewStart = 0.0, viewEnd = 500.0;
        std::vector<double> travelled;         // every speedStep ms; empty = constant speed
        double speedStep = 0.5, constantSpeed = 1.0;
        std::map<juce::uint32, EditorView::Zoom> zooms;
        bool fitPending = true, checkPending = false, dropping = false;
        int view = 0;

        Drag drag = Drag::none;
        Handle handle = Handle::none, hoverHandle = Handle::none;
        int dragIndex = -1, hover = -1;
        float dragStartValue = 0.0f, dragStartGain = 0.0f;
        double dragLoopFrom = 0.0, dragLoopLength = 0.0;
        double dragViewStart = 0.0;
        bool moved = false;

        std::vector<bool> chosen;              // selected points, by index
        ParamRef chosenOf;
        juce::uint32 chosenDrawing = 0;
        std::vector<juce::Point<float>> groupStart;
        juce::Point<float> marqueeFrom, marqueeTo;
    };
}
