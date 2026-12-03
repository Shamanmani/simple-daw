#include "Engine.h"

namespace
{
    constexpr float kPi = 3.14159265358979f;
}

// ===========================================================================
Engine::Engine()
{
    formatManager.addDefaultFormats();
    masterBuf.setSize (2, kMaxChunk);
    silence.setSize (1, kMaxChunk);
    silence.clear();
    liveMidi.ensureSize (4096);
    auditionMidi.ensureSize (1024);
    trackMidi.ensureSize (8192);
    midiCollector.reset (sampleRate);
    auditionCollector.reset (sampleRate);
    writerThread.startThread();
}

Engine::~Engine()
{
    deviceManager.removeMidiInputDeviceCallback ({}, &midiSniffer);
    deviceManager.removeMidiInputDeviceCallback ({}, &midiCollector);
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();
    {
        const ScopedLock sl (clockLock);
        clockOuts.clear();
    }
    writerThread.stopThread (2000);
    clearProject();
}

String Engine::initAudio (const XmlElement* savedState)
{
    auto err = deviceManager.initialise (2, 2, savedState, true);
    deviceManager.addAudioCallback (this);
    deviceManager.addMidiInputDeviceCallback ({}, &midiCollector);
    deviceManager.addMidiInputDeviceCallback ({}, &midiSniffer);
    pollMidiDevices();
    return err;
}

void Engine::pollMidiDevices()
{
    for (auto& d : MidiInput::getAvailableDevices())
    {
        if (! seenMidiIds.contains (d.identifier))
        {
            seenMidiIds.add (d.identifier);
            if (! deviceManager.isMidiInputDeviceEnabled (d.identifier))
                deviceManager.setMidiInputDeviceEnabled (d.identifier, true);
        }
    }

    // Open the MIDI output that has the same name as an enabled keyboard (e.g. "V25") for sending clock.
    StringArray enabledInputNames;
    for (auto& d : MidiInput::getAvailableDevices())
        if (deviceManager.isMidiInputDeviceEnabled (d.identifier)) enabledInputNames.add (d.name);

    const auto outs = MidiOutput::getAvailableDevices();
    const ScopedLock sl (clockLock);

    for (int i = (int) clockOuts.size(); --i >= 0;)      // forget outputs that were unplugged
    {
        bool still = false;
        for (auto& d : outs) if (d.identifier == clockOuts[(size_t) i]->getIdentifier()) still = true;
        if (! still) clockOuts.erase (clockOuts.begin() + i);
    }
    for (auto& d : outs)
    {
        if (! enabledInputNames.contains (d.name)) continue;
        bool open = false;
        for (auto& o : clockOuts) if (o->getIdentifier() == d.identifier) open = true;
        if (open) continue;
        if (auto o = MidiOutput::openDevice (d.identifier))     // fails quietly if another program holds it
        {
            o->startBackgroundThread();
            clockOuts.push_back (std::move (o));
        }
    }
}

// ===========================================================================
// Plug-in helpers
void Engine::configurePlugin (AudioPluginInstance& p, double sr)
{
    auto layout = p.getBusesLayout();
    for (auto& b : layout.inputBuses)  b = AudioChannelSet::stereo();
    for (auto& b : layout.outputBuses) b = AudioChannelSet::stereo();
    if (! p.setBusesLayout (layout))
        p.enableAllBuses();
    p.setRateAndBufferSizeDetails (sr, kMaxChunk);
    p.prepareToPlay (sr, kMaxChunk);
}

void Engine::destroyPlugin (std::unique_ptr<AudioPluginInstance> p)
{
    if (p == nullptr) return;
    if (onPluginWillBeDestroyed) onPluginWillBeDestroyed (p.get());
    p.reset();
}

void Engine::ensureTrackBuffer (Track& t)
{
    int needed = 2;
    auto consider = [&] (AudioPluginInstance* p)
    {
        if (p != nullptr)
            needed = jmax (needed, p->getTotalNumInputChannels(), p->getTotalNumOutputChannels());
    };
    consider (t.instrument.get());
    for (auto& fx : t.effects) consider (fx.plugin.get());
    if (t.buffer.getNumChannels() < needed)
        t.buffer.setSize (needed, kMaxChunk, true, true, true);
}

void Engine::loadPluginAsync (const PluginDescription& desc,
                              std::function<void (std::unique_ptr<AudioPluginInstance>, const String&)> done)
{
    formatManager.createPluginInstanceAsync (desc, sampleRate, kMaxChunk,
        [done = std::move (done)] (std::unique_ptr<AudioPluginInstance> inst, const String& err)
        {
            done (std::move (inst), err);
        });
}

void Engine::setInstrument (int trackId, std::unique_ptr<AudioPluginInstance> plugin, const PluginDescription& desc)
{
    configurePlugin (*plugin, sampleRate);
    std::unique_ptr<AudioPluginInstance> old;
    {
        const ScopedLock sl (lock);
        if (auto* t = findTrack (trackId))
        {
            old = std::move (t->instrument);
            t->instrument = std::move (plugin);
            t->instrumentDesc = desc;
            ensureTrackBuffer (*t);
        }
    }
    destroyPlugin (std::move (old));
    destroyPlugin (std::move (plugin));   // only non-null if the track vanished meanwhile
    sendChangeMessage();
}

