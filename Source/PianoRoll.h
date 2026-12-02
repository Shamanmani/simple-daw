#pragma once
#include "AppContext.h"
#include "Timeline.h"
#include <set>

class PianoRoll : public Component
{
public:
    static constexpr int kRowH = 14;
    static constexpr int kKeysW = 64;
    static constexpr int kBarH = 32;
    static constexpr int kRulerH = 20;

    PianoRoll (Engine& e, ui::Host& h);

    int trackId = 0;
    int clipId = 0;
    double ppb = 80.0;
    double snapBeats = 0.25;
    std::set<int> selected;

    MidiClip* getClip() const
    {
        auto* t = engine.findTrack (trackId);
        if (t == nullptr) return nullptr;
        for (auto& c : t->midiClips) if (c.id == clipId) return &c;
        return nullptr;
    }

    void setClip (int newTrackId, int newClipId);
    void refresh();                 // clip data changed from outside
    void updatePlayhead();
    void quantizeSelected();
    void deleteSelected();
    void copyNotes (bool cut);
    void pasteNotes();
    void setZoom (double factor, int anchorX);
    void resized() override;
    void paint (Graphics& g) override;

    Engine& engine;
    ui::Host& host;

private:
    // ---- sub components -------------------------------------------------
    struct Keys : public Component
    {
        Keys (PianoRoll& o) : owner (o) {}
        void paint (Graphics& g) override
        {
            const auto cb = g.getClipBounds();
            g.fillAll (ui::kPanel.darker (0.4f));
            for (int pitch = 127; pitch >= 0; --pitch)
            {
                Rectangle<int> r (0, (127 - pitch) * kRowH, getWidth(), kRowH);
                if (! r.intersects (cb)) continue;
                const bool black = isBlackKey (pitch);
                g.setColour (black ? Colour (0xff23272c) : Colour (0xffd8dde2));
                g.fillRect (r.withTrimmedBottom (1));
                if (pitch % 12 == 0)
                {
                    g.setColour (black ? ui::kText : Colours::black.withAlpha (0.8f));
                    g.setFont (11.0f);
                    g.drawText ("C" + String (pitch / 12 - 1), r.withTrimmedLeft (4), Justification::centredLeft);
                }
                if (pitch == held)
                {
                    g.setColour (ui::kAccent.withAlpha (0.7f));
                    g.fillRect (r.withTrimmedBottom (1));
                }
            }
        }
        void mouseDown (const MouseEvent& e) override { press (127 - e.y / kRowH); }
        void mouseDrag (const MouseEvent& e) override { const int p = 127 - e.y / kRowH; if (p != held) press (p); }
        void mouseUp (const MouseEvent&) override { release(); }
        void press (int pitch)
        {
            release();
            held = jlimit (0, 127, pitch);
            owner.engine.auditionNote (owner.trackId, held, true);
            repaint();
        }
        void release()
        {
            if (held >= 0) owner.engine.auditionNote (owner.trackId, held, false);
            held = -1;
            repaint();
        }
        PianoRoll& owner;
        int held = -1;
    };

    struct Ruler : public Component
    {
        Ruler (PianoRoll& o) : owner (o) {}
        void paint (Graphics& g) override
        {
            g.fillAll (ui::kPanel.darker (0.35f));
            auto* clip = owner.getClip();
            if (clip == nullptr) return;
            const double ppb = owner.ppb;
            g.setFont (11.0f);
            const double first = scrollX / ppb, last = (scrollX + getWidth()) / ppb;
            const double barLen = owner.engine.beatsPerBar();
            const double unit = owner.engine.beatUnit();
            for (double b = std::floor (first / unit) * unit; b <= last + unit; b += unit)
            {
                const int x = roundToInt (b * ppb) - scrollX;
                const double abs = clip->startBeat + b;
                const bool bar = std::fmod (abs + 1.0e-6, barLen) < 1.0e-4;
                if (! bar && ppb * unit < 24.0) continue;
                g.setColour (ui::kDimText);
                g.fillRect (x, getHeight() - (bar ? 10 : 5), 1, bar ? 10 : 5);
                if (bar)
                {
                    g.setColour (ui::kText);
                    g.drawText (String ((int) std::floor ((abs + 1.0e-6) / barLen) + 1), x + 3, 1, 40, 12, Justification::centredLeft);
                }
            }
        }
        PianoRoll& owner;
        int scrollX = 0;
    };

