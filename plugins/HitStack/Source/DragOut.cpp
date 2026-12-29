#include "DragOut.h"

namespace hs::ui
{
    DragOut::DragOut (UiState& s) : ui (s)
    {
        setTooltip ("Drag the finished sound into your DAW as a WAV: all layers and effects, macros as they are now, played like the Play button does. "
                    "Ctrl-drag: all eight chaos variants, a file each. "
                    "Right-click: save as, open the folder");
        dragFiles = [this] (const juce::StringArray& paths)
        {
            const juce::Component::SafePointer<DragOut> self (this);
            juce::DragAndDropContainer::performExternalDragDropOfFiles (paths, false, this, [self]
            {
                if (self != nullptr)
                {
                    self->dragging = false;
                    self->repaint();
                }
            });
        };
    }

    DragOut::~DragOut()
    {
        if (job != nullptr)
            job->abort = true;
        pool.removeAllJobs (true, 20000);
    }

    juce::File DragOut::folder()
    {
        return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Maki Plugins").getChildFile ("HitStack").getChildFile ("Renders");
    }

    bool DragOut::Job::sameAs (const Job& o) const
    {
        const auto equal = std::equal_to<double>();
        return patch == o.patch && hits == o.hits && equal (gate, o.gate) && equal (rate, o.rate) && equal (gain, o.gain) && equal (velocity, o.velocity);
    }

    bool DragOut::hasVariants() const { return PatchUsage::of (*ui.processor.getPatch()).chaos; }

    void DragOut::render (bool allVariants)
    {
        auto next = std::make_shared<Job>();
        next->patch = ui.processor.getPatch();
        auto hit = ui.processor.viewHit();
        if (! hasVariants())
            hit.variant = 0;
        else if (allVariants)
            for (hit.variant = 0; hit.variant < Chaos::variants - 1; ++hit.variant)
                next->hits.push_back (hit);
        next->hits.push_back (hit);
        next->gate = ui.processor.viewGate();
        next->rate = ui.processor.exportRate();
        next->gain = ui.processor.apvts.getRawParameterValue ("out")->load();
        next->velocity = ui.processor.apvts.getRawParameterValue ("vel_level")->load();
        if (job != nullptr && job->sameAs (*next))
            return;   // dragged again, nothing changed: the same file
        if (job != nullptr)
            job->abort = true;
        job = next;
        pool.addJob ([next, &p = ui.processor]
        {
            for (auto& h : next->hits)
                next->audio.push_back (p.renderForExport (next->patch, h, next->gate, next->abort));
            next->done = true;
        });
    }

    bool DragOut::write (const juce::AudioBuffer<float>& audio, double rate, const juce::File& to)
    {
        if (audio.getNumSamples() == 0 || ! to.getParentDirectory().createDirectory())
            return false;
        juce::TemporaryFile temporary (to);
        {
            std::unique_ptr<juce::OutputStream> stream = temporary.getFile().createOutputStream();
            if (stream == nullptr)
                return false;
            juce::WavAudioFormat wav;
            const auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (rate).withNumChannels (2).withBitsPerSample (32)
                                                                 .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
            if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
                return false;
        }
        return temporary.overwriteTargetFileWithTemporary();
    }

    juce::Array<juce::File> DragOut::makeFiles (const juce::File& where, bool allVariants)
    {
        render (allVariants);
        while (! job->done.load())
            juce::Thread::sleep (1);
        if (where != juce::File())
            return write (job->audio.front(), job->rate, where) ? juce::Array<juce::File> { where } : juce::Array<juce::File>();
        if (! job->files.isEmpty() && std::all_of (job->files.begin(), job->files.end(), [] (auto& f) { return f.existsAsFile(); }))
            return job->files;

        // Named after the first sample you can hear, numbered so nothing is ever overwritten.
        juce::String name;
        const auto& p = *job->patch;
        for (int i = 0; i < (int) p.layers.size() && name.isEmpty(); ++i)
            if (p.audible (i))
            {
                const auto& full = p.layers[(size_t) i].sample->name;
                const auto plain = full.upToLastOccurrenceOf (".", false, false);
                name = juce::File::createLegalFileName (plain.isNotEmpty() ? plain : full).substring (0, 60).trim();
            }
        name = (name.isEmpty() ? juce::String ("Sound") : name) + " HitStack ";
        const bool several = job->hits.size() > 1;
        for (int n = 1; n < 100000; ++n)
        {
            juce::Array<juce::File> files;
            for (int i = 0; i < (int) job->hits.size(); ++i)
                files.add (folder().getChildFile (name + juce::String (n) + (several ? " v" + juce::String (i + 1) : juce::String()) + ".wav"));
            if (std::any_of (files.begin(), files.end(), [] (auto& f) { return f.exists(); }))
                continue;
            job->files.clear();
            for (int i = 0; i < files.size(); ++i)
                if (write (job->audio[(size_t) i], job->rate, files[i]))
                    job->files.add (files[i]);
            break;
        }
        return job->files;
    }

