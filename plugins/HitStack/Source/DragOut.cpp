#include "DragOut.h"

namespace hs::ui
{
    DragOut::DragOut (UiState& s) : ui (s)
    {
        setTooltip ("Drag the finished sound into your DAW as a WAV: all layers and effects, macros as they are now, played like the Play button does. "
                    "Right-click: save as, open the folder");
        dragFile = [this] (const juce::File& f)
        {
            const juce::Component::SafePointer<DragOut> self (this);
            juce::DragAndDropContainer::performExternalDragDropOfFiles ({ f.getFullPathName() }, false, this, [self]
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
        return patch == o.patch && hit == o.hit && equal (gate, o.gate) && equal (rate, o.rate) && equal (gain, o.gain) && equal (velocity, o.velocity);
    }

    void DragOut::render()
    {
        auto next = std::make_shared<Job>();
        next->patch = ui.processor.getPatch();
        next->hit = ui.processor.viewHit();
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
            next->audio = p.renderForExport (next->patch, next->hit, next->gate, next->abort);
            next->done = true;
        });
    }

    bool DragOut::write (const Job& j, const juce::File& to)
    {
        if (j.audio.getNumSamples() == 0 || ! to.getParentDirectory().createDirectory())
            return false;
        juce::TemporaryFile temporary (to);
        {
            std::unique_ptr<juce::OutputStream> stream = temporary.getFile().createOutputStream();
            if (stream == nullptr)
                return false;
            juce::WavAudioFormat wav;
            const auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (j.rate).withNumChannels (2).withBitsPerSample (32)
                                                                 .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
            if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (j.audio, 0, j.audio.getNumSamples()))
                return false;
        }
        return temporary.overwriteTargetFileWithTemporary();
    }

    juce::File DragOut::makeFile (const juce::File& where)
    {
        render();
        while (! job->done.load())
            juce::Thread::sleep (1);
        if (where != juce::File())
            return write (*job, where) ? where : juce::File();
        if (job->file.existsAsFile())
            return job->file;

        // Named after the first sample you can hear, numbered so nothing is ever overwritten.
        juce::String name;
        const auto& p = *job->patch;
        for (int i = 0; i < (int) p.layers.size() && name.isEmpty(); ++i)
            if (p.audible (i))
                name = juce::File::createLegalFileName (p.layers[(size_t) i].sample->name.upToLastOccurrenceOf (".", false, false).isNotEmpty()
                                                            ? p.layers[(size_t) i].sample->name.upToLastOccurrenceOf (".", false, false) : p.layers[(size_t) i].sample->name).substring (0, 60).trim();
        name = (name.isEmpty() ? juce::String ("Sound") : name) + " HitStack";
        for (int n = 1; n < 100000; ++n)
            if (const auto file = folder().getChildFile (name + " " + juce::String (n) + ".wav"); ! file.exists())
            {
                if (write (*job, file))
                    job->file = file;
                break;
            }
        return job->file;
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
            render();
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
        const auto file = makeFile ({});
        if (file == juce::File())
            say (job->audio.getNumSamples() == 0 ? juce::String ("The sound is silent") : "Can't write to " + folder().getFullPathName());
        else
        {
            dragging = true;
            dragFile (file);
        }
        repaint();
    }

    void DragOut::showMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&getLookAndFeel());
        menu.addItem ("Save as...", ! ui.processor.getPatch()->layers.empty(), false, [this]
        {
            render();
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
