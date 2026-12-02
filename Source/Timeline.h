#pragma once
#include "AppContext.h"

// ===========================================================================
class SyncViewport : public Viewport
{
public:
    std::function<void (Point<int>)> onScroll;

    void visibleAreaChanged (const Rectangle<int>& r) override
    {
        Viewport::visibleAreaChanged (r);
        if (onScroll) onScroll (r.getPosition());
    }
};

// ===========================================================================
// One row of controls per track (name, arm/mute/solo, instrument or input,
// FX list, volume and pan).
class TrackHeader : public Component, private Timer
{
public:
    TrackHeader (Engine& e, ui::Host& h, int id) : engine (e), host (h), trackId (id)
    {
        auto* t = engine.findTrack (id);
        jassert (t != nullptr);

        addAndMakeVisible (nameLabel);
        nameLabel.setText (t->name, dontSendNotification);
        nameLabel.setEditable (false, true);
        nameLabel.setFont (Font (FontOptions (15.0f, Font::bold)));
        nameLabel.setColour (Label::textColourId, ui::kText);
        nameLabel.onTextChange = [this]
        {
            if (auto* tr = engine.findTrack (trackId)) { tr->name = nameLabel.getText(); host.markDirty(); }
        };

        auto setupToggle = [this] (TextButton& b, const String& text, Colour on, const String& tip)
        {
            addAndMakeVisible (b);
            b.setButtonText (text);
            b.setClickingTogglesState (true);
            b.setColour (TextButton::buttonOnColourId, on);
            b.setTooltip (tip);
            b.setMouseClickGrabsKeyboardFocus (false);
        };

        setupToggle (armBtn, "R", ui::kRed, "Record-arm: this track receives your keyboard / input and records");
        armBtn.setToggleState (t->armed.load(), dontSendNotification);
        armBtn.onClick = [this] { if (auto* tr = engine.findTrack (trackId)) tr->armed = armBtn.getToggleState(); };

        setupToggle (muteBtn, "M", ui::kOrange, "Mute");
        muteBtn.setToggleState (t->mute.load(), dontSendNotification);
        muteBtn.onClick = [this] { if (auto* tr = engine.findTrack (trackId)) { tr->mute = muteBtn.getToggleState(); host.markDirty(); } };

        setupToggle (soloBtn, "S", ui::kYellow, "Solo");
        soloBtn.setToggleState (t->solo.load(), dontSendNotification);
        soloBtn.onClick = [this] { if (auto* tr = engine.findTrack (trackId)) { tr->solo = soloBtn.getToggleState(); host.markDirty(); } };

        addAndMakeVisible (removeBtn);
        removeBtn.setButtonText ("X");
        removeBtn.setTooltip ("Delete this track");
        removeBtn.setMouseClickGrabsKeyboardFocus (false);
        removeBtn.onClick = [this]
        {
            auto* tr = engine.findTrack (trackId);
            if (tr == nullptr) return;
            AlertWindow::showAsync (MessageBoxOptions().withIconType (MessageBoxIconType::WarningIcon)
                                        .withTitle ("Delete track")
                                        .withMessage ("Delete \"" + tr->name + "\" and everything recorded on it?")
                                        .withButton ("Delete").withButton ("Cancel"),
                                    [&e = engine, id = trackId, &h = host] (int result)
                                    {
                                        if (result == 1) { e.removeTrack (id); h.markDirty(); }   // first button = 1, Cancel = 0
                                    });
        };

        if (t->type == Track::Type::Instrument)
        {
            addAndMakeVisible (instrumentBtn);
            instrumentBtn.setButtonText (t->instrument != nullptr ? t->instrumentDesc.name : "Select instrument...");
            instrumentBtn.setTooltip ("Choose the VST3 instrument that makes the sound");
            instrumentBtn.setMouseClickGrabsKeyboardFocus (false);
            instrumentBtn.onClick = [this] { showInstrumentMenu(); };
        }
        else
        {
            addAndMakeVisible (inputBox);
            int numIn = 0;
            if (auto* dev = engine.deviceManager.getCurrentAudioDevice())
                numIn = dev->getActiveInputChannels().countNumberOfSetBits();
            auto names = Engine::getInputChoiceNames (numIn);
            for (int i = 0; i < names.size(); ++i) inputBox.addItem (names[i], i + 1);
            inputBox.setSelectedId (jlimit (0, names.size() - 1, t->inputChoice) + 1, dontSendNotification);
            inputBox.setTooltip ("Which input of your sound card this track records");
            inputBox.onChange = [this]
            {
                if (auto* tr = engine.findTrack (trackId))
                {
                    const ScopedLock sl (engine.lock);
                    tr->inputChoice = inputBox.getSelectedId() - 1;
                }
            };
            setupToggle (monitorBtn, "Monitor", ui::kAccent, "Hear the input through your speakers while armed (use headphones to avoid feedback)");
            monitorBtn.setToggleState (t->monitor.load(), dontSendNotification);
            monitorBtn.onClick = [this] { if (auto* tr = engine.findTrack (trackId)) tr->monitor = monitorBtn.getToggleState(); };
        }

        addAndMakeVisible (fxBtn);
        fxBtn.setButtonText (t->effects.empty() ? "FX: none" : "FX (" + String ((int) t->effects.size()) + ")");
        fxBtn.setTooltip ("Effect plug-ins on this track");
        fxBtn.setMouseClickGrabsKeyboardFocus (false);
        fxBtn.onClick = [this] { showFxMenu(); };

        addAndMakeVisible (volSlider);
        volSlider.setSliderStyle (Slider::LinearHorizontal);
        volSlider.setTextBoxStyle (Slider::NoTextBox, true, 0, 0);
        volSlider.setRange (0.0, 1.5, 0.001);
        volSlider.setSkewFactorFromMidPoint (0.6);
        volSlider.setDoubleClickReturnValue (true, 0.8);
        volSlider.setValue (t->gain.load(), dontSendNotification);
        volSlider.setTooltip ("Volume");
        volSlider.onValueChange = [this] { if (auto* tr = engine.findTrack (trackId)) { tr->gain = (float) volSlider.getValue(); host.markDirty(); } };

        addAndMakeVisible (panSlider);
        panSlider.setSliderStyle (Slider::LinearHorizontal);
        panSlider.setTextBoxStyle (Slider::NoTextBox, true, 0, 0);
        panSlider.setRange (-1.0, 1.0, 0.01);
        panSlider.setDoubleClickReturnValue (true, 0.0);
        panSlider.setValue (t->pan.load(), dontSendNotification);
        panSlider.setTooltip ("Pan (double-click to centre)");
        panSlider.onValueChange = [this] { if (auto* tr = engine.findTrack (trackId)) { tr->pan = (float) panSlider.getValue(); host.markDirty(); } };

        startTimerHz (30);
    }

