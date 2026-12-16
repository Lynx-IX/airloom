#pragma once

#include "SoftTakeover.h"
#include "UpdateCheck.h"
#include "MidiClock.h"
#include "LinkSync.h"
#include "VisualsFeed.h"
#include "FreeInstruments.h"
#include "MusicKey.h"
#include "Chopper.h"
#include "Remix.h"
#include "CueMix.h"
#include <JuceHeader.h>
#include "ChannelStrip.h"
#include "FxPanel.h"
#include "ChannelPanel.h"
#include "MenuCard.h"
#include "Perform.h"
#include "PerformPanel.h"
#include "InputChannel.h"
#include "BeatIndicator.h"
#include "InputsView.h"
#include "LiveGroupBus.h"
#include "LiveGroupView.h"
#include "LiveDock.h"
#include "SampleEditor.h"
#include "Help.h"
#include "SettingsPanel.h"
#include "LooperBar.h"
#include "BottomBarLayout.h"
#include "PianoRoll.h"
#include "InstrumentChannel.h"
#include "LiveSet.h"
#include "LoopChannel.h"
#include "Looper.h"
#include "MidiMap.h"
#include "RowView.h"
#include "SceneBar.h"
#include "StageView.h"
#include "PresetName.h"
#include "FireSamples.h"
#include "FireScreen.h"
#include "FireVisualizer.h"
#include "SamplePool.h"
#include "SetRecorder.h"
#include "SetSaver.h"
#include "StageStatus.h"

class MainComponent : public juce::AudioAppComponent,
                      public juce::FileDragAndDropTarget,
                      public juce::DragAndDropContainer,
                      public juce::DragAndDropTarget,
                      private juce::Timer,
                      private juce::ChangeListener,
                      private juce::MidiInputCallback,
                      private juce::AsyncUpdater
{
public:
    MainComponent();
    ~MainComponent() override;

    // A set or pack double-clicked in Explorer (or passed on the command line): opens it, asking
    // about unsaved changes first. Anything else is ignored.
    void openFromCommandLine (const juce::String& commandLine);

    // Shown when the window opens: e.g. that the last run ended unexpectedly (see CrashLog).
    static inline juce::String startupWarning;

    // Where this computer's settings are kept (also read at startup for the theme).
    static juce::PropertiesFile::Options settingsOptions();

    // The main window's size, place and maximised state, kept between runs.
    juce::String savedWindowState()                       { return settings.getUserSettings()->getValue ("windowState"); }
    void rememberWindowState (const juce::String& state)  { settings.getUserSettings()->setValue ("windowState", state); }

    void prepareToPlay (int samplesPerBlockExpected, double sampleRate) override;
    void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override;
    void releaseResources() override;

    void paint (juce::Graphics& g) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress& key) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    // Samples dragged from the pool, and channels dragged to a new place.
    bool isInterestedInDragSource (const SourceDetails& details) override;
    void itemDragMove (const SourceDetails& details) override;
    void itemDragExit (const SourceDetails& details) override;
    void itemDropped (const SourceDetails& details) override;

