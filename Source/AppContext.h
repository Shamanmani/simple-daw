#pragma once
#include "Engine.h"

namespace ui
{
    constexpr int kRulerH = 26;
    constexpr int kTrackH = 112;
    constexpr int kHeaderW = 310;

    inline const Colour kBg        { 0xff181b1f };
    inline const Colour kLane1     { 0xff22262b };
    inline const Colour kLane2     { 0xff1e2226 };
    inline const Colour kPanel     { 0xff2a2f35 };
    inline const Colour kPanelHi   { 0xff353b42 };
    inline const Colour kText      { 0xffd9e0e6 };
    inline const Colour kDimText   { 0xff8d99a4 };
    inline const Colour kAccent    { 0xff3fb6a8 };
    inline const Colour kMidiClip  { 0xff4d7fd6 };
    inline const Colour kAudioClip { 0xff3da878 };
    inline const Colour kRed       { 0xffe5484d };
    inline const Colour kOrange    { 0xffe08a2e };
    inline const Colour kYellow    { 0xffd9c13b };

    struct Selection
    {
        int trackId = 0;
        int clipId = 0;
        bool isMidi = false;
        bool valid() const { return clipId != 0; }
    };

    // What the arrangement / piano roll need from the main window.
    struct Host
    {
        virtual ~Host() = default;
        virtual void markDirty() = 0;
        virtual void contentChanged() = 0;      // clips were added / moved / resized
        virtual void pickPlugin (int trackId, bool instrument) = 0;
        virtual void openPluginEditor (AudioPluginInstance& p) = 0;
        virtual void selectClip (const Selection& s) = 0;
        virtual Selection getSelection() const = 0;
        virtual void closePianoRoll() = 0;
    };

    struct ViewState
    {
        double pxPerBeat = 48.0;
    };

    inline double snapTo (double v, double grid)
    {
        return grid > 0.0 ? std::round (v / grid) * grid : v;
    }

    // beatsPerBar and beatUnit are in quarter notes (see Engine::beatsPerBar / beatUnit).
    inline String formatBarBeat (double beats, double beatsPerBar, double beatUnit)
    {
        const double b = jmax (0.0, beats);
        const double barStart = std::floor (b / beatsPerBar) * beatsPerBar;
        const int bar = (int) std::floor (b / beatsPerBar) + 1;
        return "Bar " + String (bar) + "  Beat " + String ((b - barStart) / beatUnit + 1.0, 2);
    }

    // Copy / paste storage shared by the arrangement and the piano roll.
    struct Clipboard
    {
        enum class Kind { None, MidiClip, AudioClip, Section };
        Kind kind = Kind::None;

        // Kind::Section: everything inside a selected section, from all tracks
        struct Piece
        {
            int trackId = 0;
            bool isMidi = true;
            MidiClip midi;
            AudioClip audio;
            double rel = 0.0;        // start relative to the beginning of the section
        };
        std::vector<Piece> pieces;
        MidiClip midi;
        AudioClip audio;
        int sourceTrackId = 0;

        std::vector<Note> notes;       // from the piano roll; start is relative to the earliest note
    };

    inline Clipboard& clipboard()
    {
        static Clipboard c;
        return c;
    }
}
