#pragma once
#include "Engine.h"

// ---------------------------------------------------------------------------
// "Talk to Claude" support. No network access: the person copies a text description of the project into
// a chat with Claude, and pastes Claude's answer (a list of edits) back into the program.
//   exportProject  -> project as JSON text (tempo, tracks, MIDI notes, audio clip levels)
//   prepare/apply  -> read an {"edits": [...]} block and change the project
//   Snapshot       -> one level of undo for everything Claude changed
// All positions are in beats (quarter notes), counted from 0.
// ---------------------------------------------------------------------------
namespace claudelink
{
    inline String num (double v)
    {
        String s (v, 4);
        if (s.contains ("."))
        {
            s = s.trimCharactersAtEnd ("0");
            s = s.trimCharactersAtEnd (".");
        }
        return s.isEmpty() ? String ("0") : s;
    }

    inline String q (const String& s)
    {
        String o ("\"");
        for (auto c : s)
        {
            if (c == '"')       o += "\\\"";
            else if (c == '\\') o += "\\\\";
            else if (c < 32)    o += " ";
            else                o += String::charToString (c);
        }
        return o + "\"";
    }

    // ---- export -----------------------------------------------------------------
    struct AudioStats { double peak = 0.0, rms = 0.0; std::vector<float> peakPerBeat; };

    inline AudioStats audioStats (const AudioClip& c, double bpm)
    {
        AudioStats st;
        if (c.data == nullptr || c.lengthSamples <= 0 || bpm <= 0.0) return st;
        const int chans = c.data->getNumChannels();
        const int total = jmin (c.lengthSamples, c.data->getNumSamples() - c.offsetSamples);
        if (total <= 0 || chans <= 0) return st;
        const double spb = c.sampleRate * 60.0 / bpm;
        st.peakPerBeat.assign ((size_t) jlimit (1, 256, (int) std::ceil (total / spb)), 0.0f);

        double sum = 0.0;
        for (int ch = 0; ch < chans; ++ch)
        {
            const float* p = c.data->getReadPointer (ch) + c.offsetSamples;
            for (int i = 0; i < total; ++i)
            {
                const float a = std::abs (p[i]);
                sum += (double) a * a;
                st.peak = jmax (st.peak, (double) a);
                const size_t b = (size_t) (i / spb);
                if (b < st.peakPerBeat.size()) st.peakPerBeat[b] = jmax (st.peakPerBeat[b], a);
            }
        }
        st.rms = std::sqrt (sum / ((double) total * chans));
        return st;
    }

    inline String exportProject (Engine& engine, bool onlySection)
    {
        const double bpm = engine.bpm.load();
        const bool sec = onlySection && engine.hasLoopRange();
        const double rs = engine.loopStart.load(), re = engine.loopEnd.load();

        String s;
        s << "{\n";
        s << "  \"app\": \"Simple DAW\",\n";
        s << "  \"units\": \"all positions and lengths are in beats (quarter notes), counted from 0\",\n";
        s << "  \"tempo\": " << num (bpm) << ",\n";
        s << "  \"timeSignature\": \"" << engine.sigNum.load() << "/" << engine.sigDen.load() << "\",\n";
        s << "  \"beatsPerBar\": " << num (engine.beatsPerBar()) << ",\n";
        if (sec)
            s << "  \"onlyThisSection\": { \"start\": " << num (rs) << ", \"end\": " << num (re) << " },\n";
        s << "  \"noteFormat\": \"[pitch (60 = middle C), startInsideClip, length, velocity 1-127]\",\n";
        s << "  \"tracks\": [\n";

        for (size_t ti = 0; ti < engine.tracks.size(); ++ti)
        {
            auto& t = *engine.tracks[ti];
            s << "    { \"id\": " << t.id << ", \"name\": " << q (t.name)
              << ", \"type\": " << (t.type == Track::Type::Instrument ? "\"instrument\"" : "\"audio\"")
              << ", \"volume\": " << num (t.gain.load()) << ", \"pan\": " << num (t.pan.load())
              << ", \"mute\": " << (t.mute.load() ? "true" : "false")
              << ", \"solo\": " << (t.solo.load() ? "true" : "false") << ",\n";

            s << "      \"midiClips\": [";
            bool first = true;
            for (auto& c : t.midiClips)
            {
                if (sec && (c.endBeat() <= rs || c.startBeat >= re)) continue;
                s << (first ? "\n" : ",\n");
                first = false;
                s << "        { \"id\": " << c.id << ", \"name\": " << q (c.name) << ", \"start\": " << num (c.startBeat)
                  << ", \"length\": " << num (c.lengthBeats) << ", \"notes\": [";
                for (size_t i = 0; i < c.notes.size(); ++i)
                {
                    auto& n = c.notes[i];
                    s << (i ? "," : "") << "[" << n.pitch << "," << num (n.start) << "," << num (n.length) << "," << n.velocity << "]";
                }
                s << "] }";
            }
            s << (first ? "],\n" : "\n      ],\n");

            s << "      \"audioClips\": [";
            first = true;
            for (auto& c : t.audioClips)
            {
                const double len = c.lengthBeats (bpm);
                if (sec && (c.startBeat + len <= rs || c.startBeat >= re)) continue;
                const auto st = audioStats (c, bpm);
                s << (first ? "\n" : ",\n");
                first = false;
                s << "        { \"id\": " << c.id << ", \"name\": " << q (c.name) << ", \"start\": " << num (c.startBeat)
                  << ", \"length\": " << num (len) << ", \"peak\": " << num (st.peak) << ", \"rms\": " << num (st.rms)
                  << ", \"peakPerBeat\": [";
                for (size_t i = 0; i < st.peakPerBeat.size(); ++i)
                    s << (i ? "," : "") << String (st.peakPerBeat[i], 2);
                s << "] }";
            }
            s << (first ? "]\n" : "\n      ]\n");
            s << "    }" << (ti + 1 < engine.tracks.size() ? ",\n" : "\n");
        }
        s << "  ]\n}\n";
        return s;
    }