private:
    using Row = LiveSet::Row;
    using Slot = LiveSet::Slot;

    // Audio device
    void openAudioDevice();
    void showDeviceSettings();

    // The Settings window (Audio, Look, Layout); tab 0 is Audio.
    void showSettings (int tab = 0);
    void styleDialog (juce::AlertWindow& w);
    void showHelp();
    void showFeedback();   // F9: a note to the developer (Feedback.h)
    void showFreeInstruments (bool installAll = false);   // ? > Free instruments (FreeInstruments.h)
    double lastFeedbackSent = 0.0;
    void showWelcome();
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    // Watching the interface: if it's unplugged (or stops answering) Airloom closes the audio
    // rather than falling back to the computer's own speakers and mic, shows a red banner, and
    // reopens it with the same settings as soon as it's back.
    void watchAudioDevice();
    bool deviceAvailable (const juce::String& type, const juce::String& name);
    juce::String lastDeviceName, lastDeviceType;   // the interface that was last working
    juce::AudioDeviceManager::AudioDeviceSetup lastSetup;
    juce::String lostDeviceName;                   // set while waiting for it to come back
    bool missingAtStart = false;                   // the saved interface hasn't been seen since starting
    bool takeLimitWarned = false;                  // the 15 s warning before a take runs out has been given
    void checkInputChannels();                     // input strips against this interface's inputs (see LiveSet::matchInputs)

    // MIDI clock (Settings > Sync): sent to one MIDI output, followed from one MIDI input.
    MidiClock::Sender clockSender;
    MidiClock::Follower clockFollower;
    std::atomic<int> clockInHash { 0 };            // the followed input's identifier, hashed (MIDI thread reads it)
    juce::String clockInName;
    bool clockWasPlaying = false, clockLocked = false;
    void setClockOut (const juce::String& identifier);
    void setClockIn (const juce::String& identifier);
    void updateMidiClock();                        // from the timer: the grid to the sender, the followed tempo to the set

    // Ableton Link (Settings > Sync): with other apps in the session, Airloom follows its tempo and bar.
    LinkSync link;
    VisualsFeed visuals;   // Settings > Sync > Send to visuals (docs/visuals-feed.md)
    bool captureFriendly = false;            // Settings > Look > Show up in screen capture
    int defaultRenderer = -1;                // the window's own renderer (Direct2D), to go back to
    juce::ComponentPeer* rendererPeer = nullptr;
    void updateRenderer();
    std::atomic<juce::int64> linkAnchorRaw { 0 };  // audio thread: the session's bar start on the sample clock
    std::atomic<int> outputLatency { 0 };
    bool applyingLink = false;
    int linkPeersShown = -1;
    void setLinkEnabled (bool on);
    void updateLink();

    // The cue (Settings > Cue): outputs 3-4, for headphones - a click, previews, some of the main mix.
    CueMix cue;
    std::atomic<bool> cueActive { false };         // on, and the interface has outputs 3-4 open
    bool cueWanted();
    void openCueChannels();
    void updateCue();                              // from the timer: the click's grid and on/off
    void previewInCue (const juce::File& file);
    void useAnotherAudioDevice();                  // the banner clicked: monitoring off, then Settings > Audio
    juce::uint32 lastRecoveryTry = 0;
    std::atomic<juce::uint32> lastCallbackMs { 0 };   // when the audio thread last ran

    // CPU and dropouts in the header.
    PerformanceMeter perfMeter;
    int dropoutBase = 0, lastDropouts = 0;
    juce::uint32 lastDropoutMs = 0, startedMs = 0;
    void updatePerfMeter();
    AlertBanner alertBanner;
    CountInOverlay countInOverlay;
    void updateCountIn();

    // MUTE OUT: an instant, hard silence on the outputs (not a fade); everything keeps running.
    RightClickable<juce::TextButton> muteButton { "MUTE OUT" };
    std::atomic<bool> outputMuted { false };
    juce::SmoothedValue<float> muteGain;   // audio thread: 5 ms, just enough not to click
    void toggleMute();
    void updateMuteButton();

    // Stage view: the set drawn big for performing (STAGE in the header, F11, or a MIDI button).
    StageView stageView;
    RightClickable<juce::TextButton> stageButton { "STAGE" };
    bool stageMode = false;
    juce::Rectangle<int> stageArea;
    void setStageMode (bool on);
    void updateStageView();

    // Scenes: saved mixes, recalled with a morph (see LiveSet::Scene).
    SceneBar sceneBar;
    int activeScene = -1;                  // the one last recalled (index), or -1
    // A level moving to the scene's: a channel's volume, or a group's, input's or instrument's
    // fader and mute (what's heard glides from fromGain to toGain; 0 = muted).
    struct SceneGlide
    {
        enum class Kind { channel, group, liveGroup, input, instrument } kind;
        juce::String uid;        // channel or group
        int index;               // group row, input or instrument
        double fromDb, toDb;     // the fader
        float fromGain, toGain;
        bool endMuted;
    };
    std::vector<SceneGlide> sceneGlides;

    // A scene's effects, morphing from what's on now to what the scene keeps.
    struct SceneFxGlide
    {
        enum class Kind { channel, group, liveGroup, input, instrument } kind;
        juce::String uid;   // channel, group or live group
        int index;          // input or instrument
        FxSettings from, to;
    };
    std::vector<SceneFxGlide> sceneFxGlides;
    void applyFxGlide (const SceneFxGlide& g, const FxSettings& fx, bool done);
    double morphStartMs = 0.0, morphMs = 0.0;
    LiveSet::Scene captureScene (const juce::String& name) const;
    void addScene();
    void recallScene (int index);
    void stepScene (int delta);
    void updateMorph();
    void showSceneMenu (int index);
    void showSceneBarMenu();
    void updateSceneBar();

    // Sets
    void showSetMenu();
    void checkForUpdates (bool askedFor);   // asks GitHub in the background; askedFor: say so either way
    void updateFound (const juce::String& tagsJson, bool askedFor);
    juce::TextButton updateButton;
    juce::String newerVersion;
    juce::Component::SafePointer<SettingsPanel> openSettings;
    bool silencedBySolo (int instrument) const;   // another instrument is soloed and this one isn't
    void setInstrumentSolo (int instrument, bool solo);
    void removeFromPool (const juce::Array<juce::File>& files);   // asks first
    int relinkMissing (const juce::Array<juce::File>& searchFolders);   // returns how many were found
    int countMissing() const;
    void findMissingSamples();
    void cleanUpRecordings();   // unused loop recordings to the Recycle Bin, after asking
    std::vector<std::function<void()>> skippedLoads;   // plug-ins not loaded because they crashed loading last time
    juce::String playingNow;                         // the playing loops' uids, noted every few seconds (for after a crash)
    void offerRestartAfterCrash();
    void newSet();
    void openSet();
    void openSetFile (const juce::File& file);
    void openSetNow (const juce::File& file);   // after confirmLeavingSet

    // Keeping work safe: a saved set's file is rewritten a moment after any change (with dated
    // backups beside it); leaving an untitled set that has something in it asks first.
    // Undo: each edit (not performance moves) keeps the set as it was before; undo and redo put
    // it back softly - what's playing keeps playing, faders and mutes stay, plug-ins stay loaded.
    struct UndoState { juce::String xml, edit; };
    std::vector<UndoState> undoStack, redoStack;
    UndoState committed;                 // the set as of the last save
    juce::uint32 lastUndoPushMs = 0;
    int quietSaves = 0;                  // > 0: saves that are performance (scene recalls), never undo steps
    bool applyingUndo = false;
    bool undoCheckPending = false, undoCheckQuiet = false;   // a save since the last check (quiet: performance only)
    void recordUndoPoint();   // compares the set with the last check; an edit keeps the state before it
    static constexpr int undoLimit = 60;
    static constexpr juce::uint32 undoSettleMs = 300;  // looked at once nothing has changed for this long
    static constexpr juce::uint32 undoMergeMs = 700;   // changes this close together are one step (a knob being dragged)
    void undo();
    void redo();
    void restoreEdit (const juce::String& xmlText);
    void writeSetFile();                                  // now, if there are unsaved changes
    void saveInBackground();                              // the set file and the session, once changes settle
    bool setFileNeedsWriting();
    bool backupIsDue();
    static void backUpSetFile (const juce::File& file, const juce::String& name);
    bool setHasContent() const;
    void confirmLeavingSet (std::function<void()> then);  // runs 'then' once it's safe to replace the set
    void renameSet();
    void addRecentSet (const juce::File& file);
    juce::StringArray recentSets();
    bool setFileDirty = false, sessionDirty = false;
    juce::uint32 lastChangeMs = 0, lastBackupMs = 0;
    static constexpr juce::uint32 autosaveDelayMs = 1500, backupEveryMs = 10 * 60 * 1000;
    static constexpr int backupsKept = 20;
    void saveSet (bool asNewFolder);
    void saveSetTo (const juce::File& folder, bool moveFiles);
    void exportPack();
    void writePack (const juce::File& target);
    void openPack (const juce::File& pack);     // offers a copy unpacked before
    void unpackPack (const juce::File& pack);
    void loadSet (const juce::XmlElement& xml, const juce::File& baseFolder);
    void saveSession();

    // Rows and channels
    void rebuildRows();

    // Live groups: inputs and instruments in groups with their own fader, mute and effects.
    void rebuildLiveGroups();
    void updateLiveGroupViews();
    void applyLiveRouting();
    int liveGroupIndex (const juce::String& uid) const;
    int liveGroupSize (int g) const;
    void showLiveGroupMenu (int g);   // its card
    MenuCard::Built liveGroupMenu (int g);
    static std::vector<MenuCard::Tile> liveGroupCardLayout();
    void showAddGroupMenu();
    void addLiveGroup (bool instruments);
    void removeLiveGroup (int g);
    void setLiveGroupMuted (int g, bool muted);
    void moveStripToGroup (bool instrument, int i, const juce::String& uid);
    void addMoveToGroupMenu (juce::PopupMenu& m, const juce::String& currentUid);
    juce::Colour liveGroupColour (const juce::String& uid) const;
    std::vector<std::pair<bool, int>> liveMembers (int g) const;   // (is an instrument, index), in strip order
    void toggleLiveCollapsed (int g);
    void moveLiveStrip (bool instrument, int i, int toGroup, int insertAt);
    LiveGroupView* liveGroupViewAt (juce::Point<int> pos);
    int freshColour() const;   // the group colour used least so far

    // Keys: an instrument in Any key plays every note on the Fire; the set's key buttons pick one.
    PadLayout layoutFor (int instrument) const;
    juce::StringArray keyButtonLabels() const;
    int activeKeyButton (int instrument) const;
    void refreshKeyButtons();   // the set's key buttons changed: every strip shows the new row
    static constexpr int maxKeyButtons = 5;
    void layoutRows();
    void updateRowViews();
    void addRow (std::function<void (int)> then = {});
    void showRowMenu (int row);   // its card
    MenuCard::Built rowMenu (int row);
    static std::vector<MenuCard::Tile> rowCardLayout();
    void showMenuCard (std::function<MenuCard::Built()> build, std::vector<MenuCard::Tile> tiles, std::set<int> closing,
                       juce::Colour colour, const juce::String& kind, juce::Component* from);
    void setTheme (int index);
    void shiftFireOctave (const juce::String& fireName, int direction);
    void nudgeFireVolume (const juce::String& fireName, int steps);
    struct KnobLevel { double tracked = 0.0, shown = 1000.0; };   // tracked can go below off (-60)
    std::map<juce::String, KnobLevel> knobLevels;
    juce::String runawaySources();   // which chains or plug-ins ran away since last asked
    int runawaysSeen = 0;   // FxChain::runaways already reported                 // the Fire VOLUME knob's, per instrument
    static constexpr int minPadOctave = 1, maxPadOctave = 6;   // the bottom-left pad's octave
    void toggleCollapsed (int row);
    void setAllCollapsed (bool collapse);
    void removeRow (int row);
    void addChannel (int row);
    void showChannelMenu (int row, int slot);
    // The channel's right-click: its card (ChannelPanel), whose buttons use the menu's numbers.
    juce::PopupMenu channelMenu (int row, int slot, std::vector<double>& tempoChoices,
                                 juce::PopupMenu* tempoOut = nullptr, juce::PopupMenu* transposeOut = nullptr,
                                 juce::PopupMenu* chopOut = nullptr, juce::PopupMenu* remixOut = nullptr);
    void channelChoice (int row, int slot, int choice, const std::vector<double>& tempoChoices);
    void showChannelPanel (int row, int slot);
    ChannelPanel::State channelPanelState (int row, int slot);
    void refreshChannelPanel();
    bool slotIndices (int slotId, int& row, int& slot) const;
    juce::Component::SafePointer<ChannelPanel> openChannelPanel;   // the channel card showing, if any
    int openChannelSlotId = -1;
    int channelPanelTicks = 0;
    void showSampleEditor (int row, int slot);
    void applySampleShape (int slotId, const SampleShape& shape);
    void removeChannel (int row, int slot);
    void moveChannel (int row, int slot, int delta);
    void moveChannelTo (int slotId, int targetRow, int targetIndex);
    RowView* rowViewAt (juce::Point<int> pos);
    juce::Component* groupViewAt (juce::Point<int> pos);
    static constexpr int noGroup = std::numeric_limits<int>::min();   // not a row (>= 0) or live group (< 0)
    // The width the groups are laid out in: the window's, or the set's fixed one (then the page scrolls sideways).
    int groupPageWidth() const;
    void setRearrangeToFit (bool rearrange);
    std::map<int, juce::Rectangle<int>> arrangeGroups (int moving = noGroup, juce::Point<int> movingTo = {},
                                                       std::map<int, juce::Point<int>>* wants = nullptr) const;
    juce::Point<int> droppedGroupPosition (const SourceDetails& details, int& item) const;
    void clearDropMarkers();
    void assignToChannels (int row, int firstSlot, const juce::Array<juce::File>& files);
    void appendToRow (int row, const juce::Array<juce::File>& files);
    void setRowMuted (int row, bool muted);
    int freeEngine() const;
    LoopChannel& engineFor (const Row& r)    { return *engines[(size_t) r.engine]; }

    // Live inputs and effects
    void setupInputs();
    void setupInputStrip (int input, SourceStrip& strip);
    void addInput (const juce::String& groupUid = {});
    void removeInput (int input);
    void openAllInputChannels();
    juce::String inputsOpenedFor;   // the device openAllInputChannels() last tried
    void applyInput (int input);
    void showInputMenu (int input);   // its card
    MenuCard::Built inputMenu (int input);
    static std::vector<MenuCard::Tile> inputCardLayout();
    void loadInputPlugin (int input, const juce::PluginDescription& description, const juce::String& state);
    void removeInputPlugin (int input);
    void openInputPluginEditor (int input);
    juce::Array<juce::PluginDescription> effectTypes() const;
    // 'owner' says whose effects these are, for MIDI on the knobs: "in.<i>", "inst.<i>",
    // "grp.<uid>", "ch.<uid>" or "space".
    void showFxPanel (juce::Component& anchor, const juce::String& title, const FxSettings& fx, juce::Colour colour,
                      std::function<void (const FxSettings&)> onChange, const juce::String& owner,
                      FxPanel::Kind kind = FxPanel::Kind::channel);
    const FxChain* fxChainOf (const juce::String& owner);
    juce::Component::SafePointer<FxPanel> openFxPanel;   // the effects panel showing, if any
    juce::String openFxOwner;

    // Changes an owner's effects (from a MIDI knob) and puts the change into effect.
    // False if that owner doesn't exist any more.
    bool changeFx (const juce::String& owner, const std::function<void (FxSettings&)>& change);

    // The shared Space reverb, and effect plug-ins on groups ("grp.<uid>") and the master ("master").
    void showSpacePanel();
    PluginInsert* insertFor (const juce::String& key);
    LiveSet::PluginSlot* insertSlotFor (const juce::String& key);
    juce::String insertTitle (const juce::String& key);
    void showInsertMenu (const juce::String& key, juce::Component& target);
    void loadInsertPlugin (const juce::String& key, const juce::PluginDescription& description, const juce::String& state);
    void removeInsertPlugin (const juce::String& key);
    void openInsertEditor (const juce::String& key);
    void updateMasterButtons();

    // Hosted instruments
    void updateSourceStrips();
    void setupInstrumentStrip (int index, SourceStrip& strip);
    void addInstrument (const juce::String& groupUid = {}, juce::Component* menuTarget = nullptr);
    void removeInstrument (int index);
    void showInstrumentMenu (int index);   // its card
    MenuCard::Built instrumentMenu (int index);
    void showPianoRoll (int instrument);
    static std::vector<MenuCard::Tile> instrumentCardLayout();
    void loadInstrumentPlugin (int index, const juce::PluginDescription& description, const juce::String& state);
    void openEditor (int index);
    void closeEditor (int index);
    void showPluginScanner();
    const FxSettings* fxSettingsOf (const juce::String& owner) const;
    juce::String describeFxTarget (const juce::String& target) const;
    void retryCrashedPlugins();
    juce::StringArray midiDeviceLines() const;
    void applyInstrument (int index);
    void captureInstrumentStates();
    void updateFireLights (bool allOff = false);
    void applySetMidi();
    bool findSlotByUid (const juce::String& uid, int& row, int& slot) const;
    void applyFaderMidi (const juce::String& target, juce::Slider& fader, float proportion,
                         const std::function<void (float)>& showHardwarePosition = {});
    // The key of the first instrument a Fire plays ('fireName' = that Fire; empty = any Fire).
    bool currentKey (PadLayout& key, const juce::String& fireName = {}, const juce::String& fireId = {}) const;

    // Each instrument's MIDI device, matched by USB path (see InstrumentChannel::MidiSource);
    // also picks up a device's new name after Windows renames it.
    InstrumentChannel::MidiSource midiSourceFor (int instrument) const;
    void updateMidiSources();
    InstrumentChannel::Pedal pedalFor (int instrument) const;
    juce::String sustainStatus (int instrument) const;
    juce::StringArray pedalKeyboards;   // controllers that have sent a sustain pedal (by name, without Windows' number)
    // Sustain pedals given to Airloom controls with MIDI learn: (target, control). They don't sustain.
    std::vector<std::pair<juce::String, MidiBinding>> pedalControls() const;
    std::vector<std::pair<juce::String, MidiBinding>> pedalControlsFor (int instrument) const;   // ... those on its pedal
    void updateLearnedPedals();
    juce::String learnedPedalsKey;
    juce::StringArray reversedPedals;   // controllers whose pedal works backwards (by name, without Windows' number)
    juce::String describeTarget (const juce::String& target) const;   // a MIDI-learn target, as people say it
    juce::String nextLoopLabel (const Row& row) const;
    juce::Array<juce::PluginDescription> instrumentTypes() const;
    juce::String instrumentName (int index) const;

    // The preset loaded in each instrument, read from its saved settings (see PresetName):
    // checked when it loads, when its window closes, and every 2 s while the window is open.
    std::array<juce::String, LiveSet::maxInstruments> presetNames;
    juce::uint32 lastPresetCheck = 0;
    void refreshPresetName (int index);
    juce::String instrumentDetail (int index) const;

    // Loop recording
    void recPressed();
    void dubPressed();
    void channelDubPressed (int row, int slot);
    void startPendingDub();
    void undoPressed();
    void stopOverdubbing();
    void setArmed (int input, bool armed);
    bool anyArmed() const;
    void collectFinishedTake();
    int findOrCreateLiveLoopsRow();
    void swapPlayingClip (Row& row, Slot& slot, LoopClipPtr clip, double fadeSeconds = 0.02);
    void persistLiveClip (Slot& slot);
    void updateLooperStatus();
    juce::File recordingsFolder();

    // Playing
    void playPressed (int row, int slot);
    void crossfadePressed (int row, int slot);
    // 'seconds' is the fade; -1 = the fade time.
    void startLoop (int row, int slot, bool fadeOutOthers, double seconds = -1.0);
    void stopSlot (Row& row, Slot& slot, juce::int64 startAt = -1, double seconds = -1.0);

    // When a loop pressed now comes in: straight away, or on the next beat or bar of the
    // tempo grid (counted from the last TAP, SYNC or the first loop to start).
    juce::int64 nextLoopStart();

    // When REC starts recording: now, or (with Start on beat or bar) on the next bar line at
    // least a beat away, so the beat lights and the Fire count you in. -1 = now.
    juce::int64 nextRecordStart();
    bool anyLoopPlaying() const;
    void stopAll (double seconds);

    // Samples
    void addToPool (const juce::Array<juce::File>& files);
    void showPoolMenu (const juce::Array<juce::File>& files);
    void dropFilesAt (const juce::Array<juce::File>& files, juce::Point<int> pos, bool fromOutside);
    void browseForFiles (const juce::String& title, bool multiple, std::function<void (juce::Array<juce::File>)> onChosen);

    // Clip loading: clips are read in the background and kept in memory. A
    // smoothed (seamless-loop) version is cached separately from the plain one.
    void withClip (const Slot& slot, std::function<void (LoopClipPtr)> then);

    // Following the tempo: 'base' as the slot plays it at the current BPM (stretched to its beats,
    // in the background the first time), then 'then' on the message thread.
    static bool followsTempo (const Slot& s)   { return s.beats > 0.0 && ! s.oneShot; }
    // How many times as many beats a loop lasts at a speed: half-time twice as many, double-time half.
    static double speedFactor (int speed)      { return speed < 0 ? 2.0 : speed > 0 ? 0.5 : 1.0; }
    // -1 half-time, 0 normal, +1 double-time. Half-time with 'spreadHits' is for drums (HitSpread).
    void setSpeed (Row& row, Slot& slot, int speed, bool spreadHits = false);
    static bool playsProcessed (const Slot& s)   { return followsTempo (s) || s.semitones != 0; }   // stretched or transposed
    void setTranspose (Slot& slot, int semitones);
    // Chop to pads: a new group of one-shots, each a piece of this channel's sample - cut at its
    // hits (drums), or into equal parts - that cut each other off, ready for a controller's pads.
    void chopToPads (int row, int slot, bool atHits, int count);
    void addChops (int sourceId, const std::vector<Chopper::Chop>& chops, double sampleRate, int regionLength, bool atHits);
    void assignChopPads (int row);   // the next pad pressed is the first chop; the rest follow it
    // Auto-chop: the channel's loop rearranged by a preset (Remix.h), saved as a new loop beside it
    // (or, for Again, replacing the auto-chop 'replaceId').
    void autoChop (int row, int slot, int preset, int replaceId = -1);
    void addRemix (int sourceId, int replaceId, int preset, const juce::File& file, double beats);
    juce::String chopPadsRow;        // uid of the group waiting for its first pad
    // A channel's key as recorded: the one set in its menu, else read from its name, its file's or its group's.
    MusicKey::Key keyOf (const Row& row, const Slot& slot, juce::String* from = nullptr) const;
    void withPlayable (const Slot& slot, LoopClipPtr base, std::function<void (LoopClipPtr)> then);
    void withPlayableClip (const Slot& slot, std::function<void (LoopClipPtr)> then);   // withClip, then withPlayable
    void scheduleRetempo();      // a moment after the BPM settles, loops that follow it are stretched to it
    void retempoPlaying();
    void setFollowsTempo (Row& row, Slot& slot, bool follow);
    std::map<juce::String, LoopClipPtr> stretchCache;
    std::map<juce::String, std::vector<std::function<void (LoopClipPtr)>>> pendingStretches;
    int retempoGeneration = 0;
    void clipLoaded (const juce::String& key, LoopClipPtr clip, const juce::String& error);
    void preloadAll();
    void trimCache (const juce::String& keep, size_t budget);

    // Dialogs
    void askText (const juce::String& title, const juce::String& initial, std::function<void (juce::String)> onOk);
    void askChoice (const juce::String& title, const juce::String& message, const juce::StringArray& buttons,
                    std::function<void (int)> onChosen);

    // MIDI
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& m) override;
    void enableMidiInputs();
    void handleMidi (const juce::String& device, const juce::MidiMessage& m);
    void applyFaderMidi (const juce::String& target, ChannelStrip& strip, float proportion);
    void showLearnMenu (const juce::String& target, const juce::String& label);
    void updateMidiLeds (bool allOff = false);
    void setMidiMixPage (int page);   // its BANK buttons: page 1-3, lit LEFT / both / RIGHT
    void saveMidiMap();

    void handleAsyncUpdate() override;   // a control moved: handled now, not at the next frame
    void handleQueuedMidi();
    void timerCallback() override;
    void setZoom (float scale);
    void setBpm (double bpm);
    // A tempo typed or picked: reached gradually over the set's glide (BPM > Tempo changes glide over),
    // or at once. Following Link or MIDI clock, it's at once (they lead the tempo).
    void changeTempoTo (double bpm);
    void stepTempoGlide();          // each tick: moves a glide on, a step at a time (each beat, at most)
    void showTempoMenu();
    void applyTempoKnob (int controllerValue);
    struct TempoGlide
    {
        bool active = false;
        double from = 0.0, to = 0.0, startMs = 0.0, seconds = 0.0, lastStepMs = 0.0;
    } tempoGlide;
    bool glideStepping = false;     // setBpm called by the glide itself (anything else stops it)
    bool tempoKnobHeld = false;     // a learned knob has reached the tempo and moves it (soft takeover)
    bool tempoKnobTurning = false;  // setBpm called by that knob
    bool bpmTyped = false;          // the BPM box's value is being set from what was typed
    void setTimeSignature (int beats, int unit);   // and save
    void applyTimeSignature();                     // puts the set's into effect
    void showTimeSignatureMenu();
    double samplesPerBar() const;
    void tapTempo();

    juce::ApplicationProperties settings;
    SetSaver saver;   // after settings, which it writes to
    juce::AudioFormatManager formatManager;
    juce::ThreadPool loader { juce::ThreadPoolOptions{}.withNumberOfThreads (2) };

    LiveSet liveSet;
    std::array<std::unique_ptr<LoopChannel>, LiveSet::maxRows> engines;
    // Live groups' mixes, and which one each input and instrument plays into (read by the audio thread).
    std::array<std::unique_ptr<LiveGroupBus>, LiveSet::maxLiveGroups> liveBuses;
    std::array<std::atomic<int>, LiveSet::maxInputs> inputBus {};
    std::array<std::atomic<int>, LiveSet::maxInstruments> instrumentBus {};
    std::array<std::unique_ptr<InputChannel>, LiveSet::maxInputs> inputEngines;
    std::atomic<int> activeInputs { 0 };   // how many of them the audio thread runs
    int inputGeneration = 0;               // discards input plug-in loads meant for an earlier set or layout

    juce::AudioPluginFormatManager pluginFormats;   // declared before the instruments, so it outlives them
    juce::KnownPluginList knownPlugins;
    std::array<std::unique_ptr<InstrumentChannel>, LiveSet::maxInstruments> instrumentEngines;
    SpaceReverb spaceReverb;
    PluginInsert masterInsert;
    std::map<juce::String, std::unique_ptr<juce::DocumentWindow>> insertWindows;
    int insertGeneration = 0;                  // discards group and master plug-in loads meant for an earlier set
    juce::TextButton spaceButton { "SPACE" }, masterFxButton { "FX" };
    std::array<std::unique_ptr<juce::DocumentWindow>, LiveSet::maxInstruments> editorWindows;
    std::array<std::unique_ptr<juce::DocumentWindow>, LiveSet::maxInputs> inputPluginWindows;
    // Piano rolls open, by instrument uid, and the thread that turns their notes into samples
    // (through a copy of the instrument, so the one you play is never interrupted).
    std::map<juce::String, std::unique_ptr<juce::DocumentWindow>> pianoRolls;
    juce::ThreadPool renderPool { juce::ThreadPoolOptions{}.withNumberOfThreads (1) };
    std::shared_ptr<std::atomic<bool>> rendersCancelled = std::make_shared<std::atomic<bool>> (false);
    int instrumentIndex (const juce::String& uid) const;
    PianoRoll* pianoRollFor (const juce::String& uid);
    void closePianoRolls();
    void previewNotes (const juce::String& uid, const NoteClip& clip);
    void makeSampleFromNotes (const juce::String& uid, const NoteClip& clip);
    std::array<bool, LiveSet::maxInstruments> instrumentLoading {};
    int instrumentGeneration = 0;              // discards plugin loads meant for an earlier set
    std::atomic<int> currentBlockSize { 512 };
    juce::uint32 lastStateCapture = 0;
    // Every connected Fire, by name: each lights its pads in the key of the instrument it plays.
    struct FireOutput { juce::String name, inputId; std::unique_ptr<juce::MidiOutput> output; };

    // Light show: a Fire's pads as a visualizer of the output. On the Fire, with SHIFT held:
    // ALT turns it on and off, GRID left/right picks the pattern, PATTERN up/down the palette.
    // (Without SHIFT, GRID left/right move the Fire's instruments down/up an octave.)
    // Kept per Fire, by its USB path.
    // 'position' joins two Fires into one display: where this one sits beside the other.
    enum FirePosition { separate, left, right, top, bottom, numFirePositions };
    struct LightShow { bool on = false; int pattern = 0, palette = 0, position = separate; };
    LightShow& lightShowFor (const FireOutput& fire);
    FireOutput* partnerOf (const FireOutput& fire);
    FireVisualizer fireVisualizer;
    std::map<juce::String, LightShow> fireLightShows;
    std::map<juce::String, bool> fireShiftHeld;    // by device name

    // Perform: beat repeat, a filter sweep and wash on the master or any group or channel, and
    // ducking groups and channels on the beat or to a source.
    Perform::MasterFx performFx;
    juce::String performTarget;   // what PERFORM acts on: "" the master, "grp.<uid>", "live.<uid>" or "ch.<uid>"
    struct PerformValues { float filter = 0.0f, wash = 0.0f; };
    std::map<juce::String, PerformValues> performValues;   // each target's filter and wash
    PerformValues performValuesFor (const juce::String& target) const;
    struct RepeatHold { juce::String who; int which = 0; juce::String target; };
    std::vector<RepeatHold> repeatHolds;   // who holds which repeat length on what (the latest wins)
    std::set<int> performSlotWarned;
    RightClickable<juce::TextButton> performButton { "PERFORM" };
    juce::Component::SafePointer<PerformPanel> openPerformPanel;
    void showPerformPanel();
    void switchPressed (int row, int slot);
    int inputIndexOf (const juce::String& uid) const;        // -1 if there's none
    int instrumentIndexOf (const juce::String& uid) const;   // -1 if there's none   // PLAY in a Switch group
    PerformPanel::State performState() const;
    void updatePerform();   // each tick: the beat grid and ducking to the audio thread, the Fire's pages
    void applyPerform();
    void holdRepeat (const juce::String& who, int which, bool down);   // on what PERFORM is on now
    void holdRepeatOn (const juce::String& target, const juce::String& who, int which, bool down);
    int heldRepeatFor (const juce::String& target) const;
    int heldRepeat() const   { return heldRepeatFor (performTarget); }
    void setPerformFilter (float f);
    void setPerformWash (float w);
    void setDuckDepth (double depth);
    void setPerformFilterOn (const juce::String& target, float f);
    void setPerformWashOn (const juce::String& target, float w);
    void setDuckDepthOn (const juce::String& target, double depth);
    float duckDepthOf (const juce::String& target) const;
    void toggleDuck (const juce::String& target);    // "grp.<uid>.duck", "live.<uid>.duck" or "ch.<uid>.duck"
    void setDuck (const juce::String& id, bool on, const juce::String& to);
    juce::StringArray duckTargets() const;           // loop groups, then live groups (the Fire's second row)
    juce::String performTargetName (const juce::String& id) const;   // empty: it's gone
    std::vector<PerformPanel::Target> performTargets() const;
    std::vector<PerformPanel::Target> duckSources (const juce::String& self) const;
    struct DuckRef { bool* on = nullptr; juce::String* to = nullptr; double* depth = nullptr; };
    DuckRef duckRef (const juce::String& id);
    juce::String describeDuck (const juce::String& id) const;
    static constexpr int duckMenuOff = 3000, duckMenuBeat = 3001, duckMenuPerform = 3002, duckMenuSource = 3100;
    void addDuckMenu (juce::PopupMenu& m, const juce::String& id, std::vector<PerformPanel::Target>& sources);
    bool handleDuckMenu (const juce::String& id, int choice, const std::vector<PerformPanel::Target>& sources);

    // A Fire's pages: NOTE (pads play its instruments), DRUM (the chop group), PERFORM (the above),
    // and on its STEP button SAMPLES (every group's samples, see FireSamples).
    enum class FirePage { note, drum, perform, samples };
    static int fireModeNote (FirePage p)
    {
        return p == FirePage::samples ? MidiMap::fireStepModeNote : MidiMap::fireNoteModeNote + (int) p;
    }
    std::map<juce::String, int> fireSamplesLine;     // how far down each Fire's SAMPLES page is scrolled
    void showFireSamplesInfo (const FireOutput& fire);
    void scrollFireSamples (FireOutput& fire, int topLine);

    // Each Fire's screen: its page, or for a moment the control just moved (see FireScreen). Pictures
    // go out on the output's own thread, since sending one takes a while.
    struct FireReadout { FireScreen::Readout shown; juce::uint32 until = 0; };
    std::map<juce::String, FireReadout> fireReadouts;
    struct FireScreenSent { juce::MemoryBlock picture; juce::uint32 at = 0; };
    std::map<juce::String, FireScreenSent> fireScreenSent;
    void updateFireScreens();
    juce::Image firePagePicture (const FireOutput& fire);
    void showOnFires (const FireScreen::Readout& what, const juce::String& device);   // a Fire's own control: on that Fire, else on all
    FireScreen::Readout readoutFor (const juce::String& target);                      // what a MIDI target is at now
    FireScreen::Readout readoutFor (const Row& r, const Slot& s);                     // a sample just pressed
    juce::String fxOwnerName (const juce::String& owner) const;
    StageView::State slotStateOf (const Row& r, const Slot& s);
    std::map<juce::String, FirePage> firePages;      // by Fire (USB path, else name); NOTE when missing
    std::map<juce::String, juce::String> firePadsSent;   // what each Fire's pads last showed on a page
    std::map<juce::String, int> fireModeLit;         // which mode button each Fire has lit
    juce::String drumRowUid;                         // the group the DRUM page plays (the newest chops)
    int performTicks = 0;
    static juce::String fireKey (const FireOutput& f)   { return f.inputId.isNotEmpty() ? f.inputId : f.name; }
    FirePage firePageOf (const FireOutput& f) const;
    FireOutput* fireByName (const juce::String& device);
    void setFirePage (FireOutput& fire, FirePage page);
    void updateFirePageLights();
    int drumRowIndex() const;
    bool handleFirePage (const juce::String& device, const juce::MidiMessage& m, bool pressed);   // true: used
    LightShow lightShowOf (const FireOutput& fire) const;
    void sendFirePads (FireOutput& fire, const std::array<juce::Colour, 64>& pads);
    void updateFireLightShow();
    std::vector<FireOutput> fireOutputs;
    juce::AudioBuffer<float> inputCapture;   // audio thread: the interface inputs for this block
    juce::AudioBuffer<float> recordBus;      // audio thread: armed sources for the looper, two channels per track
    juce::AudioBuffer<float> recordDiscard;  // audio thread: where a source armed mid-take goes (not recorded)

    // Recording several armed sources at once: each on its own track (and channel). The track each
    // input and instrument records into (-1: none); all 0 outside a recording, so overdubs hear them all.
    static constexpr int maxRecordTracks = LiveSet::maxInputs + LiveSet::maxInstruments;
    std::array<std::atomic<int>, LiveSet::maxInputs> inputTrack {};
    std::array<std::atomic<int>, LiveSet::maxInstruments> instrumentTrack {};
    struct RecordSource { bool instrument; int index; juce::String name, key; };
    std::vector<RecordSource> recordSources;   // message thread: who's on which track of the take
    void routeAllArmedToTrackZero();
    juce::String nextLoopLabelFor (const Row& row, const juce::String& base) const;
    std::atomic<int> deviceInputs { 0 };
    std::atomic<int> roundTripLatency { 0 };
    std::atomic<double> currentSampleRate { 48000.0 };
    juce::int64 audioClock = 0;              // audio thread: samples processed since start

    Looper looper;
    int dubTargetId = -1;                    // the loop DUB records onto
    int overdubSlotId = -1;                  // the loop being overdubbed right now
    int pendingDubId = -1;                   // a channel DUB waiting for its loop to come in
    juce::uint32 pendingDubSince = 0;
    int pendingDubOldTarget = -1;            // where the main DUB pointed before, for a cancel
    void cancelPendingDub();
    juce::int64 firstLoopLength = 0;         // for "Match first loop"
    bool restoring = false;              // suppresses autosave while a set is being loaded

    std::shared_ptr<std::atomic<double>> packProgress;   // set while a pack is being written or opened

    std::map<juce::String, LoopClipPtr> clipCache;
    std::map<juce::String, std::vector<std::function<void (LoopClipPtr)>>> pendingLoads;
    size_t cachedBytes() const;   // loaded audio in the cache, in bytes
    juce::uint32 lastMemoryCheckMs = 0, lastMemoryLogMs = 0;
    bool memoryLow = false;

    std::atomic<float> masterTarget { 1.0f };
    juce::SmoothedValue<float> masterGain;
    std::atomic<float> masterPeakL { 0.0f }, masterPeakR { 0.0f };

    // UI
    SamplePool pool { formatManager };
    juce::Viewport rowsViewport;
    // The area the groups sit on; while a group is dragged it shows where it would land.
    struct GroupCanvas : public juce::Component
    {
        juce::Rectangle<int> ghost;
        juce::Colour ghostColour;

        void showGhost (juce::Rectangle<int> r, juce::Colour c)
        {
            if (r != ghost) { repaint (ghost.expanded (4)); ghost = r; ghostColour = c; repaint (ghost.expanded (4)); }
        }

        void paintOverChildren (juce::Graphics& g) override
        {
            if (ghost.isEmpty())
                return;
            g.setColour (ghostColour.withAlpha (0.12f));
            g.fillRoundedRectangle (ghost.toFloat(), 8.0f);
            g.setColour (ghostColour);
            g.drawRoundedRectangle (ghost.toFloat().reduced (1.0f), 8.0f, 2.0f);
        }
    };
    GroupCanvas rowsContent;
    InputsView inputsView;
    LooperBar looperBar;
    juce::OwnedArray<RowView> rowViews;
    juce::OwnedArray<LiveGroupView> liveGroupViews;
    LiveDock liveDock;   // the inputs' and instruments' groups, along the bottom
    void layoutLiveDock();
    void setLiveDockFolded (bool fold);
    juce::TextButton addRowButton { "GROUP" };
    ChannelStrip masterStrip { "Master", false };
    RightClickable<juce::TextButton> stopAllButton { "STOP ALL" };
    RightClickable<juce::TextButton> freezeButton { "FREEZE" };
    FreezeHold freezeHold;
    void toggleFreeze();
    void updateFreezeButton();

    // Recording the whole set to a file.
    RightClickable<juce::TextButton> recordSetButton { "REC SET" };
    SetRecorder setRecorder;
    void toggleSetRecording();
    void updateRecordSetButton();
    juce::TextButton setButton { "Set" }, settingsButton { "Settings" }, helpButton { "?" };
    void showHelpMenu();   // the manual, the welcome screen, a note to the developer, free instruments
    bool performInBottomBar = true;   // PERFORM beside FREEZE; under the master fader in a narrow window
    bool bottomBarTwoRows = false;    // a narrow window: RECORD on its own row under PLAY and TEMPO
    juce::Slider fadeTimeSlider;
    juce::Label fadeTimeLabel { {}, "Fade time" };
    RightClickable<juce::Slider> bpmSlider;
    double bpmAtPress = 0.0;              // a click that doesn't move it opens typing
    juce::Label bpmLabel { {}, "BPM" };
    RightClickable<juce::TextButton> tapButton { "TAP" };
    RightClickable<juce::TextButton> clickButton { "CLICK" };   // the metronome, in the main mix
    Perform::Click mainClick;
    void toggleClick();
    void showClickMenu();
    RightClickable<juce::TextButton> syncButton { "SYNC" };
    juce::ComboBox loopStartBox;

    // Puts every playing loop back in phase: with the one that's been playing longest
    // (the one being overdubbed, if any), or with 'restart' all from the top together now.
    void syncLoops (bool restart);

    // Set timer: how long the performance has been going.
    RightClickable<juce::TextButton> setTimerButton { "START" };
    double setTimerStartMs = 0.0, setTimerElapsedMs = 0.0;
    bool setTimerRunning = false;
    juce::Rectangle<int> setTimerArea;
    juce::String setTimerText { "0:00" };
    double setTimerSeconds() const;
    void toggleSetTimer();
    void showSetTimerMenu();
    std::vector<double> tapTimes;   // recent TAP presses, in ms
    BeatIndicator beatIndicator;
    juce::int64 beatAnchor = 0;     // clock time of a beat 1 (set by TAP)

    // Beats since the reference point: REC while recording, otherwise the last TAP.
    double currentBeatPosition (bool& recording) const;
    juce::Rectangle<int> headerArea, messageArea;
    std::array<juce::Rectangle<int>, 3> clusterAreas;   // the bottom bar's PLAY, RECORD and TEMPO frames
    ToastStack toasts;                    // confirmations and errors, top right
    juce::Rectangle<int> busyArea;        // the end of the status line: what's loading or saving
    juce::String busyText;
    void updateNotifications();
    std::unique_ptr<juce::FileChooser> fileChooser;

    juce::String deviceStatus, midiStatus, errorMessage, infoMessage;
    bool deviceOpen = false;

    // MIDI
    MidiMap midiMap;
    juce::String learnTarget, learnLabel;

    std::map<juce::String, SoftTakeover> takeover;
    OutputLimiter outputLimiter;
    std::map<int, bool> ledState;   // MidiMix button lights as last sent
    std::map<int, int> fireButtonState;   // Fire button lights as last sent
    void updateFireButtons (bool allOff = false);

    struct PendingMidi { juce::String device; juce::MidiMessage message; };
    std::array<PendingMidi, 512> midiQueue;
    juce::AbstractFifo midiFifo { 512 };
    juce::SpinLock midiWriteLock;         // MIDI callbacks may come from several threads

    juce::MidiDeviceListConnection midiDevicesChanged;
    juce::StringArray midiInputIds;   // the MIDI inputs plugged in, as last seen (to notice one unplugged)
    std::unique_ptr<juce::MidiOutput> ledOutput;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
