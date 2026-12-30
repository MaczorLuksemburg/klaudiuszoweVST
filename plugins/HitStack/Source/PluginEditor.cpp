#include "PluginEditor.h"

using namespace hs;
using namespace hs::ui;

namespace
{
    constexpr int margin = 12, headerHeight = 44, bottomHeight = 150;
}

HitStackMainView::HitStackMainView (HitStackProcessor& p, klaud::LookAndFeel& look)
    : lookAndFeelSetter (*this, look), processor (p), ui (p), dragOut (ui), bar (ui), wave (ui), chaos (ui), loop (ui), chain (ui)
{
    play.setTooltip ("Plays the root note at velocity 100. With an ADSR it is held up to the marker over the waveform");
    play.onClick = [this] { processor.audition(); };
    undo.onClick = [this] { processor.undo(); };
    redo.onClick = [this] { processor.redo(); };
    undo.setTooltip ("Ctrl + Z");
    redo.setTooltip ("Ctrl + Y");
    playback.setTooltip ("Poly or mono, one-shot or gate, velocity to level");
    playback.onClick = [this]
    {
        juce::CallOutBox::launchAsynchronously (std::make_unique<PlaybackPanel> (processor), playback.getBounds(), this);
    };
    for (int n = 24; n <= 96; ++n)
        root.addItem ("Root " + juce::MidiMessage::getMidiNoteName (n, true, true, 3), n + 1);
    root.setTooltip ("This key plays the samples at their own pitch. C3 is MIDI note 60, which FL Studio calls C5");
    root.onChange = [this]
    {
        const int note = root.getSelectedId() - 1;
        if (note >= 0 && note != processor.getPatch()->rootNote)
            processor.edit ([note] (Patch& q) { q.setRoot (note); });
    };
    bar.fit.onClick = [this] { wave.fit(); };
    bar.view.onChange = [this] (int v) { wave.setView (shown = v); };
    for (auto* c : std::initializer_list<juce::Component*> { &play, &dragOut, &undo, &redo, &playback, &root, &bar, &wave, &chain })
        addAndMakeVisible (c);
    for (int i = 0; i <= maxLayers; ++i)
    {
        strips.push_back (std::make_unique<LayerStrip> (ui, i < maxLayers ? i : -1));
        addChildComponent (*strips.back());
        strips.back()->refresh();
    }
    for (int s = 0; s < numSources; ++s)
    {
        sources.push_back (std::make_unique<SourceTile> (ui, s));
        addAndMakeVisible (*sources.back());
    }
    addChildComponent (chaos);
    addChildComponent (loop);

    setWantsKeyboardFocus (true);
    ui.selectLayer (processor.getPatch()->layers.empty() ? -1 : 0);
    setSize (baseWidth, baseHeight);
    sendLookAndFeelChange();   // text boxes made before their controls had a parent
    seenLoads = processor.projectsLoaded();
    update();
    restoreView();
    restored = true;
    update();
    startTimerHz (60);
}

HitStackMainView::~HitStackMainView()
{
    keepView();
    setLookAndFeel (nullptr);
}

// The host closes the editor with its window, or loads another project under it: go on where that one was.
void HitStackMainView::restoreView()
{
    const auto v = processor.editorView();
    if (! v.known)
    {
        wave.setZooms ({});
        return;
    }
    ui.selectLayer (processor.getPatch()->layers.empty() ? -1 : v.layer);
    if (const auto* m = ui.module (v.module); m != nullptr && juce::isPositiveAndBelow (v.param, (int) m->def().params.size()))
        ui.select ({ v.module, v.param });
    if (v.drawing != 0 && ui.module (v.drawing) != nullptr)
        ui.draw (v.drawing);
    ui.keepSelectionValid();
    ui.openChaos (v.chaosOpen);
    if (v.loopOpen)
        ui.openLoop (true);
    seenLayer = ui.layer;
    wave.setZooms (v.zooms);
    bar.view.setSelected (v.shown);
    wave.setView (shown = v.shown);
    chain.refresh();
    chain.scrollTo (v.scroll);
    chaos.showPage (v.chaosPage);
    seenHit.revision = ~(juce::uint64) 0;
}

