#pragma once

#include "Components.h"

namespace hs::ui
{
    // One line below the waveform while it is open (the Loop button of the Sample block): how the current layer goes round.
    // The values are the usual boxes, so they take envelopes and modulation like any other.
    class LoopPanel : public juce::Component
    {
    public:
        static constexpr int height = 52;

        explicit LoopPanel (UiState&);
        void refresh();   // patch or layer changed
        void paint (juce::Graphics&) override;
        void resized() override;

        klaud::ChoiceButtons mode;
        juce::TextButton seam { "Find seam" }, close { "x" };
        juce::Component* field (int param) const;   // tests

    private:
        void remake();

        UiState& ui;
        juce::uint32 shown = 0;    // the Sample block the boxes belong to
        std::vector<std::unique_ptr<FieldControl>> fields;
        std::unique_ptr<ChoiceField> sync;
        juce::String first, second;
    };
}