    struct Grid : public Component
    {
        Grid (PianoRoll& o) : owner (o) { setWantsKeyboardFocus (true); }

        void paint (Graphics& g) override
        {
            const auto cb = g.getClipBounds();
            const double ppb = owner.ppb;
            auto* clip = owner.getClip();

            for (int pitch = 127; pitch >= 0; --pitch)
            {
                Rectangle<int> r (0, (127 - pitch) * kRowH, getWidth(), kRowH);
                if (! r.intersects (cb)) continue;
                g.setColour (isBlackKey (pitch) ? Colour (0xff1d2024) : Colour (0xff262a30));
                g.fillRect (r);
                g.setColour (Colours::black.withAlpha (pitch % 12 == 0 ? 0.6f : 0.25f));
                g.fillRect (r.getX(), r.getBottom() - 1, r.getWidth(), 1);
            }
            if (clip == nullptr) return;

            // shade beyond the clip end
            const int endX = roundToInt (clip->lengthBeats * ppb);
            if (endX < cb.getRight())
            {
                g.setColour (Colours::black.withAlpha (0.35f));
                g.fillRect (jmax (endX, cb.getX()), cb.getY(), cb.getRight() - jmax (endX, cb.getX()), cb.getHeight());
            }

            // vertical grid lines
            const double sub = owner.snapBeats > 0.0 ? owner.snapBeats : 0.25;
            const double step = (sub * ppb >= 8.0) ? sub : 1.0;
            for (double b = std::floor (cb.getX() / ppb / step) * step; b * ppb <= cb.getRight(); b += step)
            {
                if (b < 0) continue;
                const double abs = clip->startBeat + b;
                const bool bar = std::fmod (abs + 1.0e-6, owner.engine.beatsPerBar()) < 1.0e-4;
                const bool beat = std::fmod (abs + 1.0e-6, owner.engine.beatUnit()) < 1.0e-4;
                g.setColour (Colours::white.withAlpha (bar ? 0.18f : beat ? 0.09f : 0.04f));
                g.fillRect (roundToInt (b * ppb), cb.getY(), 1, cb.getHeight());
            }

            // notes
            for (auto& n : clip->notes)
            {
                auto r = noteRect (n);
                if (! r.toNearestInt().intersects (cb)) continue;
                const bool sel = owner.selected.count (n.id) > 0;
                auto col = ui::kAccent.withMultipliedBrightness (0.6f + 0.5f * (float) n.velocity / 127.0f);
                g.setColour (sel ? col.brighter (0.5f) : col);
                g.fillRoundedRectangle (r, 2.0f);
                g.setColour (sel ? Colours::white : Colours::black.withAlpha (0.6f));
                g.drawRoundedRectangle (r, 2.0f, sel ? 1.5f : 1.0f);
            }

            // playhead
            const double rel = owner.engine.positionBeats.load() - clip->startBeat;
            if (rel >= 0.0)
            {
                g.setColour (ui::kRed);
                g.fillRect (roundToInt (rel * ppb), cb.getY(), 2, cb.getHeight());
            }
        }

        void updatePlayhead()
        {
            auto* clip = owner.getClip();
            if (clip == nullptr) return;
            const int x = roundToInt ((owner.engine.positionBeats.load() - clip->startBeat) * owner.ppb);
            if (x != lastX)
            {
                repaint (jmin (x, lastX) - 3, 0, std::abs (x - lastX) + 7, getHeight());
                lastX = x;
            }
        }

        Rectangle<float> noteRect (const Note& n) const
        {
            return { (float) (n.start * owner.ppb), (float) ((127 - n.pitch) * kRowH) + 1.0f,
                     jmax (3.0f, (float) (n.length * owner.ppb)), (float) kRowH - 2.0f };
        }

        int hitNote (int x, int y) const
        {
            auto* clip = owner.getClip();
            if (clip == nullptr) return -1;
            for (int i = (int) clip->notes.size() - 1; i >= 0; --i)
                if (noteRect (clip->notes[(size_t) i]).contains ((float) x, (float) y)) return i;
            return -1;
        }

