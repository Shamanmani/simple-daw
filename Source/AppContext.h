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

    inline String formatBarBeat (double beats)
    {
        const double b = jmax (0.0, beats);
        const int bar = (int) std::floor (b / 4.0) + 1;
        const double inBar = b - std::floor (b / 4.0) * 4.0;
        return "Bar " + String (bar) + "  Beat " + String (inBar + 1.0, 2);
    }
}