void Engine::addEffect (int trackId, std::unique_ptr<AudioPluginInstance> plugin, const PluginDescription& desc)
{
    configurePlugin (*plugin, sampleRate);
    {
        const ScopedLock sl (lock);
        if (auto* t = findTrack (trackId))
        {
            Track::Fx fx;
            fx.plugin = std::move (plugin);
            fx.desc = desc;
            t->effects.push_back (std::move (fx));
            ensureTrackBuffer (*t);
        }
    }
    destroyPlugin (std::move (plugin));
    sendChangeMessage();
}

void Engine::removeInstrument (int trackId)
{
    std::unique_ptr<AudioPluginInstance> old;
    {
        const ScopedLock sl (lock);
        if (auto* t = findTrack (trackId)) old = std::move (t->instrument);
    }
    destroyPlugin (std::move (old));
    sendChangeMessage();
}

void Engine::removeEffect (int trackId, int index)
{
    std::unique_ptr<AudioPluginInstance> old;
    {
        const ScopedLock sl (lock);
        if (auto* t = findTrack (trackId))
            if (isPositiveAndBelow (index, (int) t->effects.size()))
            {
                old = std::move (t->effects[(size_t) index].plugin);
                t->effects.erase (t->effects.begin() + index);
            }
    }
    destroyPlugin (std::move (old));
    sendChangeMessage();
}

// ===========================================================================
// Tracks
Track* Engine::addTrack (Track::Type type)
{
    auto t = std::make_unique<Track>();
    t->id = nextId();
    t->type = type;
    int count = 1;
    for (auto& o : tracks) if (o->type == type) ++count;
    t->name = (type == Track::Type::Audio ? "Audio " : "Instrument ") + String (count);
    t->buffer.setSize (2, kMaxChunk);
    t->buffer.clear();
    if (type == Track::Type::Instrument) t->armed = true;

    Track* raw = t.get();
    {
        const ScopedLock sl (lock);
        tracks.push_back (std::move (t));
    }
    sendChangeMessage();
    return raw;
}

void Engine::removeTrack (int trackId)
{
    std::unique_ptr<Track> old;
    {
        const ScopedLock sl (lock);
        for (size_t i = 0; i < tracks.size(); ++i)
            if (tracks[i]->id == trackId)
            {
                old = std::move (tracks[i]);
                tracks.erase (tracks.begin() + (long) i);
                break;
            }
    }
    if (old != nullptr)
    {
        destroyPlugin (std::move (old->instrument));
        for (auto& fx : old->effects) destroyPlugin (std::move (fx.plugin));
        old.reset();
    }
    sendChangeMessage();
}

Track* Engine::findTrack (int trackId) const
{
    for (auto& t : tracks) if (t->id == trackId) return t.get();
    return nullptr;
}

double Engine::getProjectEndBeat() const
{
    double e = 0.0;
    const double b = bpm.load();
    for (auto& t : tracks)
    {
        for (auto& c : t->midiClips) e = jmax (e, c.endBeat());
        for (auto& c : t->audioClips) e = jmax (e, c.startBeat + c.lengthBeats (b));
    }
    return e;
}

StringArray Engine::getInputChoiceNames (int numInputs)
{
    StringArray names;
    for (int i = 0; i < numInputs; ++i) names.add ("In " + String (i + 1));
    for (int i = 0; i + 1 < numInputs; i += 2) names.add ("In " + String (i + 1) + "+" + String (i + 2));
    if (names.isEmpty()) names.add ("No input");
    return names;
}

void Engine::resolveInput (const Track& t, int numInputs, int& first, int& num) const
{
    first = 0; num = 1;
    if (numInputs <= 0) return;
    if (t.inputChoice < numInputs)
    {
        first = jmax (0, t.inputChoice);
    }
    else
    {
        const int pair = t.inputChoice - numInputs;
        if (pair * 2 + 1 < numInputs) { first = pair * 2; num = 2; }
    }
}

// ===========================================================================
// Transport
void Engine::resetClick (double beat)
{
    const double pos = beat / beatUnit();
    const double fl = std::floor (pos);
    const int64 idx = (int64) fl;
    clickLastBeat.store (std::abs (pos - fl) < 1.0e-9 ? idx - 1 : idx);
}

void Engine::play()
{
    if (playing.load()) return;
    playStartBeat = positionBeats.load();
    resetClick (playStartBeat);
    allNotesOffRequested = true;
    playing = true;
}

void Engine::stop()
{
    if (recording.load())
    {
        finishRecording();
    }
    else
    {
        playing = false;
        allNotesOffRequested = true;
        positionBeats = playStartBeat;
    }
    sendChangeMessage();
}

void Engine::setPosition (double beats)
{
    beats = jmax (0.0, beats);
    positionBeats = beats;
    playStartBeat = beats;
    resetClick (beats);
    allNotesOffRequested = true;
}

void Engine::auditionNote (int trackId, int pitch, bool on)
{
    auditionTrackId = trackId;
    auto m = on ? MidiMessage::noteOn (1, pitch, (uint8) 100) : MidiMessage::noteOff (1, pitch);
    m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001);
    auditionCollector.addMessageToQueue (m);
}