    void paint (Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (ui::kPanel);
        g.fillRoundedRectangle (b, 4.0f);

        auto* t = engine.findTrack (trackId);
        if (t == nullptr) return;

        g.setColour (t->type == Track::Type::Audio ? ui::kAudioClip : ui::kMidiClip);
        g.fillRoundedRectangle (b.getX(), b.getY(), 5.0f, b.getHeight(), 2.0f);

        g.setColour (ui::kDimText);
        g.setFont (11.0f);
        g.drawText ("VOL", volSlider.getX() - 28, volSlider.getY(), 26, volSlider.getHeight(), Justification::centredRight);
        g.drawText ("PAN", panSlider.getX() - 28, panSlider.getY(), 26, panSlider.getHeight(), Justification::centredRight);

        // level meter
        auto m = meterBounds().toFloat();
        g.setColour (Colours::black.withAlpha (0.5f));
        g.fillRoundedRectangle (m, 2.0f);
        const float level = jlimit (0.0f, 1.0f, t->meter.load());
        const float h = m.getHeight() * level;
        g.setColour (level > 0.95f ? ui::kRed : ui::kAccent);
        g.fillRoundedRectangle (m.getX(), m.getBottom() - h, m.getWidth(), h, 2.0f);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10, 6);
        r.removeFromRight (14);                       // meter
        auto row1 = r.removeFromTop (24);
        removeBtn.setBounds (row1.removeFromRight (28));
        row1.removeFromRight (4);
        soloBtn.setBounds (row1.removeFromRight (28));
        row1.removeFromRight (4);
        muteBtn.setBounds (row1.removeFromRight (28));
        row1.removeFromRight (4);
        armBtn.setBounds (row1.removeFromRight (28));
        row1.removeFromRight (6);
        nameLabel.setBounds (row1);

        r.removeFromTop (4);
        auto row2 = r.removeFromTop (24);
        if (instrumentBtn.isShowing() || instrumentBtn.getParentComponent() != nullptr)
            instrumentBtn.setBounds (row2);
        if (inputBox.getParentComponent() != nullptr)
        {
            monitorBtn.setBounds (row2.removeFromRight (74));
            row2.removeFromRight (4);
            inputBox.setBounds (row2);
        }

        r.removeFromTop (4);
        fxBtn.setBounds (r.removeFromTop (24));

        r.removeFromTop (6);
        auto row4 = r.removeFromTop (22);
        row4.removeFromLeft (28);
        auto half = row4.getWidth() / 2;
        volSlider.setBounds (row4.removeFromLeft (half - 4));
        row4.removeFromLeft (4);
        row4.removeFromLeft (28);
        panSlider.setBounds (row4);
    }

private:
    Rectangle<int> meterBounds() const { return { getWidth() - 16, 8, 6, getHeight() - 16 }; }

    void timerCallback() override { repaint (meterBounds().expanded (1)); }

    void showInstrumentMenu()
    {
        auto* t = engine.findTrack (trackId);
        if (t == nullptr) return;
        PopupMenu m;
        m.addItem (1, "Choose instrument...");
        m.addItem (2, "Open instrument window", t->instrument != nullptr);
        m.addItem (3, "Remove instrument", t->instrument != nullptr);
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (&instrumentBtn),
                         [this, safe = SafePointer<TrackHeader> (this)] (int r)
        {
            if (safe == nullptr) return;
            auto* tr = engine.findTrack (trackId);
            if (tr == nullptr) return;
            if (r == 1) host.pickPlugin (trackId, true);
            else if (r == 2 && tr->instrument != nullptr) host.openPluginEditor (*tr->instrument);
            else if (r == 3) { engine.removeInstrument (trackId); host.markDirty(); }
        });
    }

    void showFxMenu()
    {
        auto* t = engine.findTrack (trackId);
        if (t == nullptr) return;
        PopupMenu m;
        for (size_t i = 0; i < t->effects.size(); ++i)
            m.addItem (1000 + (int) i, "Open: " + t->effects[i].desc.name);
        for (size_t i = 0; i < t->effects.size(); ++i)
            m.addItem (2000 + (int) i, "Remove: " + t->effects[i].desc.name);
        if (! t->effects.empty()) m.addSeparator();
        m.addItem (1, "Add effect...");
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (&fxBtn),
                         [this, safe = SafePointer<TrackHeader> (this)] (int r)
        {
            if (safe == nullptr || r == 0) return;
            auto* tr = engine.findTrack (trackId);
            if (tr == nullptr) return;
            if (r == 1) host.pickPlugin (trackId, false);
            else if (r >= 2000) { engine.removeEffect (trackId, r - 2000); host.markDirty(); }
            else if (r >= 1000)
            {
                const auto idx = (size_t) (r - 1000);
                if (idx < tr->effects.size() && tr->effects[idx].plugin != nullptr)
                    host.openPluginEditor (*tr->effects[idx].plugin);
            }
        });
    }

    Engine& engine;
    ui::Host& host;
    int trackId;

    Label nameLabel;
    TextButton armBtn, muteBtn, soloBtn, removeBtn, instrumentBtn, monitorBtn, fxBtn;
    ComboBox inputBox;
    Slider volSlider, panSlider;
};

// ===========================================================================
class TimeRuler : public Component
{
public:
    TimeRuler (Engine& e, ui::ViewState& v) : engine (e), view (v) {}

    int scrollX = 0;

    void paint (Graphics& g) override
    {
        g.fillAll (ui::kPanel.darker (0.35f));
        const double ppb = view.pxPerBeat;
        const double firstBeat = scrollX / ppb;
        const double lastBeat = (scrollX + getWidth()) / ppb;
        const double barLen = engine.beatsPerBar();
        const double unit = engine.beatUnit();
        const int num = engine.sigNum.load();
        int barStep = 1;
        while (barStep * barLen * ppb < 64) barStep *= 2;

        g.setFont (12.0f);
        for (int bar = (int) std::floor (firstBeat / barLen); bar <= (int) std::ceil (lastBeat / barLen); ++bar)
        {
            const int x = roundToInt (bar * barLen * ppb) - scrollX;
            g.setColour (ui::kDimText.withAlpha (0.8f));
            g.fillRect (x, getHeight() - 10, 1, 10);
            if (bar >= 0 && bar % barStep == 0)
            {
                g.setColour (ui::kText);
                g.drawText (String (bar + 1), x + 4, 2, 60, 14, Justification::centredLeft);
            }
            if (ppb * unit >= 20.0)
                for (int b = 1; b < num; ++b)
                    g.fillRect (roundToInt ((bar * barLen + b * unit) * ppb) - scrollX, getHeight() - 5, 1, 5);
        }

        if (engine.hasLoopRange())
        {
            const int lx0 = roundToInt (engine.loopStart.load() * ppb) - scrollX;
            const int lx1 = roundToInt (engine.loopEnd.load() * ppb) - scrollX;
            g.setColour (ui::kAccent.withAlpha (engine.loopOn.load() ? 0.55f : 0.25f));
            g.fillRect (lx0, 0, jmax (1, lx1 - lx0), getHeight() - 12);
        }

        const int px = roundToInt (engine.positionBeats.load() * ppb) - scrollX;
        g.setColour (ui::kRed);
        Path tri;
        tri.addTriangle ((float) px - 6.0f, (float) getHeight() - 12.0f, (float) px + 6.0f, (float) getHeight() - 12.0f, (float) px, (float) getHeight());
        g.fillPath (tri);
    }

    void mouseDown (const MouseEvent& e) override { setFromMouse (e); }
    void mouseDrag (const MouseEvent& e) override { setFromMouse (e); }

    void updatePlayhead()
    {
        const int px = roundToInt (engine.positionBeats.load() * view.pxPerBeat) - scrollX;
        if (px != lastX) { repaint (jmin (px, lastX) - 8, 0, std::abs (px - lastX) + 16, getHeight()); lastX = px; }
    }

private:
    void setFromMouse (const MouseEvent& e)
    {
        const double beat = (e.x + scrollX) / view.pxPerBeat;
        engine.setPosition (ui::snapTo (beat, e.mods.isShiftDown() ? 0.25 : engine.beatUnit()));
        repaint();
    }

    Engine& engine;
    ui::ViewState& view;
    int lastX = -1000;
};

// ===========================================================================
// Transparent layer above the lanes: playhead and the red "recording" region.
class PlayheadOverlay : public Component
{
public:
    PlayheadOverlay (Engine& e, ui::ViewState& v) : engine (e), view (v)
    {
        setInterceptsMouseClicks (false, false);
    }

