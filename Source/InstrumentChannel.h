#pragma once

#include <JuceHeader.h>
#include "Effects.h"
#include "MidiMap.h"
#include "Perform.h"
#include "LoopPlayer.h"
#include "NoteClip.h"
#include <bitset>

// How the Akai Fire's 4x16 pads map to notes: a scale laid out left to right,
// each row up starting a few scale steps higher (like an in-key Push layout).
struct PadLayout
{
    static constexpr int numScales = 7;
    static inline const char* const scaleNames[numScales] = {
        "Minor pentatonic", "Major pentatonic", "Natural minor", "Major", "Dorian", "Hijaz", "Chromatic"
    };
    static inline const std::array<std::vector<int>, numScales> scaleSteps {{
        { 0, 3, 5, 7, 10 },
        { 0, 2, 4, 7, 9 },
        { 0, 2, 3, 5, 7, 8, 10 },
        { 0, 2, 4, 5, 7, 9, 11 },
        { 0, 2, 3, 5, 7, 9, 10 },
        { 0, 1, 4, 5, 7, 8, 10 },
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
    }};
    // Spelled the way they're usually named for these instruments: flats for Bb, Eb and Ab.
    static inline const char* const noteNames[12] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };

    int root = 9;      // A
    int scale = 0;     // minor pentatonic
    int octave = 3;    // the bottom-left pad is the root in this octave (A3 by default)
    bool keyboardsInKey = false;   // notes from keyboards and other controllers move to the nearest note in the key

    // The nearest note in the key (the lower one when two are as near). Every note for chromatic.
    int snap (int note) const
    {
        const auto& steps = scaleSteps[(size_t) juce::jlimit (0, numScales - 1, scale)];
        auto inKey = [&] (int n) { return std::find (steps.begin(), steps.end(), ((n - root) % 12 + 12) % 12) != steps.end(); };
        for (int d = 0; d <= 6; ++d)
        {
            if (note - d >= 0 && inKey (note - d))    return note - d;
            if (note + d <= 127 && inKey (note + d))  return note + d;
        }
        return note;
    }

    // Pads are numbered 0-63 from the top-left, as the Fire sends them (note 54 + pad).
    int degreeForPad (int pad) const
    {
        const auto& steps = scaleSteps[(size_t) juce::jlimit (0, numScales - 1, scale)];
        const int row = 3 - pad / 16, column = pad % 16;
        return column + row * (steps.size() == 12 ? 5 : 3);
    }

    int noteForPad (int pad) const
    {
        const auto& steps = scaleSteps[(size_t) juce::jlimit (0, numScales - 1, scale)];
        const int size = (int) steps.size();
        const int degree = degreeForPad (pad);
        return juce::jlimit (0, 127, 12 * (octave + 1) + root + 12 * (degree / size) + steps[(size_t) (degree % size)]);
    }

    bool isRootPad (int pad) const
    {
        return degreeForPad (pad) % (int) scaleSteps[(size_t) juce::jlimit (0, numScales - 1, scale)].size() == 0;
    }

    // The key that shares these notes with a different home: the relative major of a
    // minor scale (A minor -> C major), the relative minor of a major one (Bb major -> G minor).
    // -1 for scales without one (Hijaz, chromatic).
    int relativeRoot() const
    {
        switch (scale)
        {
            case 0: case 2: return (root + 3) % 12;    // minor -> relative major
            case 1: case 3: return (root + 9) % 12;    // major -> relative minor
            case 4:         return (root + 10) % 12;   // Dorian -> the major scale it comes from
            default:        return -1;
        }
    }

    bool isRelativeRootPad (int pad) const
    {
        const int relative = relativeRoot();
        return relative >= 0 && ! isRootPad (pad) && noteForPad (pad) % 12 == relative;
    }

    juce::String describeRelative() const
    {
        const int relative = relativeRoot();
        if (relative < 0)
            return {};
        return juce::String (noteNames[relative]) + (scale == 1 || scale == 3 ? " minor" : " major");
    }

    // The key as people say it: "A minor", "Bb major", "E Hijaz". Empty for chromatic.
    juce::String keyName() const
    {
        const juce::String note = noteNames[root % 12];
        switch (scale)
        {
            case 0: case 2: case 4: return note + " minor";
            case 1: case 3:         return note + " major";
            case 5:                 return note + " Hijaz";
            default:                return {};
        }
    }

    juce::String describe() const
    {
        return juce::String (noteNames[root % 12]) + " " + scaleNames[juce::jlimit (0, numScales - 1, scale)];
    }

    // A key button's label: "A min" and "Bb maj" for the pentatonics, "A minor", "D dorian" for the rest.
    static juce::String shortName (int root, int scale)
    {
        static const char* const shortScales[numScales] = { "min", "maj", "minor", "major", "dorian", "hijaz", "chrom" };
        return juce::String (noteNames[juce::jlimit (0, 11, root)]) + " " + shortScales[juce::jlimit (0, numScales - 1, scale)];
    }

    // Every note: the chromatic layout from C (rows a fourth apart), for instruments in no key in particular.
    static PadLayout anyKey (int octave)
    {
        PadLayout l;
        l.root = 0;
        l.scale = numScales - 1;
        l.octave = octave;
        return l;
    }
};