bool Engine::startRecording (String& error)
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr) { error = "No audio device is open. Choose one in Audio/MIDI Settings."; return false; }

    recMidiTracks.clear();
    recAudioTracks.clear();
    for (auto& t : tracks)
        if (t->armed.load())
            (t->type == Track::Type::Instrument ? recMidiTracks : recAudioTracks).push_back (t->id);

    if (recMidiTracks.empty() && recAudioTracks.empty())
    {
        error = "Arm a track first: press the R button on the track you want to record.";
        return false;
    }

    const int numIn = device->getActiveInputChannels().countNumberOfSetBits();
    if (! recAudioTracks.empty() && numIn == 0)
    {
        error = "There is no audio input enabled. Open Audio/MIDI Settings and enable an input.";
        return false;
    }

    // open one temp file per armed audio track
    for (int id : recAudioTracks)
    {
        auto* t = findTrack (id);
        int first = 0, num = 1;
        resolveInput (*t, numIn, first, num);

        File f = File::createTempFile (".wav");
        std::unique_ptr<FileOutputStream> stream (f.createOutputStream());
        if (stream == nullptr) { error = "Could not create a temporary recording file."; return false; }

        WavAudioFormat wav;
        std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (stream.get(), sampleRate, (unsigned int) num, 24, {}, 0));
        if (w == nullptr) { error = "Could not start the recording file."; return false; }
        stream.release();

        const ScopedLock sl (lock);
        t->recWriter = std::make_unique<AudioFormatWriter::ThreadedWriter> (w.release(), writerThread, 65536);
        t->recChannels = num;
        t->recFile = f;
    }

    recFifo.reset();
    recEvents.clear();
    recordingMidi = ! recMidiTracks.empty();

    const double start = positionBeats.load();
    recStartBeat = start;
    playStartBeat = start;
    const double from = countInOn.load() ? start - beatsPerBar() : start;
    positionBeats = from;
    resetClick (from);
    allNotesOffRequested = true;
    recording = true;
    playing = true;
    return true;
}

void Engine::pollMidiRecording()
{
    int s1, b1, s2, b2;
    recFifo.prepareToRead (recFifo.getNumReady(), s1, b1, s2, b2);
    for (int i = 0; i < b1; ++i) recEvents.push_back (recFifoStore[(size_t) (s1 + i)]);
    for (int i = 0; i < b2; ++i) recEvents.push_back (recFifoStore[(size_t) (s2 + i)]);
    recFifo.finishedRead (b1 + b2);
}

void Engine::finishRecording()
{
    const double stopPos = positionBeats.load();
    const double startPos = recStartBeat.load();

    recording = false;
    playing = false;
    allNotesOffRequested = true;
    pollMidiRecording();
    recordingMidi = false;

    struct Take { int trackId; std::unique_ptr<AudioFormatWriter::ThreadedWriter> writer; File file; };
    std::vector<Take> takes;
    {
        const ScopedLock sl (lock);
        for (auto& t : tracks)
            if (t->recWriter != nullptr)
                takes.push_back ({ t->id, std::move (t->recWriter), t->recFile });
    }
    for (auto& tk : takes) tk.writer.reset();   // flush to disk

    int inLat = 0, outLat = 0;
    if (auto* dev = deviceManager.getCurrentAudioDevice())
    {
        inLat = dev->getInputLatencyInSamples();
        outLat = dev->getOutputLatencyInSamples();
    }

    const bool tooShort = stopPos <= startPos + 0.01;

    // audio takes
    for (auto& tk : takes)
    {
        if (! tooShort)
        {
            WavAudioFormat wav;
            if (auto stream = tk.file.createInputStream())
            {
                std::unique_ptr<AudioFormatReader> reader (wav.createReaderFor (stream.release(), true));
                if (reader != nullptr && reader->lengthInSamples > 1)
                {
                    const int len = (int) reader->lengthInSamples;
                    AudioClip c;
                    c.id = nextId();
                    c.sampleRate = reader->sampleRate;
                    c.data = std::make_shared<AudioBuffer<float>> ((int) reader->numChannels, len);
                    reader->read (c.data.get(), 0, len, 0, true, true);
                    c.offsetSamples = jmin (inLat + outLat, len - 1);   // latency compensation
                    c.lengthSamples = len - c.offsetSamples;
                    c.startBeat = startPos;
                    c.buildPeaks();

                    const ScopedLock sl (lock);
                    if (auto* t = findTrack (tk.trackId))
                    {
                        c.name = t->name;
                        t->audioClips.push_back (std::move (c));
                    }
                }
            }
        }
        tk.file.deleteFile();
    }

    // MIDI takes
    if (! tooShort && ! recMidiTracks.empty() && ! recEvents.empty())
    {
        const double outLatBeats = outLat * bpm.load() / 60.0 / sampleRate;
        const double barLen = beatsPerBar();
        const double clipStart = std::floor (startPos / barLen) * barLen;

        std::vector<Note> notes;
        int pending[128];
        std::fill (std::begin (pending), std::end (pending), -1);

        for (auto& e : recEvents)
        {
            const double b = e.beat - outLatBeats;
            const int p = jlimit (0, 127, e.pitch);
            if (e.on)
            {
                if (b < startPos - 0.05) continue;
                if (pending[p] >= 0)
                    notes[(size_t) pending[p]].length = jmax (0.0625, (b - clipStart) - notes[(size_t) pending[p]].start);
                Note n;
                n.pitch = p;
                n.start = jmax (0.0, b - clipStart);
                n.length = -1.0;
                n.velocity = jlimit (1, 127, e.velocity);
                notes.push_back (n);
                pending[p] = (int) notes.size() - 1;
            }
            else if (pending[p] >= 0)
            {
                notes[(size_t) pending[p]].length = jmax (0.0625, (b - clipStart) - notes[(size_t) pending[p]].start);
                pending[p] = -1;
            }
        }

        double maxEnd = stopPos - clipStart;
        for (int p = 0; p < 128; ++p)
            if (pending[p] >= 0)
                notes[(size_t) pending[p]].length = jmax (0.0625, (stopPos - clipStart) - notes[(size_t) pending[p]].start);
        for (auto& n : notes) maxEnd = jmax (maxEnd, n.start + n.length);

        if (! notes.empty())
        {
            const double clipLen = jmax (barLen, std::ceil (maxEnd / barLen) * barLen);
            const ScopedLock sl (lock);
            for (int id : recMidiTracks)
                if (auto* t = findTrack (id))
                {
                    MidiClip mc;
                    mc.id = nextId();
                    mc.name = t->name;
                    mc.startBeat = clipStart;
                    mc.lengthBeats = clipLen;
                    mc.notes = notes;
                    for (auto& n : mc.notes) n.id = nextId();
                    t->midiClips.push_back (std::move (mc));
                }
        }
    }

    recEvents.clear();
    positionBeats = startPos;
    sendChangeMessage();
}