    void DragOut::say (const juce::String& text)
    {
        ui.message = text;
        ui.messageTime = juce::Time::getMillisecondCounter();
    }

    //==============================================================================
    void DragOut::paint (juce::Graphics& g)
    {
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        const bool lit = isMouseOver() || wanted || dragging;
        g.setColour (palette().track.brighter (lit ? 0.12f : 0.0f));
        g.fillRoundedRectangle (r, 4.0f);
        // A small sound with an arrow leaving it.
        g.setColour (lit ? colours::wave : colours::wave.withAlpha (0.8f));
        const float heights[] { 5.0f, 12.0f, 8.0f, 4.0f };
        for (int i = 0; i < 4; ++i)
            g.fillRoundedRectangle (juce::Rectangle<float> (2.0f, heights[i]).withCentre ({ r.getX() + 12.0f + (float) i * 4.0f, r.getCentreY() }), 1.0f);
        g.setColour (palette().text);
        g.setFont (klaud::font (14.0f));
        g.drawText (wanted && job != nullptr && ! job->done.load() ? "Rendering" : "Drag WAV", r.withTrimmedLeft (32.0f), juce::Justification::centredLeft, false);
    }

    void DragOut::mouseDown (const juce::MouseEvent& e)
    {
        if (e.mods.isPopupMenu())
        {
            showMenu();
            return;
        }
        wanted = false;
        if (ui.processor.getPatch()->layers.empty())
            say ("Nothing to drag yet: load a sample first");
        else
            render (e.mods.isCommandDown());
    }

    void DragOut::mouseDrag (const juce::MouseEvent& e)
    {
        if (e.mods.isPopupMenu() || wanted || dragging || e.getDistanceFromDragStart() < 4 || ui.processor.getPatch()->layers.empty())
            return;
        wanted = true;
        repaint();
        startTimerHz (60);
        timerCallback();
    }

    void DragOut::mouseUp (const juce::MouseEvent&)
    {
        wanted = false;
        stopTimer();
        repaint();
    }

    // The mouse has left with the sound: hand it over as soon as it is ready, while the button is still down.
    void DragOut::timerCallback()
    {
        if (! wanted || job == nullptr)
        {
            stopTimer();
            return;
        }
        if (! job->done.load())
            return;
        stopTimer();
        wanted = false;
        juce::StringArray paths;
        for (auto& f : makeFiles ({}, job->hits.size() > 1))
            paths.add (f.getFullPathName());
        if (paths.isEmpty())
            say (job->silent() ? juce::String ("The sound is silent") : "Can't write to " + folder().getFullPathName());
        else
        {
            dragging = true;
            dragFiles (paths);
        }
        repaint();
    }

    void DragOut::showMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        menu.addItem ("Save as...", ! ui.processor.getPatch()->layers.empty(), false, [this]
        {
            render (false);
            chooser = std::make_unique<juce::FileChooser> ("Save the sound", folder().getChildFile ("Sound.wav"), "*.wav");
            chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
                                  [this] (const juce::FileChooser& c)
            {
                if (const auto file = c.getResult(); file != juce::File() && makeFile (file.withFileExtension ("wav")) == juce::File())
                    say ("Can't write " + file.getFullPathName());
            });
        });
        menu.addItem ("Show the folder", [] { folder().createDirectory(); folder().revealToUser(); });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withDeletionCheck (*this));
    }
}
