#pragma once

#include <JuceHeader.h>
#include "Effects.h"
#include "LoopPlayer.h"

// Unique for the life of the app, so a channel can be found again after
// channels around it are moved or removed.
inline int newSlotId()
{
    static std::atomic<int> next { 1 };
    return next++;
}

// Saved with the set, so MIDI assignments still find their channel or group
// after it is moved, renamed or the set is reopened on another computer.
inline juce::String newUid()
{
    return juce::Uuid().toString().substring (0, 12);
}

// A performance set: rows of channels (one sample each), plus the pool of every
// sample loaded. Files can live anywhere; saving a set gathers them into its folder.
struct LiveSet
{
    // An effect plug-in placed on a group or the master: which one, and its settings.
    struct PluginSlot
    {
        juce::String xml;              // the plug-in's description
        juce::String state;            // its settings, base64
        juce::String name;             // shown while it's missing or loading

        bool isEmpty() const    { return xml.isEmpty(); }
        void addToXml (juce::XmlElement& parent) const;
        static PluginSlot fromXml (const juce::XmlElement* parent);
    };

    // One channel: a sample, how it plays, and its own volume.
    struct Slot
    {
        juce::File file;
        juce::String label;
        bool oneShot = false;
        double volumeDb = 0.0;
        double smoothSeconds = 0.0;    // > 0: blend the end into the start so a non-loop repeats seamlessly
        bool reverse = false;          // play the sample backwards
        bool duck = false;             // ducks (PERFORM): on every beat, or to a source
        juce::String duckTo;           // what it ducks to: "" every beat, else a source ("grp.<uid>", "live.<uid>" or "ch.<uid>")
        double duckDepth = -1.0;       // how far it dips (0..1); below 0: the set's Duck depth
        SampleShape shape;             // trim, fades and gain (Edit sample...)
        double beats = 0.0;            // > 0: it follows the tempo, lasting this many beats at any BPM
        int speed = 0;                 // while it follows the tempo: -1 half-time, +1 double-time (already in 'beats')
        bool spreadHits = false;       // half-time for drums: its hits moved apart instead of stretched (HitSpread)
        int semitones = 0;             // transposed up or down, keeping its length
        int keyRoot = -1;              // its key as recorded (0 = C ... 11 = B), set in its menu; -1 = read from its name
        bool keyMinor = false;
        juce::String remixOf;          // Auto-chop: the uid of the channel it was made from (for Again)
        int remixPreset = -1;          // ... and which preset (Remix::Preset); -1 = not an auto-chop
        FxSettings fx;                 // this channel's own effects, before the row's
        juce::String uid = newUid();   // what MIDI assignments refer to

        // Runtime state, not saved.
        int id = newSlotId();
        bool playing = false;          // loop is on (or fading in)
        bool loading = false;          // loop is being read before it fades in
        int request = 0;               // discards loads superseded by a newer click
        juce::uint32 flashUntil = 0;   // a one-shot is sounding until this time
        juce::int64 shotAt = -1;       // clock time a one-shot was last fired (for the editor's needle)
        juce::int64 anchor = -1;       // clock time the playing loop is phase-locked to
        LoopClipPtr playingClip;       // what it's playing (stretched to the tempo, if it follows it)
        std::shared_ptr<LoopClip> liveClip;   // editable audio once overdubbed
        std::shared_ptr<LoopClip> undoClip;   // the audio before the last overdub
    };

    struct Row
    {
        juce::String name;
        int colour = 0;                // index into Theme::rowColours
        bool newSlotsOneShot = false;  // what channels added to this row default to
        bool choke = false;            // a one-shot cuts off the one before it (chops, like a drum machine)
        bool duck = false;             // dips on every beat (Perform > Duck), like a sidechained kick, or to a source
        juce::String duckTo;           // what it ducks to: "" every beat, else a source ("grp.<uid>", "live.<uid>" or "ch.<uid>")
        double duckDepth = -1.0;       // how far it dips (0..1); below 0: the set's Duck depth
        bool switchLoops = false;      // Switch: one loop at a time, coming straight in on the beat or bar
        double faderDb = 0.0;
        bool muted = false;
        int columns = 0;               // grid width in channels; 0 = automatic (one line)
        bool collapsed = false;        // shown as a short bar of channel tiles
        juce::Point<int> position { -1, -1 };   // where the group was placed; -1 = not placed yet
        juce::String uid = newUid();   // what MIDI assignments refer to
        FxSettings fx;
        PluginSlot insert;             // an effect plug-in on the whole group, after its effects
        std::vector<Slot> slots;

        int engine = -1;               // runtime: which audio engine plays this row
    };