// Keyboard notes kept in key: each key's note-off releases the note its note-on played, even if
// the key changed in between, and a note two keys share sounds until both are let go.
// Not thread-safe on its own (InstrumentChannel locks it).
struct KeyboardNotes
{
    KeyboardNotes()   { played.fill (-1); sounding.fill (0); }

    // The note to play for 'note' on 'channel' (1-16).
    int noteOn (int channel, int note, const PadLayout& layout)
    {
        const int key = index (channel, note);
        if (played[(size_t) key] >= 0)                  // the same key again before its note-off
            release (channel, note);
        const int out = layout.keyboardsInKey ? layout.snap (note) : note;
        played[(size_t) key] = out;
        ++sounding[(size_t) index (channel, out)];
        return out;
    }

    // The note to stop for 'note', or -1 when another key still holds it.
    int release (int channel, int note)
    {
        const int key = index (channel, note);
        const int out = played[(size_t) key] >= 0 ? played[(size_t) key] : note;
        played[(size_t) key] = -1;
        auto& count = sounding[(size_t) index (channel, out)];
        count = juce::jmax (0, count - 1);
        return count == 0 ? out : -1;
    }

private:
    static int index (int channel, int note)   { return (juce::jlimit (1, 16, channel) - 1) * 128 + juce::jlimit (0, 127, note); }
    std::array<int, 16 * 128> played, sounding;
};

// A hosted instrument plugin: its MIDI comes in from controllers (the Fire's
// pads translated through a PadLayout, other keyboards passed straight
// through), and its audio runs through the same channel chain as an input.
//
// Thread model: setPlugin/takePlugin and the setters are called from the
// message thread, handleMidi() from MIDI threads, prepare()/process() from
// the audio thread (prepare while the device is stopped).
class InstrumentChannel
{
public:
    InstrumentChannel();

    void prepare (double sampleRate, int blockSize);
    void release();

    // Its Space send goes to 'sendBus' (its live group's, from sample 0) when given, else straight to the shared reverb.
    // 'silencedAfter': nothing after it can be heard (its group is muted and faded out). Then, as when the
    // instrument itself is muted and faded out, the plug-in rests to save CPU - unless it's armed to record.
    void process (juce::AudioBuffer<float>& out, int startSample, int numSamples, juce::AudioBuffer<float>& recordBus,
                  juce::AudioBuffer<float>* sendBus = nullptr, bool silencedAfter = false);

    // True while the plug-in is resting (muted, not armed).
    bool isResting() const   { return resting.load(); }

    // Installs a plugin (prepared here for the current device), returning the old one.
    std::unique_ptr<juce::AudioPluginInstance> setPlugin (std::unique_ptr<juce::AudioPluginInstance> newPlugin);
    std::unique_ptr<juce::AudioPluginInstance> takePlugin()   { return setPlugin (nullptr); }
    juce::AudioPluginInstance* getPlugin() const              { return plugin.get(); }

    void setGain (float linearGain)   { targetGain = linearGain; }
    void setMuted (bool shouldMute)   { muted = shouldMute; }
    void setArmed (bool shouldArm)    { armed = shouldArm; }
    void setRecordWithFx (bool wet)   { recordWithFx = wet; }
    // Which MIDI device plays it. A device is known by its USB path ('id'), which stays the same
    // when Windows renames it - a replugged Fire can come back as "3 - FL STUDIO FIRE".
    struct MidiSource
    {
        juce::String name, id;          // both empty: every keyboard and Fire
        bool connected = false;         // that exact device is plugged in (same USB port)
        juce::StringArray takenIds;     // devices other instruments are set to
    };
    void setMidiSource (const MidiSource& source);

