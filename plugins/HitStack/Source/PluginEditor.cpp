#include "PluginEditor.h"

using namespace hs;
using namespace hs::ui;

namespace
{
    constexpr int margin = 12, headerHeight = 50;
}

HitStackMainView::HitStackMainView (HitStackProcessor& p, klaud::LookAndFeel& look)
    : lookAndFeelSetter (*this, look), processor (p), ui (p), wave (ui), bar (ui), chain (ui), macros (ui)
{
    play.setTooltip ("Plays the root note at velocity 100");
    play.onClick = [this] { processor.audition(); };
    undo.onClick = [this] { processor.undo(); };
    redo.onClick = [this] { processor.redo(); };
    undo.setTooltip ("Ctrl + Z");
    redo.setTooltip ("Ctrl + Y");
    for (int n = 24; n <= 96; ++n)
        root.addItem (juce::MidiMessage::getMidiNoteName (n, true, true, 3) + "  (" + juce::String (n) + ")", n + 1);
    root.setTooltip ("Root note: this key plays the samples at their own pitch. C3 = MIDI note 60 (C5 in FL Studio)");
    root.onChange = [this]
    {
        const int note = root.getSelectedId() - 1;
        if (note >= 0 && note != processor.getPatch()->rootNote)
            processor.edit ([note] (Patch& q) { q.rootNote = note; });
    };
    for (auto* c : std::initializer_list<juce::Component*> { &play, &undo, &redo, &root, &wave, &bar, &chain, &macros })
        addAndMakeVisible (c);
    for (int i = 0; i <= maxLayers; ++i)
    {
        strips.push_back (std::make_unique<LayerStrip> (ui, i < maxLayers ? i : -1));
        addAndMakeVisible (*strips.back());
    }

    setWantsKeyboardFocus (true);
    ui.selectLayer (processor.getPatch()->layers.empty() ? -1 : 0);
    setSize (baseWidth, baseHeight);
    sendLookAndFeelChange();   // text boxes made before their knobs had a parent
    update();
    startTimerHz (60);
}

HitStackMainView::~HitStackMainView()
{
    setLookAndFeel (nullptr);
}

void HitStackMainView::update()
{
    if (const int now = processor.patchSerial(); now != seenPatch)
    {
        seenPatch = now;
        ui.keepSelectionValid();
        const int layers = (int) processor.getPatch()->layers.size();
        if (std::exchange (seenLayers, layers) == 0 && layers > 0 && ui.layer < 0)   // first sample, or a project was loaded
            ui.selectLayer (0);
        root.setSelectedId (processor.getPatch()->rootNote + 1, juce::dontSendNotification);
        undo.setEnabled (processor.canUndo());
        redo.setEnabled (processor.canRedo());
        seenSelection = -1;
        seenHit.revision = ~(juce::uint64) 0;   // draw the sound again
    }

    if (seenSelection != ui.selectionSerial())
    {
        seenSelection = ui.selectionSerial();
        if (std::exchange (seenLayer, ui.layer) != ui.layer)
        {
            wave.fitSoon();
            seenHit.revision = ~(juce::uint64) 0;
        }
        wave.refresh();
        bar.refresh();
        chain.refresh();
        macros.refresh();
        for (auto& s : strips)
            s->refresh();
    }

    // Macros and tempo change the picture as well.
    if (const auto hit = processor.viewHit(); ! (hit == seenHit))
    {
        seenHit = hit;
        processor.engine.requestPreview (processor.getPatch(), ui.layer, hit);
        wave.refresh();
    }
    if (const int now = processor.engine.previewCount(); now != seenPreview)
    {
        seenPreview = now;
        wave.setPreview (processor.engine.getPreview());
    }
    macros.refresh();

    if (ui.messageTime != 0 && juce::Time::getMillisecondCounter() - ui.messageTime > 6000)
    {
        ui.message.clear();
        ui.messageTime = 0;
    }
    const auto s = processor.engine.stats();
    const auto text = ui.message.isNotEmpty() ? ui.message
                    : (s.rendering ? juce::String ("Rendering...") : juce::String (s.stored) + (s.stored == 1 ? " hit" : " hits") + " rendered")
                          + "   " + juce::String ((double) s.bytes / 1048576.0, 1) + " MB   " + juce::String (s.liveVoices) + " live";
    if (text != status)
    {
        status = text;
        repaint (0, 0, getWidth(), headerHeight);
    }
}