    // ---- undo snapshot --------------------------------------------------------------
    struct Snapshot
    {
        struct T
        {
            int id = 0;
            String name;
            float gain = 0.8f, pan = 0.0f;
            bool mute = false, solo = false;
            std::vector<MidiClip> midi;
            std::vector<AudioClip> audio;
        };
        bool valid = false;
        double bpm = 120.0;
        int num = 4, den = 4;
        std::vector<T> tracks;
    };

    inline Snapshot takeSnapshot (Engine& engine)
    {
        Snapshot sn;
        sn.valid = true;
        sn.bpm = engine.bpm.load();
        sn.num = engine.sigNum.load();
        sn.den = engine.sigDen.load();
        for (auto& tp : engine.tracks)
        {
            Snapshot::T t;
            t.id = tp->id; t.name = tp->name; t.gain = tp->gain.load(); t.pan = tp->pan.load();
            t.mute = tp->mute.load(); t.solo = tp->solo.load();
            t.midi = tp->midiClips; t.audio = tp->audioClips;
            sn.tracks.push_back (std::move (t));
        }
        return sn;
    }

    inline void restoreSnapshot (Engine& engine, const Snapshot& sn)
    {
        const ScopedLock sl (engine.lock);
        engine.bpm = sn.bpm;
        engine.sigNum = sn.num;
        engine.sigDen = sn.den;
        for (auto& t : sn.tracks)
            if (auto* tp = engine.findTrack (t.id))
            {
                tp->name = t.name; tp->gain = t.gain; tp->pan = t.pan; tp->mute = t.mute; tp->solo = t.solo;
                tp->midiClips = t.midi;
                tp->audioClips = t.audio;
            }
    }

    // ---- reading Claude's edits ---------------------------------------------------------
    inline MidiClip* findMidi (Track& t, int id)
    {
        for (auto& c : t.midiClips) if (c.id == id) return &c;
        return nullptr;
    }

    inline AudioClip* findAudio (Track& t, int id)
    {
        for (auto& c : t.audioClips) if (c.id == id) return &c;
        return nullptr;
    }

    inline String trackLabel (Engine& engine, int id)
    {
        if (auto* t = engine.findTrack (id)) return "track '" + t->name + "'";
        return "track #" + String (id);
    }

    inline double prop (const var& o, const char* name, double fallback)
    {
        return o.hasProperty (name) ? (double) o.getProperty (name, var (fallback)) : fallback;
    }