// ===========================================================================
// Audio thread
void Engine::audioDeviceAboutToStart (AudioIODevice* device)
{
    const ScopedLock sl (lock);
    sampleRate = device->getCurrentSampleRate();
    midiCollector.reset (sampleRate);
    auditionCollector.reset (sampleRate);

    auto prep = [this] (AudioPluginInstance* p)
    {
        if (p == nullptr) return;
        p->releaseResources();
        p->setRateAndBufferSizeDetails (sampleRate, kMaxChunk);
        p->prepareToPlay (sampleRate, kMaxChunk);
    };
    for (auto& t : tracks)
    {
        prep (t->instrument.get());
        for (auto& fx : t->effects) prep (fx.plugin.get());
    }
}

void Engine::audioDeviceIOCallbackWithContext (const float* const* in, int numIn,
                                               float* const* out, int numOut,
                                               int numSamples, const AudioIODeviceCallbackContext& ctx)
{
    processAudioBlock (in, numIn, out, numOut, numSamples, ctx);

    const ScopedTryLock cl (clockLock);
    if (cl.isLocked() && ! clockOuts.empty())
    {
        const double tps = bpm.load() * 0.4 / sampleRate;           // MIDI clock ticks per sample
        MidiBuffer clk;
        double t = (1.0 - clockPhase) / tps;
        while (t < numSamples) { clk.addEvent (MidiMessage (0xf8), (int) t); t += 1.0 / tps; }
        clockPhase = std::fmod (clockPhase + tps * numSamples, 1.0);
        if (! clk.isEmpty())
            for (auto& o : clockOuts)
                o->sendBlockOfMessages (clk, Time::getMillisecondCounter() + 25.0, sampleRate);
    }
}

void Engine::processAudioBlock (const float* const* in, int numIn,
                                float* const* out, int numOut,
                                int numSamples, const AudioIODeviceCallbackContext&)
{
    ScopedNoDenormals noDenormals;
    const ScopedTryLock stl (lock);

    if (! stl.isLocked())
    {
        for (int c = 0; c < numOut; ++c)
            if (out[c] != nullptr) FloatVectorOperations::clear (out[c], numSamples);
        if (playing.load())
            positionBeats.store (positionBeats.load() + numSamples * bpm.load() / 60.0 / sampleRate);
        return;
    }

    const float* inPtrs[32];
    int offset = 0;
    while (offset < numSamples)
    {
        int n = jmin (kMaxChunk, numSamples - offset);
        const int ni = jmin (numIn, 32);

        // Looping: never run past the end of the loop region inside one chunk, so the jump back is sample-accurate.
        const double loopS = loopStart.load(), loopE = loopEnd.load();
        const bool looping = loopOn.load() && playing.load() && ! recording.load()
                             && loopE - loopS > 1.0e-6 && positionBeats.load() < loopE;
        if (looping)
        {
            const double bpsL = bpm.load() / 60.0 / sampleRate;
            n = jmin (n, jmax (1, (int) std::ceil ((loopE - positionBeats.load()) / bpsL)));
        }
        for (int c = 0; c < ni; ++c)
            inPtrs[c] = in[c] != nullptr ? in[c] + offset : silence.getReadPointer (0);

        processChunk (inPtrs, ni, n, true, true);

        for (int c = 0; c < numOut; ++c)
        {
            if (out[c] == nullptr) continue;
            float* d = out[c] + offset;
            if (numOut == 1)
            {
                const float* l = masterBuf.getReadPointer (0);
                const float* r = masterBuf.getReadPointer (1);
                for (int i = 0; i < n; ++i) d[i] = 0.5f * (l[i] + r[i]);
            }
            else if (c < 2)
                FloatVectorOperations::copy (d, masterBuf.getReadPointer (c), n);
            else
                FloatVectorOperations::clear (d, n);
        }
        if (looping)
        {
            const double pos = positionBeats.load();
            if (pos >= loopE - 1.0e-9)
            {
                positionBeats.store (loopS + (pos - loopE));
                resetClick (loopS);
                allNotesOffRequested = true;
            }
        }
        offset += n;
    }
}