        void mouseDown (const MouseEvent& e) override
        {
            grabKeyboardFocus();
            auto* clip = owner.getClip();
            if (clip == nullptr) return;

            drag = {};
            const double beat = e.x / owner.ppb;
            const int pitch = jlimit (0, 127, 127 - e.y / kRowH);
            const int hit = hitNote (e.x, e.y);

            if (e.mods.isPopupMenu())
            {
                if (hit >= 0)
                {
                    const int id = clip->notes[(size_t) hit].id;
                    {
                        const ScopedLock sl (owner.engine.lock);
                        clip->notes.erase (clip->notes.begin() + hit);
                    }
                    owner.selected.erase (id);
                    owner.host.markDirty();
                    owner.host.contentChanged();
                    repaint();
                }
                return;
            }

            if (hit >= 0)
            {
                const Note& n = clip->notes[(size_t) hit];
                const bool nearRight = n.length * owner.ppb > 14.0 && e.x > (n.start + n.length) * owner.ppb - 7.0;
                if (e.mods.isShiftDown())
                {
                    if (owner.selected.count (n.id)) { owner.selected.erase (n.id); repaint(); return; }
                    owner.selected.insert (n.id);
                }
                else if (! owner.selected.count (n.id))
                {
                    owner.selected.clear();
                    owner.selected.insert (n.id);
                }
                drag.mode = nearRight ? Drag::Resize : Drag::Move;
                drag.primaryId = n.id;
                drag.audPitch = n.pitch;
            }
            else
            {
                if (! e.mods.isShiftDown()) owner.selected.clear();
                Note nn;
                nn.id = owner.engine.nextId();
                nn.pitch = pitch;
                nn.start = jmax (0.0, owner.snapBeats > 0.0 ? std::floor (beat / owner.snapBeats) * owner.snapBeats : beat);
                nn.length = lastLength > 0.0 ? lastLength : jmax (0.25, owner.snapBeats);
                nn.velocity = 100;
                {
                    const ScopedLock sl (owner.engine.lock);
                    clip->notes.push_back (nn);
                }
                owner.selected.insert (nn.id);
                drag.mode = Drag::Resize;
                drag.primaryId = nn.id;
                drag.audPitch = nn.pitch;
            }

            drag.beat0 = beat;
            drag.pitch0 = pitch;
            for (auto& n : clip->notes)
                if (owner.selected.count (n.id)) drag.orig[n.id] = n;

            owner.engine.auditionNote (owner.trackId, drag.audPitch, true);
            owner.host.markDirty();
            owner.host.contentChanged();
            repaint();
        }

        void mouseDrag (const MouseEvent& e) override
        {
            if (drag.mode == Drag::None) return;
            auto* clip = owner.getClip();
            if (clip == nullptr || drag.orig.find (drag.primaryId) == drag.orig.end()) return;

            const double beat = e.x / owner.ppb;
            const int pitch = jlimit (0, 127, 127 - e.y / kRowH);
            const Note prim = drag.orig[drag.primaryId];
            const double grid = owner.snapBeats;
            int newPrimaryPitch = prim.pitch;

            {
                const ScopedLock sl (owner.engine.lock);
                if (drag.mode == Drag::Move)
                {
                    double dB = ui::snapTo (prim.start + (beat - drag.beat0), grid) - prim.start;
                    int dP = pitch - drag.pitch0;
                    double minStart = 1.0e9; int minP = 127, maxP = 0;
                    for (auto& kv : drag.orig)
                    {
                        minStart = jmin (minStart, kv.second.start);
                        minP = jmin (minP, kv.second.pitch);
                        maxP = jmax (maxP, kv.second.pitch);
                    }
                    if (minStart + dB < 0.0) dB = -minStart;
                    dP = jlimit (-minP, 127 - maxP, dP);
                    for (auto& n : clip->notes)
                    {
                        auto it = drag.orig.find (n.id);
                        if (it == drag.orig.end()) continue;
                        n.start = it->second.start + dB;
                        n.pitch = it->second.pitch + dP;
                    }
                    newPrimaryPitch = prim.pitch + dP;
                }
                else
                {
                    const double minLen = grid > 0.0 ? grid : 0.05;
                    const double primEnd = prim.start + prim.length;
                    const double dLen = ui::snapTo (primEnd + (beat - drag.beat0), grid) - primEnd;
                    for (auto& n : clip->notes)
                    {
                        auto it = drag.orig.find (n.id);
                        if (it == drag.orig.end()) continue;
                        n.length = jmax (minLen, it->second.length + dLen);
                    }
                }
            }

            if (newPrimaryPitch != drag.audPitch)
            {
                owner.engine.auditionNote (owner.trackId, drag.audPitch, false);
                drag.audPitch = newPrimaryPitch;
                owner.engine.auditionNote (owner.trackId, drag.audPitch, true);
            }
            owner.host.contentChanged();
            repaint();
        }

