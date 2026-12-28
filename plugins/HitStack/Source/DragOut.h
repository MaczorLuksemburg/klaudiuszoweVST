#pragma once

#include "Components.h"

namespace hs::ui
{
    // The finished sound as a WAV to drag into the DAW (or a folder): what the Play button plays, all layers and the sum,
    // macros where they are now, 32-bit float at the project's rate. Rendering starts when the mouse goes down, the
    // file is written when it is dragged off. DAWs keep pointing at that file, so it goes to a folder that stays.
    class DragOut : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
    {
    public:
        explicit DragOut (UiState&);
        ~DragOut() override;

        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

        static juce::File folder();
        // Renders if needed, waits for it, writes the file. An invalid file = nothing to export, or it can't be written.
        juce::File makeFile (const juce::File& where) { const auto f = makeFiles (where, false); return f.isEmpty() ? juce::File() : f[0]; }
        juce::Array<juce::File> makeFiles (const juce::File& where, bool allVariants);

        std::function<void (const juce::StringArray&)> dragFiles;   // tests replace the real drag

    private:
        struct Job
        {
            PatchPtr patch;
            std::vector<HitKey> hits;            // one, or all chaos variants
            double gate = -1.0, rate = 48000.0;
            float gain = 0.0f, velocity = 0.0f;
            std::atomic<bool> abort { false }, done { false };
            std::vector<juce::AudioBuffer<float>> audio;
            juce::Array<juce::File> files;       // where they have been written
            bool silent() const { return std::all_of (audio.begin(), audio.end(), [] (auto& a) { return a.getNumSamples() == 0; }); }
            bool sameAs (const Job& o) const;
        };

        void render (bool allVariants);
        bool hasVariants() const;
        void timerCallback() override;
        void showMenu();
        void say (const juce::String&);
        static bool write (const juce::AudioBuffer<float>&, double rate, const juce::File&);

        UiState& ui;
        std::shared_ptr<Job> job;
        juce::ThreadPool pool { juce::ThreadPoolOptions().withNumberOfThreads (1).withThreadName ("HitStack WAV") };
        std::unique_ptr<juce::FileChooser> chooser;
        bool wanted = false, dragging = false;
    };
}