    // A live input from the audio interface.
    struct Input
    {
        juce::String name;
        int channel = 0;               // the interface input it takes (0 = input 1)
        juce::String channelName;      // what the interface called it, to find it again on another interface
        bool stereo = false;           // true: that input and the next, as a stereo pair
        double faderDb = 0.0;
        bool muted = false;
        bool monitor = false;          // off until switched on, so a mic can't feed back by surprise
        bool recordWithFx = true;      // false: loops are recorded dry, so their effects can change later
        FxSettings fx;

        // An effect plug-in that runs first (e.g. pitch correction).
        juce::String insertXml;        // which plug-in
        juce::String insertState;      // its settings, base64
        juce::String insertName;

        juce::String group;            // the uid of the live group it sits in
        int order = 0;                 // its place in the group (lower first; ties: inputs, then by index)
        bool duck = false;             // ducks (PERFORM): on every beat, or to a source
        juce::String duckTo;           // what it ducks to: "" every beat, else a source id
        double duckDepth = -1.0;       // how far it dips (0..1); below 0: the set's Duck depth
        juce::String uid = newUid();   // what PERFORM and ducking refer to ("input.<uid>" / "instrument.<uid>")

        bool armed = false;            // runtime: feeds the looper; never restored, for safety
    };

    // A group of live strips (interface inputs or instruments): its own fader, mute and
    // effects, applied to everything in it, like a loop group.
    struct LiveGroup
    {
        juce::String name;
        bool instruments = false;      // what its + adds: instruments, or interface inputs
        int colour = 4;                // index into Theme::rowColours
        double faderDb = 0.0;
        bool muted = false;
        FxSettings fx;
        int columns = 0;               // grid width in strips; 0 = automatic (one line)
        bool collapsed = false;        // shown as a short bar of strip tiles
        bool duck = false;             // dips on every beat (Perform > Duck), or to a source
        juce::String duckTo;           // what it ducks to: "" every beat, else a source ("grp.<uid>", "live.<uid>" or "ch.<uid>")
        double duckDepth = -1.0;       // how far it dips (0..1); below 0: the set's Duck depth
        juce::Point<int> position { -1, -1 };
        juce::String uid = newUid();

        int engine = -1;               // runtime: which live bus plays it
    };
    static constexpr int maxLiveGroups = 8;

    enum class LoopLength { free, snapToBars, matchFirstLoop };

    // A hosted instrument plugin and how it's played.
    struct Instrument
    {
        juce::String pluginXml;        // the plugin's description (which plugin to load)
        juce::String state;            // the plugin's own settings, base64
        juce::String name;             // the plugin's name, shown while it's missing or loading
        juce::String label;            // what the performer called it (e.g. the preset); empty = the plugin's name
        double faderDb = 0.0;
        bool muted = false;
        bool recordWithFx = true;
        bool soloed = false;           // when one is soloed, the others on the same controller are silent
        FxSettings fx;
        juce::String midiSource;       // the MIDI device that plays it (its name when last seen); empty = every keyboard and Fire
        juce::String midiSourceId;     // that device's USB path, which survives Windows renaming it
        bool anyKey = true;            // the Fire's pads play every note (chromatic); false: padRoot/padScale
        int padRoot = 9, padScale = 0, padOctave = 3;
        bool keyboardsInKey = false;   // keyboards' notes move to the nearest note in the key
        bool sustain = true;           // the sustain pedal holds its notes
        int pedalFrom = 0;             // where its pedal is: 0 its own keyboard, 1 any controller, 2 the device below
        juce::String pedalSource, pedalSourceId;   // that device (its name when last seen, and its USB path)
        juce::String group;            // the uid of the live group it sits in
        int order = 0;                 // its place in the group, like an input's
        bool duck = false;             // ducks (PERFORM): on every beat, or to a source
        juce::String duckTo;           // what it ducks to: "" every beat, else a source id
        double duckDepth = -1.0;       // how far it dips (0..1); below 0: the set's Duck depth
        juce::String uid = newUid();   // what PERFORM and ducking refer to ("input.<uid>" / "instrument.<uid>")

        juce::String notes;            // the piano roll's notes (NoteClip as JSON); empty = none written

        bool armed = false;            // runtime, like the inputs
    };

    static constexpr int maxInstruments = 8;

    // A saved mix: which loops play and every channel and group level. Recalling one morphs
    // there over 'morphSeconds'. Channels and groups are found by uid; ones added since are
    // left alone, and ones removed since are skipped.
    struct Scene
    {
        juce::String name;
        juce::String uid = newUid();   // what MIDI assignments refer to
        double morphSeconds = 8.0;