    void paint (Graphics& g) override
    {
        const double ppb = view.pxPerBeat;
        if (engine.recording.load())
        {
            const int x0 = roundToInt (engine.recStartBeat.load() * ppb);
            const int x1 = roundToInt (engine.positionBeats.load() * ppb);
            if (x1 > x0)
                for (size_t i = 0; i < engine.tracks.size(); ++i)
                    if (engine.tracks[i]->armed.load())
                    {
                        g.setColour (ui::kRed.withAlpha (0.28f));
                        g.fillRect (x0, (int) i * ui::kTrackH + 4, x1 - x0, ui::kTrackH - 8);
                    }
        }
        if (engine.hasLoopRange())
        {
            const int lx0 = roundToInt (engine.loopStart.load() * ppb);
            const int lx1 = roundToInt (engine.loopEnd.load() * ppb);
            const bool on = engine.loopOn.load();
            g.setColour (ui::kAccent.withAlpha (on ? 0.16f : 0.09f));
            g.fillRect (lx0, 0, jmax (1, lx1 - lx0), getHeight());
            g.setColour (ui::kAccent.withAlpha (on ? 0.9f : 0.5f));
            g.fillRect (lx0, 0, 1, getHeight());
            g.fillRect (lx1 - 1, 0, 1, getHeight());
        }

        const int px = roundToInt (engine.positionBeats.load() * ppb);
        g.setColour (ui::kRed);
        g.fillRect (px, 0, 2, getHeight());
    }

    void update()
    {
        const int x = roundToInt (engine.positionBeats.load() * view.pxPerBeat);
        const bool rec = engine.recording.load();
        if (rec != lastRec) { lastRec = rec; lastX = x; repaint(); return; }
        if (x != lastX)
        {
            repaint (jmin (x, lastX) - 3, 0, std::abs (x - lastX) + 7, getHeight());
            lastX = x;
        }
    }

private:
    Engine& engine;
    ui::ViewState& view;
    int lastX = -1000;
    bool lastRec = false;
};

// ===========================================================================
// The big clip area: draws and edits clips.
class LaneArea : public Component
{
public:
    LaneArea (Engine& e, ui::Host& h, ui::ViewState& v) : engine (e), host (h), view (v)
    {
        setWantsKeyboardFocus (true);
    }

    std::function<void (double factor, int anchorX)> onZoom;