    // Reads notes written as [pitch, start, length, velocity] or {"pitch":..,"start":..,"length":..,"velocity":..}.
    inline bool readNotes (Engine& engine, const var& arr, std::vector<Note>& out, String& why)
    {
        const auto* a = arr.getArray();
        if (a == nullptr) { why = "\"notes\" must be a list"; return false; }
        for (auto& item : *a)
        {
            Note n;
            double pitch = 60, start = 0, length = 1, vel = 100;
            if (const auto* v = item.getArray())
            {
                if (v->size() < 3) continue;
                pitch = (double) (*v)[0]; start = (double) (*v)[1]; length = (double) (*v)[2];
                if (v->size() > 3) vel = (double) (*v)[3];
            }
            else if (item.isObject())
            {
                pitch = prop (item, "pitch", 60); start = prop (item, "start", 0);
                length = prop (item, "length", 1); vel = prop (item, "velocity", 100);
            }
            else continue;
            if (pitch < 0 || pitch > 127 || start < 0 || length <= 0.0) continue;
            n.id = engine.nextId();
            n.pitch = (int) std::lround (pitch);
            n.start = start;
            n.length = jmax (0.02, length);
            n.velocity = jlimit (1, 127, (int) std::lround (vel));
            out.push_back (n);
        }
        return true;
    }

    inline double roundUpToBars (Engine& engine, double beats)
    {
        const double bar = engine.beatsPerBar();
        return jmax (bar, std::ceil (beats / bar - 1.0e-9) * bar);
    }

    // Audio clips can share one buffer (after split / copy). Before changing samples, give the clip its own copy
    // of just the part it uses, so other clips and the undo snapshot keep the original sound.
    inline void detachAudio (AudioClip& c)
    {
        const int total = jmax (0, jmin (c.lengthSamples, c.data->getNumSamples() - c.offsetSamples));
        auto nb = std::make_shared<AudioBuffer<float>> (c.data->getNumChannels(), total);
        for (int ch = 0; ch < nb->getNumChannels(); ++ch)
            nb->copyFrom (ch, 0, *c.data, ch, c.offsetSamples, total);
        c.data = nb;
        c.offsetSamples = 0;
        c.lengthSamples = total;
    }

    inline bool prepare (Engine& engine, const String& text, Array<var>& ops, StringArray& lines, String& error)
    {
        const int a = text.indexOfChar ('{'), b = text.lastIndexOfChar ('}');
        if (a < 0 || b <= a)
        {
            error = "The clipboard does not contain edits from Claude.\n\nIn the chat, copy the code block that Claude wrote (use its Copy button), and try again.";
            return false;
        }
        const var root = JSON::parse (text.substring (a, b + 1));
        const var edits = root.isObject() ? root.getProperty ("edits", var()) : var();
        const auto* arr = edits.getArray();
        if (arr == nullptr || arr->isEmpty())
        {
            error = "Could not read a list of edits from the clipboard. Ask Claude to send the changes again.";
            return false;
        }

        const StringArray known { "setTempo", "setTimeSignature", "setTrack", "addMidiClip", "replaceMidiClip",
                                  "moveClip", "duplicateClip", "deleteClip", "trimClip", "splitClip",
                                  "audioGain", "audioFade", "audioNormalize", "audioReverse" };
        for (auto& o : *arr)
        {
            const String op = o.getProperty ("op", var()).toString();
            if (! known.contains (op)) { lines.add ("(unknown edit '" + op + "' - will be skipped)"); continue; }
            ops.add (o);

            const int tid = (int) prop (o, "trackId", 0), cid = (int) prop (o, "clipId", 0);
            if (op == "setTempo")                lines.add ("Tempo: " + num (prop (o, "bpm", 0)) + " BPM");
            else if (op == "setTimeSignature")   lines.add ("Time signature: " + String ((int) prop (o, "numerator", 4)) + "/" + String ((int) prop (o, "denominator", 4)));
            else if (op == "setTrack")           lines.add ("Change " + trackLabel (engine, tid) + " (volume / pan / mute / solo / name)");
            else if (op == "addMidiClip")        lines.add ("New MIDI clip on " + trackLabel (engine, tid) + " at beat " + num (prop (o, "start", 0)));
            else if (op == "replaceMidiClip")    lines.add ("Rewrite MIDI clip #" + String (cid) + " on " + trackLabel (engine, tid));
            else if (op == "moveClip")           lines.add ("Move clip #" + String (cid) + " to beat " + num (prop (o, "start", 0)));
            else if (op == "duplicateClip")      lines.add ("Copy clip #" + String (cid) + " to beat " + num (prop (o, "start", 0)));
            else if (op == "deleteClip")         lines.add ("Delete clip #" + String (cid) + " on " + trackLabel (engine, tid));
            else if (op == "trimClip")           lines.add ("Trim clip #" + String (cid) + " on " + trackLabel (engine, tid));
            else if (op == "splitClip")          lines.add ("Split clip #" + String (cid) + " at beat " + num (prop (o, "at", 0)));
            else if (op == "audioGain")          lines.add ("Audio clip #" + String (cid) + ": gain " + num (prop (o, "gainDb", 0)) + " dB"
                                                            + (o.hasProperty ("from") || o.hasProperty ("to") ? " (part of the clip)" : ""));
            else if (op == "audioFade")          lines.add ("Audio clip #" + String (cid) + ": fade in " + num (prop (o, "fadeInBeats", 0))
                                                            + " / fade out " + num (prop (o, "fadeOutBeats", 0)) + " beats");
            else if (op == "audioNormalize")     lines.add ("Audio clip #" + String (cid) + ": normalize to " + num (prop (o, "peakDb", -1)) + " dB peak");
            else if (op == "audioReverse")       lines.add ("Audio clip #" + String (cid) + ": reverse");
        }
        if (ops.isEmpty()) { error = "There are no edits in the clipboard that this version understands."; return false; }
        return true;
    }