void Engine::gatherMidiFromClips (const Track& t, double startBeat, double endBeat, double bps, int n, MidiBuffer& out)
{
    for (auto& c : t.midiClips)
    {
        if (c.startBeat >= endBeat || c.endBeat() < startBeat) continue;
        const double clipEnd = c.endBeat();
        for (auto& nt : c.notes)
        {
            const double on = c.startBeat + nt.start;
            if (on >= clipEnd) continue;
            const double off = jmax (on + 0.0005, jmin (on + nt.length - 0.0005, clipEnd));
            if (on >= startBeat && on < endBeat)
                out.addEvent (MidiMessage::noteOn (1, nt.pitch, (uint8) nt.velocity),
                              jlimit (0, n - 1, (int) ((on - startBeat) / bps)));
            if (off >= startBeat && off < endBeat)
                out.addEvent (MidiMessage::noteOff (1, nt.pitch),
                              jlimit (0, n - 1, (int) ((off - startBeat) / bps)));
        }
    }
}

void Engine::mixAudioClips (const Track& t, double startBeat, double bps, int n)
{
    const double beatsToSec = 60.0 / bpm.load();
    auto& buf = const_cast<Track&> (t).buffer;
    for (auto& c : t.audioClips)
    {
        if (c.data == nullptr || c.lengthSamples <= 1) continue;
        const double clipEndBeat = c.startBeat + c.lengthBeats (bpm.load());
        const double blockEnd = startBeat + n * bps;
        if (c.startBeat >= blockEnd || clipEndBeat <= startBeat) continue;

        const int i0 = jmax (0, (int) std::ceil ((c.startBeat - startBeat) / bps));
        const int i1 = jmin (n, (int) std::floor ((clipEndBeat - startBeat) / bps));
        const double step = c.sampleRate / sampleRate;
        const double base = c.offsetSamples + (startBeat - c.startBeat) * beatsToSec * c.sampleRate;
        const int srcChans = c.data->getNumChannels();
        const int srcEnd = c.offsetSamples + c.lengthSamples - 1;

        for (int ch = 0; ch < 2; ++ch)
        {
            const float* src = c.data->getReadPointer (jmin (ch, srcChans - 1));
            float* dst = buf.getWritePointer (ch);
            for (int i = i0; i < i1; ++i)
            {
                const double pos = base + i * step;
                const int ip = (int) pos;
                if (ip < c.offsetSamples || ip >= srcEnd) continue;
                const float frac = (float) (pos - ip);
                dst[i] += src[ip] + frac * (src[ip + 1] - src[ip]);
            }
        }
    }
}

void Engine::addClick (float* l, float* r, double startBeat, double bps, int n)
{
    const int clickLen = (int) (0.03 * sampleRate);
    int64 last = clickLastBeat.load();
    const double unit = beatUnit();
    const int num = jmax (1, sigNum.load());
    // In compound time (6/8, 9/8, 12/8) the main pulses fall every three clicks.
    const bool compound = sigDen.load() == 8 && num > 3 && num % 3 == 0;
    for (int i = 0; i < n; ++i)
    {
        const int64 idx = (int64) std::floor ((startBeat + i * bps) / unit);
        if (idx != last)
        {
            last = idx;
            clickSample = 0;
            const int inBar = (int) (((idx % num) + num) % num);
            clickFreq = inBar == 0 ? 1600.0f : (compound && inBar % 3 == 0 ? 1300.0f : 1100.0f);
        }
        if (clickSample >= 0)
        {
            if (clickSample < clickLen)
            {
                const float env = std::exp (-(float) clickSample / (0.006f * (float) sampleRate));
                const float v = 0.3f * env * std::sin (2.0f * kPi * clickFreq * (float) clickSample / (float) sampleRate);
                l[i] += v;
                r[i] += v;
                ++clickSample;
            }
            else
                clickSample = -1;
        }
    }
    clickLastBeat.store (last);
}

