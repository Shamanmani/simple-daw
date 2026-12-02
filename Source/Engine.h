#pragma once
#include "Common.h"
#include "Model.h"

class Engine : public AudioIODeviceCallback,
               public ChangeBroadcaster
{
public:
    static constexpr int kMaxChunk = 2048;

    Engine();
    ~Engine() override;

    // ---- project data (writes must hold 'lock'; the message thread may read freely) ----
    CriticalSection lock;
    std::vector<std::unique_ptr<Track>> tracks;
    std::atomic<double> bpm { 120.0 };
    std::atomic<int> sigNum { 4 };     // time signature numerator (beats per bar)
    std::atomic<int> sigDen { 4 };     // time signature denominator: 2, 4, 8 or 16
    // Positions are always stored in quarter notes. These convert the signature to that unit.
    double beatsPerBar() const { return sigNum.load() * 4.0 / sigDen.load(); }
    double beatUnit() const    { return 4.0 / sigDen.load(); }   // length of one metronome click
    std::atomic<float> masterGain { 0.9f };
    std::atomic<float> masterMeter { 0.0f };
    int nextId() { return ++idCounter; }

    // ---- transport ----
    std::atomic<bool> playing { false };
    std::atomic<bool> recording { false };
    std::atomic<bool> metronomeOn { true };
    std::atomic<bool> countInOn { true };
    std::atomic<double> positionBeats { 0.0 };
    std::atomic<double> recStartBeat { 0.0 };

    // Loop region (in beats). The region is chosen by dragging in the track area; loopOn decides whether playback repeats it.
    std::atomic<bool> loopOn { false };
    std::atomic<double> loopStart { 0.0 };
    std::atomic<double> loopEnd { 0.0 };
    bool hasLoopRange() const { return loopEnd.load() - loopStart.load() > 1.0e-6; }

    void play();
    void stop();
    bool startRecording (String& error);
    void setPosition (double beats);
    void pollMidiRecording();                // call regularly from the message thread
    void auditionNote (int trackId, int pitch, bool on);
    void panic() { allNotesOffRequested = true; }     // silence every instrument

    // Remembers the most recent MIDI message and which device sent it (for the status bar).
    struct MidiSniffer : public MidiInputCallback
    {
        void handleIncomingMidiMessage (MidiInput* source, const MidiMessage& m) override
        {
            const double now = Time::getMillisecondCounterHiRes();

            if (m.isMidiClock())        // 24 per quarter note: follow it to learn the keyboard's tempo
            {
                const ScopedLock sl (cs);
                const double d = now - lastClockMs;
                if (lastClockMs > 0.0 && d > 1.0 && d < 200.0)
                    avgTickMs = avgTickMs <= 0.0 ? d : avgTickMs * 0.97 + d * 0.03;
                else
                    avgTickMs = 0.0;
                lastClockMs = now;
                clockStamp = Time::getMillisecondCounter();
                if (avgTickMs > 0.0) clockBpm = 60000.0 / (avgTickMs * 24.0);
                return;
            }
            if (m.isActiveSense()) return;

            int key = -1;               // what a "button" looks like: a note-on, or a controller sent with a value > 0
            if (m.isNoteOn()) key = m.getNoteNumber();
            else if (m.isController() && m.getControllerValue() > 0) key = 1000 + m.getControllerNumber();

            if (key >= 0)
            {
                if (learning.load())
                {
                    tapKey = key;
                    learning = false;
                    learnedStamp = Time::getMillisecondCounter();
                }
                else if (key == tapKey.load())
                {
                    const ScopedLock sl (cs);
                    taps.push_back (now);
                }
            }

            const ScopedLock sl (cs);
            device = source != nullptr ? source->getName() : String ("?");
            text = m.getDescription();
            stamp = Time::getMillisecondCounter();
        }

        std::vector<double> takeTaps()
        {
            const ScopedLock sl (cs);
            auto t = std::move (taps);
            taps.clear();
            return t;
        }

        double getClockBpm (uint32 maxAgeMs) const
        {
            const ScopedLock sl (cs);
            return (clockStamp != 0 && Time::getMillisecondCounter() - clockStamp < maxAgeMs) ? clockBpm : 0.0;
        }

        static String describeKey (int key)
        {
            if (key < 0) return "none";
            return key >= 1000 ? "CC " + String (key - 1000) : "Note " + String (key);
        }

        mutable CriticalSection cs;
        String device, text;
        uint32 stamp = 0;
        std::vector<double> taps;
        double lastClockMs = 0.0, avgTickMs = 0.0, clockBpm = 0.0;
        uint32 clockStamp = 0;

        std::atomic<int> tapKey { -1 };           // the keyboard button used as TAP TEMPO (-1 = none)
        std::atomic<bool> learning { false };
        std::atomic<uint32> learnedStamp { 0 };
    } midiSniffer;

    // ---- audio / MIDI devices ----
    AudioDeviceManager deviceManager;
    String initAudio (const XmlElement* savedState);
    void pollMidiDevices();                  // enables newly plugged-in MIDI inputs, opens the matching MIDI outputs

    // MIDI clock (24 pulses per quarter note) is sent at the song tempo to the MIDI output that belongs to
    // each enabled keyboard, so its arpeggiator / note repeat can run when it is set to "external sync".
    String getClockOutputNames() const
    {
        const ScopedLock sl (clockLock);
        StringArray n;
        for (auto& o : clockOuts) n.add (o->getName());
        return n.joinIntoString (", ");
    }
    double getSampleRate() const { return sampleRate; }

    // ---- plug-ins ----
    AudioPluginFormatManager formatManager;
    KnownPluginList knownPlugins;
    std::function<void (AudioProcessor*)> onPluginWillBeDestroyed;

    void loadPluginAsync (const PluginDescription& desc,
                          std::function<void (std::unique_ptr<AudioPluginInstance>, const String&)> done);
    void setInstrument (int trackId, std::unique_ptr<AudioPluginInstance> plugin, const PluginDescription& desc);
    void addEffect (int trackId, std::unique_ptr<AudioPluginInstance> plugin, const PluginDescription& desc);
    void removeInstrument (int trackId);
    void removeEffect (int trackId, int index);

    // ---- tracks ----
    Track* addTrack (Track::Type type);
    void removeTrack (int trackId);
    Track* findTrack (int trackId) const;
    double getProjectEndBeat() const;
    void resolveInput (const Track& t, int numInputs, int& firstChannel, int& numChannels) const;
    static StringArray getInputChoiceNames (int numInputs);

    // ---- project files / export ----
    bool saveProject (const File& file, String& error);
    bool loadProject (const File& file, String& warnings);
    void clearProject();
    bool renderMixdown (const File& file, String& message, const std::function<bool (float)>& progress);

    // ---- AudioIODeviceCallback ----
    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData, int numInputChannels,
                                           float* const* outputChannelData, int numOutputChannels,
                                           int numSamples, const AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart (AudioIODevice* device) override;
    void audioDeviceStopped() override {}

private:
    struct RecEvent { double beat = 0; bool on = false; int pitch = 0; int velocity = 0; };

    void processChunk (const float* const* in, int numIn, int n, bool live, bool withClick);
    void gatherMidiFromClips (const Track& t, double startBeat, double endBeat, double bps, int n, MidiBuffer& out);
    void mixAudioClips (const Track& t, double startBeat, double bps, int n);
    void addClick (float* l, float* r, double startBeat, double bps, int n);
    void ensureTrackBuffer (Track& t);
    void finishRecording();
    void resetClick (double beat);
    static void configurePlugin (AudioPluginInstance& p, double sr);
    void destroyPlugin (std::unique_ptr<AudioPluginInstance> p);

    int idCounter = 0;
    double playStartBeat = 0.0;
    void processAudioBlock (const float* const* in, int numIn, float* const* out, int numOut,
                            int numSamples, const AudioIODeviceCallbackContext&);
    double sampleRate = 44100.0;

    MidiMessageCollector midiCollector, auditionCollector;
    MidiBuffer liveMidi, auditionMidi, trackMidi;
    std::atomic<int> auditionTrackId { 0 };
    std::atomic<bool> allNotesOffRequested { false };

    AudioBuffer<float> masterBuf, silence;

    // click
    std::atomic<int64> clickLastBeat { -1000000 };
    int clickSample = -1;
    float clickFreq = 1000.0f;

    // MIDI recording
    static constexpr int kRecFifoSize = 8192;
    AbstractFifo recFifo { kRecFifoSize };
    std::vector<RecEvent> recFifoStore = std::vector<RecEvent> (kRecFifoSize);
    std::vector<RecEvent> recEvents;
    std::atomic<bool> recordingMidi { false };
    std::vector<int> recMidiTracks, recAudioTracks;

    TimeSliceThread writerThread { "DAW audio writer" };
    StringArray seenMidiIds;
    mutable CriticalSection clockLock;
    std::vector<std::unique_ptr<MidiOutput>> clockOuts;
    double clockPhase = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Engine)
};