        void mouseUp (const MouseEvent&) override
        {
            if (drag.mode == Drag::None) return;
            owner.engine.auditionNote (owner.trackId, drag.audPitch, false);
            if (auto* clip = owner.getClip())
                for (auto& n : clip->notes)
                    if (n.id == drag.primaryId && drag.mode == Drag::Resize) lastLength = n.length;
            drag = {};
            owner.host.markDirty();
            owner.host.contentChanged();
            repaint();
        }

        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
        {
            if (e.mods.isCtrlDown() || e.mods.isCommandDown())
                owner.setZoom (w.deltaY > 0 ? 1.15 : 1.0 / 1.15, e.x);
            else
                Component::mouseWheelMove (e, w);
        }

        bool keyPressed (const KeyPress& k) override
        {
            auto* clip = owner.getClip();
            if (clip == nullptr) return false;
            if (k == KeyPress::deleteKey || k == KeyPress::backspaceKey) { owner.deleteSelected(); return true; }
            if (k == KeyPress ('a', ModifierKeys::ctrlModifier, 0))
            {
                owner.selected.clear();
                for (auto& n : clip->notes) owner.selected.insert (n.id);
                repaint();
                return true;
            }
            if (k == KeyPress ('c', ModifierKeys::ctrlModifier, 0)) { owner.copyNotes (false); return true; }
            if (k == KeyPress ('x', ModifierKeys::ctrlModifier, 0)) { owner.copyNotes (true); return true; }
            if (k == KeyPress ('v', ModifierKeys::ctrlModifier, 0)) { owner.pasteNotes(); return true; }
            const bool up = k.getKeyCode() == KeyPress::upKey, down = k.getKeyCode() == KeyPress::downKey;
            const bool left = k.getKeyCode() == KeyPress::leftKey, right = k.getKeyCode() == KeyPress::rightKey;
            if ((up || down || left || right) && ! owner.selected.empty())
            {
                const int dP = (up ? 1 : down ? -1 : 0) * (k.getModifiers().isShiftDown() ? 12 : 1);
                const double step = owner.snapBeats > 0.0 ? owner.snapBeats : 0.25;
                const double dB = (right ? step : left ? -step : 0.0);
                {
                    const ScopedLock sl (owner.engine.lock);
                    for (auto& n : clip->notes)
                        if (owner.selected.count (n.id))
                        {
                            n.pitch = jlimit (0, 127, n.pitch + dP);
                            n.start = jmax (0.0, n.start + dB);
                        }
                }
                owner.host.markDirty();
                owner.host.contentChanged();
                repaint();
                return true;
            }
            return false;
        }

        struct Drag
        {
            enum Mode { None, Move, Resize };
            Mode mode = None;
            int primaryId = 0;
            double beat0 = 0.0;
            int pitch0 = 0;
            int audPitch = 60;
            std::map<int, Note> orig;
        } drag;

        PianoRoll& owner;
        int lastX = -1000;
        double lastLength = 0.0;
    };

    static bool isBlackKey (int pitch)
    {
        const int p = pitch % 12;
        return p == 1 || p == 3 || p == 6 || p == 8 || p == 10;
    }

    void updateGridSize();

    Label titleLabel, hintLabel;
    ComboBox snapBox;
    TextButton quantizeBtn, closeBtn;
    Keys keys { *this };
    Ruler ruler { *this };
    Grid grid { *this };
    SyncViewport keysVP, gridVP;
};