void Engine::processChunk (const float* const* in, int numIn, int n, bool live, bool withClick)
{
    const double bps = bpm.load() / 60.0 / sampleRate;
    const bool isPlaying = playing.load();
    const double startBeat = positionBeats.load();
    const double endBeat = startBeat + n * bps;
    const bool isRec = live && isPlaying && recording.load();

    liveMidi.clear();
    auditionMidi.clear();
    if (live)
    {
        midiCollector.removeNextBlockOfMessages (liveMidi, n);
        auditionCollector.removeNextBlockOfMessages (auditionMidi, n);
    }
    const bool notesOff = allNotesOffRequested.exchange (false);

    if (isRec && recordingMidi.load())
    {
        for (const auto meta : liveMidi)
        {
            const auto m = meta.getMessage();
            if (! m.isNoteOnOrOff()) continue;
            RecEvent e;
            e.beat = startBeat + meta.samplePosition * bps;
            e.on = m.isNoteOn();
            e.pitch = m.getNoteNumber();
            e.velocity = m.getVelocity();
            int s1, b1, s2, b2;
            recFifo.prepareToWrite (1, s1, b1, s2, b2);
            if (b1 > 0)
            {
                recFifoStore[(size_t) s1] = e;
                recFifo.finishedWrite (1);
            }
        }
    }

    masterBuf.clear (0, n);
    float* outL = masterBuf.getWritePointer (0);
    float* outR = masterBuf.getWritePointer (1);

    bool anySolo = false;
    for (auto& t : tracks) if (t->solo.load()) { anySolo = true; break; }

    const int auditionId = auditionTrackId.load();

    for (auto& tp : tracks)
    {
        Track& t = *tp;
        auto& buf = t.buffer;
        for (int c = 0; c < buf.getNumChannels(); ++c) buf.clear (c, 0, n);
        trackMidi.clear();

        auto runPlugin = [&] (AudioPluginInstance& p, MidiBuffer& midi)
        {
            AudioBuffer<float> view (buf.getArrayOfWritePointers(), buf.getNumChannels(), n);
            p.processBlock (view, midi);
            if (p.getTotalNumOutputChannels() == 1 && view.getNumChannels() > 1)
                view.copyFrom (1, 0, view, 0, 0, n);
        };

        if (t.type == Track::Type::Instrument)
        {
            if (notesOff)       // first, so notes that start right at this block are not cut off again
                for (int ch = 1; ch <= 16; ++ch)
                {
                    trackMidi.addEvent (MidiMessage::allNotesOff (ch), 0);
                    trackMidi.addEvent (MidiMessage::allSoundOff (ch), 0);
                }
            if (isPlaying) gatherMidiFromClips (t, startBeat, endBeat, bps, n, trackMidi);
            if (live && t.armed.load()) trackMidi.addEvents (liveMidi, 0, n, 0);
            if (live && auditionId == t.id) trackMidi.addEvents (auditionMidi, 0, n, 0);
            if (t.instrument != nullptr) runPlugin (*t.instrument, trackMidi);
        }
        else
        {
            if (isPlaying) mixAudioClips (t, startBeat, bps, n);

            if (live && t.armed.load() && numIn > 0)
            {
                int first = 0, num = 1;
                resolveInput (t, numIn, first, num);
                const float* src0 = first < numIn ? in[first] : silence.getReadPointer (0);
                const float* src1 = (num == 2 && first + 1 < numIn) ? in[first + 1] : src0;

                if (t.monitor.load())
                {
                    FloatVectorOperations::add (buf.getWritePointer (0), src0, n);
                    FloatVectorOperations::add (buf.getWritePointer (1), src1, n);
                }

                if (isRec && t.recWriter != nullptr)
                {
                    const int skip = jlimit (0, n, (int) std::ceil ((recStartBeat.load() - startBeat) / bps));
                    if (skip < n)
                    {
                        const float* chans[2] = { src0 + skip, src1 + skip };
                        t.recWriter->write (chans, n - skip);
                    }
                }
            }
        }

        for (auto& fx : t.effects)
        {
            trackMidi.clear();
            if (fx.plugin != nullptr) runPlugin (*fx.plugin, trackMidi);
        }

        const bool audible = ! t.mute.load() && (! anySolo || t.solo.load());
        const float g = t.gain.load();
        const float p = t.pan.load();
        const float gl = g * (p <= 0.0f ? 1.0f : 1.0f - p);
        const float gr = g * (p >= 0.0f ? 1.0f : 1.0f + p);

        float peak = 0.0f;
        if (audible)
        {
            masterBuf.addFrom (0, 0, buf, 0, 0, n, gl);
            masterBuf.addFrom (1, 0, buf, 1, 0, n, gr);
            peak = jmax (buf.getMagnitude (0, 0, n) * gl, buf.getMagnitude (1, 0, n) * gr);
        }
        t.meter.store (jmax (peak, t.meter.load() * 0.88f));
    }

    const float mg = masterGain.load();
    masterBuf.applyGain (0, n, mg);
    masterMeter.store (jmax (masterBuf.getMagnitude (0, n), masterMeter.load() * 0.88f));

    if (withClick && isPlaying && metronomeOn.load())
        addClick (outL, outR, startBeat, bps, n);

    if (isPlaying) positionBeats.store (endBeat);
    juce::ignoreUnused (numIn);
}

// ===========================================================================
// Offline mixdown
bool Engine::renderMixdown (const File& file, String& message, const std::function<bool (float)>& progress)
{
    // The caller must have removed this engine from the AudioDeviceManager before calling.
    const ScopedLock sl (lock);

    const double endBeat = getProjectEndBeat();
    if (endBeat <= 0.0) { message = "There is nothing to export yet. Record or draw something first."; return false; }

    const double sr = sampleRate;
    const double tailSeconds = 4.0;
    const int64 totalSamples = (int64) ((endBeat * 60.0 / bpm.load() + tailSeconds) * sr);

    file.deleteFile();
    std::unique_ptr<FileOutputStream> stream (file.createOutputStream());
    if (stream == nullptr) { message = "Could not write to " + file.getFullPathName(); return false; }

    WavAudioFormat wav;
    std::unique_ptr<AudioFormatWriter> writer (wav.createWriterFor (stream.get(), sr, 2, 24, {}, 0));
    if (writer == nullptr) { message = "Could not create the WAV file."; return false; }
    stream.release();

    auto forEachPlugin = [this] (const std::function<void (AudioPluginInstance&)>& fn)
    {
        for (auto& t : tracks)
        {
            if (t->instrument != nullptr) fn (*t->instrument);
            for (auto& fx : t->effects) if (fx.plugin != nullptr) fn (*fx.plugin);
        }
    };
    forEachPlugin ([] (AudioPluginInstance& p) { p.setNonRealtime (true); p.reset(); });

    const bool wasPlaying = playing.load();
    const double savedPos = positionBeats.load();
    playing = true;
    positionBeats = 0.0;
    allNotesOffRequested = false;

    float peak = 0.0f;
    bool cancelled = false;
    const int block = 512;
    const float* noInput[1] = { silence.getReadPointer (0) };

    for (int64 done = 0; done < totalSamples; done += block)
    {
        const int n = (int) jmin ((int64) block, totalSamples - done);
        processChunk (noInput, 0, n, false, false);
        peak = jmax (peak, masterBuf.getMagnitude (0, n));
        writer->writeFromAudioSampleBuffer (masterBuf, 0, n);
        if (! progress ((float) done / (float) totalSamples)) { cancelled = true; break; }
    }

    writer.reset();
    forEachPlugin ([] (AudioPluginInstance& p) { p.reset(); p.setNonRealtime (false); });
    playing = wasPlaying;
    positionBeats = savedPos;
    allNotesOffRequested = true;

    if (cancelled) { file.deleteFile(); message = "Export cancelled."; return false; }

    message = "Saved " + file.getFileName();
    if (peak > 1.0f)
        message += "\nThe mix is louder than the maximum level and may sound distorted. Lower some track volumes and export again.";
    return true;
}