    // The sustain pedal (CC 64). The plug-in holds the notes itself; Airloom decides which pedal
    // reaches it, turns a backwards pedal the right way round, and lets it up whenever the pedal
    // could be left down (so nothing hangs). Values in between pass through, for half-pedalling.
    struct Pedal
    {
        bool on = true;                 // the instrument responds to the sustain pedal
        enum From { ownKeys, anyController, device } from = ownKeys;
        MidiSource source;              // for 'device': the controller the pedal is plugged into
    };
    void setPedal (const Pedal& newPedal);   // message thread; a pedal held while it changes is let up
    void pedalUp();                          // message thread: the plug-in's pedal goes up
    bool pedalHeld() const   { return pedalValue.load() >= 64; }

    // Controllers whose pedal works backwards, by name without Windows' number (see baseName).
    static void setReversedPedals (const juce::StringArray& baseNames)
    {
        const juce::SpinLock::ScopedLockType sl (pedalLock());
        reversedPedals() = baseNames;
    }
    // Pedals given to an Airloom control with MIDI learn (a footswitch for the looper, say): they don't sustain.
    static void setLearnedPedals (const std::vector<MidiBinding>& bindings)
    {
        const juce::SpinLock::ScopedLockType sl (pedalLock());
        learnedPedals() = bindings;
    }

    // "3 - FL STUDIO FIRE" -> "FL STUDIO FIRE": the name without Windows' number.
    static juce::String baseName (const juce::String& deviceName)
    {
        const auto t = deviceName.trim();
        const auto number = t.upToFirstOccurrenceOf (" - ", false, false);
        return number.isNotEmpty() && number.containsOnly ("0123456789") && t.contains (" - ")
                   ? t.fromFirstOccurrenceOf (" - ", false, false).trim() : t;
    }

    // True if notes from this device play an instrument set to 'source'. Its own device when
    // that's plugged in; otherwise (moved to another USB port, or a set from another computer)
    // the same kind of device by name - one no other instrument is set to.
    static bool playsFrom (const MidiSource& source, const juce::String& deviceName, const juce::String& deviceId)
    {
        if (source.name.isEmpty() && source.id.isEmpty())
            return true;
        if (source.id.isNotEmpty() && source.connected)
            return deviceId == source.id;
        if (source.takenIds.contains (deviceId))
            return false;
        return baseName (deviceName).equalsIgnoreCase (baseName (source.name));
    }
    void setLayout (const PadLayout& newLayout);
    FxChain& getFx()                  { return fx; }
    Perform::Strip& getPerform()      { return perform; }   // its own PERFORM and ducking
    // How many blocks the instrument plug-in itself had silenced as runaways since last asked.
    int takePluginCaught()            { return pluginCaught.exchange (0); }

    // A keyboard or Fire unplugged mid-note never sends its note-offs: let every note go
    // (sustain pedal up, then all notes off). Message thread.
    void releaseAllNotes();

    // The piano roll's notes, played round and round through the plug-in (a preview, not recorded
    // apart from what REC would take anyway). Message thread; the audio thread only reads it.
    struct Preview
    {
        juce::MidiBuffer events;   // sample positions within the loop
        int length = 0;            // samples, at the rate it was made for
        double sampleRate = 0.0;
        std::bitset<128> pitches;  // the notes it plays (let go when it changes or stops)
        bool click = false;        // a click on every beat (while recording), at 'beatLength' samples a beat
        double beatLength = 0.0;
        int beatsPerBar = 4;
    };
    void startPreview (std::shared_ptr<const Preview> newPreview);
    void stopPreview();
    int previewPosition() const   { return previewPos.load(); }   // samples into the loop, or -1 when stopped
    // While on, notes played on this instrument's keyboards are kept, with where in the loop they
    // came, for the piano roll to collect (message thread). They're heard as usual too.
    void setPreviewRecording (bool shouldRecord)   { previewRecording = shouldRecord; }
    void takePlayed (std::vector<NoteClip::Played>& into);
    // One note from the piano roll's keyboard or a note being drawn. Message thread.
    void audition (int note, int velocity);   // velocity 0: let it go
    // The notes it's playing now (keys down, the piano roll's loop): the piano roll lights them up. Any thread.
    std::bitset<128> soundingNotes() const;

    // Called for every incoming MIDI message, from the MIDI thread.
    void handleMidi (const juce::String& deviceName, const juce::String& deviceId, const juce::MidiMessage& m);

    std::pair<float, float> takePeaks()  { return { peakL.exchange (0.0f), peakR.exchange (0.0f) }; }

    static constexpr int firstFirePadNote = 54;