// ---------------------------------------------------------------------------
inline PianoRoll::PianoRoll (Engine& e, ui::Host& h) : engine (e), host (h)
{
    addAndMakeVisible (titleLabel);
    titleLabel.setFont (Font (FontOptions (15.0f, Font::bold)));
    titleLabel.setColour (Label::textColourId, ui::kText);

    addAndMakeVisible (snapBox);
    struct Opt { const char* name; double beats; };
    const Opt opts[] = { { "Snap: 1 bar", 4.0 }, { "Snap: 1/2", 2.0 }, { "Snap: 1/4", 1.0 }, { "Snap: 1/8", 0.5 },
                         { "Snap: 1/16", 0.25 }, { "Snap: 1/32", 0.125 }, { "Snap: off", 0.0 } };
    int id = 1;
    for (auto& o : opts) snapBox.addItem (o.name, id++);
    snapBox.setSelectedId (5, dontSendNotification);
    snapBox.onChange = [this]
    {
        static const double values[] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125, 0.0 };
        const int idx = jlimit (0, 6, snapBox.getSelectedId() - 1);
        snapBeats = idx == 0 ? engine.beatsPerBar() : values[idx];
        grid.repaint();
    };

    addAndMakeVisible (quantizeBtn);
    quantizeBtn.setButtonText ("Quantize");
    quantizeBtn.setTooltip ("Snap the start of the selected notes (or all notes) to the grid");
    quantizeBtn.setMouseClickGrabsKeyboardFocus (false);
    quantizeBtn.onClick = [this] { quantizeSelected(); };

    addAndMakeVisible (closeBtn);
    closeBtn.setButtonText ("Close");
    closeBtn.setMouseClickGrabsKeyboardFocus (false);
    closeBtn.onClick = [this] { host.closePianoRoll(); };

    addAndMakeVisible (hintLabel);
    hintLabel.setText ("Click: add a note   Drag: move   Drag right edge: resize   Right-click or Del: remove   Ctrl+wheel: zoom",
                       dontSendNotification);
    hintLabel.setFont (12.0f);
    hintLabel.setColour (Label::textColourId, ui::kDimText);
    hintLabel.setJustificationType (Justification::centredRight);

    addAndMakeVisible (ruler);
    addAndMakeVisible (keysVP);
    addAndMakeVisible (gridVP);
    keysVP.setViewedComponent (&keys, false);
    keysVP.setScrollBarsShown (false, false);
    gridVP.setViewedComponent (&grid, false);
    gridVP.setScrollBarsShown (true, true);
    keys.setSize (kKeysW, 128 * kRowH);

    gridVP.onScroll = [this] (Point<int> p)
    {
        ruler.scrollX = p.x;
        ruler.repaint();
        if (keysVP.getViewPositionY() != p.y) keysVP.setViewPosition (0, p.y);
    };
    keysVP.onScroll = [this] (Point<int> p)
    {
        if (gridVP.getViewPositionY() != p.y) gridVP.setViewPosition (gridVP.getViewPositionX(), p.y);
    };
}

inline void PianoRoll::setClip (int newTrackId, int newClipId)
{
    const bool sameClip = (newClipId == clipId);
    trackId = newTrackId;
    clipId = newClipId;
    if (! sameClip) selected.clear();

    if (auto* clip = getClip())
    {
        if (auto* t = engine.findTrack (trackId))
            titleLabel.setText ("Piano roll  -  " + t->name + "  -  bar " + String ((int) std::floor (clip->startBeat / engine.beatsPerBar() + 1.0e-6) + 1), dontSendNotification);
        updateGridSize();
        if (! sameClip)
        {
            int center = 64;
            if (! clip->notes.empty())
            {
                int lo = 127, hi = 0;
                for (auto& n : clip->notes) { lo = jmin (lo, n.pitch); hi = jmax (hi, n.pitch); }
                center = (lo + hi) / 2;
            }
            gridVP.setViewPosition (0, jmax (0, (127 - center) * kRowH - gridVP.getMaximumVisibleHeight() / 2));
        }
    }
    keys.repaint();
    ruler.repaint();
    grid.repaint();
}

inline void PianoRoll::refresh()
{
    if (getClip() == nullptr) return;
    updateGridSize();
    grid.repaint();
    ruler.repaint();
}

inline void PianoRoll::updateGridSize()
{
    auto* clip = getClip();
    const double len = clip != nullptr ? clip->lengthBeats : engine.beatsPerBar();
    grid.setSize (jmax (gridVP.getMaximumVisibleWidth(), (int) ((len + 8.0) * ppb)), 128 * kRowH);
}

