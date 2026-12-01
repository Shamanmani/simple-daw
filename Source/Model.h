#pragma once
#include "Common.h"

// ---------------------------------------------------------------------------
// Project data model. All times are in beats (quarter notes, 4/4 time).
// The message thread is the only writer; the audio thread only reads, and
// every write is done while holding Engine::lock.
// ---------------------------------------------------------------------------

struct Note
{
    int id = 0;
    int pitch = 60;
    double start = 0.0;    // beats, relative to the clip start
    double length = 1.0;   // beats
    int velocity = 100;
};

struct MidiClip
{
    int id = 0;
    String name = "MIDI";
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    std::vector<Note> notes;

    double endBeat() const { return startBeat + lengthBeats; }
};

struct AudioClip
{
    static constexpr int kPeakBlock = 256;

    int id = 0;
    String name = "Audio";
    double startBeat = 0.0;
    std::shared_ptr<AudioBuffer<float>> data;
    double sampleRate = 44100.0;
    int offsetSamples = 0;    // first used sample inside 'data'
    int lengthSamples = 0;    // number of used samples
    std::shared_ptr<std::vector<float>> peaks;   // (min,max) pairs per kPeakBlock samples

    double lengthBeats (double bpm) const
    {
        return sampleRate > 0.0 ? (lengthSamples / sampleRate) * bpm / 60.0 : 0.0;
    }

    void buildPeaks()
    {
        peaks = std::make_shared<std::vector<float>>();
        if (data == nullptr) return;
        const int total = data->getNumSamples();
        const int chans = data->getNumChannels();
        for (int s = 0; s < total; s += kPeakBlock)
        {
            const int n = jmin (kPeakBlock, total - s);
            float lo = 0.0f, hi = 0.0f;
            for (int c = 0; c < chans; ++c)
            {
                auto r = FloatVectorOperations::findMinAndMax (data->getReadPointer (c) + s, n);
                lo = jmin (lo, r.getStart());
                hi = jmax (hi, r.getEnd());
            }
            peaks->push_back (lo);
            peaks->push_back (hi);
        }
    }
};

struct Track
{
    enum class Type { Audio, Instrument };

    struct Fx
    {
        std::unique_ptr<AudioPluginInstance> plugin;
        PluginDescription desc;
    };

    int id = 0;
    Type type = Type::Instrument;
    String name;

    std::atomic<float> gain { 0.8f };
    std::atomic<float> pan { 0.0f };
    std::atomic<bool> mute { false };
    std::atomic<bool> solo { false };
    std::atomic<bool> armed { false };
    std::atomic<bool> monitor { false };   // audio tracks: hear the input while armed
    std::atomic<float> meter { 0.0f };
    int inputChoice = 0;                   // audio tracks: see Engine::resolveInput

    std::unique_ptr<AudioPluginInstance> instrument;
    PluginDescription instrumentDesc;
    std::vector<Fx> effects;

    std::vector<MidiClip> midiClips;
    std::vector<AudioClip> audioClips;

    // audio-thread scratch and recording state (touched only under Engine::lock)
    AudioBuffer<float> buffer;
    std::unique_ptr<AudioFormatWriter::ThreadedWriter> recWriter;
    File recFile;
    int recChannels = 1;
};
