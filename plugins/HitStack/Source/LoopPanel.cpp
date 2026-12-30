#include "LoopPanel.h"

namespace hs::ui
{
    namespace { constexpr int shownParams[] { sampleP::loopStart, sampleP::loopLength, sampleP::loopFade, sampleP::loopRepeats }; }

    LoopPanel::LoopPanel (UiState& s) : ui (s)
    {
        mode.setOptions ({ "Off", "Sustain", "Loop" });
        mode.setColour (juce::TextButton::buttonOnColourId, colours::wave);
        mode.setTooltip ("Sustain: only the sample goes round, envelopes and effects run on once.\n"
                         "Loop: the envelopes of this layer start over with every round. Reverbs and delays ring on in both");
        mode.onChange = [this] (int m) { ui.setLoop ((LoopMode) m); };
        seam.setTooltip ("Moves the end of the loop a little (with Sync: its start), to where the turn is least noticeable");
        seam.onClick = [this]
        {
            const double bpm = ui.processor.viewHit().input (*ui.processor.getPatch()).bpm;
            ui.processor.edit ([=, l = ui.layer] (Patch& p) { p.layers[(size_t) l].findSeam (bpm); });
        };
        close.setTooltip ("Close (Esc). The loop stays on");
        close.onClick = [this] { ui.openLoop (false); };
        for (auto* c : std::initializer_list<juce::Component*> { &mode, &seam, &close })
            addAndMakeVisible (c);
    }

    void LoopPanel::remake()
    {
        const auto& def = defOf (ModuleType::sample);
        fields.clear();
        for (int p : shownParams)
        {
            fields.push_back (std::make_unique<FieldControl> (ui, ParamRef { shown, p }, def.params[(size_t) p]));
            addAndMakeVisible (*fields.back());
        }
        sync = std::make_unique<ChoiceField> (ui, shown, sampleP::loopSync, def.choices[sampleP::loopSync]);
        sync->setTooltip ("One round in note values, exactly in time with the song. Free: as long as Loop length says");
        addAndMakeVisible (*sync);
        sendLookAndFeelChange();
        resized();
    }

    juce::Component* LoopPanel::field (int param) const
    {
        for (size_t i = 0; i < fields.size(); ++i)
            if (shownParams[i] == param)
                return fields[i].get();
        return nullptr;
    }

    void LoopPanel::refresh()
    {
        const auto patch = ui.processor.getPatch();
        if (ui.layer < 0 || ui.layer >= (int) patch->layers.size())
            return;
        const auto& l = patch->layers[(size_t) ui.layer];
        if (std::exchange (shown, l.source.id) != l.source.id)
            remake();
        const int now = l.source.choices[sampleP::loop], rounds = juce::roundToInt (l.source.params[sampleP::loopRepeats].value);
        const bool wave = l.sample != nullptr && l.sample->wave != Wave::none, synced = l.source.choices[sampleP::loopSync] != 0;
        mode.setSelected (now);
        for (size_t i = 0; i < fields.size(); ++i)
        {
            const auto& p = l.source.params[(size_t) shownParams[i]];
            const bool moves = p.env.active() || std::any_of (p.mod.begin(), p.mod.end(), [] (float m) { return m != 0.0f; });   // that works with Sync too
            fields[i]->refresh (p);
            fields[i]->setAlpha (now == loopOff || (shownParams[i] == sampleP::loopLength && synced && ! moves) || (shownParams[i] == sampleP::loopFade && wave) ? 0.45f : 1.0f);
        }
        sync->refresh (l.source.choices[sampleP::loopSync]);
        sync->setAlpha (now == loopOff ? 0.45f : 1.0f);
        seam.setEnabled (now != loopOff && ! wave);

        first = now == loopOff ? "The layer plays through once." : now == loopSustain ? "Only the sample goes round, envelopes run once." : "Envelopes start over with every round.";
        second = now == loopOff ? juce::String()
               : l.source.choices[sampleP::amp] == 1 ? (rounds == 0 ? "Until the ADSR's release is over." : "The ADSR stays with the key.")
               : rounds == 0 ? "Let go: the rest of the sample plays." : "Then the rest of the sample plays.";
        repaint();
    }

    void LoopPanel::paint (juce::Graphics& g)
    {
        const auto& pal = palette();
        g.setColour (pal.panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
        g.setColour (colours::wave);
        g.setFont (klaud::font (14.5f, true));
        g.drawText ("Loop", 12, 0, 50, height, juce::Justification::centredLeft, false);
        g.setColour (pal.textDim);
        g.setFont (klaud::font (13.0f));
        const auto text = juce::Rectangle<int>::leftTopRightBottom (seam.getRight() + 16, 9, close.getX() - 8, height - 9);
        if (second.isEmpty())
            g.drawText (first, text, juce::Justification::centredLeft, true);
        else
        {
            g.drawText (first, text.withHeight (17), juce::Justification::centredLeft, true);
            g.drawText (second, text.withTrimmedTop (17), juce::Justification::centredLeft, true);
        }
    }

    void LoopPanel::resized()
    {
        auto r = getLocalBounds().reduced (10, 9);
        close.setBounds (r.removeFromRight (22).withSizeKeepingCentre (22, 22));
        r.removeFromLeft (46);
        mode.setBounds (r.removeFromLeft (210).withSizeKeepingCentre (210, 24));
        r.removeFromLeft (14);
        const auto place = [&r] (juce::Component* c, int width)
        {
            if (c != nullptr)
                c->setBounds (r.removeFromLeft (width));
            r.removeFromLeft (5);
        };
        place (field (sampleP::loopStart), 104);
        place (field (sampleP::loopLength), 104);
        place (sync.get(), 92);
        place (field (sampleP::loopRepeats), 92);
        place (field (sampleP::loopFade), 104);
        r.removeFromLeft (5);
        seam.setBounds (r.removeFromLeft (84).withSizeKeepingCentre (84, 24));
    }
}