inline void PianoRoll::setZoom (double factor, int anchorX)
{
    const double anchorBeat = anchorX / ppb;
    const int offsetInView = anchorX - gridVP.getViewPositionX();
    ppb = jlimit (16.0, 600.0, ppb * factor);
    updateGridSize();
    gridVP.setViewPosition (jmax (0, (int) (anchorBeat * ppb) - offsetInView), gridVP.getViewPositionY());
    ruler.repaint();
    grid.repaint();
}

inline void PianoRoll::updatePlayhead()
{
    if (isVisible()) grid.updatePlayhead();
}

inline void PianoRoll::deleteSelected()
{
    auto* clip = getClip();
    if (clip == nullptr || selected.empty()) return;
    {
        const ScopedLock sl (engine.lock);
        clip->notes.erase (std::remove_if (clip->notes.begin(), clip->notes.end(),
                                           [this] (const Note& n) { return selected.count (n.id) > 0; }),
                           clip->notes.end());
    }
    selected.clear();
    host.markDirty();
    host.contentChanged();
    grid.repaint();
}

inline void PianoRoll::copyNotes (bool cut)
{
    auto* clip = getClip();
    if (clip == nullptr || selected.empty()) return;
    auto& cb = ui::clipboard();
    cb.notes.clear();
    double first = 1.0e9;
    for (auto& n : clip->notes)
        if (selected.count (n.id)) { cb.notes.push_back (n); first = jmin (first, n.start); }
    if (cb.notes.empty()) return;
    for (auto& n : cb.notes) n.start -= first;
    if (cut) deleteSelected();
}

inline void PianoRoll::pasteNotes()
{
    auto* clip = getClip();
    auto& cb = ui::clipboard();
    if (clip == nullptr || cb.notes.empty()) return;

    // paste at the playhead when it is inside this clip, otherwise at the start of the clip
    const double head = engine.positionBeats.load() - clip->startBeat;
    double at = (head >= 0.0 && head < clip->lengthBeats) ? head : 0.0;
    if (snapBeats > 0.0) at = ui::snapTo (at, snapBeats);

    std::vector<int> newIds;
    {
        const ScopedLock sl (engine.lock);
        double maxEnd = clip->lengthBeats;
        for (auto n : cb.notes)
        {
            n.id = engine.nextId();
            n.start += at;
            maxEnd = jmax (maxEnd, n.start + n.length);
            newIds.push_back (n.id);
            clip->notes.push_back (n);
        }
        const double barLen = engine.beatsPerBar();
        clip->lengthBeats = std::ceil (maxEnd / barLen - 1.0e-9) * barLen;
    }
    selected.clear();
    for (int id : newIds) selected.insert (id);
    updateGridSize();
    host.markDirty();
    host.contentChanged();
    grid.repaint();
}

inline void PianoRoll::quantizeSelected()
{
    auto* clip = getClip();
    if (clip == nullptr) return;
    const double g = snapBeats > 0.0 ? snapBeats : 0.25;
    {
        const ScopedLock sl (engine.lock);
        for (auto& n : clip->notes)
            if (selected.empty() || selected.count (n.id))
                n.start = jmax (0.0, std::round (n.start / g) * g);
    }
    host.markDirty();
    host.contentChanged();
    grid.repaint();
}

inline void PianoRoll::resized()
{
    auto r = getLocalBounds();
    auto bar = r.removeFromTop (kBarH).reduced (8, 3);
    closeBtn.setBounds (bar.removeFromRight (64));
    bar.removeFromRight (6);
    quantizeBtn.setBounds (bar.removeFromRight (86));
    bar.removeFromRight (6);
    snapBox.setBounds (bar.removeFromRight (120));
    bar.removeFromRight (10);
    titleLabel.setBounds (bar.removeFromLeft (360));
    hintLabel.setBounds (bar);

    auto rulerRow = r.removeFromTop (kRulerH);
    rulerRow.removeFromLeft (kKeysW);
    ruler.setBounds (rulerRow);

    const int sb = gridVP.getScrollBarThickness();
    keysVP.setBounds (r.removeFromLeft (kKeysW).withTrimmedBottom (sb));
    gridVP.setBounds (r);
    updateGridSize();
}

inline void PianoRoll::paint (Graphics& g)
{
    g.fillAll (ui::kPanel);
    g.setColour (ui::kAccent);
    g.fillRect (0, 0, getWidth(), 2);
}
