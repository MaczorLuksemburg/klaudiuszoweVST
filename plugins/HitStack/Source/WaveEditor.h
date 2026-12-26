#pragma once

#include "Components.h"

namespace hs::ui
{
    // The waveform with the selected knob's envelope on top. The original stays put, the rendered sound follows
    // every change. Times are those of the sound you hear, counted from the start of the layer.
    class WaveEditor : public juce::Component, public juce::FileDragAndDropTarget, public juce::SettableTooltipClient
    {
    public:
        explicit WaveEditor (UiState&);

        void refresh();                    // patch or selection changed
        void setPreview (PreviewPtr);
        void fitSoon() { fitPending = true; }

        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseMove (const juce::MouseEvent&) override;
        void mouseExit (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        bool isInterestedInFileDrag (const juce::StringArray&) override;
        void fileDragEnter (const juce::StringArray&, int, int) override { dropping = true; repaint(); }
        void fileDragExit (const juce::StringArray&) override            { dropping = false; repaint(); }
        void filesDropped (const juce::StringArray&, int, int) override;

        // For tests: where an envelope point is on screen.
        juce::Point<float> pointPosition (double ms, float norm) const { return { xOf (ms + delayMs), yOf (norm) }; }

    private:
        enum class Drag { none, point, curve, delay };

        static constexpr float inset = 8.0f;
        juce::Rectangle<float> plot() const { return getLocalBounds().toFloat().withTrimmedTop (30.0f).withTrimmedBottom (17.0f).reduced (1.0f, 0.0f); }
        float xOf (double ms) const;
        double msAt (float x) const;
        float yOf (float norm) const;
        float normAt (float y) const;
        const ParamDef* def() const;
        const Param* param() const;
        float baseNorm() const;            // knob plus modulation
        float usableDepth() const;
        int pointAt (juce::Point<float>) const;
        void fit();
        void limitView();
        double contentMs() const;
        double gridStep() const;
        void drawWave (juce::Graphics&, const float* left, const float* right, int length, double samplesPerMs, double startMs, juce::Colour);
        void drawEnvelope (juce::Graphics&);
        float snap (float norm, bool on) const;

        UiState& ui;
        PatchPtr patch;
        PreviewPtr preview;
        ParamRef ref;
        double delayMs = 0.0, viewStart = 0.0, viewEnd = 500.0;
        bool fitPending = true, dropping = false;

        Drag drag = Drag::none;
        int dragIndex = -1, hover = -1;
        float dragStartValue = 0.0f;

        klaud::ChoiceButtons viewChoice;   // both, original, wet
        juce::TextButton fitButton { "Fit" };
    };
}