// ===========================================================================
// Project files
void Engine::clearProject()
{
    std::vector<std::unique_ptr<Track>> old;
    {
        const ScopedLock sl (lock);
        old.swap (tracks);
    }
    for (auto& t : old)
    {
        destroyPlugin (std::move (t->instrument));
        for (auto& fx : t->effects) destroyPlugin (std::move (fx.plugin));
    }
    old.clear();
}

bool Engine::saveProject (const File& file, String& error)
{
    XmlElement root ("SIMPLEDAW");
    root.setAttribute ("version", 1);
    root.setAttribute ("bpm", bpm.load());
    root.setAttribute ("sigNum", sigNum.load());
    root.setAttribute ("sigDen", sigDen.load());
    root.setAttribute ("master", (double) masterGain.load());

    const File audioDir = file.getSiblingFile (file.getFileNameWithoutExtension() + "_audio");

    for (auto& t : tracks)
    {
        auto* te = root.createNewChildElement ("TRACK");
        te->setAttribute ("name", t->name);
        te->setAttribute ("type", t->type == Track::Type::Audio ? "audio" : "instrument");
        te->setAttribute ("gain", (double) t->gain.load());
        te->setAttribute ("pan", (double) t->pan.load());
        te->setAttribute ("mute", t->mute.load());
        te->setAttribute ("solo", t->solo.load());
        te->setAttribute ("input", t->inputChoice);

        auto savePlugin = [] (XmlElement* parent, const char* tag, AudioPluginInstance& p, const PluginDescription& d)
        {
            auto* pe = parent->createNewChildElement (tag);
            if (auto dx = d.createXml()) pe->addChildElement (dx.release());
            MemoryBlock mb;
            p.getStateInformation (mb);
            pe->setAttribute ("state", mb.toBase64Encoding());
        };
        if (t->instrument != nullptr) savePlugin (te, "INSTRUMENT", *t->instrument, t->instrumentDesc);
        for (auto& fx : t->effects) if (fx.plugin != nullptr) savePlugin (te, "FX", *fx.plugin, fx.desc);

        for (auto& c : t->midiClips)
        {
            auto* ce = te->createNewChildElement ("MIDICLIP");
            ce->setAttribute ("name", c.name);
            ce->setAttribute ("start", c.startBeat);
            ce->setAttribute ("length", c.lengthBeats);
            for (auto& n : c.notes)
            {
                auto* ne = ce->createNewChildElement ("NOTE");
                ne->setAttribute ("pitch", n.pitch);
                ne->setAttribute ("start", n.start);
                ne->setAttribute ("length", n.length);
                ne->setAttribute ("vel", n.velocity);
            }
        }

        for (auto& c : t->audioClips)
        {
            if (c.data == nullptr) continue;
            audioDir.createDirectory();
            const String fname = "clip_" + String (c.id) + ".wav";
            const File wavFile = audioDir.getChildFile (fname);
            // Always rewrite: clip ids are renumbered on load and clips can be edited, so an old file with the
            // same name may hold different sound.
            {
                wavFile.deleteFile();
                std::unique_ptr<FileOutputStream> stream (wavFile.createOutputStream());
                WavAudioFormat wav;
                std::unique_ptr<AudioFormatWriter> w;
                if (stream != nullptr)
                    w.reset (wav.createWriterFor (stream.get(), c.sampleRate, (unsigned int) c.data->getNumChannels(), 24, {}, 0));
                if (w == nullptr) { error = "Could not write audio file " + wavFile.getFullPathName(); return false; }
                stream.release();
                w->writeFromAudioSampleBuffer (*c.data, 0, c.data->getNumSamples());
            }
            auto* ce = te->createNewChildElement ("AUDIOCLIP");
            ce->setAttribute ("name", c.name);
            ce->setAttribute ("start", c.startBeat);
            ce->setAttribute ("offset", c.offsetSamples);
            ce->setAttribute ("length", c.lengthSamples);
            ce->setAttribute ("file", fname);
        }
    }

    if (! root.writeTo (file))
    {
        error = "Could not write " + file.getFullPathName();
        return false;
    }
    return true;
}

