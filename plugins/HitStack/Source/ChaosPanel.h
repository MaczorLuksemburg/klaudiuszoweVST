#pragma once

#include "Components.h"

namespace hs::ui
{
    // Below the waveform while it is open (a click on a Chaos tile): the eight variants with their two values each on the
    // left, the sequence that chooses between them on the right, 32 bars to a page.
    class ChaosPanel : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        static constexpr int height = 158;

        explicit ChaosPanel (UiState&);
        void refresh();                    // patch changed
        void follow();                     // on every frame: where the song is

        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseMove (const juce::MouseEvent&) override;
        void mouseExit (const juce::MouseEvent&) override;

        // For tests: where things are on screen.
        juce::Point<float> stepPosition (int column, int variant) const;
        juce::Point<float> valuePosition (int variant, int source, float value) const;
        juce::Point<float> numberPosition (int variant) const { return cell (variant).withHeight (numberHeight).getCentre(); }
        int shownPage() const { return page; }
        void showPage (int);

    private:
        static constexpr float numberHeight = 20.0f;
        enum class Part { none, number, value, step };
        struct Place { Part part = Part::none; int index = -1, source = 0; bool operator== (const Place&) const = default; };

        Place placeAt (juce::Point<float>) const;
        juce::Rectangle<float> cell (int variant) const;
        juce::Rectangle<float> valueBar (int variant, int source) const;
        juce::Rectangle<float> stepsArea() const;
        juce::Rectangle<float> column (int) const;
        int variantAt (float y) const;
        void setStep (int column, int variant);
        void paintVariants (juce::Graphics&);
        void paintSteps (juce::Graphics&);

        UiState& ui;
        PatchPtr patch;
        juce::OwnedArray<juce::TextButton> pageButtons;
        juce::ComboBox pages, rate;
        juce::TextButton followSong { "Follow" }, newSteps { "New" }, newValues { "New" }, close { "x" };
        int page = 0, seenStep = -2, seenHits = -1, lastColumn = -1;
        juce::uint32 lit = 0;              // when the last hit came
        Place hover, dragged;
        bool used = false;
    };
}
