#pragma once

// Reads a standard MIDI file (.mid) into plain note data. Kept free of the rest of the app so it can be
// tested on its own. All times are in beats (quarter notes), the same unit the project uses.

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace midiimport
{
    struct ParsedNote
    {
        int pitch = 60;
        double start = 0.0;     // beats from the start of the file
        double length = 1.0;    // beats
        int velocity = 100;
    };

    struct Parsed
    {
        std::vector<ParsedNote> notes;   // sorted by start, then pitch
        double endBeat = 0.0;            // end of the last note, or of the file's tracks if that is later
        double fileBpm = 0.0;            // first tempo in the file, 0 when it has none
    };

    inline bool parse (const juce::File& file, Parsed& out, juce::String& error)
    {
        out = Parsed();

        juce::FileInputStream in (file);
        if (! in.openedOk()) { error = "could not open the file"; return false; }

        juce::MidiFile mf;
        if (! mf.readFrom (in)) { error = "this is not a valid MIDI file"; return false; }

        const int timeFormat = mf.getTimeFormat();
        if (timeFormat <= 0) { error = "this MIDI file uses SMPTE timing, which is not supported"; return false; }
        const double ticksPerBeat = (double) timeFormat;

        double endTicks = 0.0;
        for (int t = 0; t < mf.getNumTracks(); ++t)
        {
            const auto* src = mf.getTrack (t);
            if (src == nullptr) continue;

            juce::MidiMessageSequence seq (*src);
            seq.updateMatchedPairs();
            endTicks = std::max (endTicks, seq.getEndTime());

            for (int i = 0; i < seq.getNumEvents(); ++i)
            {
                auto* ev = seq.getEventPointer (i);
                const auto& m = ev->message;

                if (out.fileBpm <= 0.0 && m.isTempoMetaEvent())
                {
                    const double spq = m.getTempoSecondsPerQuarterNote();
                    if (spq > 0.0) out.fileBpm = 60.0 / spq;
                }

                if (! m.isNoteOn()) continue;       // note-ons with velocity 0 count as note-offs and are skipped here

                ParsedNote n;
                n.pitch = juce::jlimit (0, 127, m.getNoteNumber());
                n.velocity = juce::jlimit (1, 127, (int) m.getVelocity());
                n.start = std::max (0.0, m.getTimeStamp()) / ticksPerBeat;
                if (ev->noteOffObject != nullptr)
                    n.length = (ev->noteOffObject->message.getTimeStamp() - m.getTimeStamp()) / ticksPerBeat;
                else
                    n.length = 1.0;                  // note that never ends: give it one beat
                n.length = std::max (0.0625, n.length);

                out.endBeat = std::max (out.endBeat, n.start + n.length);
                out.notes.push_back (n);
            }
        }

        out.endBeat = std::max (out.endBeat, endTicks / ticksPerBeat);

        if (out.notes.empty()) { error = "there are no notes in this file"; return false; }

        std::stable_sort (out.notes.begin(), out.notes.end(), [] (const ParsedNote& a, const ParsedNote& b)
        {
            if (a.start != b.start) return a.start < b.start;
            return a.pitch < b.pitch;
        });
        return true;
    }
}