void HitStackMainView::keepView()
{
    if (! restored)
        return;
    EditorView v;
    v.known = true;
    v.layer = ui.layer;
    v.module = ui.selected.module;
    v.param = ui.selected.param;
    v.drawing = ui.drawing;
    v.chaosOpen = ui.chaosOpen;
    v.loopOpen = ui.loopOpen;
    v.chaosPage = chaos.shownPage();
    v.shown = shown;
    v.scroll = chain.scrolled();
    v.zooms = wave.keptZooms();
    if (v == kept)
        return;
    const auto patch = processor.getPatch();
    kept = v;
    std::erase_if (v.zooms, [&] (auto& z) { return z.first != 0 && patch->find (z.first) == nullptr; });   // removed layers
    processor.setEditorView (v, seenLoads);
}

void HitStackMainView::update()
{
    keepView();
    if (const int now = processor.patchSerial(); now != seenPatch)
    {
        seenPatch = now;
        ui.keepSelectionValid();
        const int layers = (int) processor.getPatch()->layers.size();
        if (std::exchange (seenLayers, layers) == 0 && layers > 0 && ui.layer < 0)   // first sample, or a project was loaded
            ui.selectLayer (0);
        if (layers != laidOutLayers)
        {
            laidOutLayers = layers;
            resized();
        }
        root.setSelectedId (processor.getPatch()->rootNote + 1, juce::dontSendNotification);
        undo.setEnabled (processor.canUndo());
        redo.setEnabled (processor.canRedo());
        seenSelection = -1;
        if (std::exchange (seenSound, processor.getPatch()->sound) != processor.getPatch()->sound)
            seenHit.revision = ~(juce::uint64) 0;   // draw the sound again
        chaos.refresh();
    }
    if (const int now = processor.projectsLoaded(); std::exchange (seenLoads, now) != now)
        restoreView();

    if (seenSelection != ui.selectionSerial())
    {
        seenSelection = ui.selectionSerial();
        if (std::exchange (seenLayer, ui.layer) != ui.layer)
        {
            wave.showLayer();
            seenHit.revision = ~(juce::uint64) 0;
        }
        const bool loopShown = ui.loopOpen && ui.layer >= 0;
        if (chaos.isVisible() != ui.chaosOpen || loop.isVisible() != loopShown)
        {
            chaos.setVisible (ui.chaosOpen);
            loop.setVisible (loopShown);
            resized();
        }
        loop.refresh();
        if (std::exchange (seenLength, ui.lengthSerial) != ui.lengthSerial)
        {
            wave.refit();
            seenHit.revision = ~(juce::uint64) 0;   // up to its end
        }
        chaos.repaint();
        wave.refresh();
        bar.refresh();
        chain.refresh();
        for (auto& s : strips)
            s->refresh();
        for (auto& s : sources)
            s->refresh();
    }

    if (chaos.isVisible())
        chaos.follow();

    // Macros and tempo change the picture as well. Automation doesn't redraw it until it rests: the CPU is for the sound.
    const double gate = processor.viewGate();
    if (const auto hit = processor.viewHit(); ! (hit == seenHit && std::equal_to<double>() (gate, seenGate))
        && ! (processor.isPlaying() && processor.engine.macrosMoving() && hit.revision == seenHit.revision))
    {
        seenHit = hit;
        seenGate = gate;
        // The layer is drawn from its own start, so its start delay comes off the length of the note.
        processor.engine.requestPreview (processor.getPatch(), ui.layer, hit, wave.visibleMs(), gate < 0.0 ? -1.0 : std::max (0.0, gate - ui.layerDelayMs()));
        wave.refresh();
    }
    if (const int now = processor.engine.previewCount(); now != seenPreview)
    {
        seenPreview = now;
        if (auto p = processor.engine.getPreview(); p != nullptr && p->layer == ui.layer)
        {
            ui.setPreview (std::move (p));
            wave.previewChanged();
            for (auto* c : chain.getChildren())
                c->repaint();
        }
    }
    if (const float out = processor.apvts.getRawParameterValue ("out")->load(); out != seenOut)
    {
        seenOut = out;
        strips.back()->refresh();
    }

    if (ui.messageTime != 0 && juce::Time::getMillisecondCounter() - ui.messageTime > 6000)
    {
        ui.message.clear();
        ui.messageTime = 0;
    }
    const auto s = processor.engine.stats();
    const auto text = ui.message.isNotEmpty() ? ui.message
                    : s.rendering ? juce::String ("rendering") : s.liveVoices > 0 ? juce::String ("live") : s.stored > 0 ? juce::String ("rendered") : juce::String();
    if (text != status)
    {
        status = text;
        repaint (0, 0, getWidth(), headerHeight);
    }
}