        // Each also keeps its effects (hasFx false: a scene from before they were kept - left alone).
        struct Channel { juce::String uid; bool playing = false; double volumeDb = 0.0; bool hasFx = false; FxSettings fx; };
        struct Group   { juce::String uid; double faderDb = 0.0; bool muted = false; bool hasFx = false; FxSettings fx; };
        struct Key     { int instrument = 0, root = 9, scale = 0, octave = 3; bool anyKey = false; };   // an instrument's Fire key, by index
        struct Strip   { enum Kind { input, instrument } kind = input; int index = 0; double faderDb = 0.0; bool muted = false;
                         bool hasFx = false; FxSettings fx; };
        std::vector<Channel> channels;
        std::vector<Group> groups;
        std::vector<Key> keys;
        std::vector<Strip> strips;     // inputs' and instruments' faders and mutes, by index

        // The layout: where each group sits, collapsed or not, and its grid width (loop groups
        // and input/instrument groups, by uid). Empty: a scene that doesn't keep it - left alone.
        struct Place { juce::String uid; juce::Point<int> position { -1, -1 }; bool collapsed = false; int columns = 0; };
        std::vector<Place> places;
    };

    static constexpr int maxInputs = 8;          // input strips in a set
    static constexpr int maxDeviceInputs = 16;   // interface inputs opened
    static std::vector<Input> defaultInputs();

    std::vector<Row> rows;
    std::vector<Input> inputs = defaultInputs();
    std::vector<Instrument> instruments;

    // Instrument SOLO works per MIDI controller: soloing one silences the others played from the
    // same controller (instruments on other controllers carry on), and only one is soloed per
    // controller at a time - soloing another moves the solo to it.
    static juce::String controllerOf (const Instrument& inst)
    {
        return inst.midiSourceId.isNotEmpty() ? inst.midiSourceId : inst.midiSource;   // empty = every keyboard
    }

    bool silencedBySolo (int instrument) const
    {
        if (! juce::isPositiveAndBelow (instrument, (int) instruments.size()) || instruments[(size_t) instrument].soloed)
            return false;
        const auto controller = controllerOf (instruments[(size_t) instrument]);
        return std::any_of (instruments.begin(), instruments.end(),
                            [&] (const Instrument& other) { return other.soloed && controllerOf (other) == controller; });
    }

    void setSolo (int instrument, bool solo)
    {
        if (! juce::isPositiveAndBelow (instrument, (int) instruments.size()))
            return;
        const auto controller = controllerOf (instruments[(size_t) instrument]);
        if (solo)
            for (auto& other : instruments)
                if (controllerOf (other) == controller)
                    other.soloed = false;
        instruments[(size_t) instrument].soloed = solo;
    }
    std::vector<LiveGroup> liveGroups;
    std::vector<Scene> scenes;

    // One-click keys shown on every instrument strip (none: no row). Sets from before these were
    // per set start with the original three flute keys.
    struct KeyButton { int root = 9, scale = 0; };
    std::vector<KeyButton> keyButtons;
    bool scenesKeepChanges = true;     // leaving a scene saves the mix you made in it
    bool scenesKeepLayout = true;      // scenes also keep where groups sit and which are collapsed
    juce::Array<juce::File> pool;      // every sample loaded into the set, used or not

    // The samples panel's folders. A sample sits in the folder it's in on disk unless it's been
    // moved to one of the panel's own (by full path); moving never touches the file.
    struct PoolFolders
    {
        std::map<juce::String, juce::String> moved;   // sample path -> folder name
        juce::StringArray made;                       // folders made in the panel (kept even while empty)
        juce::StringArray closed;                     // folders shown closed
    };
    PoolFolders poolFolders;
    juce::File file;                   // the .airloom (or older .liverig) file; empty until saved
    double masterDb = 0.0;
    FxSettings space = SpaceReverb::defaults();   // the shared reverb channels send to
    PluginSlot masterInsert;                       // an effect plug-in on the master
    double fadeSeconds = 8.0;
    enum class LoopStart { now, beat, bar };
    LoopStart loopStart = LoopStart::now;   // when a pressed loop comes in
    bool recordOnFirstNote = false;         // REC waits for the first sound and lines the loop up with the beat
    double bpm = 72.0;                 // for synced delays and snapping recorded loops to bars