    void paint (Graphics& g) override
    {
        const auto cb = g.getClipBounds();
        const double ppb = view.pxPerBeat;
        const int numTracks = (int) engine.tracks.size();

        g.fillAll (ui::kBg);
        for (int i = 0; i < numTracks; ++i)
        {
            Rectangle<int> lane (0, i * ui::kTrackH, getWidth(), ui::kTrackH);
            if (! lane.intersects (cb)) continue;
            g.setColour (i % 2 ? ui::kLane1 : ui::kLane2);
            g.fillRect (lane);
        }

        // grid
        const double unit = engine.beatUnit();
        const int num = jmax (1, engine.sigNum.load());
        const int b0 = (int) std::floor (cb.getX() / (ppb * unit));
        const int b1 = (int) std::ceil (cb.getRight() / (ppb * unit));
        for (int b = jmax (0, b0); b <= b1; ++b)
        {
            const bool bar = (b % num) == 0;
            if (! bar && ppb * unit < 14.0) continue;
            g.setColour (Colours::white.withAlpha (bar ? 0.10f : 0.04f));
            g.fillRect (roundToInt (b * unit * ppb), cb.getY(), 1, cb.getHeight());
        }
        for (int i = 0; i <= numTracks; ++i)
        {
            g.setColour (Colours::black.withAlpha (0.5f));
            g.fillRect (cb.getX(), i * ui::kTrackH - 1, cb.getWidth(), 1);
        }

        if (numTracks == 0)
        {
            g.setColour (ui::kDimText);
            g.setFont (16.0f);
            g.drawText ("Add a track with the buttons at the top, then arm it (R) and press Record.",
                        getLocalBounds().withHeight (80).withTrimmedLeft (20), Justification::centredLeft);
        }

        const auto sel = host.getSelection();
        const double bpm = engine.bpm.load();
        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = *engine.tracks[(size_t) i];
            const int laneY = i * ui::kTrackH;
            for (auto& c : t.midiClips)
            {
                auto r = Rectangle<float> ((float) (c.startBeat * ppb), (float) laneY + 5.0f,
                                           (float) (c.lengthBeats * ppb), (float) ui::kTrackH - 10.0f);
                if (! r.toNearestInt().intersects (cb)) continue;
                drawMidiClip (g, c, r, sel.valid() && sel.isMidi && sel.clipId == c.id);
            }
            for (auto& c : t.audioClips)
            {
                auto r = Rectangle<float> ((float) (c.startBeat * ppb), (float) laneY + 5.0f,
                                           (float) (c.lengthBeats (bpm) * ppb), (float) ui::kTrackH - 10.0f);
                if (! r.toNearestInt().intersects (cb)) continue;
                drawAudioClip (g, c, r, sel.valid() && ! sel.isMidi && sel.clipId == c.id, bpm);
            }
        }
    }

    void mouseDown (const MouseEvent& e) override
    {
        grabKeyboardFocus();
        drag = {};
        rangeActive = false;
        rangeMoved = false;
        const auto hit = hitTest (e.x, e.y);

        if (hit.clipId == 0)
        {
            host.selectClip ({});
            if (e.mods.isPopupMenu()) { showEmptyMenu (e.x, e.y); return; }
            const double grid = e.mods.isShiftDown() ? 0.25 : engine.beatUnit();
            engine.setPosition (ui::snapTo (e.x / view.pxPerBeat, grid));
            rangeAnchor = jmax (0.0, ui::snapTo (e.x / view.pxPerBeat, grid));
            rangeActive = true;
            rangeMoved = false;
            return;
        }

        ui::Selection s;
        s.trackId = engine.tracks[(size_t) hit.trackIndex]->id;
        s.clipId = hit.clipId;
        s.isMidi = hit.isMidi;
        host.selectClip (s);

        if (e.mods.isPopupMenu()) { showClipMenu(); return; }

        drag.trackIndex = hit.trackIndex;
        drag.clipId = hit.clipId;
        drag.isMidi = hit.isMidi;
        drag.mode = hit.nearLeftEdge ? Drag::TrimLeft : (hit.nearRightEdge ? Drag::TrimRight : Drag::Move);
        drag.grabOffset = e.x / view.pxPerBeat - hit.startBeat;
        if (drag.mode == Drag::TrimLeft)
        {
            auto* t = engine.tracks[(size_t) hit.trackIndex].get();
            for (auto& c : t->midiClips)  if (c.id == hit.clipId) drag.origMidi = c;
            for (auto& c : t->audioClips) if (c.id == hit.clipId) drag.origAudio = c;
        }
        repaint();
    }

    void mouseDrag (const MouseEvent& e) override
    {
        if (rangeActive)
        {
            // Dragging over empty space selects a section (used for looping).
            if (! rangeMoved && std::abs (e.getDistanceFromDragStartX()) < 4) return;
            rangeMoved = true;
            const double grid = e.mods.isShiftDown() ? 0.25 : engine.beatUnit();
            const double cur = jmax (0.0, ui::snapTo (e.x / view.pxPerBeat, grid));
            const double a = jmin (rangeAnchor, cur), b = jmax (rangeAnchor, cur);
            if (b - a > 1.0e-6)
            {
                engine.loopStart = a;
                engine.loopEnd = b;
                if (onRangeChanged) onRangeChanged();
            }
            return;
        }
        if (drag.mode == Drag::None) return;
        const double beat = e.x / view.pxPerBeat;
        const double grid = e.mods.isShiftDown() ? 0.25 : engine.beatUnit();

        if (drag.mode == Drag::Move)
        {
            const double newStart = jmax (0.0, ui::snapTo (beat - drag.grabOffset, grid));
            int ti = jlimit (0, (int) engine.tracks.size() - 1, e.y / ui::kTrackH);
            auto* src = engine.tracks[(size_t) drag.trackIndex].get();
            auto* dst = engine.tracks[(size_t) ti].get();
            const ScopedLock sl (engine.lock);

            if (dst != src && dst->type == src->type)
            {
                if (drag.isMidi)
                {
                    for (size_t k = 0; k < src->midiClips.size(); ++k)
                        if (src->midiClips[k].id == drag.clipId)
                        {
                            auto c = std::move (src->midiClips[k]);
                            src->midiClips.erase (src->midiClips.begin() + (long) k);
                            c.startBeat = newStart;
                            dst->midiClips.push_back (std::move (c));
                            break;
                        }
                }
                else
                {
                    for (size_t k = 0; k < src->audioClips.size(); ++k)
                        if (src->audioClips[k].id == drag.clipId)
                        {
                            auto c = std::move (src->audioClips[k]);
                            src->audioClips.erase (src->audioClips.begin() + (long) k);
                            c.startBeat = newStart;
                            dst->audioClips.push_back (std::move (c));
                            break;
                        }
                }
                drag.trackIndex = ti;
                ui::Selection s;
                s.trackId = dst->id; s.clipId = drag.clipId; s.isMidi = drag.isMidi;
                host.selectClip (s);
            }
            else if (drag.isMidi)
            {
                for (auto& c : src->midiClips) if (c.id == drag.clipId) c.startBeat = newStart;
            }
            else
            {
                for (auto& c : src->audioClips) if (c.id == drag.clipId) c.startBeat = newStart;
            }
        }
        else if (drag.mode == Drag::TrimRight)
        {
            auto* t = engine.tracks[(size_t) drag.trackIndex].get();
            const double bpm = engine.bpm.load();
            const double minLen = engine.beatUnit();
            const ScopedLock sl (engine.lock);
            if (drag.isMidi)
            {
                for (auto& c : t->midiClips)
                    if (c.id == drag.clipId)
                        c.lengthBeats = jmax (minLen, ui::snapTo (beat, grid) - c.startBeat);
            }
            else
            {
                for (auto& c : t->audioClips)
                    if (c.id == drag.clipId && c.data != nullptr)
                    {
                        const double wanted = jmax (minLen, ui::snapTo (beat, grid) - c.startBeat);
                        const int maxSamples = c.data->getNumSamples() - c.offsetSamples;
                        c.lengthSamples = jlimit (64, jmax (64, maxSamples), (int) std::round (wanted * 60.0 / bpm * c.sampleRate));
                    }
            }
        }
        else if (drag.mode == Drag::TrimLeft)
        {
            auto* t = engine.tracks[(size_t) drag.trackIndex].get();
            const double bpm = engine.bpm.load();
            const double minLen = engine.beatUnit();
            const ScopedLock sl (engine.lock);
            if (drag.isMidi)
            {
                const auto& o = drag.origMidi;
                const double newStart = jlimit (0.0, o.endBeat() - minLen, ui::snapTo (beat, grid));
                const double delta = newStart - o.startBeat;
                for (auto& c : t->midiClips)
                    if (c.id == drag.clipId)
                    {
                        c.startBeat = newStart;
                        c.lengthBeats = o.lengthBeats - delta;
                        c.notes.clear();
                        for (auto n : o.notes)
                        {
                            n.start -= delta;
                            if (n.start + n.length <= 0.0) continue;       // entirely before the new start
                            if (n.start < 0.0) { n.length += n.start; n.start = 0.0; }
                            c.notes.push_back (n);
                        }
                    }
            }
            else
            {
                const auto& o = drag.origAudio;
                const int minSamples = 64;
                const double wantedDelta = ui::snapTo (beat, grid) - o.startBeat;
                int deltaSamples = (int) std::round (wantedDelta * 60.0 / bpm * o.sampleRate);
                deltaSamples = jlimit (-o.offsetSamples, jmax (-o.offsetSamples, o.lengthSamples - minSamples), deltaSamples);
                if (o.startBeat + deltaSamples / o.sampleRate * bpm / 60.0 < 0.0)
                    deltaSamples = (int) std::ceil (-o.startBeat * 60.0 / bpm * o.sampleRate);
                for (auto& c : t->audioClips)
                    if (c.id == drag.clipId)
                    {
                        c.startBeat = o.startBeat + deltaSamples / o.sampleRate * bpm / 60.0;
                        c.offsetSamples = o.offsetSamples + deltaSamples;
                        c.lengthSamples = o.lengthSamples - deltaSamples;
                    }
            }
        }
        drag.moved = true;
        host.contentChanged();
        repaint();
    }

    // The cursor is asked for by JUCE on every mouse move, so the double arrow appears as soon as
    // the pointer touches a clip edge, without needing a click first.
    MouseCursor getMouseCursor() override
    {
        if (drag.mode == Drag::TrimLeft || drag.mode == Drag::TrimRight)
            return MouseCursor::LeftRightResizeCursor;
        if (drag.mode != Drag::None)
            return MouseCursor::NormalCursor;

        const auto p = getMouseXYRelative();
        const auto h = hitTest (p.x, p.y);
        return h.clipId != 0 && (h.nearLeftEdge || h.nearRightEdge) ? MouseCursor::LeftRightResizeCursor
                                                                     : MouseCursor::NormalCursor;
    }

    void mouseMove (const MouseEvent&) override { updateMouseCursor(); }

    void mouseEnter (const MouseEvent&) override { updateMouseCursor(); }

    void mouseUp (const MouseEvent&) override
    {
        if (rangeActive && rangeMoved && engine.hasLoopRange())
            engine.setPosition (engine.loopStart.load());       // playback starts at the beginning of the section
        rangeActive = false;
        rangeMoved = false;
        if (drag.mode != Drag::None && drag.moved) host.markDirty();
        drag = {};
        updateMouseCursor();
    }

    void mouseDoubleClick (const MouseEvent& e) override
    {
        if (hitTest (e.x, e.y).clipId != 0) return;
        const int ti = e.y / ui::kTrackH;
        if (! isPositiveAndBelow (ti, (int) engine.tracks.size())) return;
        auto* t = engine.tracks[(size_t) ti].get();
        if (t->type != Track::Type::Instrument) return;

        MidiClip c;
        c.id = engine.nextId();
        c.name = t->name;
        const double barLen = engine.beatsPerBar();
        c.startBeat = std::floor (e.x / view.pxPerBeat / barLen) * barLen;
        c.lengthBeats = barLen;
        {
            const ScopedLock sl (engine.lock);
            t->midiClips.push_back (c);
        }
        ui::Selection s;
        s.trackId = t->id; s.clipId = c.id; s.isMidi = true;
        host.selectClip (s);
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
    {
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
        {
            if (onZoom) onZoom (w.deltaY > 0 ? 1.15 : 1.0 / 1.15, e.x);
        }
        else
            Component::mouseWheelMove (e, w);
    }

    bool keyPressed (const KeyPress& k) override
    {
        if (k == KeyPress::deleteKey || k == KeyPress::backspaceKey) { deleteSelected(); return true; }
        if (k == KeyPress ('s')) { splitSelected(); return true; }
        if (k == KeyPress ('d', ModifierKeys::ctrlModifier, 0)) { duplicateSelected(); return true; }
        if (k == KeyPress ('c', ModifierKeys::ctrlModifier, 0)) { copySelected (false); return true; }
        if (k == KeyPress ('x', ModifierKeys::ctrlModifier, 0)) { copySelected (true); return true; }
        if (k == KeyPress ('v', ModifierKeys::ctrlModifier, 0)) { pasteClip (-1, engine.positionBeats.load()); return true; }
        return false;
    }

    // ---- clipboard -------------------------------------------------------------
    // When a section is selected (dragged in the lanes) and it covers only part of the selected clip,
    // copy / cut work on just that part. Otherwise they work on the whole clip.
    bool partialOverlap (double clipStart, double clipEnd, double& a, double& b) const
    {
        if (! engine.hasLoopRange()) return false;
        a = jmax (engine.loopStart.load(), clipStart);
        b = jmin (engine.loopEnd.load(), clipEnd);
        if (b - a <= 1.0e-6) return false;
        return ! (a <= clipStart + 1.0e-6 && b >= clipEnd - 1.0e-6);     // covers everything: same as the whole clip
    }

    static MidiClip sliceMidi (const MidiClip& c, double a, double b)
    {
        const double rs = a - c.startBeat, re = b - c.startBeat;
        MidiClip out;
        out.name = c.name;
        out.startBeat = a;
        out.lengthBeats = b - a;
        for (auto n : c.notes)
        {
            const double ns = n.start, ne = n.start + n.length;
            if (ne <= rs || ns >= re) continue;
            n.start = jmax (ns, rs) - rs;
            n.length = jmin (ne, re) - jmax (ns, rs);
            out.notes.push_back (n);
        }
        return out;
    }

    // part of an audio clip, between absolute beats a and b
    AudioClip sliceAudio (const AudioClip& c, double a, double b) const
    {
        const double spb = c.sampleRate * 60.0 / engine.bpm.load();
        const int from = jlimit (0, c.lengthSamples, roundToInt ((a - c.startBeat) * spb));
        const int to = jlimit (from, c.lengthSamples, roundToInt ((b - c.startBeat) * spb));
        AudioClip out = c;
        out.startBeat = a;
        out.offsetSamples = c.offsetSamples + from;
        out.lengthSamples = to - from;
        return out;
    }

    // Removes the part between a and b from the selected clip, leaving a left and/or right piece. Caller holds the lock.
    ui::Selection removeSection (Track& t, const ui::Selection& sel, double a, double b)
    {
        ui::Selection ns;
        ns.trackId = t.id;
        ns.isMidi = sel.isMidi;
        constexpr double eps = 1.0e-6;

        if (sel.isMidi)
        {
            for (size_t i = 0; i < t.midiClips.size(); ++i)
            {
                if (t.midiClips[i].id != sel.clipId) continue;
                const MidiClip c = t.midiClips[i];
                const double rs = a - c.startBeat, re = b - c.startBeat;
                std::vector<MidiClip> parts;
                if (rs > eps)
                {
                    MidiClip left = c;
                    left.lengthBeats = rs;
                    left.notes.clear();
                    for (auto n : c.notes)
                        if (n.start < rs) { n.length = jmin (n.length, rs - n.start); left.notes.push_back (n); }
                    parts.push_back (std::move (left));
                }
                if (re < c.lengthBeats - eps)
                {
                    MidiClip right;
                    right.id = engine.nextId();
                    right.name = c.name;
                    right.startBeat = b;
                    right.lengthBeats = c.lengthBeats - re;
                    for (auto n : c.notes)
                        if (n.start >= re - eps) { n.start -= re; right.notes.push_back (n); }
                    parts.push_back (std::move (right));
                }
                if (! parts.empty()) ns.clipId = parts.front().id;
                t.midiClips.erase (t.midiClips.begin() + (long) i);
                for (auto& p : parts) t.midiClips.push_back (std::move (p));
                break;
            }
        }
        else
        {
            for (size_t i = 0; i < t.audioClips.size(); ++i)
            {
                if (t.audioClips[i].id != sel.clipId) continue;
                const AudioClip c = t.audioClips[i];
                const double spb = c.sampleRate * 60.0 / engine.bpm.load();
                const int from = jlimit (0, c.lengthSamples, roundToInt ((a - c.startBeat) * spb));
                const int to = jlimit (from, c.lengthSamples, roundToInt ((b - c.startBeat) * spb));
                std::vector<AudioClip> parts;
                if (from > 0)
                {
                    AudioClip left = c;
                    left.lengthSamples = from;
                    parts.push_back (std::move (left));
                }
                if (to < c.lengthSamples)
                {
                    AudioClip right = c;
                    right.id = engine.nextId();
                    right.startBeat = b;
                    right.offsetSamples = c.offsetSamples + to;
                    right.lengthSamples = c.lengthSamples - to;
                    parts.push_back (std::move (right));
                }
                if (! parts.empty()) ns.clipId = parts.front().id;
                t.audioClips.erase (t.audioClips.begin() + (long) i);
                for (auto& p : parts) t.audioClips.push_back (std::move (p));
                break;
            }
        }
        return ns;
    }

    // No clip is selected but a section is: copy / cut / delete what lies inside it on every track.
    bool sectionOperation (bool copy, bool remove)
    {
        if (! engine.hasLoopRange()) return false;
        const double rs = engine.loopStart.load(), re = engine.loopEnd.load();
        const double bpm = engine.bpm.load();

        struct Target { Track* t; ui::Selection sel; double a, b; };
        std::vector<Target> targets;
        std::vector<ui::Clipboard::Piece> pieces;

        for (auto& tp : engine.tracks)
        {
            for (auto& c : tp->midiClips)
            {
                const double a = jmax (rs, c.startBeat), b = jmin (re, c.endBeat());
                if (b - a <= 1.0e-6) continue;
                ui::Clipboard::Piece p;
                p.trackId = tp->id; p.isMidi = true; p.midi = sliceMidi (c, a, b); p.rel = a - rs;
                pieces.push_back (std::move (p));
                ui::Selection s; s.trackId = tp->id; s.clipId = c.id; s.isMidi = true;
                targets.push_back ({ tp.get(), s, a, b });
            }
            for (auto& c : tp->audioClips)
            {
                const double a = jmax (rs, c.startBeat), b = jmin (re, c.startBeat + c.lengthBeats (bpm));
                if (b - a <= 1.0e-6) continue;
                ui::Clipboard::Piece p;
                p.trackId = tp->id; p.isMidi = false; p.audio = sliceAudio (c, a, b); p.rel = a - rs;
                pieces.push_back (std::move (p));
                ui::Selection s; s.trackId = tp->id; s.clipId = c.id; s.isMidi = false;
                targets.push_back ({ tp.get(), s, a, b });
            }
        }
        if (pieces.empty()) return false;

        if (copy)
        {
            auto& cb = ui::clipboard();
            cb.kind = ui::Clipboard::Kind::Section;
            cb.pieces = std::move (pieces);
        }
        if (remove)
        {
            {
                const ScopedLock sl (engine.lock);
                for (auto& x : targets) removeSection (*x.t, x.sel, x.a, x.b);
            }
            host.selectClip ({});
            host.markDirty();
            host.contentChanged();
            repaint();
        }
        return true;
    }

    void pasteSection (int trackIndex, double atBeat)
    {
        auto& cb = ui::clipboard();
        if (cb.pieces.empty()) return;

        auto indexOfTrack = [this] (int id)
        {
            for (size_t i = 0; i < engine.tracks.size(); ++i) if (engine.tracks[i]->id == id) return (int) i;
            return -1;
        };
        int shift = 0;      // pasting from a track's menu moves everything to start on that track
        if (trackIndex >= 0)
            if (const int first = indexOfTrack (cb.pieces.front().trackId); first >= 0) shift = trackIndex - first;

        const double pos = jmax (0.0, atBeat);
        {
            const ScopedLock sl (engine.lock);
            for (auto& p : cb.pieces)
            {
                const int idx = indexOfTrack (p.trackId) + shift;
                if (indexOfTrack (p.trackId) < 0 || ! isPositiveAndBelow (idx, (int) engine.tracks.size())) continue;
                auto& tr = *engine.tracks[(size_t) idx];
                if ((tr.type == Track::Type::Instrument) != p.isMidi) continue;
                if (p.isMidi)
                {
                    MidiClip c = p.midi;
                    c.id = engine.nextId();
                    c.startBeat = pos + p.rel;
                    for (auto& n : c.notes) n.id = engine.nextId();
                    tr.midiClips.push_back (std::move (c));
                }
                else
                {
                    AudioClip c = p.audio;
                    c.id = engine.nextId();
                    c.startBeat = pos + p.rel;
                    tr.audioClips.push_back (std::move (c));
                }
            }
        }
        host.selectClip ({});
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    void copySelected (bool cut)
    {
        const auto sel = host.getSelection();
        if (! sel.valid()) { sectionOperation (true, cut); return; }
        auto* t = engine.findTrack (sel.trackId);
        if (t == nullptr) return;
        auto& cb = ui::clipboard();
        bool found = false, partial = false;
        double pa = 0.0, pb = 0.0;
        if (sel.isMidi)
        {
            for (auto& c : t->midiClips)
                if (c.id == sel.clipId)
                {
                    partial = partialOverlap (c.startBeat, c.endBeat(), pa, pb);
                    cb.midi = partial ? sliceMidi (c, pa, pb) : c;
                    cb.kind = ui::Clipboard::Kind::MidiClip;
                    found = true;
                }
        }
        else
        {
            const double bpm = engine.bpm.load();
            for (auto& c : t->audioClips)
                if (c.id == sel.clipId)
                {
                    partial = partialOverlap (c.startBeat, c.startBeat + c.lengthBeats (bpm), pa, pb);
                    cb.audio = partial ? sliceAudio (c, pa, pb) : c;
                    cb.kind = ui::Clipboard::Kind::AudioClip;
                    found = true;
                }
        }
        if (! found) return;
        cb.sourceTrackId = sel.trackId;
        if (! cut) return;

        if (! partial) { deleteSelected(); return; }
        ui::Selection ns;
        {
            const ScopedLock sl (engine.lock);
            ns = removeSection (*t, sel, pa, pb);
        }
        host.selectClip (ns.clipId != 0 ? ns : ui::Selection());
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    // trackIndex < 0: use the selected track, else the track the clip came from, else the first matching track.
    void pasteClip (int trackIndex, double atBeat)
    {
        auto& cb = ui::clipboard();
        if (cb.kind == ui::Clipboard::Kind::None) return;
        if (cb.kind == ui::Clipboard::Kind::Section) { pasteSection (trackIndex, atBeat); return; }
        const bool wantMidi = cb.kind == ui::Clipboard::Kind::MidiClip;
        const auto type = wantMidi ? Track::Type::Instrument : Track::Type::Audio;

        Track* target = nullptr;
        if (trackIndex >= 0 && trackIndex < (int) engine.tracks.size())
        {
            target = engine.tracks[(size_t) trackIndex].get();
            if (target->type != type) return;
        }
        else
        {
            if (auto* st = engine.findTrack (host.getSelection().trackId); st != nullptr && st->type == type) target = st;
            if (target == nullptr)
                if (auto* src = engine.findTrack (cb.sourceTrackId); src != nullptr && src->type == type) target = src;
            if (target == nullptr)
                for (auto& t : engine.tracks) if (t->type == type) { target = t.get(); break; }
        }
        if (target == nullptr) return;

        const double pos = jmax (0.0, atBeat);
        ui::Selection ns;
        ns.trackId = target->id;
        ns.isMidi = wantMidi;
        {
            const ScopedLock sl (engine.lock);
            if (wantMidi)
            {
                MidiClip c = cb.midi;
                c.id = engine.nextId();
                c.startBeat = pos;
                for (auto& n : c.notes) n.id = engine.nextId();
                ns.clipId = c.id;
                target->midiClips.push_back (std::move (c));
            }
            else
            {
                AudioClip c = cb.audio;
                c.id = engine.nextId();
                c.startBeat = pos;
                ns.clipId = c.id;
                target->audioClips.push_back (std::move (c));
            }
        }
        host.selectClip (ns);
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    void deleteSelected()
    {
        const auto sel = host.getSelection();
        if (! sel.valid()) { sectionOperation (false, true); return; }
        auto* t = engine.findTrack (sel.trackId);
        if (t == nullptr) return;

        // A selected section that covers only part of the clip: delete just that part.
        double pa = 0.0, pb = 0.0;
        bool partial = false;
        if (sel.isMidi)
        {
            for (auto& c : t->midiClips)
                if (c.id == sel.clipId) partial = partialOverlap (c.startBeat, c.endBeat(), pa, pb);
        }
        else
        {
            const double bpm = engine.bpm.load();
            for (auto& c : t->audioClips)
                if (c.id == sel.clipId) partial = partialOverlap (c.startBeat, c.startBeat + c.lengthBeats (bpm), pa, pb);
        }
        if (partial)
        {
            ui::Selection ns;
            {
                const ScopedLock sl (engine.lock);
                ns = removeSection (*t, sel, pa, pb);
            }
            host.selectClip (ns.clipId != 0 ? ns : ui::Selection());
            host.markDirty();
            host.contentChanged();
            repaint();
            return;
        }

        {
            const ScopedLock sl (engine.lock);
            if (sel.isMidi)
                t->midiClips.erase (std::remove_if (t->midiClips.begin(), t->midiClips.end(),
                                                    [&] (const MidiClip& c) { return c.id == sel.clipId; }), t->midiClips.end());
            else
                t->audioClips.erase (std::remove_if (t->audioClips.begin(), t->audioClips.end(),
                                                     [&] (const AudioClip& c) { return c.id == sel.clipId; }), t->audioClips.end());
        }
        host.selectClip ({});
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    void splitSelected()
    {
        const auto sel = host.getSelection();
        if (! sel.valid()) return;
        auto* t = engine.findTrack (sel.trackId);
        if (t == nullptr) return;
        const double pos = engine.positionBeats.load();
        const double bpm = engine.bpm.load();
        const ScopedLock sl (engine.lock);

        if (sel.isMidi)
        {
            for (auto& c : t->midiClips)
                if (c.id == sel.clipId && pos > c.startBeat + 0.05 && pos < c.endBeat() - 0.05)
                {
                    const double leftLen = pos - c.startBeat;
                    MidiClip right;
                    right.id = engine.nextId();
                    right.name = c.name;
                    right.startBeat = pos;
                    right.lengthBeats = c.lengthBeats - leftLen;
                    std::vector<Note> keep;
                    for (auto& n : c.notes)
                    {
                        if (n.start < leftLen) keep.push_back (n);
                        else { Note m = n; m.start -= leftLen; right.notes.push_back (m); }
                    }
                    c.notes = keep;
                    c.lengthBeats = leftLen;
                    t->midiClips.push_back (std::move (right));
                    break;
                }
        }
        else
        {
            for (auto& c : t->audioClips)
            {
                const double len = c.lengthBeats (bpm);
                if (c.id == sel.clipId && pos > c.startBeat + 0.05 && pos < c.startBeat + len - 0.05)
                {
                    const int leftSamples = (int) ((pos - c.startBeat) * 60.0 / bpm * c.sampleRate);
                    AudioClip right = c;
                    right.id = engine.nextId();
                    right.startBeat = pos;
                    right.offsetSamples = c.offsetSamples + leftSamples;
                    right.lengthSamples = c.lengthSamples - leftSamples;
                    c.lengthSamples = leftSamples;
                    t->audioClips.push_back (std::move (right));
                    break;
                }
            }
        }
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    void duplicateSelected()
    {
        const auto sel = host.getSelection();
        if (! sel.valid()) return;
        auto* t = engine.findTrack (sel.trackId);
        if (t == nullptr) return;
        const double bpm = engine.bpm.load();
        ui::Selection ns = sel;
        {
            const ScopedLock sl (engine.lock);
            if (sel.isMidi)
            {
                for (size_t k = 0; k < t->midiClips.size(); ++k)
                    if (t->midiClips[k].id == sel.clipId)
                    {
                        MidiClip c = t->midiClips[k];
                        c.id = engine.nextId();
                        c.startBeat += c.lengthBeats;
                        for (auto& n : c.notes) n.id = engine.nextId();
                        ns.clipId = c.id;
                        t->midiClips.push_back (std::move (c));
                        break;
                    }
            }
            else
            {
                for (size_t k = 0; k < t->audioClips.size(); ++k)
                    if (t->audioClips[k].id == sel.clipId)
                    {
                        AudioClip c = t->audioClips[k];
                        c.id = engine.nextId();
                        c.startBeat += c.lengthBeats (bpm);
                        ns.clipId = c.id;
                        t->audioClips.push_back (std::move (c));
                        break;
                    }
            }
        }
        host.selectClip (ns);
        host.markDirty();
        host.contentChanged();
        repaint();
    }

    std::function<void()> onRangeChanged;

private:
    double rangeAnchor = 0.0;
    bool rangeActive = false, rangeMoved = false;

    struct Hit
    {
        int trackIndex = -1;
        int clipId = 0;
        bool isMidi = false;
        bool nearRightEdge = false;
        bool nearLeftEdge = false;
        double startBeat = 0.0;
    };

    struct Drag
    {
        enum Mode { None, Move, TrimRight, TrimLeft };
        Mode mode = None;
        MidiClip origMidi;       // snapshot taken when a trim starts, so a drag never loses data
        AudioClip origAudio;
        int trackIndex = 0;
        int clipId = 0;
        bool isMidi = false;
        bool moved = false;
        double grabOffset = 0.0;
    } drag;

    Hit hitTest (int x, int y) const
    {
        Hit h;
        const int ti = y / ui::kTrackH;
        if (! isPositiveAndBelow (ti, (int) engine.tracks.size())) return h;
        h.trackIndex = ti;
        const double beat = x / view.pxPerBeat;
        auto& t = *engine.tracks[(size_t) ti];
        const double bpm = engine.bpm.load();
        for (auto& c : t.midiClips)
            if (beat >= c.startBeat && beat < c.endBeat())
            {
                h.clipId = c.id; h.isMidi = true; h.startBeat = c.startBeat;
                h.nearRightEdge = x > c.endBeat() * view.pxPerBeat - 10;
                h.nearLeftEdge = x < c.startBeat * view.pxPerBeat + 10 && c.lengthBeats * view.pxPerBeat > 24.0;
            }
        for (auto& c : t.audioClips)
            if (beat >= c.startBeat && beat < c.startBeat + c.lengthBeats (bpm))
            {
                const double len = c.lengthBeats (bpm);
                h.clipId = c.id; h.isMidi = false; h.startBeat = c.startBeat;
                h.nearRightEdge = x > (c.startBeat + len) * view.pxPerBeat - 10;
                h.nearLeftEdge = x < c.startBeat * view.pxPerBeat + 10 && len * view.pxPerBeat > 24.0;
                h.nearRightEdge = h.nearRightEdge && ! h.nearLeftEdge;
            }
        return h;
    }

    void showClipMenu()
    {
        PopupMenu m;
        m.addItem (1, "Split at playhead  (S)");
        m.addItem (2, "Duplicate  (Ctrl+D)");
        m.addSeparator();
        m.addItem (4, "Copy  (Ctrl+C)");
        m.addItem (5, "Cut  (Ctrl+X)");
        m.addItem (6, "Paste at playhead  (Ctrl+V)", ui::clipboard().kind != ui::Clipboard::Kind::None);
        m.addSeparator();
        m.addItem (3, "Delete  (Del)");
        m.showMenuAsync ({}, [safe = SafePointer<LaneArea> (this)] (int r)
        {
            if (safe == nullptr) return;
            if (r == 1) safe->splitSelected();
            else if (r == 2) safe->duplicateSelected();
            else if (r == 3) safe->deleteSelected();
            else if (r == 4) safe->copySelected (false);
            else if (r == 5) safe->copySelected (true);
            else if (r == 6) safe->pasteClip (-1, safe->engine.positionBeats.load());
        });
    }

    void showEmptyMenu (int x, int y)
    {
        const int ti = y / ui::kTrackH;
        if (! isPositiveAndBelow (ti, (int) engine.tracks.size())) return;
        const double beat = ui::snapTo (x / view.pxPerBeat, engine.beatUnit());
        auto& cb = ui::clipboard();
        const bool ok = cb.kind == ui::Clipboard::Kind::Section
                        || (cb.kind != ui::Clipboard::Kind::None
                            && (cb.kind == ui::Clipboard::Kind::MidiClip) == (engine.tracks[(size_t) ti]->type == Track::Type::Instrument));
        PopupMenu m;
        m.addItem (1, "Paste here  (Ctrl+V pastes at the playhead)", ok);
        m.addSeparator();
        m.addItem (2, "Clear loop selection", engine.hasLoopRange());
        m.showMenuAsync ({}, [safe = SafePointer<LaneArea> (this), ti, beat] (int r)
        {
            if (safe == nullptr) return;
            if (r == 1) safe->pasteClip (ti, beat);
            else if (r == 2)
            {
                safe->engine.loopStart = 0.0;
                safe->engine.loopEnd = 0.0;
                if (safe->onRangeChanged) safe->onRangeChanged();
            }
        });
    }

    void drawMidiClip (Graphics& g, const MidiClip& c, Rectangle<float> r, bool selected) const
    {
        g.setColour (ui::kMidiClip.withAlpha (0.35f));
        g.fillRoundedRectangle (r, 4.0f);
        g.setColour (selected ? Colours::white : ui::kMidiClip);
        g.drawRoundedRectangle (r, 4.0f, selected ? 2.0f : 1.0f);

        if (! c.notes.empty())
        {
            int lo = 127, hi = 0;
            for (auto& n : c.notes) { lo = jmin (lo, n.pitch); hi = jmax (hi, n.pitch); }
            if (hi - lo < 11) { const int mid = (hi + lo) / 2; lo = mid - 6; hi = mid + 5; }
            auto body = r.reduced (2.0f, 18.0f);
            const float rowH = body.getHeight() / (float) (hi - lo + 1);
            g.setColour (ui::kMidiClip.brighter (0.7f));
            for (auto& n : c.notes)
            {
                const float x = r.getX() + (float) (n.start * view.pxPerBeat);
                const float w = jmax (1.5f, (float) (n.length * view.pxPerBeat));
                const float y = body.getBottom() - (float) (n.pitch - lo + 1) * rowH;
                g.fillRect (x, y, jmin (w, r.getRight() - x), jmax (1.5f, rowH - 0.5f));
            }
        }
        g.setColour (ui::kText);
        g.setFont (12.0f);
        g.drawText (c.name, r.reduced (6.0f, 2.0f).withHeight (16.0f), Justification::centredLeft, true);
    }

    void drawAudioClip (Graphics& g, const AudioClip& c, Rectangle<float> r, bool selected, double bpm) const
    {
        g.setColour (ui::kAudioClip.withAlpha (0.25f));
        g.fillRoundedRectangle (r, 4.0f);

        if (c.peaks != nullptr && ! c.peaks->empty())
        {
            const auto cb = getLocalBounds().getIntersection (g.getClipBounds());
            const int xs = jmax ((int) r.getX(), cb.getX());
            const int xe = jmin ((int) r.getRight(), cb.getRight());
            const float mid = r.getCentreY() + 7.0f;
            const float half = (r.getHeight() - 26.0f) * 0.5f;
            const double samplesPerPixel = (60.0 / bpm / view.pxPerBeat) * c.sampleRate;
            const auto& pk = *c.peaks;
            g.setColour (ui::kAudioClip.brighter (0.6f));
            for (int x = xs; x < xe; ++x)
            {
                const double s0 = c.offsetSamples + (x - r.getX()) * samplesPerPixel;
                const double s1 = s0 + samplesPerPixel;
                int b0 = (int) (s0 / AudioClip::kPeakBlock);
                int b1 = jmax (b0, (int) (s1 / AudioClip::kPeakBlock));
                float lo = 0.0f, hi = 0.0f;
                for (int b = b0; b <= b1; ++b)
                {
                    if ((size_t) b * 2 + 1 >= pk.size()) break;
                    lo = jmin (lo, pk[(size_t) b * 2]);
                    hi = jmax (hi, pk[(size_t) b * 2 + 1]);
                }
                g.drawVerticalLine (x, mid - hi * half, mid - lo * half + 1.0f);
            }
        }
        g.setColour (selected ? Colours::white : ui::kAudioClip);
        g.drawRoundedRectangle (r, 4.0f, selected ? 2.0f : 1.0f);
        g.setColour (ui::kText);
        g.setFont (12.0f);
        g.drawText (c.name, r.reduced (6.0f, 2.0f).withHeight (16.0f), Justification::centredLeft, true);
    }

    Engine& engine;
    ui::Host& host;
    ui::ViewState& view;
};

// ===========================================================================
// Ruler + track headers + scrolling clip lanes, kept in sync.
class ArrangementView : public Component
{
public:
    ArrangementView (Engine& e, ui::Host& h)
        : engine (e), host (h), ruler (e, view), laneContent (e, h, view)
    {
        addAndMakeVisible (ruler);
        addAndMakeVisible (headerVP);
        addAndMakeVisible (laneVP);

        headerVP.setViewedComponent (&headerContent, false);
        headerVP.setScrollBarsShown (false, false);
        laneVP.setViewedComponent (&laneContent.container, false);
        laneVP.setScrollBarsShown (true, true);

        laneContent.lanes.onRangeChanged = [this] { repaintRange(); };

        laneVP.onScroll = [this] (Point<int> p)
        {
            ruler.scrollX = p.x;
            ruler.repaint();
            if (headerVP.getViewPositionY() != p.y) headerVP.setViewPosition (0, p.y);
        };
        headerVP.onScroll = [this] (Point<int> p)
        {
            if (laneVP.getViewPositionY() != p.y) laneVP.setViewPosition (laneVP.getViewPositionX(), p.y);
        };
        laneContent.lanes.onZoom = [this] (double factor, int anchorX) { zoom (factor, anchorX); };
    }

    void rebuild()
    {
        headers.clear();
        int i = 0;
        for (auto& t : engine.tracks)
        {
            auto* hd = new TrackHeader (engine, host, t->id);
            headers.add (hd);
            headerContent.addAndMakeVisible (hd);
            hd->setBounds (0, i * ui::kTrackH + 2, ui::kHeaderW, ui::kTrackH - 4);
            ++i;
        }
        updateSizes();
        laneContent.lanes.repaint();
    }

    void updateSizes()
    {
        const int h = jmax (laneVP.getMaximumVisibleHeight(), (int) engine.tracks.size() * ui::kTrackH + 40);
        const int w = jmax (laneVP.getMaximumVisibleWidth(), (int) ((engine.getProjectEndBeat() + 32.0) * view.pxPerBeat));
        laneContent.setSize (w, h);
        headerContent.setSize (ui::kHeaderW, h);
    }

    void zoom (double factor, int anchorX)
    {
        const double anchorBeat = anchorX / view.pxPerBeat;
        const int offsetInView = anchorX - laneVP.getViewPositionX();
        view.pxPerBeat = jlimit (8.0, 400.0, view.pxPerBeat * factor);
        updateSizes();
        laneVP.setViewPosition (jmax (0, (int) (anchorBeat * view.pxPerBeat) - offsetInView), laneVP.getViewPositionY());
        ruler.repaint();
        laneContent.lanes.repaint();
        laneContent.overlay.repaint();
    }

    void repaintLanes() { laneContent.lanes.repaint(); }
    void repaintRange() { ruler.repaint(); laneContent.overlay.repaint(); }
    void repaintAll() { ruler.repaint(); laneContent.lanes.repaint(); }
    LaneArea& getLanes() { return laneContent.lanes; }

    void updatePlayhead()
    {
        laneContent.overlay.update();
        ruler.updatePlayhead();
        if (engine.playing.load())
        {
            const int px = roundToInt (engine.positionBeats.load() * view.pxPerBeat);
            const int vx = laneVP.getViewPositionX();
            const int vw = laneVP.getMaximumVisibleWidth();
            if (px > vx + vw - 40 || px < vx)
                laneVP.setViewPosition (jmax (0, px - 80), laneVP.getViewPositionY());
        }
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto top = r.removeFromTop (ui::kRulerH);
        top.removeFromLeft (ui::kHeaderW);
        ruler.setBounds (top);
        const int sb = laneVP.getScrollBarThickness();
        headerVP.setBounds (r.removeFromLeft (ui::kHeaderW).withTrimmedBottom (sb));
        laneVP.setBounds (r);
        updateSizes();
    }

    void paint (Graphics& g) override
    {
        g.fillAll (ui::kBg);
        g.setColour (ui::kPanel.darker (0.35f));
        g.fillRect (0, 0, ui::kHeaderW, ui::kRulerH);
        g.setColour (ui::kDimText);
        g.setFont (12.0f);
        g.drawText ("TRACKS", 10, 0, 100, ui::kRulerH, Justification::centredLeft);
    }

private:
    struct LaneContent : public Component
    {
        LaneContent (Engine& e, ui::Host& h, ui::ViewState& v) : lanes (e, h, v), overlay (e, v)
        {
            addAndMakeVisible (lanes);
            addAndMakeVisible (overlay);
            container.addAndMakeVisible (*this);
        }
        void setSize (int w, int hgt)
        {
            container.setSize (w, hgt);
            Component::setSize (w, hgt);
        }
        void resized() override { lanes.setBounds (getLocalBounds()); overlay.setBounds (getLocalBounds()); }
        Component container;
        LaneArea lanes;
        PlayheadOverlay overlay;
    };

    Engine& engine;
    ui::Host& host;
    ui::ViewState view;
    TimeRuler ruler;
    SyncViewport headerVP, laneVP;
    Component headerContent;
    LaneContent laneContent;
    OwnedArray<TrackHeader> headers;
};