    // ---- applying one edit --------------------------------------------------------------
    inline bool applyOne (Engine& engine, const String& op, const var& o, String& why)
    {
        const int tid = (int) prop (o, "trackId", 0), cid = (int) prop (o, "clipId", 0);

        if (op == "setTempo")
        {
            const double v = prop (o, "bpm", 0);
            if (v < 30 || v > 300) { why = "tempo must be 30-300"; return false; }
            engine.bpm = v;
            return true;
        }
        if (op == "setTimeSignature")
        {
            const int n = (int) prop (o, "numerator", 4), d = (int) prop (o, "denominator", 4);
            if (n < 1 || n > 32 || (d != 2 && d != 4 && d != 8 && d != 16)) { why = "unsupported time signature"; return false; }
            engine.sigNum = n;
            engine.sigDen = d;
            return true;
        }

        auto* t = engine.findTrack (tid);
        if (t == nullptr) { why = "no such track"; return false; }

        if (op == "setTrack")
        {
            if (o.hasProperty ("name"))   t->name = o.getProperty ("name", var()).toString();
            if (o.hasProperty ("volume")) t->gain = (float) jlimit (0.0, 1.5, prop (o, "volume", 0.8));
            if (o.hasProperty ("pan"))    t->pan = (float) jlimit (-1.0, 1.0, prop (o, "pan", 0.0));
            if (o.hasProperty ("mute"))   t->mute = (bool) o.getProperty ("mute", var (false));
            if (o.hasProperty ("solo"))   t->solo = (bool) o.getProperty ("solo", var (false));
            return true;
        }

        if (op == "addMidiClip")
        {
            if (t->type != Track::Type::Instrument) { why = "not an instrument track"; return false; }
            MidiClip c;
            c.id = engine.nextId();
            c.name = o.hasProperty ("name") ? o.getProperty ("name", var()).toString() : String ("MIDI");
            c.startBeat = jmax (0.0, prop (o, "start", 0.0));
            if (! readNotes (engine, o.getProperty ("notes", var (Array<var>())), c.notes, why)) return false;
            double end = 0.0;
            for (auto& n : c.notes) end = jmax (end, n.start + n.length);
            c.lengthBeats = o.hasProperty ("length") ? jmax (0.25, prop (o, "length", 4.0)) : roundUpToBars (engine, end);
            t->midiClips.push_back (std::move (c));
            return true;
        }

        if (op == "replaceMidiClip")
        {
            auto* c = findMidi (*t, cid);
            if (c == nullptr) { why = "no such MIDI clip"; return false; }
            if (o.hasProperty ("name"))  c->name = o.getProperty ("name", var()).toString();
            if (o.hasProperty ("start")) c->startBeat = jmax (0.0, prop (o, "start", c->startBeat));
            if (o.hasProperty ("notes"))
            {
                std::vector<Note> notes;
                if (! readNotes (engine, o.getProperty ("notes", var()), notes, why)) return false;
                c->notes = std::move (notes);
            }
            double end = 0.0;
            for (auto& n : c->notes) end = jmax (end, n.start + n.length);
            if (o.hasProperty ("length")) c->lengthBeats = jmax (0.25, prop (o, "length", c->lengthBeats));
            else if (end > c->lengthBeats) c->lengthBeats = roundUpToBars (engine, end);
            return true;
        }

        const double bpm = engine.bpm.load();

        if (op == "audioGain" || op == "audioFade" || op == "audioNormalize" || op == "audioReverse")
        {
            auto* c = findAudio (*t, cid);
            if (c == nullptr || c->data == nullptr) { why = "no such audio clip"; return false; }
            detachAudio (*c);
            auto& buf = *c->data;
            const int total = buf.getNumSamples();
            const double spb = c->sampleRate * 60.0 / bpm;

            // optional part of the clip, in absolute beats
            const int s0 = jlimit (0, total, o.hasProperty ("from") ? (int) std::lround ((prop (o, "from", 0) - c->startBeat) * spb) : 0);
            const int s1 = jlimit (s0, total, o.hasProperty ("to") ? (int) std::lround ((prop (o, "to", 0) - c->startBeat) * spb) : total);
            if (s1 - s0 < 2) { why = "nothing to change in that range"; return true; }

            if (op == "audioGain")
            {
                const double db = jlimit (-100.0, 24.0, prop (o, "gainDb", 0.0));
                const float g = db <= -80.0 ? 0.0f : (float) Decibels::decibelsToGain (db);
                for (int ch = 0; ch < buf.getNumChannels(); ++ch) buf.applyGain (ch, s0, s1 - s0, g);
            }
            else if (op == "audioFade")
            {
                const int fi = jlimit (0, total, (int) std::lround (jmax (0.0, prop (o, "fadeInBeats", 0.0)) * spb));
                const int fo = jlimit (0, total, (int) std::lround (jmax (0.0, prop (o, "fadeOutBeats", 0.0)) * spb));
                for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                {
                    if (fi > 0) buf.applyGainRamp (ch, 0, fi, 0.0f, 1.0f);
                    if (fo > 0) buf.applyGainRamp (ch, total - fo, fo, 1.0f, 0.0f);
                }
            }
            else if (op == "audioNormalize")
            {
                const float peak = buf.getMagnitude (0, total);
                if (peak < 1.0e-5f) { why = "the clip is silent"; return false; }
                const float g = (float) Decibels::decibelsToGain (jlimit (-60.0, 0.0, prop (o, "peakDb", -1.0))) / peak;
                buf.applyGain (g);
            }
            else   // audioReverse
            {
                for (int ch = 0; ch < buf.getNumChannels(); ++ch) buf.reverse (ch, s0, s1 - s0);
            }
            c->buildPeaks();
            return true;
        }

        if (op == "deleteClip")
        {
            const auto sizeBefore = t->midiClips.size() + t->audioClips.size();
            t->midiClips.erase (std::remove_if (t->midiClips.begin(), t->midiClips.end(),
                                                [&] (const MidiClip& c) { return c.id == cid; }), t->midiClips.end());
            t->audioClips.erase (std::remove_if (t->audioClips.begin(), t->audioClips.end(),
                                                 [&] (const AudioClip& c) { return c.id == cid; }), t->audioClips.end());
            if (t->midiClips.size() + t->audioClips.size() == sizeBefore) { why = "no such clip"; return false; }
            return true;
        }

        if (op == "moveClip" || op == "duplicateClip")
        {
            const bool copy = op == "duplicateClip";
            Track* dest = o.hasProperty ("toTrackId") ? engine.findTrack ((int) prop (o, "toTrackId", 0)) : t;
            if (dest == nullptr) { why = "no such destination track"; return false; }
            const double start = jmax (0.0, prop (o, "start", 0.0));

            if (auto* mc = findMidi (*t, cid))
            {
                if (dest->type != Track::Type::Instrument) { why = "destination track has the wrong type"; return false; }
                MidiClip c = *mc;
                c.startBeat = start;
                if (copy) { c.id = engine.nextId(); for (auto& n : c.notes) n.id = engine.nextId(); }
                else t->midiClips.erase (t->midiClips.begin() + (long) (mc - t->midiClips.data()));
                dest->midiClips.push_back (std::move (c));
                return true;
            }
            if (auto* ac = findAudio (*t, cid))
            {
                if (dest->type != Track::Type::Audio) { why = "destination track has the wrong type"; return false; }
                AudioClip c = *ac;
                c.startBeat = start;
                if (copy) c.id = engine.nextId();
                else t->audioClips.erase (t->audioClips.begin() + (long) (ac - t->audioClips.data()));
                dest->audioClips.push_back (std::move (c));
                return true;
            }
            why = "no such clip";
            return false;
        }

        if (op == "trimClip")
        {
            if (auto* c = findMidi (*t, cid))
            {
                const double newStart = jmax (0.0, prop (o, "start", c->startBeat));
                const double newEnd = prop (o, "end", c->endBeat());
                if (newEnd - newStart < 0.05) { why = "clip would be empty"; return false; }
                const double shift = newStart - c->startBeat, newLen = newEnd - newStart;
                std::vector<Note> keep;
                for (auto n : c->notes)
                {
                    double ns = n.start - shift, ne = ns + n.length;
                    if (ne <= 0.0 || ns >= newLen) continue;
                    ns = jmax (0.0, ns); ne = jmin (newLen, ne);
                    n.start = ns; n.length = ne - ns;
                    keep.push_back (n);
                }
                c->notes = std::move (keep);
                c->startBeat = newStart;
                c->lengthBeats = newLen;
                return true;
            }
            if (auto* c = findAudio (*t, cid))
            {
                const double spb = c->sampleRate * 60.0 / bpm;
                const double newStart = prop (o, "start", c->startBeat);
                const double newEnd = prop (o, "end", c->startBeat + c->lengthBeats (bpm));
                const int from = jlimit (0, c->lengthSamples, (int) std::lround ((newStart - c->startBeat) * spb));
                const int to = jlimit (from, c->lengthSamples, (int) std::lround ((newEnd - c->startBeat) * spb));
                if (to - from < 64) { why = "clip would be empty"; return false; }
                c->startBeat += from / spb;
                c->offsetSamples += from;
                c->lengthSamples = to - from;
                return true;
            }
            why = "no such clip";
            return false;
        }

        if (op == "splitClip")
        {
            const double at = prop (o, "at", -1.0);
            if (auto* c = findMidi (*t, cid))
            {
                if (at <= c->startBeat + 0.05 || at >= c->endBeat() - 0.05) { why = "split point is outside the clip"; return false; }
                const double leftLen = at - c->startBeat;
                MidiClip right;
                right.id = engine.nextId();
                right.name = c->name;
                right.startBeat = at;
                right.lengthBeats = c->lengthBeats - leftLen;
                std::vector<Note> keep;
                for (auto& n : c->notes)
                {
                    if (n.start < leftLen) keep.push_back (n);
                    else { Note m = n; m.start -= leftLen; right.notes.push_back (m); }
                }
                c->notes = std::move (keep);
                c->lengthBeats = leftLen;
                t->midiClips.push_back (std::move (right));
                return true;
            }
            if (auto* c = findAudio (*t, cid))
            {
                const double spb = c->sampleRate * 60.0 / bpm;
                const int cut = (int) std::lround ((at - c->startBeat) * spb);
                if (cut <= 64 || cut >= c->lengthSamples - 64) { why = "split point is outside the clip"; return false; }
                AudioClip right = *c;
                right.id = engine.nextId();
                right.startBeat = at;
                right.offsetSamples = c->offsetSamples + cut;
                right.lengthSamples = c->lengthSamples - cut;
                c->lengthSamples = cut;
                t->audioClips.push_back (std::move (right));
                return true;
            }
            why = "no such clip";
            return false;
        }

        why = "unknown edit";
        return false;
    }

    struct ApplyResult { int applied = 0; StringArray problems; };

    inline ApplyResult apply (Engine& engine, const Array<var>& ops)
    {
        ApplyResult r;
        const ScopedLock sl (engine.lock);
        for (auto& o : ops)
        {
            const String op = o.getProperty ("op", var()).toString();
            String why;
            if (applyOne (engine, op, o, why)) ++r.applied;
            else r.problems.add (op + ": " + why);
        }
        return r;
    }
}