    // Beats in a bar, and the note that's one beat (BPM counts these: in 6/8 it counts eighths).
    int beatsPerBar = 4, beatUnit = 4;
    double keyChangeBeats = 4.0;   // a playing loop blends into a new key over this many beats (0 = at once)
    double duckDepth = 0.5;        // how far ducked groups dip on each beat (0..1)
    int tempoGlideBars = 0;        // a typed tempo is reached gradually over this many bars (0 = at once)
    struct TimeSignature { int beats, unit; };
    static constexpr TimeSignature timeSignatures[] = { { 2, 4 }, { 3, 4 }, { 4, 4 }, { 5, 4 }, { 6, 8 }, { 7, 8 } };
    LoopLength loopLength = LoopLength::free;
    std::shared_ptr<juce::XmlElement> midi;       // MIDI assigned to this set's channels and groups
    int layoutWidth = 0;               // the groups' page width; 0 = the window's (they rearrange to fit it)

    static constexpr int maxRows = 8;
    static constexpr const char* fileExtension = ".airloom";
    static constexpr const char* packExtension = ".airloompack";   // a set and its samples in one file (a zip)

    // Sets and packs saved when the app was Live Rig still open (and a set keeps its own file).
    static constexpr const char* oldFileExtension = ".liverig";
    static constexpr const char* oldPackExtension = ".liverigpack";
    static bool isSetFile (const juce::File& f)    { return f.hasFileExtension (fileExtension) || f.hasFileExtension (oldFileExtension); }
    static bool isPackFile (const juce::File& f)   { return f.hasFileExtension (packExtension) || f.hasFileExtension (oldPackExtension); }
    static juce::String openPattern()              { return juce::String ("*") + fileExtension + ";*" + packExtension + ";*" + oldFileExtension + ";*" + oldPackExtension; }

    static LiveSet makeDefault();

    // Every input and instrument in a live group of its kind: makes an Inputs and an
    // Instruments group when there are none (new sets, and sets from before live groups),
    // and puts strips whose group is gone into the first group of their kind.
    void ensureLiveGroups();
    LiveGroup* findLiveGroup (const juce::String& uid);
    LiveGroup* firstLiveGroup (bool instruments);
    static Row makeRow (const juce::String& name, bool oneShot, int numSlots = 4);

    // Finds a channel by id; both pointers are null if it no longer exists.
    std::pair<Row*, Slot*> findSlot (int id);

    juce::String getName() const    { return file == juce::File() ? "Untitled set" : file.getFileNameWithoutExtension(); }
    juce::File getFolder() const    { return file == juce::File() ? juce::File() : file.getParentDirectory(); }

    juce::Array<juce::File> allFiles() const;

    // Adds files to the pool (keeping it sorted by name) and returns how many were new.
    int addToPool (const juce::Array<juce::File>& files);

    // Names of the rows a file is used in; empty if it's only in the pool.
    juce::String describeUsage (const juce::File& f) const;

    // Points every reference to an old path (full path name) at its new file.
    void relocate (const std::map<juce::String, juce::File>& moved);

    // Checks the input strips against the interface's inputs (its names for them, in order): a strip
    // whose input now has another name moves to the input with its old name, if there is one, else
    // it's reported (another interface: its input needs picking). Strips remember the names they
    // find, so the next check is quiet. Returns "Mic: In 3" for moved ones, "Mic (was In 1)" for the rest.
    struct InputCheck { juce::StringArray moved, unmatched; juce::Array<int> changed; };

    // Loops recorded into 'folder' (the WAVs directly in it, not its subfolders such as set recordings)
    // that nothing uses: not in 'used', and not named in any of 'texts' (e.g. the undo history).
    static juce::Array<juce::File> unusedRecordings (const juce::File& folder, const juce::Array<juce::File>& used,
                                                     const juce::StringArray& texts);
    InputCheck matchInputs (const juce::StringArray& deviceInputNames);

    // Where samples that aren't at their saved paths are now, e.g. on another computer: the same
    // place under this computer's user folder (C:\Users\<someone else>\...), or a file of the same
    // name inside one of the folders searched (a same-named parent folder breaks ties). Returns
    // old full path -> found file, for relocate().
    static std::map<juce::String, juce::File> findMoved (const juce::Array<juce::File>& missing,
                                                         const juce::Array<juce::File>& searchFolders,
                                                         const juce::File& userHome);

    std::unique_ptr<juce::XmlElement> toXml (const juce::File& baseFolder) const;

    // The set as saved, minus what changes while performing (faders, mutes, monitoring, keys
    // and octaves, instruments' own settings, tempo, scenes' contents): two sets with the same
    // edit text differ only by playing, so there's nothing to undo between them.
    static juce::String editText (const juce::XmlElement& setXml);
    void loadFromXml (const juce::XmlElement& xml, const juce::File& baseFolder);

    // Paths inside the set folder are stored relative to it so the folder can be moved.
    static juce::String encode (const juce::File& f, const juce::File& baseFolder);
    static juce::File decode (const juce::String& path, const juce::File& baseFolder);
};