bool HitStackMainView::keyPressed (const juce::KeyPress& key)
{
    const auto command = juce::ModifierKeys::commandModifier;
    if (key == juce::KeyPress (juce::KeyPress::escapeKey) && ui.drawing != 0)
        ui.draw (0);
    else if (key == juce::KeyPress (juce::KeyPress::escapeKey) && ui.chaosOpen)
        ui.openChaos (false);
    else if (key == juce::KeyPress (juce::KeyPress::escapeKey) && ui.loopOpen)
        ui.openLoop (false);
    else if ((key == juce::KeyPress (juce::KeyPress::deleteKey) || key == juce::KeyPress (juce::KeyPress::backspaceKey)) && wave.deleteSelected())
        return true;
    else if (key == juce::KeyPress ('z', command, 0))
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
    g.setFont (klaud::font (23.0f, true));
    g.drawText ("HitStack", margin, 6, 120, 32, juce::Justification::centredLeft, false);
    g.setColour (pal.textDim);
    g.setFont (klaud::font (13.0f));
    g.drawText ("Maki Plugins", 124, 9, 100, 30, juce::Justification::centredLeft, false);
    g.setColour (ui.message.isNotEmpty() ? juce::Colour (0xffef8a75) : pal.textDim);
    g.drawText (status, 330, 9, 404, 28, juce::Justification::centredRight, true);
}

void HitStackMainView::resized()
{
    auto header = getLocalBounds().reduced (margin, 0).withHeight (headerHeight).withSizeKeepingCentre (getWidth() - margin * 2, 28);
    const auto place = [&header] (juce::Component& c, int width) { c.setBounds (header.removeFromRight (width)); header.removeFromRight (6); };
    place (playback, 84);
    place (root, 104);
    place (redo, 56);
    place (undo, 56);
    header.removeFromRight (10);
    place (dragOut, 98);
    place (play, 76);

    auto r = getLocalBounds().reduced (margin, 0).withTrimmedTop (headerHeight).withTrimmedBottom (margin);
    auto bottom = r.removeFromBottom (bottomHeight);
    chain.setBounds (r.removeFromBottom (ChainView::height));
    r.removeFromBottom (7);
    bar.setBounds (r.removeFromBottom (26));
    r.removeFromBottom (6);
    if (chaos.isVisible())
    {
        chaos.setBounds (r.removeFromBottom (ChaosPanel::height));
        r.removeFromBottom (6);
    }
    if (loop.isVisible())
    {
        loop.setBounds (r.removeFromBottom (LoopPanel::height));
        r.removeFromBottom (6);
    }
    wave.setBounds (r);

    constexpr int tile = 78, gap = 6;
    for (int i = 0; i < (int) sources.size(); ++i)
        sources[(size_t) i]->setBounds (bottom.getRight() - ((int) sources.size() - i) * (tile + gap) + gap, bottom.getY(), tile, bottom.getHeight());
    bottom.removeFromRight ((int) sources.size() * (tile + gap) + 4);

    constexpr int rowGap = 3;
    const int rowHeight = (bottom.getHeight() - rowGap * 4) / 5;
    const int columns = seenLayers < 4 ? 1 : 2, columnWidth = (bottom.getWidth() - gap * (columns - 1)) / columns;   // room for the next one too
    for (int i = 0; i < maxLayers; ++i)
        strips[(size_t) i]->setBounds (bottom.getX() + (i / 4) * (columnWidth + gap), bottom.getY() + (i % 4) * (rowHeight + rowGap), columnWidth, rowHeight);
    strips.back()->setBounds (bottom.getX(), bottom.getBottom() - rowHeight, bottom.getWidth(), rowHeight);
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
    hitStack.engine.releasePictures();
    setLookAndFeel (nullptr);
}

void HitStackEditor::resized()
{
    view.setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) HitStackMainView::baseWidth));
    view.setBounds (0, 0, HitStackMainView::baseWidth, HitStackMainView::baseHeight);
    hitStack.uiWidth = getWidth();
}