bool Engine::loadProject (const File& file, String& warnings)
{
    std::unique_ptr<XmlElement> root (XmlDocument::parse (file));
    if (root == nullptr || ! root->hasTagName ("SIMPLEDAW"))
    {
        warnings = "This is not a Simple DAW project file.";
        return false;
    }

    const File audioDir = file.getSiblingFile (file.getFileNameWithoutExtension() + "_audio");
    std::vector<std::unique_ptr<Track>> newTracks;

    for (auto* te : root->getChildWithTagNameIterator ("TRACK"))
    {
        auto t = std::make_unique<Track>();
        t->id = nextId();
        t->name = te->getStringAttribute ("name");
        t->type = te->getStringAttribute ("type") == "audio" ? Track::Type::Audio : Track::Type::Instrument;
        t->gain = (float) te->getDoubleAttribute ("gain", 0.8);
        t->pan = (float) te->getDoubleAttribute ("pan", 0.0);
        t->mute = te->getBoolAttribute ("mute");
        t->solo = te->getBoolAttribute ("solo");
        t->inputChoice = te->getIntAttribute ("input", 0);
        t->armed = (t->type == Track::Type::Instrument);
        t->buffer.setSize (2, kMaxChunk);
        t->buffer.clear();

        auto loadPlugin = [&] (XmlElement* pe, PluginDescription& desc) -> std::unique_ptr<AudioPluginInstance>
        {
            auto* dx = pe->getFirstChildElement();
            if (dx == nullptr || ! desc.loadFromXml (*dx)) return nullptr;
            String err;
            auto inst = formatManager.createPluginInstance (desc, sampleRate, kMaxChunk, err);
            if (inst == nullptr)
            {
                warnings << "Could not load plug-in \"" << desc.name << "\" on track \"" << t->name << "\": " << err << "\n";
                return nullptr;
            }
            MemoryBlock mb;
            if (mb.fromBase64Encoding (pe->getStringAttribute ("state")) && mb.getSize() > 0)
                inst->setStateInformation (mb.getData(), (int) mb.getSize());
            configurePlugin (*inst, sampleRate);
            return inst;
        };

        if (auto* ie = te->getChildByName ("INSTRUMENT"))
            t->instrument = loadPlugin (ie, t->instrumentDesc);
        for (auto* fe : te->getChildWithTagNameIterator ("FX"))
        {
            Track::Fx fx;
            fx.plugin = loadPlugin (fe, fx.desc);
            if (fx.plugin != nullptr) t->effects.push_back (std::move (fx));
        }
        ensureTrackBuffer (*t);

        for (auto* ce : te->getChildWithTagNameIterator ("MIDICLIP"))
        {
            MidiClip c;
            c.id = nextId();
            c.name = ce->getStringAttribute ("name");
            c.startBeat = ce->getDoubleAttribute ("start");
            c.lengthBeats = ce->getDoubleAttribute ("length", 4.0);
            for (auto* ne : ce->getChildWithTagNameIterator ("NOTE"))
            {
                Note n;
                n.id = nextId();
                n.pitch = ne->getIntAttribute ("pitch", 60);
                n.start = ne->getDoubleAttribute ("start");
                n.length = ne->getDoubleAttribute ("length", 1.0);
                n.velocity = ne->getIntAttribute ("vel", 100);
                c.notes.push_back (n);
            }
            t->midiClips.push_back (std::move (c));
        }

        for (auto* ce : te->getChildWithTagNameIterator ("AUDIOCLIP"))
        {
            const File wavFile = audioDir.getChildFile (ce->getStringAttribute ("file"));
            WavAudioFormat wav;
            std::unique_ptr<AudioFormatReader> reader;
            if (auto stream = wavFile.createInputStream())
                reader.reset (wav.createReaderFor (stream.release(), true));
            if (reader == nullptr)
            {
                warnings << "Missing audio file: " << wavFile.getFullPathName() << "\n";
                continue;
            }
            AudioClip c;
            c.id = nextId();
            c.name = ce->getStringAttribute ("name");
            c.startBeat = ce->getDoubleAttribute ("start");
            c.sampleRate = reader->sampleRate;
            const int len = (int) reader->lengthInSamples;
            c.data = std::make_shared<AudioBuffer<float>> ((int) reader->numChannels, len);
            reader->read (c.data.get(), 0, len, 0, true, true);
            c.offsetSamples = jlimit (0, jmax (0, len - 1), ce->getIntAttribute ("offset"));
            c.lengthSamples = jlimit (0, len - c.offsetSamples, ce->getIntAttribute ("length", len));
            c.buildPeaks();
            t->audioClips.push_back (std::move (c));
        }

        newTracks.push_back (std::move (t));
    }

    clearProject();
    bpm = root->getDoubleAttribute ("bpm", 120.0);
    sigNum = jlimit (1, 32, root->getIntAttribute ("sigNum", 4));
    {
        const int d = root->getIntAttribute ("sigDen", 4);
        sigDen = (d == 2 || d == 4 || d == 8 || d == 16) ? d : 4;
    }
    masterGain = (float) root->getDoubleAttribute ("master", 0.9);
    {
        const ScopedLock sl (lock);
        tracks = std::move (newTracks);
    }
    playing = false;
    recording = false;
    setPosition (0.0);
    sendChangeMessage();
    return true;
}