bool HitStackMainView::keyPressed (const juce::KeyPress& key)
{
    const auto command = juce::ModifierKeys::commandModifier;
    if (key == juce::KeyPress ('z', command, 0))
        processor.undo();
    else if (key == juce::KeyPress ('y', command, 0) || key == juce::KeyPress ('z', command | juce::ModifierKeys::shiftModifier, 0))
        processor.redo();
    else
        return false;
    return true;
}

void HitStackMainView::paint (juce::Graphics& g)
{
    const auto& pal = palette();
    g.fillAll (pal.background);
    g.setColour (pal.text);
    g.setFont (klaud::font (26.0f, true));
    g.drawText ("HitStack", margin + 2, 8, 130, 34, juce::Justification::centredLeft, false);
    g.setColour (colours::wave.withAlpha (0.85f));
    g.setFont (klaud::font (12.5f));
    g.drawText ("layered one-shots, rendered while you work", 142, 18, 300, 18, juce::Justification::centredLeft, false);

    g.setColour (ui.message.isNotEmpty() ? juce::Colour (0xfff07f5a) : pal.textDim);
    g.setFont (klaud::font (12.0f));
    g.drawText (status, 440, 16, 380, 20, juce::Justification::centredRight, true);
    g.setColour (pal.textDim);
    g.setFont (klaud::font (11.0f));
    g.drawText ("Maki Plugins", getWidth() - 110, 17, 98, 18, juce::Justification::centredRight, false);
    g.setFont (klaud::font (12.0f));
    g.drawText ("Root", 1016, 16, 32, 20, juce::Justification::centredRight, false);
}

void HitStackMainView::resized()
{
    play.setBounds (836, 13, 64, 26);
    undo.setBounds (908, 13, 50, 26);
    redo.setBounds (962, 13, 50, 26);
    root.setBounds (1054, 13, 92, 26);

    auto r = getLocalBounds().reduced (margin, 0).withTrimmedTop (headerHeight).withTrimmedBottom (margin);
    wave.setBounds (r.removeFromTop (248));
    r.removeFromTop (4);
    bar.setBounds (r.removeFromTop (30));
    r.removeFromTop (4);

    auto bottom = r.removeFromBottom (174);
    r.removeFromBottom (2);
    chain.setBounds (r);

    macros.setBounds (bottom.removeFromRight (480));
    bottom.removeFromRight (8);
    const int gap = 4, rowHeight = (bottom.getHeight() - gap * 4) / 5, columnWidth = (bottom.getWidth() - gap) / 2;
    for (int i = 0; i < maxLayers; ++i)
        strips[(size_t) i]->setBounds (bottom.getX() + (i / 4) * (columnWidth + gap), bottom.getY() + (i % 4) * (rowHeight + gap), columnWidth, rowHeight);
    strips.back()->setBounds (bottom.getX(), bottom.getY() + 4 * (rowHeight + gap), bottom.getWidth(), rowHeight);
}

//==============================================================================
HitStackEditor::HitStackEditor (HitStackProcessor& p) : AudioProcessorEditor (&p), hitStack (p), view (p, lookAndFeel)
{
    setLookAndFeel (&lookAndFeel);
    addAndMakeVisible (view);
    constexpr int w = HitStackMainView::baseWidth, h = HitStackMainView::baseHeight;
    const int saved = p.uiWidth.load();
    const int width = saved > 0 ? juce::jlimit (w * 6 / 10, w * 2, saved) : w;
    setResizable (true, true);
    getConstrainer()->setFixedAspectRatio ((double) w / (double) h);
    setResizeLimits (w * 6 / 10, h * 6 / 10, w * 2, h * 2);
    setSize (width, juce::roundToInt (width * (double) h / (double) w));
}

HitStackEditor::~HitStackEditor()
{
    setLookAndFeel (nullptr);
}

void HitStackEditor::resized()
{
    view.setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) HitStackMainView::baseWidth));
    view.setBounds (0, 0, HitStackMainView::baseWidth, HitStackMainView::baseHeight);
    hitStack.uiWidth = getWidth();
}