    // Fires (by device id) whose pads are on another page (DRUM or PERFORM): their pads don't play notes.
    static void setPadsElsewhere (const juce::StringArray& ids)
    {
        const juce::SpinLock::ScopedLockType sl (padsElsewhereLock());
        padsElsewhereIds() = ids;
    }
    static bool padsElsewhere (const juce::String& id)
    {
        const juce::SpinLock::ScopedLockType sl (padsElsewhereLock());
        return padsElsewhereIds().contains (id);
    }
    static juce::SpinLock& padsElsewhereLock()     { static juce::SpinLock l; return l; }
    static juce::StringArray& padsElsewhereIds()   { static juce::StringArray ids; return ids; }
    static juce::SpinLock& pedalLock()                    { static juce::SpinLock l; return l; }
    static juce::StringArray& reversedPedals()            { static juce::StringArray names; return names; }
    static std::vector<MidiBinding>& learnedPedals()      { static std::vector<MidiBinding> b; return b; }

private:
    // Gives plugins the set's tempo, so their own synced effects follow it.
    struct TempoPlayHead : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            // Plug-ins count quarter notes, so an eighth-note BPM (6/8) is halved for them.
            info.setBpm (FxChain::tempoBpm.load() * 4.0 / FxChain::beatUnit.load());
            info.setTimeSignature (TimeSignature { FxChain::beatsPerBar.load(), FxChain::beatUnit.load() });
            info.setIsPlaying (false);
            return info;
        }
    };

    static inline TempoPlayHead playHead;

    std::unique_ptr<juce::AudioPluginInstance> plugin;   // swapped under pluginLock
    std::atomic<int> guardName { -1 };                   // its name for the crash handler (PluginGuard)
    std::atomic<int> pluginCaught { 0 };
    juce::SpinLock pluginLock;
    juce::AudioBuffer<float> pluginBuffer, stereo;       // audio thread (swapped under pluginLock)
    juce::MidiMessageCollector collector;
    juce::MidiBuffer midi;
    double sampleRate = 48000.0;
    int blockSize = 512;

    juce::SpinLock previewLock;                          // guards 'preview' for the audio thread
    std::shared_ptr<const Preview> preview;
    int previewAt = 0;                                   // audio thread
    std::atomic<int> previewPos { -1 };
    std::atomic<bool> previewEnded { false };            // the audio thread lets 'endedPitches' go
    std::bitset<128> endedPitches;                       // under previewLock
    juce::int64 previewClock = 0;                        // audio thread: samples since the loop first started
    std::atomic<bool> previewRecording { false };
    juce::AbstractFifo playedFifo { 2048 };
    std::array<NoteClip::Played, 2048> playedNotes;
    int clickFrom = -1;                                  // audio thread: the loop position this chunk's click starts at
    void addPreviewMidi (int numSamples);                // audio thread, into 'midi'
    std::atomic<juce::uint64> soundingLow { 0 }, soundingHigh { 0 };   // notes 0-63 and 64-127 on now
    void noteSounding (const juce::MidiBuffer& buffer);  // audio thread: what's going into the plug-in
    void noneSounding()   { soundingLow = 0; soundingHigh = 0; }
    void addPreviewClick (juce::AudioBuffer<float>& out, int startSample, int numSamples);
    double clickBeat = 0.0;
    int clickBar = 4, clickLength = 0;

    juce::SpinLock configLock;                           // guards the two below for the MIDI thread
    MidiSource midiSource;
    PadLayout layout;
    std::array<int, 64> padNotes;                        // the note each held pad started (Fire's MIDI thread)
    Pedal pedal;                                         // under configLock
    std::atomic<int> pedalValue { 0 };                   // the pedal as last sent to the plug-in (0 = up)
    std::atomic<int> pedalChannel { 1 };                 // ... and the channel it went on
    std::atomic<int> noteChannel { 1 };                  // the channel its keys last played on

    void handlePedal (const juce::String& deviceName, const juce::String& deviceId, const juce::MidiMessage& m,
                      const MidiSource& keys, const Pedal& settings);
    juce::SpinLock keyboardLock;
    KeyboardNotes keyboardNotes;                         // keyboards' notes, kept in key or not (under keyboardLock)

    FxChain fx;
    Perform::Strip perform;
    juce::SmoothedValue<float> gain;
    std::atomic<float> targetGain { 1.0f };
    std::atomic<bool> muted { false }, armed { false }, recordWithFx { true };
    std::atomic<bool> resting { false };   // audio thread writes: the plug-in isn't being run
    std::atomic<float> peakL { 0.0f }, peakR { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InstrumentChannel)
};
