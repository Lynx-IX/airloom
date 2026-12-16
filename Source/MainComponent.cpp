#include "MainComponent.h"
#include "TempoGuess.h"
#include "TimeStretch.h"
#include "HitSpread.h"
#include "Feedback.h"
#include "Theme.h"
#include "GroupLayout.h"
#include "AppFolder.h"
#include "MemoryBudget.h"
#include "SavedAudio.h"
#include "CrashLog.h"   // last: it brings in windows.h
#include "TitleBar.h"
#include "MemoryStats.h"

namespace
{
    // Loaded audio kept in memory: a quarter of the computer's, between 512 MB and 2 GB.
    const size_t cacheBudgetBytes = MemoryBudget::loopCacheBytes (juce::SystemStats::getMemorySizeInMegabytes());
    constexpr int rowGap = GroupLayout::gap;
    const double smoothOptions[] = { 0.0, 0.5, 1.0, 2.0, 4.0, 8.0 };       // seconds; 0 = off

    // Each version of a sample (smoothed, reversed, trimmed and shaped) is kept in memory under its own key.
    juce::String clipKey (const juce::File& file, double smoothSeconds, bool reversed, const SampleShape& shape = {})
    {
        return file.getFullPathName() + (smoothSeconds > 0.0 ? "|smooth" + juce::String (smoothSeconds) : juce::String())
                                      + (reversed ? "|rev" : "") + shape.key();
    }

    double smoothingFor (const LiveSet::Slot& s)   { return s.oneShot ? 0.0 : s.smoothSeconds; }

    juce::String clipKey (const LiveSet::Slot& s)
    {
        return clipKey (s.file, smoothingFor (s), s.reverse, s.shape);
    }

    bool writeWav (const LoopClip& clip, const juce::File& file)
    {
        file.getParentDirectory().createDirectory();
        file.deleteFile();

        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        if (stream == nullptr)
            return false;

        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate (clip.sampleRate)
                                 .withNumChannels (clip.data.getNumChannels())
                                 .withBitsPerSample (32)
                                 .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);   // headroom: a hot take is never clipped
        auto writer = wav.createWriterFor (stream, options);
        return writer != nullptr && writer->writeFromAudioSampleBuffer (clip.data, 0, clip.data.getNumSamples());
    }

    juce::String formatTime (double seconds)
    {
        const int s = (int) seconds;
        return juce::String::formatted ("%d:%02d", s / 60, s % 60);
    }

    // A hosted plugin's own editor in a window of its own.
    class PluginWindow : public juce::DocumentWindow
    {
    public:
        PluginWindow (juce::AudioPluginInstance& plugin, std::function<void()> closed)
            : DocumentWindow (plugin.getName(), Theme::panel, DocumentWindow::closeButton), onClose (std::move (closed))
        {
            setUsingNativeTitleBar (true);

            juce::AudioProcessorEditor* editor = nullptr;
            {
                const PluginGuard::Inside inside (PluginGuard::inMain, PluginGuard::nameSlot (plugin.getName()));
                editor = plugin.createEditorIfNeeded();
            }
            if (editor == nullptr)
                editor = new juce::GenericAudioProcessorEditor (plugin);

            setContentOwned (editor, true);
            setResizable (editor->isResizable(), false);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
            TitleBar::tint (*this);
        }

        void closeButtonPressed() override
        {
            if (onClose)
                onClose();
        }

    private:
        std::function<void()> onClose;
    };

    float dbToGain (double db)
    {
        return db <= -60.0 ? 0.0f : juce::Decibels::decibelsToGain ((float) db);
    }

    size_t clipBytes (const LoopClipPtr& clip)
    {
        return (size_t) clip->data.getNumSamples() * (size_t) clip->data.getNumChannels() * sizeof (float);
    }

    void disableKeyboardFocus (juce::Component& parent)
    {
        for (auto* child : parent.getChildren())
        {
            child->setWantsKeyboardFocus (false);
            disableKeyboardFocus (*child);
        }
    }
}

MainComponent::MainComponent()
{
    settings.setStorageParameters (settingsOptions());
    auto* props = settings.getUserSettings();

    formatManager.registerBasicFormats();

    if (auto xml = props->getXmlValue ("midiMap"))
        midiMap.fromXml (*xml);
    reversedPedals.addTokens (props->getValue ("reversedPedals"), ";", {});
    reversedPedals.removeEmptyStrings();
    pedalKeyboards.addTokens (props->getValue ("pedalKeyboards"), ";", {});
    pedalKeyboards.removeEmptyStrings();
    InstrumentChannel::setReversedPedals (reversedPedals);
    updateLearnedPedals();

    // Groups used to take MidiMix faders and mutes by position; that's gone, as are
    // assignments for the set's controls, which now come with the set itself.
    midiMap.removeIf ([] (const juce::String& t)
    {
        return MidiMap::isSetTarget (t) || (t.startsWith ("fader.") && t != "fader.master") || t.startsWith ("mute.");
    });

    // The Fire's REC button became a default later: add it once, unless REC or that button already has a job.
    if (! props->getBoolValue ("fireRecAdded", false))
    {
        if (! midiMap.get ("rec").isValid()
            && midiMap.findTargets ("FL STUDIO FIRE", juce::MidiMessage::noteOn (1, MidiMap::fireRecNote, 1.0f)).isEmpty())
            midiMap.bind ("rec", { MidiMap::fireName, true, MidiMap::fireRecNote, 0 });
        props->setValue ("fireRecAdded", true);
        props->setValue ("midiMap", midiMap.toXml().get());
    }

    juce::Desktop::getInstance().setGlobalScaleFactor ((float) props->getDoubleValue ("uiScale", 1.0));

    for (auto& e : engines)
        e = std::make_unique<LoopChannel>();
    for (auto& e : inputEngines)
        e = std::make_unique<InputChannel>();
    for (auto& e : instrumentEngines)
        e = std::make_unique<InstrumentChannel>();
    for (auto& b : liveBuses)
        b = std::make_unique<LiveGroupBus>();

    juce::addDefaultFormatsToManager (pluginFormats);
    if (auto xml = props->getXmlValue ("knownPlugins"))
        knownPlugins.recreateFromXml (*xml);
    knownPlugins.addChangeListener (this);

    addAndMakeVisible (pool);
    pool.onFilesAdded = [this] (const juce::Array<juce::File>& files) { addToPool (files); };
    pool.onRightClick = [this] (const juce::Array<juce::File>& files) { showPoolMenu (files); };
    pool.describeUsage = [this] (const juce::File& f) { return liveSet.describeUsage (f); };
    pool.isPlaying = [this] (const juce::File& f)
    {
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.playing && s.file == f)
                    return true;
        return false;
    };
    pool.onFoldersChanged = [this] { saveSession(); };
    pool.onDelete = [this] (const juce::Array<juce::File>& files) { removeFromPool (files); };
    pool.setFolders (&liveSet.poolFolders);
    pool.setCollapsed (props->getBoolValue ("poolCollapsed"));
    pool.onToggleCollapse = [this]
    {
        pool.setCollapsed (! pool.isCollapsed());
        settings.getUserSettings()->setValue ("poolCollapsed", pool.isCollapsed());
        resized();
    };

    addAndMakeVisible (liveDock);
    liveDock.setFolded (props->getBoolValue ("liveDockFolded"));
    liveDock.onToggleFold = [this] { setLiveDockFolded (! liveDock.isFolded()); };

    addAndMakeVisible (rowsViewport);
    rowsViewport.setViewedComponent (&rowsContent, false);
    rowsViewport.setScrollBarsShown (true, false);
    rowsViewport.setScrollBarThickness (10);
    inputsView.onInputStripCreated = [this] (int i, SourceStrip& s)
    {
        setupInputStrip (i, s);
        s.dragId = SourceStrip::dragPrefix + juce::String ("in:") + juce::String (i);
        disableKeyboardFocus (s);
    };
    inputsView.onInstrumentStripCreated = [this] (int i, SourceStrip& s)
    {
        setupInstrumentStrip (i, s);
        s.dragId = SourceStrip::dragPrefix + juce::String ("inst:") + juce::String (i);
        disableKeyboardFocus (s);
    };
    inputsView.onStripsChanged = [this] { updateLiveGroupViews(); layoutRows(); };
    liveSet.ensureLiveGroups();
    rebuildLiveGroups();
    setupInputs();
    addAndMakeVisible (addRowButton);
    addRowButton.setTooltip ("Add a group: loops, interface inputs or instruments");
    Icons::set (addRowButton, "add-group");
    addRowButton.onClick = [this] { showAddGroupMenu(); };

    addAndMakeVisible (masterStrip);
    masterStrip.muteButton.setVisible (false);
    masterStrip.fader.onValueChange = [this]
    {
        liveSet.masterDb = masterStrip.fader.getValue();
        masterTarget = dbToGain (liveSet.masterDb);
        saveSession();
    };
    masterStrip.fader.onDragStart = [this] { takeover["fader.master"].locked = false; };
    masterStrip.fader.onRightClick = [this] { showLearnMenu ("fader.master", "Master fader"); };

    addAndMakeVisible (spaceButton);
    spaceButton.setWantsKeyboardFocus (false);
    spaceButton.setTooltip ("The shared reverb every channel can send to with its Space knob (in its FX)");
    spaceButton.onClick = [this] { showSpacePanel(); };
    addAndMakeVisible (masterFxButton);
    masterFxButton.setWantsKeyboardFocus (false);
    masterFxButton.setTooltip ("A plug-in effect on everything (before the master fader)");
    masterFxButton.onClick = [this] { showInsertMenu ("master", masterFxButton); };
    addAndMakeVisible (performButton);
    performButton.setWantsKeyboardFocus (false);
    performButton.setTooltip ("Beat repeat, a filter sweep and a wash - on the whole mix, a group or one channel - and ducking");
    performButton.onClick = [this] { showPerformPanel(); };
    updateMasterButtons();

    addAndMakeVisible (stopAllButton);
    stopAllButton.onClick = [this] { stopAll (fadeTimeSlider.getValue()); };
    Icons::set (stopAllButton, "stop-all");
    stopAllButton.setColour (juce::TextButton::buttonColourId, Theme::danger.darker (1.2f));
    stopAllButton.onRightClick = [this] { showLearnMenu ("stopAll", "Stop all"); };

    addAndMakeVisible (freezeButton);
    freezeButton.setWantsKeyboardFocus (false);
    Icons::set (freezeButton, "freeze");
    freezeButton.setTooltip ("Hold what you just played as an endless pad to play over. Press again to let it go "
                             "(it fades out over the fade time). Right-click to assign a MIDI button.");
    freezeButton.onClick = [this] { toggleFreeze(); };
    freezeButton.onRightClick = [this] { showLearnMenu ("freeze", "Freeze"); };
    updateFreezeButton();

    addAndMakeVisible (recordSetButton);
    recordSetButton.setWantsKeyboardFocus (false);
    Icons::set (recordSetButton, "record-set");
    recordSetButton.setTooltip ("Record everything going to the speakers to a WAV file. Right-click for the recordings folder.");
    recordSetButton.onClick = [this] { toggleSetRecording(); };
    recordSetButton.onRightClick = [this]
    {
        juce::PopupMenu m;
        m.addItem (1, "Show set recordings");
        m.addItem (2, "Assign MIDI button...");
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&recordSetButton), [this] (int r)
        {
            if (r == 1) { recordingsFolder().getChildFile ("Sets").createDirectory(); recordingsFolder().getChildFile ("Sets").revealToUser(); }
            if (r == 2) showLearnMenu ("recSet", "Record set");
        });
    };
    updateRecordSetButton();

    addAndMakeVisible (setButton);
    addAndMakeVisible (settingsButton);
    setButton.onClick = [this] { showSetMenu(); };
    Icons::set (setButton, "folder");
    settingsButton.onClick = [this] { showSettings(); };
    Icons::set (settingsButton, "settings");
    addAndMakeVisible (helpButton);
    helpButton.setWantsKeyboardFocus (false);
    helpButton.setTooltip ("Help: the manual (F1), the welcome screen, free instruments, and a note to the developer (F9)");
    helpButton.onClick = [this] { showHelpMenu(); };

    // A newer Airloom: the button shows up at the top; it opens the shop page to download it.
    addChildComponent (updateButton);
    updateButton.setColour (juce::TextButton::buttonColourId, Theme::accent);
    updateButton.setColour (juce::TextButton::textColourOffId, Theme::background);
    updateButton.setTooltip ("A newer Airloom is out: opens the shop page where you got Airloom, to download the new installer");
    updateButton.onClick = [] { juce::URL (UpdateCheck::shopUrl).launchInDefaultBrowser(); };
    if (const auto out = settings.getUserSettings()->getValue ("clockOut"); out.isNotEmpty())  setClockOut (out);
    if (settings.getUserSettings()->getBoolValue ("linkOn", false))                         setLinkEnabled (true);
    visuals.setEnabled (settings.getUserSettings()->getBoolValue ("visualsFeed", false));
    captureFriendly = settings.getUserSettings()->getBoolValue ("captureFriendly", false);
    if (const auto in = settings.getUserSettings()->getValue ("clockIn"); in.isNotEmpty())    setClockIn (in);
    {
        auto* props = settings.getUserSettings();
        const auto last = props->getValue ("lastUpdateCheck", "0").getLargeIntValue();
        if (props->getBoolValue ("checkUpdates", true) && juce::Time::currentTimeMillis() - last > 20LL * 60 * 60 * 1000)
        {
            juce::Component::SafePointer<MainComponent> safe (this);
            juce::Timer::callAfterDelay (4000, [safe] { if (auto* self = safe.getComponent()) self->checkForUpdates (false); });
        }
    }
    settingsButton.setTooltip ("Audio device, theme, zoom and layout   (Ctrl ,)");

    addAndMakeVisible (fadeTimeLabel);
    addAndMakeVisible (fadeTimeSlider);
    fadeTimeLabel.setColour (juce::Label::textColourId, Theme::textDim);
    fadeTimeSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    fadeTimeSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 60, 24);
    fadeTimeSlider.setRange (0.5, 30.0, 0.5);
    fadeTimeSlider.setTextValueSuffix (" s");
    fadeTimeSlider.setValue (8.0);
    fadeTimeSlider.onValueChange = [this]
    {
        liveSet.fadeSeconds = fadeTimeSlider.getValue();
        saveSession();
    };

    addAndMakeVisible (bpmLabel);
    addAndMakeVisible (bpmSlider);
    addAndMakeVisible (tapButton);

    addAndMakeVisible (setTimerButton);
    Icons::set (setTimerButton, "transport-go");
    setTimerButton.setTooltip ("Start or pause the set timer. Right-click to reset it.");
    setTimerButton.setWantsKeyboardFocus (false);
    setTimerButton.onClick = [this] { toggleSetTimer(); };
    setTimerButton.onRightClick = [this] { showSetTimerMenu(); };
    bpmLabel.setColour (juce::Label::textColourId, Theme::textDim);
    bpmLabel.setJustificationType (juce::Justification::centredRight);
    bpmSlider.setSliderStyle (juce::Slider::LinearBar);
    bpmSlider.setRange (30.0, 240.0, 0.01);   // fine enough to match a loop's exact tempo
    bpmSlider.textFromValueFunction = [] (double v)
    {
        // Whole numbers stay short; exact tempos from loops show their decimals.
        return std::abs (v - std::round (v)) < 0.005 ? juce::String ((int) std::round (v)) : juce::String (v, 2);
    };
    bpmSlider.setColour (juce::Slider::trackColourId, Theme::panelEdge);
    bpmSlider.setTooltip ("Click to type a tempo, or drag (slowly for small steps). Right-click: glide to typed tempos, MIDI learn.");
    // Dragging moves it as you go; a typed tempo can glide there (see changeTempoTo).
    bpmSlider.valueFromTextFunction = [this] (const juce::String& text)
    {
        // JUCE reads the text just before setting the value (only if it's a different one).
        const double v = juce::jlimit (30.0, 240.0, text.retainCharacters ("0123456789.").getDoubleValue());
        bpmTyped = std::abs (v - bpmSlider.getValue()) >= 0.005;
        return v;
    };
    bpmSlider.onValueChange = [this]
    {
        if (bpmTyped)
            changeTempoTo (bpmSlider.getValue());
        else
            setBpm (bpmSlider.getValue());
    };
    bpmSlider.onRightClick = [this] { showTempoMenu(); };

    // A click types a tempo; a drag moves from where it is (not to where it was clicked), in small
    // steps when slow, and settles on a whole BPM. Exact tempos from loops keep their decimals.
    bpmSlider.setSliderSnapsToMousePosition (false);
    bpmSlider.setVelocityBasedMode (true);
    bpmSlider.setVelocityModeParameters (0.6, 1, 0.0, false);
    bpmSlider.onDragStart = [this] { bpmAtPress = bpmSlider.getValue(); };
    bpmSlider.onDragEnd = [this]
    {
        if (std::exchange (bpmTyped, false))
            return;   // typed, not dragged: it keeps its decimals (and may be gliding)
        // A click that wobbled a few pixels moves it by a fraction of a BPM: still a click, to type.
        if (std::abs (bpmSlider.getValue() - bpmAtPress) < 0.5)
        {
            setBpm (bpmAtPress);
            bpmSlider.showTextBox();
        }
        else
            setBpm (std::round (bpmSlider.getValue()));
    };
    Icons::set (tapButton, "tap-tempo");
    tapButton.setTooltip ("Tap along to set the tempo");
    tapButton.onClick = [this] { tapTempo(); };
    tapButton.onRightClick = [this] { showLearnMenu ("tap", "Tap tempo"); };

    addAndMakeVisible (clickButton);
    clickButton.setWantsKeyboardFocus (false);
    clickButton.setTooltip ("Metronome through the main output (the room hears it). Right-click for its level or a MIDI button.");
    clickButton.setClickingTogglesState (false);
    clickButton.setColour (juce::TextButton::buttonOnColourId, Theme::accent);
    clickButton.setColour (juce::TextButton::textColourOnId, Theme::background);
    clickButton.onClick = [this] { toggleClick(); };
    clickButton.onRightClick = [this] { showClickMenu(); };
    mainClick.setLevel ((float) settings.getUserSettings()->getDoubleValue ("mainClickLevel", 0.5));

    addAndMakeVisible (loopStartBox);
    loopStartBox.addItem ("Loops in: now", 1);
    loopStartBox.addItem ("Loops in: beat", 2);
    loopStartBox.addItem ("Loops in: bar", 3);
    loopStartBox.setWantsKeyboardFocus (false);
    loopStartBox.setTooltip ("When a loop you press comes in: straight away, or on the next beat or bar at the BPM, "
                             "in time with the loops already playing");
    loopStartBox.setSelectedId (1, juce::dontSendNotification);
    loopStartBox.onChange = [this]
    {
        liveSet.loopStart = (LiveSet::LoopStart) (loopStartBox.getSelectedId() - 1);
        saveSession();
    };

    addAndMakeVisible (syncButton);
    syncButton.setWantsKeyboardFocus (false);
    syncButton.setTooltip ("Loops drifted apart? Lines every playing loop back up with the one that's been playing longest. "
                           "Right-click to restart them all from the top together.");
    syncButton.onClick = [this] { syncLoops (false); };
    syncButton.onRightClick = [this]
    {
        juce::PopupMenu m;
        m.addItem (1, "Restart all loops together from the top");
        m.addItem (2, "Assign MIDI button...");
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&syncButton), [this] (int r)
        {
            if (r == 1) syncLoops (true);
            if (r == 2) showLearnMenu ("sync", "Sync loops");
        });
    };
    addAndMakeVisible (beatIndicator);
    beatIndicator.onClick = [this] { showTimeSignatureMenu(); };

    disableKeyboardFocus (*this);
    setWantsKeyboardFocus (true);
    setSize (1440, 900);

    openAudioDevice();

    deviceManager.addMidiInputDeviceCallback ({}, this);
    midiDevicesChanged = juce::MidiDeviceListConnection::make ([this] { enableMidiInputs(); });
    enableMidiInputs();

    // Pick up where the last session left off, saved set or not.
    auto session = props->getXmlValue ("session");
    if (session != nullptr && session->getChildByName ("Row") != nullptr)
    {
        const juce::File setFile (props->getValue ("setFile"));
        liveSet.file = setFile.existsAsFile() ? setFile : juce::File();
        loadSet (*session, liveSet.getFolder());
    }
    else
    {
        loadSet (*LiveSet::makeDefault().toXml ({}), {});
    }

    if (! props->getBoolValue ("welcomed"))
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
        {
            if (auto* self = safe.getComponent())
                self->showWelcome();
        });

    addAndMakeVisible (toasts);

    addAndMakeVisible (perfMeter);
    perfMeter.onReset = [this] { dropoutBase = deviceManager.getXRunCount(); lastDropouts = 0; lastDropoutMs = 0; };

    addAndMakeVisible (muteButton);
    muteButton.setWantsKeyboardFocus (false);
    Icons::set (muteButton, "mute");
    muteButton.setTooltip ("Silences the speakers instantly - for emergencies (feedback, a wrong sound). Everything keeps "
                           "running, so press again to come straight back. STOP ALL and Esc are the musical fades. "
                           "Right-click to assign a MIDI button.");
    muteButton.onClick = [this] { toggleMute(); };
    muteButton.onRightClick = [this] { showLearnMenu ("mute", "Mute out"); };
    updateMuteButton();

    addChildComponent (stageView);
    stageView.onScene = [this] (int i) { recallScene (i); };
    stageView.onAddScene = [this] { addScene(); };
    stageView.onMuteOut = [this] { toggleMute(); };
    stageView.onTile = [this] (int row, int slot)
    {
        if (row < (int) liveSet.rows.size() && slot < (int) liveSet.rows[(size_t) row].slots.size())
            playPressed (row, slot);
    };
    stageView.onGroupMute = [this] (int row)
    {
        if (row < (int) liveSet.rows.size())
            setRowMuted (row, ! liveSet.rows[(size_t) row].muted);
    };
    stageView.onLiveMute = [this] (bool instrument, int i)
    {
        if (instrument && i < (int) liveSet.instruments.size())
        {
            liveSet.instruments[(size_t) i].muted = ! liveSet.instruments[(size_t) i].muted;
            applyInstrument (i);
        }
        else if (! instrument && i < (int) liveSet.inputs.size())
        {
            liveSet.inputs[(size_t) i].muted = ! liveSet.inputs[(size_t) i].muted;
            applyInput (i);
        }
        saveSession();
    };

    addAndMakeVisible (stageButton);
    stageButton.setWantsKeyboardFocus (false);
    stageButton.setClickingTogglesState (false);
    Icons::set (stageButton, "stage-mode");
    stageButton.setTooltip ("Stage view: scenes, loops and mutes drawn big for performing (F11). Right-click to assign a MIDI button.");
    stageButton.onClick = [this] { setStageMode (! stageMode); };
    stageButton.onRightClick = [this] { showLearnMenu ("stage", "Stage view"); };

    addAndMakeVisible (sceneBar);
    sceneBar.onAdd = [this] { addScene(); };
    sceneBar.onRecall = [this] (int i) { recallScene (i); };
    sceneBar.onSceneMenu = [this] (int i) { showSceneMenu (i); };
    sceneBar.onBarMenu = [this] { showSceneBarMenu(); };

    addChildComponent (alertBanner);
    alertBanner.onClick = [this] { useAnotherAudioDevice(); };
    addChildComponent (countInOverlay);
    startedMs = juce::Time::getMillisecondCounter();
    setStageMode (settings.getUserSettings()->getBoolValue ("stageMode", false));
    if (startupWarning.isNotEmpty())
    {
        errorMessage = startupWarning;
        // After a crash: the loops that were playing, offered back once the set is up.
        juce::Component::SafePointer<MainComponent> safe (this);
        juce::Timer::callAfterDelay (2500, [safe] { if (auto* self = safe.getComponent()) self->offerRestartAfterCrash(); });
    }

    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    // A sample still being made from a piano roll stops (its copy of the instrument goes too).
    rendersCancelled->store (true);
    renderPool.removeAllJobs (true, 20000);
    closePianoRolls();

    // Keep the instruments' latest settings, then close their windows before the plugins go.
    cancelPendingUpdate();
    captureInstrumentStates();
    saveSession();
    writeSetFile();   // the last changes, too
    SetSaver::writeSession (*settings.getUserSettings(), *liveSet.toXml (liveSet.getFolder()), liveSet.file);
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
        closeEditor (i);
    for (auto& w : inputPluginWindows)
        w.reset();
    knownPlugins.removeChangeListener (this);

    loader.removeAllJobs (true, 10000);
    setRecorder.stop();
    updateMidiLeds (true);
    updateFireLights (true);
    updateFireButtons (true);
    deviceManager.removeMidiInputDeviceCallback ({}, this);
    deviceManager.removeChangeListener (this);
    shutdownAudio();
}

//==============================================================================
void MainComponent::openAudioDevice()
{
    // Every interface input is opened (see openAllInputChannels), so any input strip can use any of them.
    // With no saved choice this opens the Windows default device.
    std::unique_ptr<juce::XmlElement> saved (settings.getUserSettings()->getXmlValue ("audioDevice"));

    // The interface from last time: if it isn't connected, it's waited for (see changeListenerCallback)
    // rather than JUCE's fallback, this computer's own speakers and mic - with monitoring on, feedback.
    if (const auto choice = SavedAudio::read (saved.get()); choice.isSet())
    {
        lastDeviceType = choice.type;
        lastDeviceName = choice.name;
        lastSetup = choice.setup;
        missingAtStart = true;   // until it's seen open
    }
    setAudioChannels (LiveSet::maxDeviceInputs, 2, saved.get());

    deviceManager.addChangeListener (this);
    changeListenerCallback (&deviceManager);
}

void MainComponent::useAnotherAudioDevice()
{
    // Another device (often this computer's own mic and speakers): no input is heard until it's
    // switched on again, so nothing can feed back.
    int monitored = 0;
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        if (liveSet.inputs[(size_t) i].monitor)
        {
            liveSet.inputs[(size_t) i].monitor = false;
            applyInput (i);
            ++monitored;
        }
    if (monitored > 0)
    {
        infoMessage = "Input monitoring is off - press MON on an input when you're set up";
        saveSession();
    }
    missingAtStart = false;
    showDeviceSettings();
}

void MainComponent::showDeviceSettings()
{
    // Picking a device by hand ends any wait for a lost one.
    lostDeviceName.clear();
    alertBanner.setMessage ({});

    showSettings (0);
}

void MainComponent::showHelp()
{
    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (new HelpView());
    o.dialogTitle = "Airloom - Manual";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);
}

void MainComponent::showFeedback()
{
    // The picture is of the window as it is now, before the note window opens over it.
    juce::MemoryBlock png;
    {
        const auto shot = createComponentSnapshot (getLocalBounds(), true, 1.0f);
        juce::MemoryOutputStream out (png, false);
        juce::PNGImageFormat().writeImageToStream (shot, out);
    }

    const auto url = Feedback::webhookUrl();
    auto* panel = new FeedbackPanel (url.isNotEmpty());
    juce::Component::SafePointer<FeedbackPanel> safePanel (panel);
    auto closeIt = [safePanel]
    {
        if (auto* p = safePanel.getComponent())
            if (auto* w = p->findParentComponentOfClass<juce::DialogWindow>())
                w->exitModalState (0);
    };
    panel->onCancel = closeIt;
    panel->onSend = [this, closeIt, url, png] (const juce::String& note, const juce::String& name, bool withPicture)
    {
        // What helps make sense of it.
        juce::StringPairArray details;
        details.set ("Airloom", JUCE_APPLICATION_VERSION_STRING);
        details.set ("Windows", juce::SystemStats::getOperatingSystemName());
        if (auto* device = deviceManager.getCurrentAudioDevice())
            details.set ("Audio", device->getTypeName() + " - " + device->getName() + ", " + juce::String (device->getCurrentSampleRate() / 1000.0, 1)
                                  + " kHz, " + juce::String (device->getCurrentBufferSizeSamples()) + " samples");
        else
            details.set ("Audio", "no interface open");
        details.set ("CPU", juce::String (juce::roundToInt (deviceManager.getCpuUsage() * 100.0)) + "%, "
                              + juce::String (deviceManager.getXRunCount() - dropoutBase) + " dropouts");
        const auto memory = MemoryStats::read();
        details.set ("Memory", juce::String ((int) (memory.airloom >> 20)) + " MB used, " + juce::String ((int) (memory.free >> 20)) + " MB free of "
                                  + juce::String ((int) (memory.total >> 20)) + " MB");
        int playing = 0;
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                playing += s.playing ? 1 : 0;
        details.set ("Set", liveSet.getName() + ", " + juce::String (liveSet.bpm, 2) + " BPM, " + juce::String (playing) + " loops playing, "
                               + juce::String ((int) liveSet.instruments.size()) + " instruments");
        details.set ("Last crash", Feedback::crashTail (CrashLog::logFile()));

        const auto text = Feedback::compose (note, name, details);
        const auto saved = Feedback::saveCopy (text, withPicture ? png : juce::MemoryBlock());
        closeIt();

        const double now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
        if (url.isEmpty())
        {
            infoMessage = "Note saved in " + saved.getParentDirectory().getFullPathName() + " - thank you";
        }
        else if (lastFeedbackSent > 0.0 && now - lastFeedbackSent < Feedback::minGapSeconds)
        {
            infoMessage = "Note saved - wait a few seconds between notes to send them (this one is in " + saved.getParentDirectory().getFullPathName() + ")";
        }
        else
        {
            lastFeedbackSent = now;
            infoMessage = "Sending your note...";
            juce::Component::SafePointer<MainComponent> safe (this);
            juce::Thread::launch ([safe, url, text, saved]
            {
                const bool sent = Feedback::send (url, text, saved);
                juce::MessageManager::callAsync ([safe, sent, saved]
                {
                    if (auto* self = safe.getComponent())
                    {
                        if (sent)
                            self->infoMessage = "Note sent to the developer - thank you";
                        else
                            self->errorMessage = "Couldn't send the note (no internet?) - it's saved in " + saved.getParentDirectory().getFullPathName();
                        self->repaint();
                    }
                });
            });
        }
        repaint();
    };

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "Airloom - Send a note";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);
    juce::MessageManager::callAsync ([safePanel] { if (auto* p = safePanel.getComponent()) p->focusNote(); });
}

void MainComponent::showWelcome()
{
    auto* panel = new WelcomePanel();
    juce::Component::SafePointer<WelcomePanel> safe (panel);
    auto closeIt = [safe]
    {
        if (auto* p = safe.getComponent())
            if (auto* w = p->findParentComponentOfClass<juce::DialogWindow>())
                w->exitModalState (0);
    };
    panel->onAudio = [this, closeIt] { closeIt(); showSettings (0); };
    panel->onManual = [this, closeIt] { closeIt(); showHelp(); };
    panel->onClose = closeIt;

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "Welcome";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);
    settings.getUserSettings()->setValue ("welcomed", true);
}

void MainComponent::showSettings (int tab)
{
    auto* panel = new SettingsPanel (deviceManager, tab, juce::Desktop::getInstance().getGlobalScaleFactor(),
                                     liveSet.layoutWidth == 0, liveDock.isFolded(), pool.isCollapsed());
    panel->onTheme = [this] (int t) { setTheme (t); };
    {
        auto& page = panel->cuePage;
        auto* props = settings.getUserSettings();
        auto* device = deviceManager.getCurrentAudioDevice();
        const bool canCue = device != nullptr && device->getOutputChannelNames().size() >= 4;
        page.onToggle.setToggleState (cueWanted(), juce::dontSendNotification);
        page.status.setText (canCue ? (cueActive.load() ? "On - outputs 3-4" : "Off")
                                    : "This interface has only two outputs - the cue needs outputs 3-4", juce::dontSendNotification);
        page.clickBox.setSelectedId (props->getIntValue ("clickMode", 1) + 1, juce::dontSendNotification);
        page.clickLevel.setValue (props->getDoubleValue ("clickLevel", 0.5), juce::dontSendNotification);
        page.mainLevel.setValue (props->getDoubleValue ("mainInCue", 0.5), juce::dontSendNotification);
        page.onToggle.onClick = [this, panel]
        {
            settings.getUserSettings()->setValue ("cueOn", panel->cuePage.onToggle.getToggleState());
            openCueChannels();
            panel->cuePage.status.setText (cueActive.load() ? "On - outputs 3-4" : cueWanted() ? "Outputs 3-4 aren't available" : "Off",
                                           juce::dontSendNotification);
        };
        page.clickBox.onChange = [this, panel] { settings.getUserSettings()->setValue ("clickMode", panel->cuePage.clickBox.getSelectedId() - 1); };
        page.clickLevel.onValueChange = [this, panel] { settings.getUserSettings()->setValue ("clickLevel", panel->cuePage.clickLevel.getValue()); };
        page.mainLevel.onValueChange = [this, panel] { settings.getUserSettings()->setValue ("mainInCue", panel->cuePage.mainLevel.getValue()); };
    }
    {
        auto& sync = panel->sync;
        const auto outId = settings.getUserSettings()->getValue ("clockOut"), inId = settings.getUserSettings()->getValue ("clockIn");
        sync.outBox.addItem ("Off", 1);
        sync.inBox.addItem ("Off", 1);
        auto outs = juce::MidiOutput::getAvailableDevices(), ins = juce::MidiInput::getAvailableDevices();
        for (int d = 0; d < outs.size(); ++d)
            sync.outBox.addItem (outs[d].name, d + 2);
        for (int d = 0; d < ins.size(); ++d)
            sync.inBox.addItem (ins[d].name, d + 2);
        sync.outBox.setSelectedId (1, juce::dontSendNotification);
        sync.inBox.setSelectedId (1, juce::dontSendNotification);
        for (int d = 0; d < outs.size(); ++d) if (outs[d].identifier == outId) sync.outBox.setSelectedId (d + 2, juce::dontSendNotification);
        for (int d = 0; d < ins.size(); ++d)  if (ins[d].identifier == inId)   sync.inBox.setSelectedId (d + 2, juce::dontSendNotification);
        sync.linkToggle.setToggleState (link.isEnabled(), juce::dontSendNotification);
        sync.linkStatus.setText (! link.isEnabled() ? juce::String ("Off")
                                 : link.peers() == 0 ? juce::String ("On - no other apps yet")
                                 : "On - " + juce::String (link.peers()) + " other app(s)", juce::dontSendNotification);
        sync.visualsToggle.setToggleState (visuals.isEnabled(), juce::dontSendNotification);
        sync.visualsToggle.onClick = [this, panel]
        {
            const bool on = panel->sync.visualsToggle.getToggleState();
            visuals.setEnabled (on);
            settings.getUserSettings()->setValue ("visualsFeed", on);
            infoMessage = on ? juce::String ("Sending each loop's level and hits to visuals apps on this computer (port 9123)")
                             : juce::String ("Stopped sending to visuals apps");
        };
        sync.linkToggle.onClick = [this, panel]
        {
            setLinkEnabled (panel->sync.linkToggle.getToggleState());
            panel->sync.linkStatus.setText (link.isEnabled() ? "On - no other apps yet" : "Off", juce::dontSendNotification);
        };
        sync.outBox.onChange = [this, panel, outs]
        {
            const int d = panel->sync.outBox.getSelectedId() - 2;
            setClockOut (juce::isPositiveAndBelow (d, outs.size()) ? outs[d].identifier : juce::String());
        };
        sync.inBox.onChange = [this, panel, ins]
        {
            const int d = panel->sync.inBox.getSelectedId() - 2;
            setClockIn (juce::isPositiveAndBelow (d, ins.size()) ? ins[d].identifier : juce::String());
        };
    }
    {
        // MIDI: what each controller does here, and every learned control.
        auto& midi = panel->midi;
        midi.getDevices = [this] { return midiDeviceLines(); };
        midi.getRows = [this]
        {
            std::vector<SettingsPanel::ListPage::Row> rows;
            for (const auto& t : midiMap.getTargets())
                if (const auto b = midiMap.get (t); b.isValid())
                {
                    auto what = describeTarget (t);
                    if (what.isEmpty())
                        what = t;
                    rows.push_back ({ what.substring (0, 1).toUpperCase() + what.substring (1), b.describe(),
                                      MidiMap::isSetTarget (t) ? "this set" : "this computer", t });
                }
            std::stable_sort (rows.begin(), rows.end(), [] (const auto& a, const auto& b) { return a.main.compareNatural (b.main) < 0; });
            return rows;
        };
        midi.onRowButton = [this] (const juce::String& target)
        {
            midiMap.clear (target);
            saveMidiMap();
            updateMidiLeds();
            infoMessage = "Forgot the MIDI control for " + describeTarget (target);
            repaint();
        };
        midi.refresh();
    }
    {
        // Plug-ins: the ones found, scanning, and any being skipped.
        auto& page = panel->plugins;
        page.getRows = [this]
        {
            std::vector<SettingsPanel::ListPage::Row> rows;
            for (const auto& t : knownPlugins.getTypes())
                rows.push_back ({ t.name, t.manufacturerName, (t.isInstrument ? "Instrument" : "Effect") + juce::String ("  ") + t.pluginFormatName,
                                  t.createIdentifierString() });
            std::stable_sort (rows.begin(), rows.end(), [] (const auto& a, const auto& b)
            {
                const bool ai = a.tag.startsWith ("Instrument"), bi = b.tag.startsWith ("Instrument");
                return ai != bi ? ai : a.main.compareNatural (b.main) < 0;
            });
            return rows;
        };
        page.getProblems = [this]
        {
            juce::StringArray lines;
            if (const auto crashed = PluginGuard::crashedNames(); ! crashed.isEmpty())
                lines.add ("Not loaded, because Airloom closed while loading them: " + crashed.joinIntoString (", "));
            juce::StringArray skipped;
            for (const auto& f : knownPlugins.getBlacklistedFiles())
                skipped.add (juce::File::createFileWithoutCheckingPath (f).getFileNameWithoutExtension());
            if (! skipped.isEmpty())
                lines.add ("Skipped when scanning, because they failed or crashed: " + skipped.joinIntoString (", "));
            return lines;
        };
        page.onScan = [this] { showPluginScanner(); };
        page.onFreeInstruments = [this] { showFreeInstruments (false); };
        page.onRetry = [this]
        {
            knownPlugins.clearBlacklistedFiles();
            retryCrashedPlugins();
        };
        page.refresh();
    }
    panel->updates.checkToggle.setToggleState (settings.getUserSettings()->getBoolValue ("checkUpdates", true), juce::dontSendNotification);
    panel->updates.checkToggle.onClick = [this, panel]
    {
        settings.getUserSettings()->setValue ("checkUpdates", panel->updates.checkToggle.getToggleState());
    };
    panel->updates.status.setText ("This is Airloom " + juce::JUCEApplication::getInstance()->getApplicationVersion()
                                       + (newerVersion.isNotEmpty() ? " - " + newerVersion + " is available" : juce::String()),
                                   juce::dontSendNotification);
    panel->updates.checkNow.onClick = [this, panel]
    {
        panel->updates.status.setText ("Checking...", juce::dontSendNotification);
        checkForUpdates (true);
    };
    openSettings = panel;
    panel->onZoom = [this] (float z) { setZoom (z); };
    panel->captureToggle.setToggleState (captureFriendly, juce::dontSendNotification);
    panel->captureToggle.onClick = [this, panel]
    {
        captureFriendly = panel->captureToggle.getToggleState();
        settings.getUserSettings()->setValue ("captureFriendly", captureFriendly);
        updateRenderer();
    };
    panel->onRearrange = [this] (bool on) { setRearrangeToFit (on); };
    panel->onDockFolded = [this] (bool fold) { setLiveDockFolded (fold); };
    panel->onSamplesFolded = [this] (bool fold)
    {
        if (fold != pool.isCollapsed())
            pool.onToggleCollapse();
    };

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "Settings";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &knownPlugins)
    {
        // A scan found or removed plug-ins: remember the list for next time.
        if (auto xml = knownPlugins.createXml())
            settings.getUserSettings()->setValue ("knownPlugins", xml.get());
        return;
    }

    auto* device = deviceManager.getCurrentAudioDevice();
    lastCallbackMs = juce::Time::getMillisecondCounter();

    // The interface vanished (unplugged, powered off): JUCE falls back to the default device,
    // i.e. the laptop's speakers and mic - feedback risk. Close that and wait for the interface.
    if (lostDeviceName.isEmpty() && lastDeviceName.isNotEmpty()
        && (device == nullptr || device->getName() != lastDeviceName)
        && ! deviceAvailable (lastDeviceType, lastDeviceName))
    {
        lostDeviceName = lastDeviceName;
        if (device != nullptr)
        {
            deviceManager.closeAudioDevice();
            device = nullptr;
        }
    }

    if (device != nullptr && lostDeviceName.isEmpty())
    {
        missingAtStart = false;
        lastDeviceName = device->getName();
        lastDeviceType = deviceManager.getCurrentAudioDeviceType();
        lastSetup = deviceManager.getAudioDeviceSetup();
    }

    deviceOpen = device != nullptr;

    if (device != nullptr)
    {
        deviceStatus = device->getName()
                     + "   " + juce::String (device->getCurrentSampleRate() / 1000.0, 1) + " kHz"
                     + "   " + juce::String (device->getCurrentBufferSizeSamples()) + " samples"
                     + "   (" + deviceManager.getCurrentAudioDeviceType() + ")";
    }
    else
    {
        deviceStatus = lostDeviceName.isNotEmpty() ? lostDeviceName + " disconnected - waiting for it"
                                                   : "No audio device - open Settings > Audio";
    }

    // While waiting for a lost interface, keep it as the saved choice for next time.
    if (lostDeviceName.isEmpty())
        if (auto xml = deviceManager.createStateXml())
            settings.getUserSettings()->setValue ("audioDevice", xml.get());

    alertBanner.setMessage (lostDeviceName.isEmpty() ? juce::String()
        : missingAtStart
            ? "AUDIO INTERFACE NOT CONNECTED: " + lostDeviceName + ".  Plug it in and Airloom starts with it - "
              "or click here to use this computer's own audio (input monitoring goes off first)."
            : "AUDIO INTERFACE LOST: " + lostDeviceName + ".  Check its cable and power - Airloom reconnects by itself "
              "the moment it's back, and the loops carry on from where they stopped.  (Click to choose another device.)");

    repaint();
    openAllInputChannels();
    openCueChannels();
    checkInputChannels();
}

bool MainComponent::cueWanted()
{
    return settings.getUserSettings()->getBoolValue ("cueOn", false);
}

void MainComponent::openCueChannels()
{
    // Outputs 1-2 always; 3-4 too while the cue is on and the interface has them.
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
    {
        cueActive = false;
        return;
    }
    const bool canCue = device->getOutputChannelNames().size() >= 4;
    juce::BigInteger wanted;
    wanted.setRange (0, cueWanted() && canCue ? 4 : 2, true);
    if (device->getActiveOutputChannels() != wanted)
    {
        auto setup = deviceManager.getAudioDeviceSetup();
        setup.useDefaultOutputChannels = false;
        setup.outputChannels = wanted;
        deviceManager.setAudioDeviceSetup (setup, true);
        device = deviceManager.getCurrentAudioDevice();
    }
    cueActive = device != nullptr && cueWanted() && device->getActiveOutputChannels().countNumberOfSetBits() >= 4;
}

void MainComponent::updateCue()
{
    if (! cueActive.load())
    {
        cue.setClick (false, 0, 0.0, 4, 0.0f);
        return;
    }
    auto* props = settings.getUserSettings();
    const int mode = props->getIntValue ("clickMode", 1);   // 0 off, 1 counting in and recording, 2 always
    const auto state = looper.getState();
    const bool recordingNow = state == Looper::State::waiting || state == Looper::State::listening
                           || state == Looper::State::recording || state == Looper::State::finishing;
    const bool on = mode == 2 || (mode == 1 && recordingNow);
    cue.setClick (on, beatAnchor, currentSampleRate > 0.0 ? 60.0 / liveSet.bpm * currentSampleRate : 0.0, liveSet.beatsPerBar,
                  (float) props->getDoubleValue ("clickLevel", 0.5));
    cue.setMainLevel ((float) props->getDoubleValue ("mainInCue", 0.5));
}

void MainComponent::previewInCue (const juce::File& file)
{
    if (! cueActive.load())
    {
        errorMessage = "Previewing needs the cue output on (Settings > Cue) and an interface with outputs 3-4";
        return;
    }
    if (auto it = clipCache.find (clipKey (file, 0.0, false)); it != clipCache.end())
    {
        cue.play (it->second);
        infoMessage = "Previewing " + file.getFileNameWithoutExtension() + " in the cue";
        return;
    }
    juce::Component::SafePointer<MainComponent> safe (this);
    auto* formats = &formatManager;
    loader.addJob ([safe, formats, file]
    {
        juce::String error;
        auto clip = loadLoopClip (file, *formats, error);
        juce::MessageManager::callAsync ([safe, clip, error, file]
        {
            if (auto* self = safe.getComponent())
            {
                if (clip == nullptr) { self->errorMessage = error; return; }
                self->cue.play (clip);
                self->infoMessage = "Previewing " + file.getFileNameWithoutExtension() + " in the cue";
            }
        });
    });
}

void MainComponent::setLinkEnabled (bool on)
{
    settings.getUserSettings()->setValue ("linkOn", on);
    link.setEnabled (on);
    linkPeersShown = -1;
    if (on)
        link.setTempo (liveSet.bpm / (liveSet.beatUnit == 8 ? 2.0 : 1.0));
    infoMessage = on ? "Ableton Link on - Airloom joins any Link session on this network (Windows may ask to allow it)"
                     : "Ableton Link off";
}

void MainComponent::updateLink()
{
    if (! link.isEnabled())
        return;

    const int peers = link.peers();
    if (peers != linkPeersShown)
    {
        if (linkPeersShown >= 0 || peers > 0)
            infoMessage = peers == 0 ? juce::String ("Link: no other apps right now - Airloom keeps its own tempo")
                                     : "Link: " + juce::String (peers) + (peers == 1 ? " other app" : " other apps")
                                       + " - Airloom follows the shared tempo and bar (loops already playing keep their timing)";
        linkPeersShown = peers;
        if (auto* panel = openSettings.getComponent())
            panel->sync.linkStatus.setText (peers == 0 ? juce::String ("On - no other apps yet")
                                                       : "On - " + juce::String (peers) + (peers == 1 ? " other app" : " other apps"),
                                            juce::dontSendNotification);
    }
    if (peers == 0)
        return;   // alone: Airloom's tempo is the session's

    // With others: their tempo, and the bar's start (moved only when it's more than 3 ms off).
    const double perQuarter = liveSet.beatUnit == 8 ? 2.0 : 1.0;
    const double tempo = link.tempo();
    if (tempo <= 0.0 || currentSampleRate <= 0.0)
        return;
    if (const double bpm = std::round (tempo * perQuarter * 100.0) / 100.0; std::abs (bpm - liveSet.bpm) >= 0.01)
    {
        const juce::ScopedValueSetter<bool> fromLink (applyingLink, true);
        setBpm (bpm);
    }
    const double samplesPerQuarter = 60.0 / tempo * currentSampleRate;
    const auto anchor = linkAnchor (linkAnchorRaw.load(), 0.0, samplesPerQuarter,
                                    samplesPerQuarter * liveSet.beatsPerBar / perQuarter, beatAnchor);
    if (std::abs (anchor - beatAnchor) > (juce::int64) (0.003 * currentSampleRate))
        beatAnchor = anchor;
}

void MainComponent::setClockOut (const juce::String& identifier)
{
    settings.getUserSettings()->setValue ("clockOut", identifier);
    if (identifier.isEmpty())
    {
        clockSender.setOutput (nullptr);
        return;
    }
    auto output = juce::MidiOutput::openDevice (identifier);
    if (output == nullptr)
    {
        errorMessage = "Couldn't open that MIDI output to send clock - is another program using it?";
        return;
    }
    infoMessage = "Sending MIDI clock to " + output->getName();
    clockSender.setOutput (std::move (output));
    clockWasPlaying = false;   // loops already playing: Start goes out on the next bar
}

void MainComponent::setClockIn (const juce::String& identifier)
{
    settings.getUserSettings()->setValue ("clockIn", identifier);
    clockFollower.reset();
    clockLocked = false;
    clockInName.clear();
    for (const auto& d : juce::MidiInput::getAvailableDevices())
        if (d.identifier == identifier)
            clockInName = d.name;
    clockInHash = identifier.isEmpty() ? 0 : identifier.hashCode();
}

void MainComponent::updateMidiClock()
{
    // MIDI clock counts quarter notes; in 6/8 and 7/8 Airloom's BPM counts eighths.
    const double perQuarter = liveSet.beatUnit == 8 ? 2.0 : 1.0;
    auto* device = deviceManager.getCurrentAudioDevice();

    if (clockSender.isSending() && currentSampleRate > 0.0 && liveSet.bpm > 0.0)
    {
        const double samplesPerQuarter = 60.0 / liveSet.bpm * currentSampleRate * perQuarter;
        const int ticksPerBar = juce::roundToInt (MidiClock::ticksPerBeat * liveSet.beatsPerBar / perQuarter);
        clockSender.setGrid (beatAnchor, samplesPerQuarter, ticksPerBar, device != nullptr ? device->getOutputLatencyInSamples() : 0);

        // Loops (or a recording) starting from silence: Start on the bar; everything stopped: Stop.
        const bool playing = anyLoopPlaying() || looper.getState() != Looper::State::idle;
        if (playing && ! clockWasPlaying)  clockSender.startOnNextBar();
        if (! playing && clockWasPlaying)  clockSender.stop();
        clockWasPlaying = playing;
    }

    if (clockInHash.load() != 0)
    {
        // Following: the tempo, to a tenth of a BPM; a Start makes now beat 1 (as heard).
        if (const double quarterBpm = clockFollower.bpm(); quarterBpm > 0.0)
        {
            const double bpm = std::round (quarterBpm * perQuarter * 10.0) / 10.0;
            if (std::abs (bpm - liveSet.bpm) >= 0.1 && bpm >= 30.0 && bpm <= 240.0)
                setBpm (bpm);
            if (! clockLocked)
            {
                clockLocked = true;
                infoMessage = "Following MIDI clock from " + clockInName + ": " + juce::String (liveSet.bpm, 1) + " BPM";
            }
        }
        if (clockFollower.takeStart())
            beatAnchor = LoopPlayer::blockClock.load() - (device != nullptr ? device->getOutputLatencyInSamples() : 0);
    }
}

void MainComponent::checkInputChannels()
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr || restoring)
        return;

    const auto check = liveSet.matchInputs (device->getInputChannelNames());
    for (const int i : check.changed)
        if (i < (int) inputEngines.size())
            applyInput (i);
    if (check.changed.isEmpty())
        return;

    if (! check.unmatched.isEmpty())
        errorMessage = "Check the inputs on this interface: " + check.unmatched.joinIntoString (", ")
                     + " - click an input's name to pick its source";
    else if (! check.moved.isEmpty())
        infoMessage = "Inputs moved to match this interface - " + check.moved.joinIntoString (", ");
    updateSourceStrips();
    saveSession();
}

void MainComponent::openAllInputChannels()
{
    // Every interface input (up to 16) is opened, so an input strip can take any of them.
    // Tried once per device, in case a driver won't open them all.
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return;

    juce::BigInteger all;
    all.setRange (0, juce::jmin (LiveSet::maxDeviceInputs, device->getInputChannelNames().size()), true);
    const auto key = device->getName() + "/" + juce::String (all.countNumberOfSetBits());
    if (device->getActiveInputChannels() == all || inputsOpenedFor == key)
        return;

    inputsOpenedFor = key;
    auto setup = deviceManager.getAudioDeviceSetup();
    setup.useDefaultInputChannels = false;
    setup.inputChannels = all;
    deviceManager.setAudioDeviceSetup (setup, true);
}

//==============================================================================
void MainComponent::prepareToPlay (int samplesPerBlockExpected, double sampleRate)
{
    for (auto& e : engines)
        e->prepare (sampleRate, samplesPerBlockExpected);
    for (auto& e : inputEngines)
        e->prepare (sampleRate, samplesPerBlockExpected);
    for (auto& e : instrumentEngines)
        e->prepare (sampleRate, samplesPerBlockExpected);
    for (auto& b : liveBuses)
        b->prepare (sampleRate, samplesPerBlockExpected);
    currentBlockSize = samplesPerBlockExpected;

    inputCapture.setSize (LiveSet::maxDeviceInputs, juce::jmax (4096, samplesPerBlockExpected));
    recordBus.setSize (2 * maxRecordTracks, juce::jmax (4096, samplesPerBlockExpected));
    recordDiscard.setSize (2, juce::jmax (4096, samplesPerBlockExpected));
    looper.prepare (sampleRate);
    currentSampleRate = sampleRate;

    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        deviceInputs = device->getActiveInputChannels().countNumberOfSetBits();
        roundTripLatency = device->getInputLatencyInSamples() + device->getOutputLatencyInSamples();
        outputLatency = device->getOutputLatencyInSamples();
    }

    masterGain.reset (sampleRate, 0.05);
    masterGain.setCurrentAndTargetValue (masterTarget);
    muteGain.reset (sampleRate, 0.005);
    muteGain.setCurrentAndTargetValue (outputMuted ? 0.0f : 1.0f);
    outputLimiter.prepare (sampleRate);
    freezeHold.prepare (sampleRate);
    spaceReverb.prepare (sampleRate, samplesPerBlockExpected);
    fireVisualizer.prepare (sampleRate);
    masterInsert.prepare (sampleRate, samplesPerBlockExpected);
    performFx.prepare (sampleRate, samplesPerBlockExpected);
    Perform::grid().sampleRate = sampleRate;
}

void MainComponent::getNextAudioBlock (const juce::AudioSourceChannelInfo& info)
{
    auto& buffer = *info.buffer;
    LoopPlayer::blockClock = audioClock;
    clockSender.audioAt (audioClock, currentSampleRate);
    if (link.isEnabled())
    {
        const double perQuarter = liveSet.beatUnit == 8 ? 2.0 : 1.0;
        link.audio (liveSet.beatsPerBar / perQuarter, outputLatency.load(), currentSampleRate);
        if (const double tempo = link.tempo(); tempo > 0.0)
            linkAnchorRaw.store (audioClock - (juce::int64) std::llround (link.barPhase() * 60.0 / tempo * currentSampleRate));
    }

    // The buffer arrives holding the interface inputs; keep them before it becomes the output.
    const int numIn = juce::jmin (deviceInputs.load(), buffer.getNumChannels(), inputCapture.getNumChannels());
    const int inputSamples = juce::jmin (info.numSamples, inputCapture.getNumSamples());
    for (int ch = 0; ch < numIn; ++ch)
        inputCapture.copyFrom (ch, 0, buffer, ch, info.startSample, inputSamples);

    info.clearActiveBufferRegion();
    recordBus.clear (0, juce::jmin (juce::jmax (inputSamples, info.numSamples), recordBus.getNumSamples()));

    // Each armed source records onto its own track: a two-channel view of recordBus (no allocation).
    auto trackFor = [this] (int track)
    {
        if (track < 0 || track >= maxRecordTracks)
            return juce::AudioBuffer<float> (recordDiscard.getArrayOfWritePointers(), 2, recordDiscard.getNumSamples());
        return juce::AudioBuffer<float> (recordBus.getArrayOfWritePointers() + 2 * track, 2, recordBus.getNumSamples());
    };

    // Each input and instrument plays into its live group, whose effects, fader and mute
    // then go over the lot on the way to the master.
    const int liveSamples = juce::jmin (info.numSamples, LiveGroupBus::capacity);
    auto busFor = [this] (int index) -> LiveGroupBus& { return *liveBuses[(size_t) juce::jlimit (0, LiveSet::maxLiveGroups - 1, index)]; };
    for (auto& b : liveBuses)
        b->begin (liveSamples);
    for (int i = 0; i < juce::jmin (activeInputs.load(), LiveSet::maxInputs); ++i)
    {
        auto& bus = busFor (inputBus[(size_t) i].load());
        auto track = trackFor (inputTrack[(size_t) i].load());
        inputEngines[(size_t) i]->process (inputCapture, numIn, bus.main, 0, juce::jmin (inputSamples, liveSamples), track, &bus.send);
    }
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
    {
        auto& bus = busFor (instrumentBus[(size_t) i].load());
        auto track = trackFor (instrumentTrack[(size_t) i].load());
        instrumentEngines[(size_t) i]->process (bus.main, 0, liveSamples, track, &bus.send, bus.isSilenced());
    }
    for (auto& b : liveBuses)
        b->finish (buffer, info.startSample, liveSamples);

    looper.process (recordBus, juce::jmin (inputSamples, recordBus.getNumSamples()), audioClock, roundTripLatency);

    // So far the buffer holds only the live inputs and instruments: freeze listens to
    // those (not the loops) and adds its held pad.
    freezeHold.process (buffer, info.startSample, info.numSamples);

    // Groups that something ducks to go first, so what ducks to them hears them in the same block.
    std::array<bool, LiveSet::maxRows> sourceFirst {};
    for (size_t k = 0; k < engines.size(); ++k)
        sourceFirst[k] = engines[k]->isSidechainSource();
    for (int pass = 0; pass < 2; ++pass)
        for (size_t k = 0; k < engines.size(); ++k)
            if (sourceFirst[k] == (pass == 0))
                engines[k]->process (buffer, info.startSample, info.numSamples);

    // Everything sent to Space this block comes back as one shared reverb; then the master's plug-in.
    spaceReverb.process (buffer, info.startSample, info.numSamples);
    masterInsert.process (buffer, info.startSample, info.numSamples);
    performFx.process (buffer, info.startSample, info.numSamples, audioClock);
    mainClick.process (buffer, info.startSample, info.numSamples, audioClock);   // after the effects: always crisp

    masterGain.setTargetValue (masterTarget);
    const int outChannels = juce::jmin (2, buffer.getNumChannels());

    if (masterGain.isSmoothing())
    {
        for (int i = 0; i < info.numSamples; ++i)
        {
            const float g = masterGain.getNextValue();
            for (int ch = 0; ch < outChannels; ++ch)
                buffer.getWritePointer (ch, info.startSample)[i] *= g;
        }
    }
    else
    {
        buffer.applyGain (info.startSample, info.numSamples, masterGain.getCurrentValue());
    }

    // Safety limiter: nothing reaches the speakers above -0.5 dBFS, and nothing hard-clips.
    outputLimiter.process (buffer, info.startSample, info.numSamples, outChannels);

    // MUTE OUT, after everything (the set recording hears what the room hears).
    muteGain.setTargetValue (outputMuted ? 0.0f : 1.0f);
    if (muteGain.isSmoothing())
    {
        for (int i = 0; i < info.numSamples; ++i)
        {
            const float g = muteGain.getNextValue();
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.getWritePointer (ch, info.startSample)[i] *= g;
        }
    }
    else if (muteGain.getCurrentValue() <= 0.0f)
    {
        info.clearActiveBufferRegion();
    }

    if (cueActive.load() && buffer.getNumChannels() >= 4)
        cue.render (buffer.getWritePointer (2, info.startSample), buffer.getWritePointer (3, info.startSample),
                    buffer.getReadPointer (0, info.startSample), buffer.getReadPointer (1, info.startSample),
                    info.numSamples, audioClock, currentSampleRate);

    lastCallbackMs = juce::Time::getMillisecondCounter();
    setRecorder.write (buffer, info.startSample, info.numSamples);
    if (outChannels > 0)
        fireVisualizer.push (buffer.getReadPointer (0, info.startSample),
                             outChannels > 1 ? buffer.getReadPointer (1, info.startSample) : nullptr, info.numSamples);

    if (outChannels > 0) masterPeakL = juce::jmax (masterPeakL.load(), buffer.getMagnitude (0, info.startSample, info.numSamples));
    if (outChannels > 1) masterPeakR = juce::jmax (masterPeakR.load(), buffer.getMagnitude (1, info.startSample, info.numSamples));

    audioClock += info.numSamples;
}

void MainComponent::releaseResources()
{
    for (auto& e : instrumentEngines)
        e->release();
}

//==============================================================================
juce::PropertiesFile::Options MainComponent::settingsOptions()
{
    juce::PropertiesFile::Options options;
    options.applicationName = AppFolder::name();
    options.filenameSuffix = ".settings";
    options.folderName = AppFolder::get().getFullPathName();   // absolute, so --settings-folder works too
    options.osxLibrarySubFolder = "Application Support";
    return options;
}

int MainComponent::groupPageWidth() const
{
    return liveSet.layoutWidth > 0 ? liveSet.layoutWidth : rowsViewport.getWidth() - rowsViewport.getScrollBarThickness() - 2;
}

void MainComponent::setRearrangeToFit (bool rearrange)
{
    // Fixing the layout keeps it exactly as it is at this window size.
    liveSet.layoutWidth = rearrange ? 0 : rowsViewport.getWidth() - rowsViewport.getScrollBarThickness() - 2;
    layoutRows();
    saveSession();
    infoMessage = rearrange ? juce::String ("Groups rearrange to fit the window")
                            : "Layout kept as it is - a smaller window scrolls sideways instead of moving groups";
    repaint();
}

void MainComponent::setTheme (int index)
{
    Theme::switchTo (index);
    settings.getUserSettings()->setValue ("theme", Theme::palettes[Theme::currentPalette].name);
    updateRowViews();
    repaint();
}

void MainComponent::showSetMenu()
{
    const bool saved = liveSet.file.existsAsFile();

    juce::PopupMenu m;
    m.addSectionHeader (liveSet.getName());
    m.addItem (12, "Undo   (Ctrl Z)", ! undoStack.empty());
    m.addItem (13, "Redo   (Ctrl Y)", ! redoStack.empty());
    m.addSeparator();
    m.addItem (1, "New set   (Ctrl N)");
    m.addItem (2, "Open set...   (Ctrl O)");
    m.addSeparator();
    m.addItem (3, saved ? juce::String ("Save set (it saves itself as you go)") : juce::String ("Save set"), saved);
    m.addItem (4, "Save set as new folder...   (Ctrl Shift S)");
    m.addItem (10, "Rename set...", saved);

    juce::PopupMenu recent;
    const auto recents = recentSets();
    for (int i = 0; i < recents.size(); ++i)
    {
        const juce::File f (recents[i]);
        recent.addItem (400 + i, f.getFileNameWithoutExtension() + "   (" + f.getParentDirectory().getFileName() + ")",
                        f.existsAsFile() && f != liveSet.file);
    }
    m.addSubMenu ("Open recent", recent, ! recents.isEmpty());
    m.addItem (9, "Export set as one file (to move to another computer)...", packProgress == nullptr);
    if (const int missing = countMissing(); missing > 0)
        m.addItem (18, "Find missing samples (" + juce::String (missing) + ")...");
    m.addItem (19, "Clean up recordings...");
    if (const auto crashed = PluginGuard::crashedNames(); ! crashed.isEmpty())
        m.addItem (20, "Load plug-ins that crashed (" + crashed.joinIntoString (", ") + ")");
    m.addSeparator();
    m.addItem (5, "Show set folder", saved);
    m.addItem (11, "Show backups", saved && liveSet.getFolder().getChildFile ("Backups").isDirectory());
    // Zoom, theme and layout are in Settings > Look and Layout; the manual and the rest under ?.

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&setButton), [this] (int r)
    {
        if (r == 1) newSet();
        if (r == 2) openSet();
        if (r == 10) renameSet();
        if (r == 12) undo();
        if (r == 13) redo();
        if (r == 11) liveSet.getFolder().getChildFile ("Backups").revealToUser();
        if (r == 18) findMissingSamples();
        if (r == 19) cleanUpRecordings();
        if (r == 20) retryCrashedPlugins();
        if (r >= 400 && r < 400 + recentSets().size()) openSetFile (juce::File (recentSets()[r - 400]));
        if (r == 3) saveSet (false);
        if (r == 4) saveSet (true);
        if (r == 5) liveSet.file.revealToUser();
        if (r == 9) exportPack();
    });
}

void MainComponent::showHelpMenu()
{
    juce::PopupMenu m;
    m.addItem (1, "Manual   (F1)");
    m.addItem (2, "Welcome screen");
    m.addSeparator();
    m.addItem (3, "Free instruments...");
    m.addSeparator();
    m.addItem (4, "Send a note to the developer   (F9)");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&helpButton), [this] (int r)
    {
        if (r == 1) showHelp();
        if (r == 2) showWelcome();
        if (r == 3) showFreeInstruments();
        if (r == 4) showFeedback();
    });
}

void MainComponent::setBpm (double bpm)
{
    bpm = juce::jlimit (30.0, 240.0, bpm);
    if (! glideStepping)
        tempoGlide.active = false;
    if (! tempoKnobTurning)
        tempoKnobHeld = false;   // the tempo moved without the knob: it picks up again
    if (std::abs (bpm - liveSet.bpm) > 1.0e-6 && currentSampleRate > 0.0)
    {
        // The beat count carries on from where it is at the new tempo (Link sets its own).
        const auto now = LoopPlayer::blockClock.load();
        if (! applyingLink && now > beatAnchor)
        {
            const double beats = (double) (now - beatAnchor) / (60.0 / liveSet.bpm * currentSampleRate);
            beatAnchor = now - (juce::int64) std::llround (beats * 60.0 / bpm * currentSampleRate);
        }
        liveSet.bpm = bpm;
        scheduleRetempo();
    }
    liveSet.bpm = bpm;
    if (! applyingLink && link.isEnabled())
        link.setTempo (liveSet.bpm / (liveSet.beatUnit == 8 ? 2.0 : 1.0));   // Link counts quarter notes
    FxChain::tempoBpm = liveSet.bpm;   // synced delays pick this up on their next block
    bpmSlider.setValue (liveSet.bpm, juce::dontSendNotification);
    saveSession();
}

//==============================================================================
LiveSet::Scene MainComponent::captureScene (const juce::String& name) const
{
    LiveSet::Scene sc;
    sc.name = name;
    sc.morphSeconds = fadeTimeSlider.getValue();
    for (const auto& r : liveSet.rows)
    {
        sc.groups.push_back ({ r.uid, r.faderDb, r.muted, true, r.fx });
        for (const auto& s : r.slots)
            if (s.file != juce::File())
                sc.channels.push_back ({ s.uid, s.playing && ! s.oneShot, s.volumeDb, true, s.fx });
    }
    for (const auto& lg : liveSet.liveGroups)
        sc.groups.push_back ({ lg.uid, lg.faderDb, lg.muted, true, lg.fx });
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        sc.strips.push_back ({ LiveSet::Scene::Strip::input, i, liveSet.inputs[(size_t) i].faderDb, liveSet.inputs[(size_t) i].muted,
                               true, liveSet.inputs[(size_t) i].fx });
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        const auto& inst = liveSet.instruments[(size_t) i];
        sc.strips.push_back ({ LiveSet::Scene::Strip::instrument, i, inst.faderDb, inst.muted, true, inst.fx });
        sc.keys.push_back ({ i, inst.padRoot, inst.padScale, inst.padOctave, inst.anyKey });
    }
    if (liveSet.scenesKeepLayout)
    {
        for (const auto& r : liveSet.rows)
            sc.places.push_back ({ r.uid, r.position, r.collapsed, r.columns });
        for (const auto& lg : liveSet.liveGroups)
            sc.places.push_back ({ lg.uid, lg.position, lg.collapsed, lg.columns });
    }
    return sc;
}

void MainComponent::addScene()
{
    liveSet.scenes.push_back (captureScene ("Scene " + juce::String ((int) liveSet.scenes.size() + 1)));
    activeScene = (int) liveSet.scenes.size() - 1;
    infoMessage = "Saved " + liveSet.scenes.back().name + " - right-click it to rename it, set its morph time or assign MIDI";
    updateSceneBar();
    saveSession();
    repaint();
}

void MainComponent::recallScene (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) liveSet.scenes.size()))
        return;

    if (undoCheckPending && ! undoCheckQuiet)
        recordUndoPoint();   // an edit made just before is still one
    const juce::ScopedValueSetter<int> quiet (quietSaves, quietSaves + 1);   // a scene is played, not edited

    // Finish any morph still going, so this one starts from where things really are.
    if (! sceneGlides.empty())
    {
        morphMs = 0.0;
        updateMorph();
    }

    // Leaving a scene keeps what you did in it (loops started or stopped, levels, mutes, keys),
    // so coming back finds it as you left it - unless that's switched off, when scenes stay as saved.
    if (liveSet.scenesKeepChanges && juce::isPositiveAndBelow (activeScene, (int) liveSet.scenes.size()) && activeScene != index)
    {
        auto& leaving = liveSet.scenes[(size_t) activeScene];
        auto kept = captureScene (leaving.name);
        kept.uid = leaving.uid;
        kept.morphSeconds = leaving.morphSeconds;
        leaving = std::move (kept);
    }

    const auto& sc = liveSet.scenes[(size_t) index];
    const double seconds = sc.morphSeconds;
    activeScene = index;
    sceneGlides.clear();
    sceneFxGlides.clear();

    // Effects the scene keeps that differ from now morph there too.
    auto glideFx = [this] (SceneFxGlide::Kind kind, const juce::String& uid, int i, const FxSettings& now, bool has, const FxSettings& to)
    {
        if (has && ! sameFx (now, to))
            sceneFxGlides.push_back ({ kind, uid, i, now, to });
    };
    for (const auto& r : liveSet.rows)
    {
        for (const auto& g : sc.groups)
            if (g.uid == r.uid)
                glideFx (SceneFxGlide::Kind::group, r.uid, -1, r.fx, g.hasFx, g.fx);
        for (const auto& s : r.slots)
            for (const auto& c : sc.channels)
                if (c.uid == s.uid)
                    glideFx (SceneFxGlide::Kind::channel, s.uid, -1, s.fx, c.hasFx, c.fx);
    }
    for (const auto& lg : liveSet.liveGroups)
        for (const auto& g : sc.groups)
            if (g.uid == lg.uid)
                glideFx (SceneFxGlide::Kind::liveGroup, lg.uid, -1, lg.fx, g.hasFx, g.fx);
    for (const auto& st : sc.strips)
    {
        if (st.kind == LiveSet::Scene::Strip::input && st.index < (int) liveSet.inputs.size())
            glideFx (SceneFxGlide::Kind::input, {}, st.index, liveSet.inputs[(size_t) st.index].fx, st.hasFx, st.fx);
        else if (st.kind == LiveSet::Scene::Strip::instrument && st.index < (int) liveSet.instruments.size())
            glideFx (SceneFxGlide::Kind::instrument, {}, st.index, liveSet.instruments[(size_t) st.index].fx, st.hasFx, st.fx);
    }

    // A strip (group, input or instrument) whose fader or mute differs glides there. A mute
    // fades out and an unmute fades in over the morph, so e.g. one instrument voice crossfades
    // into another; the mute button shows where it's going straight away.
    auto glideStrip = [&] (SceneGlide::Kind kind, const juce::String& uid, int i, double& faderDb, bool& muted,
                           double toDb, bool toMuted, juce::Button& muteButton)
    {
        if (std::abs (toDb - faderDb) <= 0.05 && toMuted == muted)
            return;
        SceneGlide g { kind, uid, i, faderDb, toDb, muted ? 0.0f : dbToGain (faderDb), toMuted ? 0.0f : dbToGain (toDb), toMuted };
        muted = toMuted;
        muteButton.setToggleState (toMuted, juce::dontSendNotification);
        sceneGlides.push_back (g);
    };

    for (int ri = 0; ri < (int) liveSet.rows.size(); ++ri)
    {
        auto& r = liveSet.rows[(size_t) ri];

        for (const auto& g : sc.groups)
            if (g.uid == r.uid && ri < rowViews.size())
                glideStrip (SceneGlide::Kind::group, r.uid, ri, r.faderDb, r.muted, g.faderDb, g.muted, rowViews[ri]->strip.muteButton);

        for (int si = 0; si < (int) r.slots.size(); ++si)
        {
            auto& s = r.slots[(size_t) si];
            for (const auto& c : sc.channels)
            {
                if (c.uid != s.uid || s.file == juce::File() || s.oneShot)
                    continue;

                const bool on = s.playing || s.loading;
                if (c.playing && ! on)
                {
                    // Starts at the scene's level, fading in over the morph (on the beat or bar if set).
                    s.volumeDb = c.volumeDb;
                    startLoop (ri, si, false, seconds);
                }
                else if (! c.playing && on)
                {
                    stopSlot (r, s, nextLoopStart(), seconds);
                }
                else if (on && std::abs (c.volumeDb - s.volumeDb) > 0.05)
                {
                    sceneGlides.push_back ({ SceneGlide::Kind::channel, s.uid, -1, s.volumeDb, c.volumeDb, 0.0f, 0.0f, false });
                }
            }
        }
    }

    for (int g = 0; g < (int) liveSet.liveGroups.size() && g < liveGroupViews.size(); ++g)
    {
        auto& lg = liveSet.liveGroups[(size_t) g];
        for (const auto& sg : sc.groups)
            if (sg.uid == lg.uid)
                glideStrip (SceneGlide::Kind::liveGroup, lg.uid, g, lg.faderDb, lg.muted, sg.faderDb, sg.muted,
                            liveGroupViews[g]->strip.muteButton);
    }

    for (const auto& st : sc.strips)
    {
        if (st.kind == LiveSet::Scene::Strip::input && st.index < (int) liveSet.inputs.size() && st.index < inputsView.inputStrips.size())
        {
            auto& in = liveSet.inputs[(size_t) st.index];
            glideStrip (SceneGlide::Kind::input, {}, st.index, in.faderDb, in.muted, st.faderDb, st.muted,
                        inputsView.inputStrips[st.index]->strip.muteButton);
        }
        else if (st.kind == LiveSet::Scene::Strip::instrument && st.index < (int) liveSet.instruments.size()
                 && st.index < inputsView.instrumentStrips.size())
        {
            auto& inst = liveSet.instruments[(size_t) st.index];
            glideStrip (SceneGlide::Kind::instrument, {}, st.index, inst.faderDb, inst.muted, st.faderDb, st.muted,
                        inputsView.instrumentStrips[st.index]->strip.muteButton);
        }
    }

    // Instruments change key straight away, so the next notes are in the scene's key.
    for (const auto& k : sc.keys)
    {
        if (! juce::isPositiveAndBelow (k.instrument, (int) liveSet.instruments.size()))
            continue;
        auto& inst = liveSet.instruments[(size_t) k.instrument];
        if (inst.padRoot != k.root || inst.padScale != k.scale || inst.padOctave != k.octave || inst.anyKey != k.anyKey)
        {
            inst.anyKey = k.anyKey;
            inst.padRoot = k.root;
            inst.padScale = juce::jlimit (0, PadLayout::numScales - 1, k.scale);
            inst.padOctave = k.octave;
            applyInstrument (k.instrument);
        }
    }
    updateFireLights();

    // The layout moves straight away: groups to where the scene had them, collapsed or open.
    if (liveSet.scenesKeepLayout && ! sc.places.empty())
    {
        bool changed = false;
        auto place = [&] (const juce::String& uid, juce::Point<int>& position, bool& collapsed, int& columns)
        {
            for (const auto& p : sc.places)
                if (p.uid == uid && (p.position != position || p.collapsed != collapsed || p.columns != columns))
                {
                    position = p.position;
                    collapsed = p.collapsed;
                    columns = p.columns;
                    changed = true;
                }
        };
        for (auto& r : liveSet.rows)
            place (r.uid, r.position, r.collapsed, r.columns);
        for (auto& lg : liveSet.liveGroups)
            place (lg.uid, lg.position, lg.collapsed, lg.columns);
        if (changed)
        {
            updateRowViews();
            updateLiveGroupViews();
            layoutLiveDock();
            layoutRows();
            saveSession();   // now, while it counts as playing a scene - never an undo step
        }
    }

    morphStartMs = juce::Time::getMillisecondCounterHiRes();
    morphMs = seconds * 1000.0;
    infoMessage = sc.name + (seconds > 0.0 ? " - morphing over " + (seconds < 10.0 ? juce::String (seconds, 1) : juce::String (juce::roundToInt (seconds))) + " s" : juce::String());
    updateMorph();
    updateMidiLeds();
    repaint();
}

void MainComponent::stepScene (int delta)
{
    if (liveSet.scenes.empty())
        return;
    const int next = activeScene < 0 ? (delta > 0 ? 0 : (int) liveSet.scenes.size() - 1)
                                     : juce::jlimit (0, (int) liveSet.scenes.size() - 1, activeScene + delta);
    recallScene (next);
}

void MainComponent::updateMorph()
{
    if (sceneGlides.empty() && sceneFxGlides.empty())
        return;
    const juce::ScopedValueSetter<int> quiet (quietSaves, quietSaves + 1);

    // Smooth in and out, so levels don't lurch at the start or stop dead at the end.
    const double t = morphMs <= 0.0 ? 1.0 : juce::jlimit (0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - morphStartMs) / morphMs);
    const double eased = t * t * (3.0 - 2.0 * t);
    const bool done = t >= 1.0;

    for (const auto& g : sceneGlides)
    {
        const double db = g.fromDb + (g.toDb - g.fromDb) * eased;
        const float gain = g.fromGain + (g.toGain - g.fromGain) * (float) eased;

        switch (g.kind)
        {
            case SceneGlide::Kind::channel:
                for (auto& r : liveSet.rows)
                    for (auto& s : r.slots)
                        if (s.uid == g.uid)
                        {
                            s.volumeDb = db;
                            engineFor (r).setOwnerGain (s.id, dbToGain (db));
                        }
                break;

            case SceneGlide::Kind::group:
                if (g.index < (int) liveSet.rows.size() && liveSet.rows[(size_t) g.index].uid == g.uid)
                {
                    auto& r = liveSet.rows[(size_t) g.index];
                    r.faderDb = db;
                    rowViews[g.index]->strip.fader.setValue (db, juce::dontSendNotification);
                    if (done)
                    {
                        engineFor (r).setGain (dbToGain (g.toDb));
                        setRowMuted (g.index, g.endMuted);
                    }
                    else
                    {
                        engineFor (r).setMuted (false);
                        engineFor (r).setGain (gain);
                    }
                }
                break;

            case SceneGlide::Kind::liveGroup:
                if (g.index < (int) liveSet.liveGroups.size() && liveSet.liveGroups[(size_t) g.index].uid == g.uid)
                {
                    auto& lg = liveSet.liveGroups[(size_t) g.index];
                    auto& bus = *liveBuses[(size_t) g.index];
                    lg.faderDb = db;
                    liveGroupViews[g.index]->strip.fader.setValue (db, juce::dontSendNotification);
                    if (done)
                    {
                        bus.setGain (dbToGain (g.toDb));
                        setLiveGroupMuted (g.index, g.endMuted);
                    }
                    else
                    {
                        bus.setMuted (false);
                        bus.setGain (gain);
                    }
                }
                break;

            case SceneGlide::Kind::input:
                if (g.index < (int) liveSet.inputs.size())
                {
                    liveSet.inputs[(size_t) g.index].faderDb = db;
                    if (done)
                        applyInput (g.index);
                    else
                    {
                        inputsView.inputStrips[g.index]->strip.fader.setValue (db, juce::dontSendNotification);
                        inputEngines[(size_t) g.index]->setMuted (false);
                        inputEngines[(size_t) g.index]->setGain (gain);
                    }
                }
                break;

            case SceneGlide::Kind::instrument:
                if (g.index < (int) liveSet.instruments.size())
                {
                    liveSet.instruments[(size_t) g.index].faderDb = db;
                    if (done)
                        applyInstrument (g.index);
                    else
                    {
                        inputsView.instrumentStrips[g.index]->strip.fader.setValue (db, juce::dontSendNotification);
                        instrumentEngines[(size_t) g.index]->setMuted (false);
                        instrumentEngines[(size_t) g.index]->setGain (gain);
                    }
                }
                break;
        }
    }

    for (const auto& g : sceneFxGlides)
        applyFxGlide (g, blendFx (g.from, g.to, (float) eased), done);

    if (done)
    {
        sceneGlides.clear();
        if (! sceneFxGlides.empty())
        {
            sceneFxGlides.clear();
            updateRowViews();
            updateSourceStrips();
        }
        updateMidiLeds();
        saveSession();
    }
}

void MainComponent::applyFxGlide (const SceneFxGlide& g, const FxSettings& fx, bool done)
{
    // On the way: just the sound. At the end: the settings themselves, and an open FX panel showing them.
    juce::String owner;
    switch (g.kind)
    {
        case SceneFxGlide::Kind::channel:
            for (auto& r : liveSet.rows)
                for (auto& s : r.slots)
                    if (s.uid == g.uid && engineFor (r).setOwnerFx (s.id, fx) && done)
                        s.fx = fx;
            owner = "ch." + g.uid;
            break;

        case SceneFxGlide::Kind::group:
            for (auto& r : liveSet.rows)
                if (r.uid == g.uid)
                {
                    engineFor (r).getFx().setSettings (fx);
                    if (done) r.fx = fx;
                }
            owner = "grp." + g.uid;
            break;

        case SceneFxGlide::Kind::liveGroup:
            if (const int lg = liveGroupIndex (g.uid); lg >= 0)
            {
                liveBuses[(size_t) lg]->getFx().setSettings (fx);
                if (done) liveSet.liveGroups[(size_t) lg].fx = fx;
            }
            owner = "live." + g.uid;
            break;

        case SceneFxGlide::Kind::input:
            if (g.index < (int) liveSet.inputs.size())
            {
                inputEngines[(size_t) g.index]->getFx().setSettings (fx);
                if (done) liveSet.inputs[(size_t) g.index].fx = fx;
            }
            owner = "in." + juce::String (g.index);
            break;

        case SceneFxGlide::Kind::instrument:
            if (g.index < (int) liveSet.instruments.size())
            {
                instrumentEngines[(size_t) g.index]->getFx().setSettings (fx);
                if (done) liveSet.instruments[(size_t) g.index].fx = fx;
            }
            owner = "inst." + juce::String (g.index);
            break;
    }

    if (done && openFxPanel != nullptr && openFxOwner == owner)
        openFxPanel->setSettings (fx);
}

void MainComponent::setStageMode (bool on)
{
    stageMode = on;
    stageView.setVisible (on);
    if (on)
    {
        updateStageView();
        // Over the mixer, under the count-in and the alert banner.
        stageView.toFront (false);
        countInOverlay.toFront (false);
        alertBanner.toFront (false);
    }
    stageButton.setColour (juce::TextButton::buttonColourId, on ? Theme::accent.darker (0.3f) : Theme::raised);
    stageButton.setColour (juce::TextButton::textColourOffId, on ? Theme::background : Theme::text);
    stageButton.setButtonText (on ? "MIXER" : "STAGE");
    settings.getUserSettings()->setValue ("stageMode", on);
    resized();
}

StageView::State MainComponent::slotStateOf (const Row& r, const Slot& s)
{
    using State = StageView::State;
    auto& engine = engineFor (r);
    const auto cue = engine.cueFor (s.id);
    return s.loading                       ? State::loading
         : cue == LoopChannel::Cue::start   ? State::cuedStart
         : cue == LoopChannel::Cue::stop    ? State::cuedStop
         : s.playing                        ? (engine.isFadingIn (s.id) ? State::fadingIn : State::playing)
         : s.flashUntil > juce::Time::getMillisecondCounter() ? State::playing
                                                              : State::idle;
}

void MainComponent::updateStageView()
{
    if (! stageMode)
        return;

    StageView::Content c;
    for (const auto& sc : liveSet.scenes)
        c.scenes.add (sc.name);
    c.activeScene = activeScene;
    if (! sceneGlides.empty() && morphMs > 0.0)
        c.morphProgress = (float) juce::jlimit (0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - morphStartMs) / morphMs);
    c.outputMuted = outputMuted;

    for (int ri = 0; ri < (int) liveSet.rows.size(); ++ri)
    {
        const auto& r = liveSet.rows[(size_t) ri];
        StageView::Group grp { r.name, Theme::rowColour (r.colour), r.muted, ri, {} };
        for (int si = 0; si < (int) r.slots.size(); ++si)
        {
            const auto& s = r.slots[(size_t) si];
            if (s.file == juce::File())
                continue;

            grp.tiles.push_back ({ s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension(), ri, si, slotStateOf (r, s), s.oneShot });
        }
        if (! grp.tiles.empty())
            c.groups.push_back (std::move (grp));
    }

    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        c.live.push_back ({ liveSet.inputs[(size_t) i].name, liveGroupColour (liveSet.inputs[(size_t) i].group), liveSet.inputs[(size_t) i].muted, false, i });
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        c.live.push_back ({ instrumentName (i), liveGroupColour (liveSet.instruments[(size_t) i].group), liveSet.instruments[(size_t) i].muted, true, i });

    stageView.setContent (std::move (c));
}

void MainComponent::updateSceneBar()
{
    juce::StringArray names;
    for (const auto& sc : liveSet.scenes)
        names.add (sc.name);

    float progress = -1.0f;
    if (! sceneGlides.empty() && morphMs > 0.0)
        progress = (float) juce::jlimit (0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - morphStartMs) / morphMs);

    sceneBar.setScenes (names, activeScene, progress);
}

void MainComponent::showSceneMenu (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) liveSet.scenes.size()))
        return;
    const auto& sc = liveSet.scenes[(size_t) index];

    juce::PopupMenu m;
    m.addSectionHeader (sc.name);
    m.addItem (1, "Go to this scene");
    m.addItem (2, "Update it to the current mix");
    m.addItem (3, "Rename...");
    juce::PopupMenu morph;
    for (double s : { 0.0, 2.0, 4.0, 8.0, 15.0, 30.0, 60.0 })
        morph.addItem (100 + (int) s, s == 0.0 ? juce::String ("Instant") : juce::String ((int) s) + " s", true,
                       std::abs (sc.morphSeconds - s) < 0.01);
    m.addSubMenu ("Morph time: " + (sc.morphSeconds <= 0.0 ? juce::String ("instant") : juce::String (sc.morphSeconds, 0) + " s"), morph);
    m.addItem (4, "Assign MIDI button...");
    m.addSeparator();
    m.addItem (5, "Move left", index > 0);
    m.addItem (6, "Move right", index < (int) liveSet.scenes.size() - 1);
    m.addItem (7, "Delete");

    m.showMenuAsync (juce::PopupMenu::Options(), [this, index] (int r)
    {
        if (! juce::isPositiveAndBelow (index, (int) liveSet.scenes.size()))
            return;
        auto& scene = liveSet.scenes[(size_t) index];

        if (r == 1) recallScene (index);
        if (r == 2)
        {
            auto updated = captureScene (scene.name);
            updated.uid = scene.uid;
            updated.morphSeconds = scene.morphSeconds;
            scene = std::move (updated);
            activeScene = index;
            infoMessage = scene.name + " updated to the current mix";
        }
        if (r == 3)
            askText ("Rename scene", scene.name, [this, index] (juce::String name)
            {
                if (juce::isPositiveAndBelow (index, (int) liveSet.scenes.size()) && name.trim().isNotEmpty())
                {
                    liveSet.scenes[(size_t) index].name = name.trim();
                    updateSceneBar();
                    saveSession();
                }
            });
        if (r >= 100 && r <= 160) scene.morphSeconds = r - 100;
        if (r == 4) showLearnMenu ("scene." + scene.uid, scene.name);
        if (r == 5 || r == 6)
        {
            const int other = index + (r == 5 ? -1 : 1);
            std::swap (liveSet.scenes[(size_t) index], liveSet.scenes[(size_t) other]);
            if (activeScene == index) activeScene = other;
            else if (activeScene == other) activeScene = index;
        }
        if (r == 7)
        {
            midiMap.clear ("scene." + scene.uid);
            liveSet.scenes.erase (liveSet.scenes.begin() + index);
            activeScene = activeScene == index ? -1 : activeScene > index ? activeScene - 1 : activeScene;
        }

        updateSceneBar();
        saveSession();
        repaint();
    });
}

void MainComponent::showSceneBarMenu()
{
    juce::PopupMenu m;
    m.addItem (3, "Scenes keep changes made in them", true, liveSet.scenesKeepChanges);
    m.addItem (4, "Scenes keep the layout (where groups sit, which are collapsed)", true, liveSet.scenesKeepLayout);
    m.addSeparator();
    m.addItem (1, "Assign MIDI button: next scene");
    m.addItem (2, "Assign MIDI button: previous scene");
    m.showMenuAsync (juce::PopupMenu::Options(), [this] (int r)
    {
        if (r == 3)
        {
            liveSet.scenesKeepChanges = ! liveSet.scenesKeepChanges;
            infoMessage = liveSet.scenesKeepChanges ? "Scenes now keep what you change in them when you move on"
                                                    : "Scenes now stay as saved - right-click one > Update to change it";
            saveSession();
            repaint();
        }
        if (r == 4)
        {
            liveSet.scenesKeepLayout = ! liveSet.scenesKeepLayout;
            infoMessage = liveSet.scenesKeepLayout ? "Scenes now keep the layout - each scene remembers it from the next time you leave or update it"
                                                   : "Scenes now leave the layout as it is";
            saveSession();
            repaint();
        }
        if (r == 1) showLearnMenu ("scene.next", "Next scene");
        if (r == 2) showLearnMenu ("scene.prev", "Previous scene");
    });
}

void MainComponent::updateCountIn()
{
    // Counts the bar's beats as they come (from wherever in the bar REC was pressed), the last
    // one in red, then shows REC for the first beat of the recording.
    const auto state = looper.getState();
    const double samplesPerBeat = 60.0 / liveSet.bpm * currentSampleRate;
    const auto now = LoopPlayer::blockClock.load();
    const int perBar = liveSet.beatsPerBar;

    if (state == Looper::State::waiting)
    {
        const double fromAnchor = (double) (now - beatAnchor) / samplesPerBeat;
        const double whole = std::floor (fromAnchor);
        const int beatInBar = ((int) whole % perBar + perBar) % perBar + 1;
        const double left = (double) (looper.getStartTime() - roundTripLatency - now) / samplesPerBeat;
        const bool last = left <= 1.0;
        countInOverlay.show (juce::String (beatInBar), last ? "play on the next 1" : "COUNT-IN  -  REC to cancel",
                             (float) (fromAnchor - whole), last);
        return;
    }

    if (state == Looper::State::recording)
    {
        const double sinceStart = (double) (now - (looper.getTakeStart() - roundTripLatency)) / samplesPerBeat;
        if (sinceStart >= 0.0 && sinceStart < 1.0)
        {
            countInOverlay.show ("REC", "recording", (float) sinceStart, true);
            return;
        }
    }

    countInOverlay.hide();
}

double MainComponent::samplesPerBar() const
{
    return liveSet.beatsPerBar * 60.0 / liveSet.bpm * currentSampleRate;
}

void MainComponent::applyTimeSignature()
{
    FxChain::beatsPerBar = liveSet.beatsPerBar;
    FxChain::beatUnit = liveSet.beatUnit;
    beatIndicator.setTimeSignature (liveSet.beatsPerBar, liveSet.beatUnit);
}

void MainComponent::setTimeSignature (int beats, int unit)
{
    liveSet.beatsPerBar = beats;
    liveSet.beatUnit = unit;
    applyTimeSignature();
    infoMessage = "Time signature " + juce::String (beats) + "/" + juce::String (unit)
                + (unit == 8 ? " - the BPM counts eighth notes" : juce::String());
    saveSession();
    repaint();
}

void MainComponent::showTimeSignatureMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Time signature");
    int id = 1;
    for (const auto& ts : LiveSet::timeSignatures)
        m.addItem (id++, juce::String (ts.beats) + "/" + juce::String (ts.unit), true,
                   ts.beats == liveSet.beatsPerBar && ts.unit == liveSet.beatUnit);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&beatIndicator), [this] (int r)
    {
        if (r >= 1 && r <= (int) std::size (LiveSet::timeSignatures))
        {
            const auto ts = LiveSet::timeSignatures[(size_t) r - 1];
            setTimeSignature (ts.beats, ts.unit);
        }
    });
}

void MainComponent::changeTempoTo (double bpm)
{
    bpm = juce::jlimit (30.0, 240.0, bpm);
    const bool led = link.isEnabled() || clockInHash.load() != 0;
    if (liveSet.tempoGlideBars <= 0 || led || std::abs (bpm - liveSet.bpm) < 0.01)
    {
        setBpm (bpm);
        return;
    }
    // Over the bars at the average of the two tempos, so it takes about as long as it says.
    const double beats = liveSet.tempoGlideBars * liveSet.beatsPerBar;
    const double now = juce::Time::getMillisecondCounterHiRes();
    tempoGlide = { true, liveSet.bpm, bpm, now, beats * 60.0 / ((liveSet.bpm + bpm) * 0.5), now };
    tempoKnobHeld = false;
    bpmSlider.setValue (liveSet.bpm, juce::dontSendNotification);
    infoMessage = "Tempo gliding to " + bpmSlider.getTextFromValue (bpm) + " over " + juce::String (liveSet.tempoGlideBars)
                + (liveSet.tempoGlideBars == 1 ? " bar" : " bars") + " - type or drag the BPM to stop it";
}

void MainComponent::stepTempoGlide()
{
    if (! tempoGlide.active)
        return;
    const double now = juce::Time::getMillisecondCounterHiRes();
    const double f = (now - tempoGlide.startMs) / juce::jmax (1.0, tempoGlide.seconds * 1000.0);
    // A step each beat at most (and not faster than playing loops can be re-stretched): each step
    // moves the beat grid, synced delays and clock on, and loops that follow the tempo are
    // stretched to it straight away rather than once it settles.
    if (f < 1.0 && now - tempoGlide.lastStepMs < juce::jmax (60000.0 / juce::jmax (20.0, liveSet.bpm), 750.0))
        return;
    tempoGlide.lastStepMs = now;
    const bool last = f >= 1.0;
    const double bpm = last ? tempoGlide.to : std::round (tempoGlide.from + (tempoGlide.to - tempoGlide.from) * f);   // whole BPMs on the way
    {
        const juce::ScopedValueSetter<bool> stepping (glideStepping, true);
        setBpm (bpm);
    }
    ++retempoGeneration;   // now, not after the usual pause (that one's dropped)
    retempoPlaying();
    if (last)
    {
        tempoGlide.active = false;
        infoMessage = "Tempo: " + bpmSlider.getTextFromValue (liveSet.bpm) + " BPM";
    }
}

void MainComponent::applyTempoKnob (int controllerValue)
{
    // A knob covers 60 to 187 BPM, a whole BPM per step. Like the faders it picks up (soft
    // takeover): it moves the tempo once it's turned to the tempo shown, so it never jumps.
    const double bpm = 60.0 + juce::jlimit (0, 127, controllerValue);
    if (! tempoKnobHeld)
    {
        if (std::abs (bpm - liveSet.bpm) > 1.0)
        {
            infoMessage = "Tempo knob is at " + juce::String ((int) bpm) + " - turn it to "
                        + bpmSlider.getTextFromValue (liveSet.bpm) + " to pick up the tempo";
            return;
        }
        tempoKnobHeld = true;
    }
    if (std::abs (bpm - liveSet.bpm) >= 0.01)
    {
        const juce::ScopedValueSetter<bool> turning (tempoKnobTurning, true);
        setBpm (bpm);
    }
}

void MainComponent::showTempoMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Tempo: " + bpmSlider.getTextFromValue (liveSet.bpm) + " BPM"
                        + (tempoGlide.active ? " (gliding to " + bpmSlider.getTextFromValue (tempoGlide.to) + ")" : juce::String()));
    juce::PopupMenu glide;
    const int bars[] = { 0, 1, 2, 4, 8, 16 };
    for (int k = 0; k < (int) std::size (bars); ++k)
    {
        const double seconds = bars[k] * liveSet.beatsPerBar * 60.0 / juce::jmax (20.0, liveSet.bpm);
        glide.addItem (10 + k, (bars[k] == 0 ? juce::String ("At once")
                                             : juce::String (bars[k]) + (bars[k] == 1 ? " bar" : " bars")
                                                 + "  (" + (seconds < 10.0 ? juce::String (seconds, 1) : juce::String (juce::roundToInt (seconds))) + " s now)"),
                       true, liveSet.tempoGlideBars == bars[k]);
    }
    m.addSubMenu ("Typed tempos glide over" + juce::String (liveSet.tempoGlideBars > 0 ? ": " + juce::String (liveSet.tempoGlideBars)
                                                                                         + (liveSet.tempoGlideBars == 1 ? " bar" : " bars")
                                                                                     : juce::String (": at once")), glide);
    m.addItem (20, "Stop the glide here", tempoGlide.active);
    m.addSeparator();
    const auto binding = midiMap.get ("bpm");
    m.addSectionHeader ("MIDI: " + binding.describe());
    m.addItem (1, "Learn MIDI control (a knob: 60 to 187 BPM)");
    m.addItem (2, "Clear MIDI", binding.isValid());

    m.showMenuAsync (juce::PopupMenu::Options(), [this, bars] (int r)
    {
        if (r >= 10 && r < 10 + (int) std::size (bars))
        {
            liveSet.tempoGlideBars = bars[r - 10];
            infoMessage = liveSet.tempoGlideBars == 0 ? juce::String ("Typed tempos now change at once")
                        : "Typed tempos now glide there over " + juce::String (liveSet.tempoGlideBars)
                              + (liveSet.tempoGlideBars == 1 ? " bar" : " bars");
            saveSession();
        }
        if (r == 20)
        {
            tempoGlide.active = false;
            infoMessage = "Tempo stays at " + bpmSlider.getTextFromValue (liveSet.bpm) + " BPM";
        }
        if (r == 1) { learnTarget = "bpm"; learnLabel = "Tempo"; infoMessage = "Turn a knob on your controller to use it for the tempo"; }
        if (r == 2) { midiMap.clear ("bpm"); saveMidiMap(); }
        repaint();
    });
}

void MainComponent::tapTempo()
{
    const double now = juce::Time::getMillisecondCounterHiRes();

    // A long pause starts a fresh count.
    if (! tapTimes.empty() && now - tapTimes.back() > 2000.0)
        tapTimes.clear();

    tapTimes.push_back (now);
    if (tapTimes.size() > 6)
        tapTimes.erase (tapTimes.begin());

    // The latest tap is a beat 1, so the beat lights line up with the taps.
    beatAnchor = LoopPlayer::blockClock.load();

    if (tapTimes.size() >= 2)
    {
        const double averageMs = (tapTimes.back() - tapTimes.front()) / (double) (tapTimes.size() - 1);
        setBpm (std::round (60000.0 / averageMs));   // tapping is only ever this accurate
    }
}

double MainComponent::currentBeatPosition (bool& recording) const
{
    const auto state = looper.getState();
    const bool taking = state == Looper::State::recording || state == Looper::State::finishing;
    recording = taking || state == Looper::State::waiting;   // the count-in shows red too

    // While recording, beats count from where the performer played the first note
    // (the input reaches the looper a round trip after the sound they played along to).
    const double samplesPerBeat = 60.0 / liveSet.bpm * currentSampleRate;
    const auto from = taking ? looper.getTakeStart() - roundTripLatency : beatAnchor;
    return (double) juce::jmax ((juce::int64) 0, LoopPlayer::blockClock.load() - from) / samplesPerBeat;
}

void MainComponent::setZoom (float scale)
{
    scale = juce::jlimit (0.6f, 1.6f, std::round (scale * 10.0f) / 10.0f);
    juce::Desktop::getInstance().setGlobalScaleFactor (scale);
    settings.getUserSettings()->setValue ("uiScale", (double) scale);
    infoMessage = "Zoom " + juce::String (juce::roundToInt (scale * 100.0f)) + "%";
    repaint();
}

void MainComponent::newSet()
{
    confirmLeavingSet ([this]
    {
        stopAll (1.0);
        liveSet.file = juce::File();
        loadSet (*LiveSet::makeDefault().toXml ({}), {});
        updateFireLights();
    });
}

void MainComponent::openSet()
{
    // Start where the sets are: beside this set, else beside the last one opened, else Music\Airloom Sets.
    // (With no folder given, Windows opened wherever it was last - often Downloads.)
    juce::File startDir;
    if (liveSet.file.existsAsFile())
        startDir = liveSet.getFolder().getParentDirectory();
    for (const auto& path : recentSets())
        if (startDir == juce::File() && juce::File (path).existsAsFile())
            startDir = juce::File (path).getParentDirectory().getParentDirectory();
    if (startDir == juce::File() || ! startDir.isDirectory())
    {
        const auto music = juce::File::getSpecialLocation (juce::File::userMusicDirectory);
        startDir = music.getChildFile ("Airloom Sets").isDirectory() ? music.getChildFile ("Airloom Sets") : music;
    }

    fileChooser = std::make_unique<juce::FileChooser> ("Open a set (or a set packed into one file)",
                                                       startDir, LiveSet::openPattern());

    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (file.existsAsFile())
                                      openSetFile (file);
                              });
}

void MainComponent::openFromCommandLine (const juce::String& commandLine)
{
    if (commandLine.contains ("--get-instruments"))   // Airloom's setup: "Get free instruments" was ticked
    {
        showFreeInstruments (true);
        return;
    }
    const juce::File file (commandLine.trim().unquoted());
    if (commandLine.trim().isNotEmpty() && juce::File::isAbsolutePath (commandLine.trim().unquoted()) && file.existsAsFile()
        && (LiveSet::isSetFile (file) || LiveSet::isPackFile (file)))
    {
        openSetFile (file);
        if (AppFolder::devChop() && ! liveSet.rows.empty() && ! liveSet.rows.front().slots.empty())
            juce::Timer::callAfterDelay (1500, [safe = juce::Component::SafePointer<MainComponent> (this)]
            {
                if (auto* self = safe.getComponent())
                {
                    self->chopToPads (0, 0, true, 16);
                    self->autoChop (0, 0, Remix::boomBap);
                }
            });
        if (const int n = AppFolder::devCard(); n >= 0 && ! liveSet.rows.empty() && n < (int) liveSet.rows.front().slots.size())
            juce::Timer::callAfterDelay (19000, [safe = juce::Component::SafePointer<MainComponent> (this), n]
            {
                if (auto* self = safe.getComponent())
                {
                    // Snapshots of the card as a loop, a one-shot and an empty channel, for checking its layout.
                    auto st = self->channelPanelState (0, n);
                    auto snap = [&] (const ChannelPanel::State& state, const char* name)
                    {
                        ChannelPanel panel (state, Theme::rowColour (self->liveSet.rows.front().colour));
                        auto image = panel.createComponentSnapshot (panel.getLocalBounds());
                        juce::FileOutputStream out (AppFolder::overridden().getChildFile (name));
                        out.setPosition (0);
                        out.truncate();
                        juce::PNGImageFormat().writeImageToStream (image, out);
                    };
                    snap (st, "card-loop.png");
                    auto once = st; once.oneShot = true; once.follows = false;
                    snap (once, "card-oneshot.png");
                    ChannelPanel::State empty; empty.title = "Empty channel"; empty.canMoveLeft = true;
                    snap (empty, "card-empty.png");
                    {
                        PerformPanel perform (self->performState());
                        perform.setSize (PerformPanel::panelWidth, PerformPanel::panelHeight);
                        auto image = perform.createComponentSnapshot (perform.getLocalBounds());
                        juce::FileOutputStream out (AppFolder::overridden().getChildFile ("perform.png"));
                        out.setPosition (0);
                        out.truncate();
                        juce::PNGImageFormat().writeImageToStream (image, out);
                    }
                    // The group, input and instrument cards.
                    auto snapCard = [&] (std::function<MenuCard::Built()> build, std::vector<MenuCard::Tile> tiles,
                                         juce::Colour colour, const char* kind, const char* name)
                    {
                        MenuCard card (std::move (build), std::move (tiles), {}, colour, kind);
                        auto image = card.createComponentSnapshot (card.getLocalBounds());
                        juce::FileOutputStream out (AppFolder::overridden().getChildFile (name));
                        out.setPosition (0);
                        out.truncate();
                        juce::PNGImageFormat().writeImageToStream (image, out);
                    };
                    snapCard ([self] { return self->rowMenu (0); }, rowCardLayout(),
                              Theme::rowColour (self->liveSet.rows.front().colour), "GROUP", "card-group.png");
                    if (! self->liveSet.liveGroups.empty())
                        snapCard ([self] { return self->liveGroupMenu (0); }, liveGroupCardLayout(),
                                  self->liveGroupColour (self->liveSet.liveGroups.front().uid), "GROUP", "card-livegroup.png");
                    if (! self->liveSet.inputs.empty() && ! self->inputsView.inputStrips.isEmpty())
                        snapCard ([self] { return self->inputMenu (0); }, inputCardLayout(),
                                  self->liveGroupColour (self->liveSet.inputs.front().group), "INPUT", "card-input.png");
                    if (! self->liveSet.instruments.empty() && ! self->inputsView.instrumentStrips.isEmpty())
                        snapCard ([self] { return self->instrumentMenu (0); }, instrumentCardLayout(),
                                  self->liveGroupColour (self->liveSet.instruments.front().group), "INSTRUMENT", "card-instrument.png");
                    self->showChannelPanel (0, n);
                }
            });
    }
}

int MainComponent::countMissing() const
{
    int missing = 0;
    for (const auto& f : liveSet.allFiles())
        if (f != juce::File() && ! f.existsAsFile())
            ++missing;
    return missing;
}

int MainComponent::relinkMissing (const juce::Array<juce::File>& searchFolders)
{
    const auto moved = LiveSet::findMoved (liveSet.allFiles(), searchFolders,
                                           juce::File::getSpecialLocation (juce::File::userHomeDirectory));
    if (! moved.empty())
        liveSet.relocate (moved);
    return (int) moved.size();
}

void MainComponent::offerRestartAfterCrash()
{
    const auto uids = juce::StringArray::fromTokens (settings.getUserSettings()->getValue ("playingLoops"), ",", "");
    std::vector<std::pair<int, int>> loops;
    for (const auto& uid : uids)
    {
        int r = -1, s = -1;
        if (uid.isNotEmpty() && findSlotByUid (uid, r, s))
            loops.push_back ({ r, s });
    }
    if (loops.empty())
        return;

    askChoice ("Airloom closed unexpectedly",
               CrashLog::previousRunProblem().upToFirstOccurrenceOf (". Details", false, false) + ".\n\n"
                   + juce::String ((int) loops.size()) + (loops.size() == 1 ? " loop was" : " loops were") + " playing. Start "
                   + (loops.size() == 1 ? "it" : "them") + " again?",
               { "Start again", "Not now" },
               [this, loops] (int choice)
               {
                   if (choice != 1)
                       return;
                   for (const auto& [r, s] : loops)
                       if (r < (int) liveSet.rows.size() && s < (int) liveSet.rows[(size_t) r].slots.size()
                           && ! liveSet.rows[(size_t) r].slots[(size_t) s].playing)
                           playPressed (r, s);
               });
}

void MainComponent::cleanUpRecordings()
{
    // In use: this set, the recent sets, and anything the undo history or a load still names.
    auto used = liveSet.allFiles();
    for (const auto& path : recentSets())
    {
        const juce::File setFile (path);
        if (auto xml = setFile.existsAsFile() ? juce::XmlDocument::parse (setFile) : nullptr)
        {
            LiveSet other;
            other.loadFromXml (*xml, setFile.getParentDirectory());
            used.addArray (other.allFiles());
        }
    }
    juce::StringArray texts;
    for (const auto* stack : { &undoStack, &redoStack })
        for (const auto& state : *stack)
            texts.add (state.xml);
    for (const auto& [key, waiting] : pendingLoads)
        texts.add (key);

    const auto folder = recordingsFolder();
    const auto unused = LiveSet::unusedRecordings (folder, used, texts);
    if (unused.isEmpty())
    {
        infoMessage = "No unused recordings - nothing to clean up";
        repaint();
        return;
    }

    juce::int64 bytes = 0;
    for (const auto& f : unused)
        bytes += f.getSize();
    const auto size = bytes > 1024 * 1024 * 1024 ? juce::String ((double) bytes / (1024.0 * 1024.0 * 1024.0), 1) + " GB"
                                                 : juce::String (bytes / (1024 * 1024)) + " MB";

    askChoice ("Clean up recordings",
               juce::String (unused.size()) + (unused.size() == 1 ? " loop recording" : " loop recordings") + " (" + size
                   + ") aren't used by this set, your recent sets or undo - loops recorded but never kept, or removed since.\n\n"
                   "They go to the Recycle Bin, so they can still be brought back. Set recordings (REC SET) are kept.",
               { "Move to Recycle Bin", "Show the folder", "Cancel" },
               [this, unused, size, folder] (int choice)
               {
                   if (choice == 2)
                   {
                       folder.revealToUser();
                       return;
                   }
                   if (choice != 1)
                       return;
                   int moved = 0;
                   for (const auto& f : unused)
                       if (f.moveToTrash())
                           ++moved;
                   if (moved == unused.size())
                       infoMessage = juce::String (moved) + (moved == 1 ? " recording" : " recordings") + " (" + size + ") moved to the Recycle Bin";
                   else
                       errorMessage = juce::String (moved) + " of " + juce::String (unused.size()) + " recordings moved to the Recycle Bin - "
                                    + "the rest couldn't be (in use by another program?)";
                   repaint();
               });
}

void MainComponent::findMissingSamples()
{
    fileChooser = std::make_unique<juce::FileChooser> ("Find missing samples: pick a folder they're in (subfolders are searched too)",
                                                       juce::File::getSpecialLocation (juce::File::userHomeDirectory));
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [this] (const juce::FileChooser& fc)
                              {
                                  const auto folder = fc.getResult();
                                  if (! folder.isDirectory())
                                      return;
                                  const int found = relinkMissing ({ folder });
                                  if (found > 0)
                                  {
                                      rebuildRows();
                                      preloadAll();
                                      saveSession();
                                  }
                                  const int left = countMissing();
                                  if (found == 0)
                                      errorMessage = "None of the missing samples are in " + folder.getFileName();
                                  else
                                      infoMessage = "Found " + juce::String (found) + (found == 1 ? " sample" : " samples")
                                                  + (left > 0 ? " - " + juce::String (left) + " still missing" : " - all there now");
                                  repaint();
                              });
}

void MainComponent::checkForUpdates (bool askedFor)
{
    settings.getUserSettings()->setValue ("lastUpdateCheck", juce::Time::currentTimeMillis());
    juce::Component::SafePointer<MainComponent> safe (this);
    juce::Thread::launch ([safe, askedFor]
    {
        const auto json = UpdateCheck::fetchTags();
        juce::MessageManager::callAsync ([safe, json, askedFor]
        {
            if (auto* self = safe.getComponent())
                self->updateFound (json, askedFor);
        });
    });
}

void MainComponent::updateFound (const juce::String& tagsJson, bool askedFor)
{
    const auto current = juce::JUCEApplication::getInstance()->getApplicationVersion();
    const auto latest = UpdateCheck::latestVersion (tagsJson);
    juce::String said;

    if (latest.isEmpty())
    {
        said = "Couldn't reach GitHub to check for updates - is the computer online?";
        if (askedFor)
            errorMessage = said;
    }
    else if (UpdateCheck::isNewer (latest, current))
    {
        newerVersion = latest;
        updateButton.setButtonText ("UPDATE " + latest);
        updateButton.setVisible (true);
        resized();
        said = "Airloom " + latest + " is available - press UPDATE at the top to get it";
        infoMessage = said;
    }
    else
    {
        said = "Airloom " + current + " is the latest version";
        if (askedFor)
            infoMessage = said;
    }

    if (auto* panel = openSettings.getComponent())
        panel->updates.status.setText (said, juce::dontSendNotification);
    repaint();
}

void MainComponent::openSetFile (const juce::File& file)
{
    confirmLeavingSet ([this, file]
    {
        if (LiveSet::isPackFile (file))
            openPack (file);
        else
            openSetNow (file);
    });
}

void MainComponent::openSetNow (const juce::File& file)
{
    auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr || ! xml->hasTagName ("LiveRigSet"))
    {
        errorMessage = file.getFileName() + " is not an Airloom set";
        repaint();
        return;
    }

    stopAll (1.0);
    liveSet.file = file;
    loadSet (*xml, file.getParentDirectory());
    addRecentSet (file);
}

void MainComponent::saveSet (bool asNewFolder)
{
    auto saveInto = [this] (const juce::File& folder)
    {
        int external = 0;
        for (auto& f : liveSet.allFiles())
            if (f.existsAsFile() && ! f.isAChildOf (folder))
                ++external;

        if (external == 0)
        {
            saveSetTo (folder, false);
            return;
        }

        askChoice ("Save set",
                   juce::String (external) + (external == 1 ? " file" : " files") + " will be gathered into\n"
                       + folder.getFullPathName() + "\n\nCopy them (the originals stay where they are), or move them?",
                   { "Copy files", "Move files", "Cancel" },
                   [this, folder] (int r)
                   {
                       if (r == 1) saveSetTo (folder, false);
                       if (r == 2) saveSetTo (folder, true);
                   });
    };

    if (! asNewFolder && liveSet.file.existsAsFile())
    {
        saveInto (liveSet.getFolder());
        return;
    }

    const auto startDir = liveSet.file.existsAsFile() ? liveSet.getFolder().getParentDirectory()
                                                      : juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    fileChooser = std::make_unique<juce::FileChooser> ("Name the new set folder",
                                                       startDir.getChildFile (liveSet.file.existsAsFile() ? liveSet.getName() + " copy"
                                                                                                          : "My Set"));

    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                              [saveInto] (const juce::FileChooser& fc)
                              {
                                  const auto chosen = fc.getResult();
                                  if (chosen != juce::File())
                                      saveInto (chosen.getParentDirectory().getChildFile (chosen.getFileNameWithoutExtension()));
                              });
}

void MainComponent::saveSetTo (const juce::File& folder, bool moveFiles)
{
    if (! folder.createDirectory())
    {
        errorMessage = "Could not create " + folder.getFullPathName();
        repaint();
        return;
    }

    captureInstrumentStates();

    // One subfolder per row, plus Samples for anything not on a channel.
    std::map<juce::String, juce::File> moved;
    juce::StringArray failed;

    auto place = [&] (const juce::File& f, const juce::File& destFolder)
    {
        if (! f.existsAsFile() || f.isAChildOf (folder) || moved.count (f.getFullPathName()) > 0)
            return;

        destFolder.createDirectory();
        const auto dest = destFolder.getNonexistentChildFile (f.getFileNameWithoutExtension(), f.getFileExtension(), true);

        if (moveFiles ? f.moveFileTo (dest) : f.copyFileTo (dest))
            moved[f.getFullPathName()] = dest;
        else
            failed.add (f.getFileName());
    };

    for (auto& r : liveSet.rows)
        for (auto& s : r.slots)
            place (s.file, folder.getChildFile (juce::File::createLegalFileName (r.name)));

    for (auto& f : liveSet.pool)
        place (f, folder.getChildFile ("Samples"));

    liveSet.relocate (moved);

    // Loaded clips stay valid; just file them (and their smoothed versions) under the new paths.
    for (auto& [from, to] : moved)
    {
        std::vector<juce::String> keys;
        for (auto& [key, clip] : clipCache)
            if (key == from || key.startsWith (from + "|"))
                keys.push_back (key);

        for (auto& key : keys)
        {
            auto node = clipCache.extract (key);
            clipCache[to.getFullPathName() + key.substring (from.length())] = node.mapped();
        }
    }

    liveSet.file = folder.getChildFile (juce::File::createLegalFileName (folder.getFileName()) + LiveSet::fileExtension);

    saver.finish();   // nothing older may land on top of this
    if (! liveSet.toXml (folder)->writeTo (liveSet.file))
    {
        errorMessage = "Could not write " + liveSet.file.getFullPathName();
    }
    else
    {
        errorMessage = failed.isEmpty() ? juce::String()
                                        : "Could not " + juce::String (moveFiles ? "move" : "copy") + ": " + failed.joinIntoString (", ");
        addRecentSet (liveSet.file);
        infoMessage = "Saved " + liveSet.getName()
                    + (moved.empty() ? juce::String()
                                     : " - " + juce::String ((int) moved.size()) + (moveFiles ? " files moved" : " files copied"))
                    + " into " + folder.getFullPathName();
    }

    pool.setFiles (liveSet.pool);
    saveSession();
    repaint();
}

void MainComponent::exportPack()
{
    const auto name = liveSet.file.existsAsFile() ? liveSet.getName() : juce::String ("My Set");
    fileChooser = std::make_unique<juce::FileChooser> ("Export the set and its samples as one file",
                                                       juce::File::getSpecialLocation (juce::File::userDesktopDirectory)
                                                           .getChildFile (name + LiveSet::packExtension),
                                                       juce::String ("*") + LiveSet::packExtension);

    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
                              [this] (const juce::FileChooser& fc)
                              {
                                  if (const auto chosen = fc.getResult(); chosen != juce::File())
                                      writePack (chosen.withFileExtension (LiveSet::packExtension));
                              });
}

void MainComponent::writePack (const juce::File& target)
{
    captureInstrumentStates();

    // Lay the pack out like a saved set folder: one folder per group, Samples for the
    // rest. Each sample gets a unique path inside the pack; nothing is copied yet.
    const auto setName = juce::File::createLegalFileName (target.getFileNameWithoutExtension());
    const auto staging = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LiveRigPack-" + juce::Uuid().toDashedString());
    staging.createDirectory();   // only so paths can be written relative to it

    std::map<juce::String, juce::File> placed;          // original path -> where it sits in the pack
    std::vector<std::pair<juce::File, juce::String>> entries;
    std::set<juce::String> used;
    int missing = 0;

    auto place = [&] (const juce::File& f, const juce::String& folder)
    {
        if (f == juce::File() || placed.count (f.getFullPathName()) > 0)
            return;
        if (! f.existsAsFile())
        {
            ++missing;
            return;
        }

        auto name = f.getFileName();
        for (int n = 2; used.count ((folder + "/" + name).toLowerCase()) > 0; ++n)
            name = f.getFileNameWithoutExtension() + " (" + juce::String (n) + ")" + f.getFileExtension();

        const auto path = folder + "/" + name;
        used.insert (path.toLowerCase());
        placed[f.getFullPathName()] = staging.getChildFile (path);
        entries.push_back ({ f, setName + "/" + path });
    };

    for (auto& r : liveSet.rows)
        for (auto& s : r.slots)
            place (s.file, juce::File::createLegalFileName (r.name));
    for (auto& f : liveSet.pool)
        place (f, "Samples");

    LiveSet packed = liveSet;
    packed.relocate (placed);
    const auto xmlText = packed.toXml (staging)->toString();
    staging.deleteRecursively();

    // Plug-ins can't travel in the pack (they need installing, often with a licence), so
    // list what this set uses, to install on the other computer.
    juce::StringArray needed;
    auto note = [&needed] (const juce::String& pluginXml, const juce::String& usedFor)
    {
        juce::PluginDescription d;
        if (auto xml = juce::parseXML (pluginXml); xml != nullptr && d.loadFromXml (*xml))
            needed.addIfNotAlreadyThere (d.name + "  by " + d.manufacturerName
                                         + (d.version.isNotEmpty() ? "  (version " + d.version + ")" : juce::String())
                                         + "  -  " + usedFor);
    };
    for (auto& inst : liveSet.instruments)
        note (inst.pluginXml, "instrument");
    for (auto& in : liveSet.inputs)
        note (in.insertXml, "effect on " + in.name);
    for (auto& r : liveSet.rows)
        note (r.insert.xml, "effect on " + r.name);
    note (liveSet.masterInsert.xml, "effect on the master");

    const auto pluginNote = needed.isEmpty()
        ? juce::String ("This set doesn't use any plug-ins.\n")
        : "Install these plug-ins on the other computer (from their makers, with your licence where needed).\n"
          "Their settings are saved in the set and come back once they're installed.\n\n"
              + needed.joinIntoString ("\n") + "\n";

    packProgress = std::make_shared<std::atomic<double>> (0.0);
    infoMessage = "Exporting " + juce::String ((int) entries.size()) + " samples...";
    repaint();

    juce::Component::SafePointer<MainComponent> safe (this);
    auto progress = packProgress;

    loader.addJob ([safe, progress, target, entries, xmlText, pluginNote, setName, missing]
    {
        juce::ZipFile::Builder zip;
        for (auto& [file, path] : entries)
            zip.addFile (file, 0, path);   // audio barely compresses; storing is quick
        zip.addEntry (new juce::MemoryInputStream (xmlText.toRawUTF8(), xmlText.getNumBytesAsUTF8(), true), 6,
                      setName + "/" + setName + LiveSet::fileExtension, juce::Time::getCurrentTime());
        zip.addEntry (new juce::MemoryInputStream (pluginNote.toRawUTF8(), pluginNote.getNumBytesAsUTF8(), true), 6,
                      setName + "/Plug-ins needed.txt", juce::Time::getCurrentTime());

        // Write beside the target first, so a half-written pack never replaces a good one.
        const auto temp = target.getSiblingFile (target.getFileName() + ".part");
        bool ok = false;
        {
            juce::FileOutputStream out (temp);
            if (out.openedOk())
            {
                out.truncate();
                double fraction = 0.0;
                ok = zip.writeToStream (out, &fraction);
                progress->store (1.0);
            }
        }
        ok = ok && temp.moveFileTo (target);
        if (! ok)
            temp.deleteFile();

        const auto size = target.getSize();
        juce::MessageManager::callAsync ([safe, ok, target, missing, size, count = (int) entries.size()]
        {
            if (auto* self = safe.getComponent())
            {
                self->packProgress = nullptr;
                if (ok)
                {
                    self->infoMessage = "Exported " + juce::String (count) + " samples to " + target.getFileName()
                                      + " (" + juce::File::descriptionOfSizeInBytes (size) + ")"
                                      + (missing > 0 ? " - " + juce::String (missing) + " missing samples left out" : juce::String())
                                      + ". Plug-ins themselves must be installed on the other computer.";
                    target.revealToUser();
                }
                else
                {
                    self->errorMessage = "Couldn't write " + target.getFullPathName();
                }
                self->repaint();
            }
        });
    });
}

// The set file inside an unpacked pack's folder (not one of its dated backups).
static juce::File findUnpackedSetFile (const juce::File& folder)
{
    juce::File found;
    for (auto& f : folder.findChildFiles (juce::File::findFiles, true, "*"))
        if (LiveSet::isSetFile (f) && f.getParentDirectory().getFileName() != "Backups")
            found = f;
    return found;
}

void MainComponent::openPack (const juce::File& pack)
{
    // Opened before? Each opening used to unpack another copy ("name(2)", "name(3)"...), splitting
    // the work between them. Offer the most recently saved copy instead.
    const auto base = pack.getFileNameWithoutExtension();
    const auto sets = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Airloom Sets");
    juce::File newest, newestFolder;
    int copies = 0;
    for (auto& folder : sets.findChildFiles (juce::File::findDirectories, false, "*"))
    {
        const auto name = folder.getFileName();
        const bool sameName = name.equalsIgnoreCase (base)
                           || (name.startsWithIgnoreCase (base + "(") && name.endsWith (")")
                               && name.substring (base.length() + 1, name.length() - 1).containsOnly ("0123456789"))
                           || (name.startsWithIgnoreCase (base + " (") && name.endsWith (")")
                               && name.substring (base.length() + 2, name.length() - 1).containsOnly ("0123456789"));
        if (! sameName)
            continue;
        const auto setFile = findUnpackedSetFile (folder);
        if (! setFile.existsAsFile())
            continue;
        ++copies;
        if (! newest.existsAsFile() || setFile.getLastModificationTime() > newest.getLastModificationTime())
        {
            newest = setFile;
            newestFolder = folder;
        }
    }

    if (! newest.existsAsFile())
    {
        unpackPack (pack);
        return;
    }

    const auto saved = newest.getLastModificationTime();
    // The unpack folder was made when the copy was unpacked; a pack written after that was re-made.
    const bool packIsNewer = pack.getLastModificationTime() > newestFolder.getCreationTime();
    juce::String message;
    message << "You've unpacked " << pack.getFileName() << " before"
            << (copies > 1 ? " (" + juce::String (copies) + " copies; this is the newest)" : juce::String()) << ":\n\n"
            << newest.getParentDirectory().getFullPathName() << "\n"
            << "last saved " << saved.formatted ("%#d %b %Y, %#I:%M %p") << "\n\n"
            << (packIsNewer ? "The pack is newer than that copy, so it may hold changes the copy doesn't.\n\n" : "")
            << "Open that copy to carry on where you left off, or unpack a fresh one from the pack?";

    const juce::StringArray buttons = packIsNewer
        ? juce::StringArray { "Unpack a fresh copy", "Open my copy", "Cancel" }
        : juce::StringArray { "Open my copy", "Unpack a fresh copy", "Cancel" };
    askChoice ("Already unpacked", message, buttons, [this, pack, newest, packIsNewer] (int r)
    {
        if (r == 0)
            return;
        const bool fresh = (r == 1) == packIsNewer;
        if (fresh)
        {
            unpackPack (pack);
        }
        else
        {
            openSetNow (newest);
            infoMessage = "Opened your copy in " + newest.getParentDirectory().getFullPathName();
            repaint();
        }
    });
}

void MainComponent::unpackPack (const juce::File& pack)
{
    // Unpack into Music\Airloom Sets\<name>, never over an existing folder.
    const auto destination = juce::File::getSpecialLocation (juce::File::userMusicDirectory)
                                 .getChildFile ("Airloom Sets")
                                 .getChildFile (pack.getFileNameWithoutExtension())
                                 .getNonexistentSibling (true);
    destination.createDirectory();

    packProgress = std::make_shared<std::atomic<double>> (0.0);
    infoMessage = "Unpacking " + pack.getFileName() + "...";
    repaint();

    juce::Component::SafePointer<MainComponent> safe (this);
    loader.addJob ([safe, pack, destination]
    {
        juce::ZipFile zip (pack);
        const bool ok = zip.getNumEntries() > 0 && zip.uncompressTo (destination, true).wasOk();

        // The set file is the .airloom (or older .liverig) inside, in a folder named after the set.
        const auto setFile = ok ? findUnpackedSetFile (destination) : juce::File();

        juce::MessageManager::callAsync ([safe, ok, setFile, destination, pack]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;

            self->packProgress = nullptr;
            auto xml = setFile.existsAsFile() ? juce::XmlDocument::parse (setFile) : nullptr;

            if (! ok || xml == nullptr || ! xml->hasTagName ("LiveRigSet"))
            {
                self->errorMessage = pack.getFileName() + " isn't an Airloom pack (or couldn't be unpacked)";
                self->repaint();
                return;
            }

            self->stopAll (1.0);
            self->liveSet.file = setFile;
            self->loadSet (*xml, setFile.getParentDirectory());
            self->addRecentSet (setFile);   // so next time it opens from the list, not the pack
            self->infoMessage = "Opened " + self->liveSet.getName() + " - unpacked into " + setFile.getParentDirectory().getFullPathName();
            self->repaint();
        });
    });
}

void MainComponent::loadSet (const juce::XmlElement& xml, const juce::File& baseFolder)
{
    restoring = true;
    errorMessage.clear();
    infoMessage.clear();

    for (auto& e : engines)
        e->stopAll (0.5);

    // Unload the previous set's group and master plug-ins.
    ++insertGeneration;
    insertWindows.clear();
    masterInsert.setPlugin (nullptr);
    for (auto& e : engines)
        e->getInsert().setPlugin (nullptr);

    // Unload the previous set's instruments; any loads still in flight are ignored.
    closePianoRolls();
    ++instrumentGeneration;
    ++inputGeneration;
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
    {
        closeEditor (i);
        instrumentEngines[(size_t) i]->takePlugin();
        instrumentEngines[(size_t) i]->releaseAllNotes();
        instrumentLoading[(size_t) i] = false;
    }
    for (int i = 0; i < LiveSet::maxInputs; ++i)
    {
        inputPluginWindows[(size_t) i].reset();
        inputEngines[(size_t) i]->setInsert (nullptr);
    }

    const auto file = liveSet.file;
    liveSet.loadFromXml (xml, baseFolder);
    liveSet.file = file;
    applySetMidi();

    for (size_t i = 0; i < liveSet.rows.size(); ++i)
        liveSet.rows[i].engine = (int) i;

    masterStrip.fader.setValue (liveSet.masterDb);
    masterTarget = dbToGain (liveSet.masterDb);
    fadeTimeSlider.setValue (liveSet.fadeSeconds);
    loopStartBox.setSelectedId ((int) liveSet.loopStart + 1, juce::dontSendNotification);
    bpmSlider.setValue (liveSet.bpm, juce::dontSendNotification);
    looperBar.lengthBox.setSelectedId ((int) liveSet.loopLength + 1, juce::dontSendNotification);
    looperBar.firstNoteButton.setToggleState (liveSet.recordOnFirstNote, juce::dontSendNotification);
    looper.stopOverdub();
    dubTargetId = overdubSlotId = -1;
    activeScene = -1;
    sceneGlides.clear();
    firstLoopLength = 0;
    FxChain::tempoBpm = liveSet.bpm;
    applyTimeSignature();
    pool.setFiles (liveSet.pool);

    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
    {
        applyInput (i);

        juce::PluginDescription description;
        const auto& in = liveSet.inputs[(size_t) i];
        if (auto pluginXml = juce::parseXML (in.insertXml); pluginXml != nullptr && description.loadFromXml (*pluginXml))
            loadInputPlugin (i, description, in.insertState);
    }

    updateSourceStrips();
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        applyInstrument (i);

        juce::PluginDescription description;
        if (auto pluginXml = juce::parseXML (liveSet.instruments[(size_t) i].pluginXml); pluginXml != nullptr && description.loadFromXml (*pluginXml))
            loadInstrumentPlugin (i, description, liveSet.instruments[(size_t) i].state);
    }

    refreshKeyButtons();
    spaceReverb.setSettings (liveSet.space);
    auto loadSlot = [this] (const juce::String& key, const LiveSet::PluginSlot& slot)
    {
        juce::PluginDescription description;
        if (auto pluginXml = juce::parseXML (slot.xml); pluginXml != nullptr && description.loadFromXml (*pluginXml))
            loadInsertPlugin (key, description, slot.state);
    };
    for (auto& r : liveSet.rows)
        loadSlot ("grp." + r.uid, r.insert);
    loadSlot ("master", liveSet.masterInsert);

    // Samples not where the set says (e.g. opened on another computer): look for them first.
    const int relinked = countMissing() > 0 ? relinkMissing ({ liveSet.getFolder() }) : 0;

    rebuildLiveGroups();
    rebuildRows();

    if (const int missing = countMissing(); missing > 0)
        errorMessage = juce::String (missing) + (missing == 1 ? " sample in this set wasn't" : " samples in this set weren't")
                     + " found" + (relinked > 0 ? " (" + juce::String (relinked) + " others were, in new places)" : juce::String())
                     + " - Set > Find missing samples to show Airloom where they are";
    else if (relinked > 0)
        infoMessage = juce::String (relinked) + (relinked == 1 ? " sample was" : " samples were") + " found in a new place and relinked";

    restoring = false;
    checkInputChannels();
    undoStack.clear();
    redoStack.clear();
    committed = {};
    saveSession();
    preloadAll();
    repaint();
}

void MainComponent::saveSession()
{
    if (restoring)
        return;

    // Only noted here: this runs for every step of a knob, and writing a set with plug-ins in it takes
    // long enough (22 ms for 2 MB) that steps would queue up. The timer does the work once changes settle.
    undoCheckPending = true;
    if (quietSaves > 0 || applyingUndo)
        undoCheckQuiet = true;

    sessionDirty = true;
    setFileDirty = true;
    lastChangeMs = juce::Time::getMillisecondCounter();
}

void MainComponent::recordUndoPoint()
{
    // An edit (not just playing) keeps the set as it was before it. Edits in quick succession
    // (a knob being turned) are one step.
    const auto xml = liveSet.toXml (liveSet.getFolder());
    const UndoState now { xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader()), LiveSet::editText (*xml) };

    if (committed.xml.isNotEmpty() && now.edit != committed.edit && ! undoCheckQuiet)
    {
        const auto ms = juce::Time::getMillisecondCounter();
        if (undoStack.empty() || ms - lastUndoPushMs > undoMergeMs)
        {
            undoStack.push_back (committed);
            if ((int) undoStack.size() > undoLimit)
                undoStack.erase (undoStack.begin());
        }
        lastUndoPushMs = ms;
        redoStack.clear();
    }

    committed = now;
    undoCheckPending = undoCheckQuiet = false;
}

void MainComponent::updateNotifications()
{
    // Confirmations and errors set anywhere become cards (and leave the status line to hints).
    if (errorMessage.isNotEmpty())
    {
        toasts.post (errorMessage, ToastStack::Kind::error);
        errorMessage.clear();
        repaint (messageArea);
    }
    if (infoMessage.isNotEmpty())
    {
        toasts.post (infoMessage, ToastStack::Kind::info);
        infoMessage.clear();
        repaint (messageArea);
    }

    // What's busy: samples loading, an instrument loading, a pack being written or opened.
    juce::String busy;
    if (packProgress != nullptr)
        busy = "Packing the set  " + juce::String (juce::roundToInt (packProgress->load() * 100.0)) + "%";
    else if (std::any_of (instrumentLoading.begin(), instrumentLoading.end(), [] (bool b) { return b; }))
        busy = "Loading an instrument...";
    else if (! pendingLoads.empty())
        busy = "Loading " + juce::String ((int) pendingLoads.size()) + ((int) pendingLoads.size() == 1 ? " sample..." : " samples...");

    if (busy != busyText || busy.isNotEmpty())
    {
        busyText = busy;
        repaint (busyArea);
    }
}

void MainComponent::undo()
{
    if (undoCheckPending)
        recordUndoPoint();

    if (undoStack.empty())
    {
        infoMessage = "Nothing to undo";
        repaint();
        return;
    }
    auto back = undoStack.back();
    undoStack.pop_back();
    redoStack.push_back (committed);
    restoreEdit (back.xml);
    infoMessage = "Undone" + juce::String (undoStack.empty() ? "" : "   (Ctrl Z for more, Ctrl Y to redo)");
    repaint();
}

void MainComponent::redo()
{
    if (undoCheckPending)
        recordUndoPoint();

    if (redoStack.empty())
    {
        infoMessage = "Nothing to redo";
        repaint();
        return;
    }
    auto forward = redoStack.back();
    redoStack.pop_back();
    undoStack.push_back (committed);
    restoreEdit (forward.xml);
    infoMessage = "Redone";
    repaint();
}

void MainComponent::restoreEdit (const juce::String& xmlText)
{
    auto xml = juce::parseXML (xmlText);
    if (xml == nullptr)
        return;

    const juce::ScopedValueSetter<bool> undoing (applyingUndo, true);
    if (looper.getState() == Looper::State::overdubbing)
        stopOverdubbing();

    LiveSet target;
    target.loadFromXml (*xml, liveSet.getFolder());

    auto findCurrentSlot = [this] (const juce::String& uid) -> std::pair<Row*, Slot*>
    {
        for (auto& r : liveSet.rows)
            for (auto& s : r.slots)
                if (s.uid == uid)
                    return { &r, &s };
        return { nullptr, nullptr };
    };

    // Channels and groups the undo takes away go quiet; their effects slots are freed.
    std::set<juce::String> targetSlots, targetRows;
    for (const auto& r : target.rows)
    {
        targetRows.insert (r.uid);
        for (const auto& s : r.slots)
            targetSlots.insert (s.uid);
    }
    for (auto& r : liveSet.rows)
    {
        if (targetRows.count (r.uid) == 0)
        {
            auto& engine = engineFor (r);
            engine.stopAll (0.3);
            engine.getFx().setSettings ({});
            insertWindows.erase ("grp." + r.uid);
            engine.getInsert().setPlugin (nullptr);
            continue;
        }
        for (auto& s : r.slots)
            if (targetSlots.count (s.uid) == 0)
            {
                if (s.playing)
                    engineFor (r).stopLoop (s.id, 0.3);
                engineFor (r).setOwnerFx (s.id, {});
            }
    }

    // What stays keeps how it's playing: its engine, loop, timing, and the faders and mutes as they are now.
    std::set<int> usedEngines;
    for (auto& r : target.rows)
        for (const auto& cur : liveSet.rows)
            if (cur.uid == r.uid)
            {
                r.engine = cur.engine;
                r.faderDb = cur.faderDb;
                r.muted = cur.muted;
                usedEngines.insert (cur.engine);
            }
    for (auto& r : target.rows)
        if (r.engine < 0)
            for (int e = 0; e < (int) engines.size(); ++e)
                if (usedEngines.count (e) == 0) { r.engine = e; usedEngines.insert (e); break; }
    target.rows.erase (std::remove_if (target.rows.begin(), target.rows.end(), [] (const Row& r) { return r.engine < 0; }),
                       target.rows.end());

    std::vector<std::pair<juce::String, juce::String>> reshaped;   // playing channels whose sound changes: uid, old clip key
    for (auto& r : target.rows)
        for (auto& s : r.slots)
        {
            auto [curRow, cur] = findCurrentSlot (s.uid);
            if (cur == nullptr)
                continue;

            const bool sameSound = cur->file == s.file;
            s.volumeDb = cur->volumeDb;
            s.id = cur->id;

            if (cur->playing && sameSound && curRow->engine == r.engine)
            {
                s.playing = true;
                s.anchor = cur->anchor;
                s.loading = cur->loading;
                if (clipKey (*cur) == clipKey (s))
                {
                    s.liveClip = cur->liveClip;
                    s.undoClip = cur->undoClip;
                }
                else
                {
                    reshaped.push_back ({ s.uid, clipKey (*cur) });
                }
            }
            else if (cur->playing)
            {
                engineFor (*curRow).stopLoop (cur->id, 0.3);   // moved to another group, or a different sample now
                engineFor (*curRow).setOwnerFx (cur->id, {});
            }
            else if (curRow->engine != r.engine)
            {
                engineFor (*curRow).setOwnerFx (cur->id, {});
            }

            if (! s.fx.isActive())
                engineFor (r).setOwnerFx (s.id, {});
        }

    // Live groups keep their faders and mutes; inputs and instruments their settings unless the
    // undo goes back past one being added or removed (that isn't undone).
    for (auto& lg : target.liveGroups)
        for (const auto& cur : liveSet.liveGroups)
            if (cur.uid == lg.uid)
            {
                lg.faderDb = cur.faderDb;
                lg.muted = cur.muted;
            }

    const bool sameInputs = target.inputs.size() == liveSet.inputs.size();
    const bool sameInstruments = target.instruments.size() == liveSet.instruments.size();
    if (sameInputs)
        for (size_t i = 0; i < target.inputs.size(); ++i)
        {
            auto& in = liveSet.inputs[i];
            const auto& t = target.inputs[i];
            in.name = t.name;  in.group = t.group;  in.order = t.order;  in.fx = t.fx;
            in.channel = t.channel;  in.stereo = t.stereo;  in.recordWithFx = t.recordWithFx;
        }
    if (sameInstruments)
        for (size_t i = 0; i < target.instruments.size(); ++i)
        {
            auto& inst = liveSet.instruments[i];
            const auto& t = target.instruments[i];
            inst.label = t.label;  inst.group = t.group;  inst.order = t.order;  inst.fx = t.fx;
            inst.recordWithFx = t.recordWithFx;  inst.midiSource = t.midiSource;  inst.midiSourceId = t.midiSourceId;
        }

    // Group plug-ins: a group brought back gets its plug-in again.
    std::vector<std::pair<juce::String, LiveSet::PluginSlot>> reload;
    for (const auto& r : target.rows)
        if (std::none_of (liveSet.rows.begin(), liveSet.rows.end(), [&r] (const Row& cur) { return cur.uid == r.uid; })
            && r.insert.xml.isNotEmpty())
            reload.push_back ({ "grp." + r.uid, r.insert });

    liveSet.rows = std::move (target.rows);
    liveSet.liveGroups = std::move (target.liveGroups);
    for (auto& in : liveSet.inputs)      if (liveSet.findLiveGroup (in.group) == nullptr)   in.group = {};
    for (auto& inst : liveSet.instruments) if (liveSet.findLiveGroup (inst.group) == nullptr) inst.group = {};
    liveSet.ensureLiveGroups();
    liveSet.scenes = std::move (target.scenes);
    liveSet.scenesKeepChanges = target.scenesKeepChanges;
    liveSet.scenesKeepLayout = target.scenesKeepLayout;
    liveSet.keyButtons = std::move (target.keyButtons);
    liveSet.pool = std::move (target.pool);
    liveSet.poolFolders = std::move (target.poolFolders);
    if (target.midi != nullptr)
        liveSet.midi = target.midi;

    for (auto& [key, slot] : reload)
    {
        juce::PluginDescription description;
        if (auto pluginXml = juce::parseXML (slot.xml); pluginXml != nullptr && description.loadFromXml (*pluginXml))
            loadInsertPlugin (key, description, slot.state);
    }

    rebuildLiveGroups();
    rebuildRows();
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        applyInput (i);
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        applyInstrument (i);
    refreshKeyButtons();
    pool.setFiles (liveSet.pool);
    updateSceneBar();

    // Playing channels whose trim, fades, reverse or smoothing changed crossfade to the version they go back to.
    for (const auto& [uid, oldKey] : reshaped)
    {
        int r = -1, s = -1;
        if (! findSlotByUid (uid, r, s))
            continue;
        withClip (liveSet.rows[(size_t) r].slots[(size_t) s], [this, uid] (LoopClipPtr clip)
        {
            int rr = -1, ss = -1;
            if (clip != nullptr && findSlotByUid (uid, rr, ss))
                swapPlayingClip (liveSet.rows[(size_t) rr], liveSet.rows[(size_t) rr].slots[(size_t) ss], clip);
        });
    }

    if (! sameInputs || ! sameInstruments)
        errorMessage = "Undo can't add or remove inputs and instruments - those stay as they are";

    layoutRows();
    updateRowViews();
    updateMidiLeds();
    saveSession();
    recordUndoPoint();   // quiet: the restored set is where history now stands
}

bool MainComponent::setFileNeedsWriting()
{
    if (! setFileDirty || restoring || liveSet.file == juce::File())
        return false;
    setFileDirty = false;

    // Moved or renamed outside Airloom while open: don't bring the old name back.
    if (! liveSet.file.existsAsFile())
    {
        errorMessage = liveSet.file.getFileName() + " was moved or renamed outside Airloom - Set > Save set as new folder to keep this set";
        repaint();
        return false;
    }
    return true;
}

void MainComponent::saveInBackground()
{
    if (restoring)
        return;
    const bool toSetFile = setFileNeedsWriting();
    if (! toSetFile && ! sessionDirty)
        return;
    sessionDirty = false;

    saver.add ([safe = juce::Component::SafePointer<MainComponent> (this), props = settings.getUserSettings(),
                xml = std::shared_ptr<juce::XmlElement> (liveSet.toXml (liveSet.getFolder())),
                file = liveSet.file, name = liveSet.getName(), toSetFile, backup = toSetFile && backupIsDue()]
    {
        if (backup)
            backUpSetFile (file, name);
        if (toSetFile && ! xml->writeTo (file))
            juce::MessageManager::callAsync ([safe, file]
            {
                if (auto* self = safe.getComponent())
                {
                    self->errorMessage = "Could not save " + file.getFullPathName();
                    self->repaint();
                }
            });
        SetSaver::writeSession (*props, *xml, file);
    });
}

void MainComponent::writeSetFile()
{
    saver.finish();   // even with nothing new to write: whoever asks may be about to move the file
    if (! setFileNeedsWriting())
        return;

    if (backupIsDue())
        backUpSetFile (liveSet.file, liveSet.getName());
    if (! liveSet.toXml (liveSet.getFolder())->writeTo (liveSet.file))
    {
        errorMessage = "Could not save " + liveSet.file.getFullPathName();
        repaint();
    }
}

bool MainComponent::backupIsDue()
{
    const auto now = juce::Time::getMillisecondCounter();
    if (lastBackupMs != 0 && now - lastBackupMs < backupEveryMs)
        return false;
    lastBackupMs = now;
    return true;
}

void MainComponent::backUpSetFile (const juce::File& file, const juce::String& name)
{
    // Before overwriting: a dated copy in Backups, at most every ten minutes, the newest kept.
    const auto backups = file.getSiblingFile ("Backups");
    if (! backups.createDirectory())
        return;
    const auto extension = file.getFileExtension();   // an old .liverig set's backups stay .liverig
    file.copyFileTo (backups.getChildFile (name + " " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H%M%S")
                                                   + extension));

    auto old = backups.findChildFiles (juce::File::findFiles, false, juce::File::createLegalFileName (name) + " *" + extension);
    std::sort (old.begin(), old.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName() > b.getFileName(); });
    for (int i = backupsKept; i < old.size(); ++i)
        old.getReference (i).deleteFile();   // only Airloom's own dated backups of this set
}

bool MainComponent::setHasContent() const
{
    for (const auto& r : liveSet.rows)
        for (const auto& s : r.slots)
            if (s.file != juce::File())
                return true;
    return ! liveSet.instruments.empty() || ! liveSet.scenes.empty();
}

void MainComponent::confirmLeavingSet (std::function<void()> then)
{
    // A saved set is safe: make sure its last changes are written, then carry on.
    if (liveSet.file.existsAsFile() || ! setHasContent())
    {
        writeSetFile();
        then();
        return;
    }

    askChoice ("This set hasn't been saved",
               "Your current set has never been saved, so opening another one would lose it.\n\nSave it first?",
               { "Save it first", "Don't save", "Cancel" },
               [this, then] (int r)
               {
                   if (r == 1) saveSet (true);   // after saving, open the other set again
                   if (r == 2) then();
               });
}

void MainComponent::renameSet()
{
    if (! liveSet.file.existsAsFile())
        return;

    askText ("Rename set", liveSet.getName(), [this] (juce::String name)
    {
        name = juce::File::createLegalFileName (name.trim());
        if (name.isEmpty() || name == liveSet.getName())
            return;

        const auto renamed = liveSet.getFolder().getChildFile (name + liveSet.file.getFileExtension());
        if (renamed.exists())
        {
            errorMessage = "There's already a " + renamed.getFileName() + " in that folder";
            repaint();
            return;
        }

        writeSetFile();
        if (! liveSet.file.moveFileTo (renamed))
        {
            errorMessage = "Could not rename " + liveSet.file.getFileName();
            repaint();
            return;
        }

        liveSet.file = renamed;
        addRecentSet (renamed);
        saveSession();
        infoMessage = "Renamed to " + name + " (its folder stays " + liveSet.getFolder().getFileName() + ")";
        repaint();
    });
}

juce::StringArray MainComponent::recentSets()
{
    auto list = juce::StringArray::fromLines (settings.getUserSettings()->getValue ("recentSets"));
    list.removeEmptyStrings();
    return list;
}

void MainComponent::addRecentSet (const juce::File& file)
{
    if (file == juce::File())
        return;
    auto list = recentSets();
    list.removeString (file.getFullPathName(), true);
    list.insert (0, file.getFullPathName());
    list.removeRange (8, list.size());
    settings.getUserSettings()->setValue ("recentSets", list.joinIntoString ("\n"));
}

//==============================================================================
void MainComponent::rebuildRows()
{
    rowViews.clear();
    takeover.clear();   // fader positions belong to rows, which may have moved

    for (int i = 0; i < (int) liveSet.rows.size(); ++i)
    {
        auto& r = liveSet.rows[(size_t) i];
        auto* view = rowViews.add (new RowView());
        view->index = i;
        rowsContent.addAndMakeVisible (view);

        const auto faderTarget = "grp." + r.uid + ".fader";
        const auto muteTarget = "grp." + r.uid + ".mute";
        auto& strip = view->strip;
        strip.fader.setValue (r.faderDb, juce::dontSendNotification);
        engineFor (r).setGain (dbToGain (r.faderDb));
        strip.fader.onValueChange = [this, i]
        {
            auto& row = liveSet.rows[(size_t) i];
            row.faderDb = rowViews[i]->strip.fader.getValue();
            engineFor (row).setGain (dbToGain (row.faderDb));
            saveSession();
        };
        strip.fader.onDragStart = [this, faderTarget] { takeover[faderTarget].locked = false; };
        strip.fader.onRightClick = [this, faderTarget, i] { showLearnMenu (faderTarget, liveSet.rows[(size_t) i].name + " fader"); };

        strip.muteButton.onClick = [this, i] { setRowMuted (i, rowViews[i]->strip.muteButton.getToggleState()); };
        strip.muteButton.onRightClick = [this, muteTarget, i] { showLearnMenu (muteTarget, liveSet.rows[(size_t) i].name + " mute"); };
        strip.muteButton.setToggleState (r.muted, juce::dontSendNotification);
        engineFor (r).setMuted (r.muted);
        engineFor (r).getFx().setSettings (r.fx);

        for (auto& s : r.slots)
            if (s.fx.isActive())
                engineFor (r).setOwnerFx (s.id, s.fx);

        view->onChannelFx = [this, i] (int s)
        {
            auto& row = liveSet.rows[(size_t) i];
            auto& slot = row.slots[(size_t) s];
            auto* card = rowViews[i]->getCard (s);
            if (card == nullptr)
                return;

            const auto title = slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension();
            showFxPanel (*card, title, slot.fx, Theme::rowColour (row.colour), [this, id = slot.id] (const FxSettings& fx)
            {
                auto [rw, sl] = liveSet.findSlot (id);
                if (sl == nullptr)
                    return;

                if (! engineFor (*rw).setOwnerFx (id, fx))
                {
                    errorMessage = "Up to " + juce::String (LoopChannel::numChannelFx) + " channels per group can have their own effects - "
                                   "turn them off on another channel in " + rw->name;
                    repaint();
                    return;
                }

                sl->fx = fx;
                updateRowViews();
                saveSession();
            }, "ch." + slot.uid);
        };

        view->onFx = [this, i]
        {
            const auto& row = liveSet.rows[(size_t) i];
            showFxPanel (*rowViews[i], row.name, row.fx, Theme::rowColour (row.colour), [this, i] (const FxSettings& fx)
            {
                if (i < (int) liveSet.rows.size())
                {
                    auto& rw = liveSet.rows[(size_t) i];
                    rw.fx = fx;
                    engineFor (rw).getFx().setSettings (fx);
                    updateRowViews();
                    saveSession();
                }
            }, "grp." + row.uid);
        };

        view->onPlay = [this, i] (int s) { playPressed (i, s); };
        view->onCrossfade = [this, i] (int s) { crossfadePressed (i, s); };
        view->onDub = [this, i] (int s) { channelDubPressed (i, s); };
        view->onMenu = [this, i] (int s) { showChannelPanel (i, s); };
        view->onHeaderMenu = [this, i] { showRowMenu (i); };
        view->onToggleCollapsed = [this, i] { toggleCollapsed (i); };
        view->onAddChannel = [this, i] { addChannel (i); };
        view->onLayoutChanged = [this] { layoutRows(); };
        view->resizer.onColumnsChanged = [this, i] (int columns)
        {
            if (i < (int) liveSet.rows.size())
            {
                liveSet.rows[(size_t) i].columns = columns;
                updateRowViews();
                layoutRows();
                saveSession();
            }
        };
        view->onChannelLearn = [this, i] (int s, const juce::String& control)
        {
            const auto& slot = liveSet.rows[(size_t) i].slots[(size_t) s];
            const auto name = slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension();
            const auto what = control == "play" ? (slot.oneShot ? "play" : "play / stop") : control == "xf" ? "crossfade"
                            : control == "dub" ? "overdub" : "volume";
            showLearnMenu ("ch." + slot.uid + "." + control, name + " " + what);
        };

        view->onVolume = [this, i] (int s, double db)
        {
            auto& row = liveSet.rows[(size_t) i];
            auto& slot = row.slots[(size_t) s];
            slot.volumeDb = db;
            engineFor (row).setOwnerGain (slot.id, dbToGain (db));
            saveSession();
        };

        disableKeyboardFocus (*view);
    }

    // Loop groups and input/instrument groups have their own limits: the button stays while either has room.
    addRowButton.setEnabled ((int) liveSet.rows.size() < LiveSet::maxRows || (int) liveSet.liveGroups.size() < LiveSet::maxLiveGroups);
    layoutRows();
    updateRowViews();
    updateMidiLeds();
}

void MainComponent::layoutRows()
{
    const auto bounds = arrangeGroups();
    int bottom = 0;

    for (const auto& [item, r] : bounds)
    {
        juce::Component* view = item < 0 ? static_cast<juce::Component*> (liveGroupViews[-item - 1]) : rowViews[item];
        if (view == nullptr)
            continue;
        view->setBounds (r);
        bottom = juce::jmax (bottom, r.getBottom());
    }

    // A fixed layout wider than the window scrolls sideways rather than rearranging.
    const int windowWidth = rowsViewport.getWidth() - rowsViewport.getScrollBarThickness() - 2;
    rowsViewport.setScrollBarsShown (true, liveSet.layoutWidth > 0);
    rowsContent.setSize (juce::jmax (windowWidth, groupPageWidth()), bottom + 40);
}

std::map<int, juce::Rectangle<int>> MainComponent::arrangeGroups (int moving, juce::Point<int> movingTo,
                                                                  std::map<int, juce::Point<int>>* wants) const
{
    // Groups (row indices; live group g is -1 - g): see GroupLayout for the rules.
    const int width = groupPageWidth();
    const int rows = juce::jmin (rowViews.size(), (int) liveSet.rows.size());

    using Group = GroupLayout::Group;
    std::vector<Group> groups;

    // As it is now, or (expanded) as it would be open.
    auto sizeOf = [&] (int item, bool expanded = false)
    {
        if (item < 0)
        {
            const auto& lg = liveSet.liveGroups[(size_t) (-item - 1)];
            return LiveGroupView::preferredSize (liveGroupSize (-item - 1), width, lg.columns, lg.collapsed && ! expanded);
        }
        const auto& r = liveSet.rows[(size_t) item];
        return RowView::preferredSize ((int) r.slots.size(), width, r.columns, r.collapsed && ! expanded);
    };

    for (int i = 0; i < rows; ++i)
        groups.push_back ({ i, liveSet.rows[(size_t) i].position, sizeOf (i), sizeOf (i, true) });

    // A set that has never been arranged: the live groups first, then the rows, left to right, wrapping.
    if (std::all_of (groups.begin(), groups.end(), [] (const Group& g) { return g.want.x < 0; }))
    {
        int x = 0, y = 0, lineHeight = 0;
        for (auto& g : groups)
        {
            if (x > 0 && x + g.size.x > width)
            {
                x = 0;
                y += lineHeight + rowGap;
                lineHeight = 0;
            }
            g.want = { x, y };
            x += g.size.x + rowGap;
            lineHeight = juce::jmax (lineHeight, g.fullSize.y);
        }
    }

    return GroupLayout::arrangeCollapsed (groups, width, rowGap, moving, movingTo, wants);
}

juce::Point<int> MainComponent::droppedGroupPosition (const SourceDetails& details, int& item) const
{
    // Where the dragged group's top-left corner would go, snapped to line up with the others.
    const auto text = details.description.toString();
    juce::Point<int> grab;

    if (text.startsWith (LiveGroupView::dragPrefix))
    {
        const int g = text.fromFirstOccurrenceOf (LiveGroupView::dragPrefix, false, false).getIntValue();
        item = -1 - g;
        if (juce::isPositiveAndBelow (g, liveGroupViews.size()))
            grab = liveGroupViews[g]->grabOffset;
    }
    else
    {
        item = text.fromFirstOccurrenceOf (RowView::dragPrefix, false, false).getIntValue();
        if (juce::isPositiveAndBelow (item, rowViews.size()))
            grab = rowViews[item]->grabOffset;
    }

    auto pos = rowsContent.getLocalPoint (this, details.localPosition) - grab;

    const juce::Component* self = nullptr;
    if (item < 0 && -item - 1 < liveGroupViews.size()) self = liveGroupViews[-item - 1];
    if (item >= 0 && item < rowViews.size())           self = rowViews[item];
    const int w = self != nullptr ? self->getWidth() : 0, h = self != nullptr ? self->getHeight() : 0;

    juce::Array<juce::Rectangle<int>> others;
    for (auto* c : rowsContent.getChildren())
        if (c != self && (dynamic_cast<RowView*> (c) != nullptr || dynamic_cast<LiveGroupView*> (c) != nullptr))
            others.add (c->getBounds());

    return GroupLayout::snap (pos, { w, h }, others, rowGap);
}

void MainComponent::updateRowViews()
{
    const auto now = juce::Time::getMillisecondCounter();

    for (int i = 0; i < rowViews.size() && i < (int) liveSet.rows.size(); ++i)
    {
        const auto& r = liveSet.rows[(size_t) i];
        auto& engine = *engines[(size_t) r.engine];
        rowViews[i]->update (r, [&engine] (int id) { return engine.isFadingIn (id); },
                             [&engine] (int id)
                             {
                                 using State = ChannelCard::State;
                                 const auto cue = engine.cueFor (id);
                                 return cue == LoopChannel::Cue::start ? State::cuedStart
                                      : cue == LoopChannel::Cue::stop  ? State::cuedStop : State::idle;
                             }, now);

        for (int s = 0; s < (int) r.slots.size(); ++s)
            if (auto* card = rowViews[i]->getChannelCard (s))
            {
                const auto prefix = "ch." + r.slots[(size_t) s].uid + ".";
                card->setMidiAssigned (midiMap.get (prefix + "play").isValid() || midiMap.get (prefix + "xf").isValid()
                                       || midiMap.get (prefix + "dub").isValid() || midiMap.get (prefix + "vol").isValid());
            }
    }
}

//==============================================================================
int MainComponent::liveGroupIndex (const juce::String& uid) const
{
    for (int g = 0; g < (int) liveSet.liveGroups.size(); ++g)
        if (liveSet.liveGroups[(size_t) g].uid == uid)
            return g;
    return -1;
}

std::vector<std::pair<bool, int>> MainComponent::liveMembers (int g) const
{
    std::vector<std::pair<bool, int>> members;
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
        return members;
    const auto& uid = liveSet.liveGroups[(size_t) g].uid;
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        if (liveSet.inputs[(size_t) i].group == uid)
            members.push_back ({ false, i });
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        if (liveSet.instruments[(size_t) i].group == uid)
            members.push_back ({ true, i });

    // In the order they were arranged (dragging sets it); until then inputs first, then instruments.
    std::stable_sort (members.begin(), members.end(), [this] (const auto& a, const auto& b)
    {
        auto orderOf = [this] (const std::pair<bool, int>& m)
        {
            return m.first ? liveSet.instruments[(size_t) m.second].order : liveSet.inputs[(size_t) m.second].order;
        };
        return orderOf (a) < orderOf (b);
    });
    return members;
}

void MainComponent::moveLiveStrip (bool instrument, int i, int toGroup, int insertAt)
{
    if (! juce::isPositiveAndBelow (toGroup, (int) liveSet.liveGroups.size())
        || ! juce::isPositiveAndBelow (i, instrument ? (int) liveSet.instruments.size() : (int) liveSet.inputs.size()))
        return;

    auto& groupOf = instrument ? liveSet.instruments[(size_t) i].group : liveSet.inputs[(size_t) i].group;

    // The group's strips as they are, without the one moving (dropping it after itself counts one fewer).
    auto members = liveMembers (toGroup);
    const std::pair<bool, int> moving { instrument, i };
    if (const auto it = std::find (members.begin(), members.end(), moving); it != members.end())
    {
        if ((int) std::distance (members.begin(), it) < insertAt)
            --insertAt;
        members.erase (it);
    }
    members.insert (members.begin() + juce::jlimit (0, (int) members.size(), insertAt), moving);

    groupOf = liveSet.liveGroups[(size_t) toGroup].uid;
    for (int n = 0; n < (int) members.size(); ++n)
    {
        const auto [isInstrument, index] = members[(size_t) n];
        (isInstrument ? liveSet.instruments[(size_t) index].order : liveSet.inputs[(size_t) index].order) = n;
    }

    updateSourceStrips();
    layoutRows();
    saveSession();
}

LiveGroupView* MainComponent::liveGroupViewAt (juce::Point<int> pos)
{
    if (auto* hit = getComponentAt (pos))
    {
        if (auto* lv = dynamic_cast<LiveGroupView*> (hit))
            return lv;
        return hit->findParentComponentOfClass<LiveGroupView>();
    }
    return nullptr;
}

void MainComponent::toggleLiveCollapsed (int g)
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
        return;
    liveSet.liveGroups[(size_t) g].collapsed = ! liveSet.liveGroups[(size_t) g].collapsed;
    updateLiveGroupViews();
    layoutLiveDock();
    saveSession();
}

PadLayout MainComponent::layoutFor (int i) const
{
    const auto& inst = liveSet.instruments[(size_t) i];
    if (inst.anyKey)
        return PadLayout::anyKey (inst.padOctave);
    PadLayout layout;
    layout.root = inst.padRoot;
    layout.scale = inst.padScale;
    layout.octave = inst.padOctave;
    layout.keyboardsInKey = inst.keyboardsInKey;
    return layout;
}

juce::StringArray MainComponent::keyButtonLabels() const
{
    juce::StringArray labels;
    for (const auto& k : liveSet.keyButtons)
        labels.add (PadLayout::shortName (k.root, k.scale));
    return labels;
}

int MainComponent::activeKeyButton (int i) const
{
    const auto& inst = liveSet.instruments[(size_t) i];
    if (inst.anyKey)
        return -1;
    for (int k = 0; k < (int) liveSet.keyButtons.size(); ++k)
        if (liveSet.keyButtons[(size_t) k].root == inst.padRoot && liveSet.keyButtons[(size_t) k].scale == inst.padScale)
            return k;
    return -1;
}

void MainComponent::refreshKeyButtons()
{
    const auto labels = keyButtonLabels();
    for (int i = 0; i < inputsView.instrumentStrips.size() && i < (int) liveSet.instruments.size(); ++i)
    {
        inputsView.instrumentStrips[i]->setChoices (labels);
        inputsView.instrumentStrips[i]->setActiveChoice (activeKeyButton (i));
    }
}

int MainComponent::freshColour() const
{
    std::array<int, Theme::numRowColours> uses {};
    for (const auto& r : liveSet.rows)
        ++uses[(size_t) juce::jlimit (0, Theme::numRowColours - 1, r.colour)];
    for (const auto& lg : liveSet.liveGroups)
        ++uses[(size_t) juce::jlimit (0, Theme::numRowColours - 1, lg.colour)];
    return (int) std::distance (uses.begin(), std::min_element (uses.begin(), uses.end()));
}

int MainComponent::liveGroupSize (int g) const
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
        return 0;
    const auto& uid = liveSet.liveGroups[(size_t) g].uid;
    return (int) std::count_if (liveSet.inputs.begin(), liveSet.inputs.end(), [&uid] (const auto& in) { return in.group == uid; })
         + (int) std::count_if (liveSet.instruments.begin(), liveSet.instruments.end(), [&uid] (const auto& in) { return in.group == uid; });
}

juce::Colour MainComponent::liveGroupColour (const juce::String& uid) const
{
    const int g = liveGroupIndex (uid);
    return g >= 0 ? Theme::rowColour (liveSet.liveGroups[(size_t) g].colour) : Theme::accent;
}

void MainComponent::applyLiveRouting()
{
    // Strips whose group is gone play into the first group (the set fixes their membership on load).
    for (int i = 0; i < LiveSet::maxInputs; ++i)
        inputBus[(size_t) i] = i < (int) liveSet.inputs.size() ? juce::jmax (0, liveGroupIndex (liveSet.inputs[(size_t) i].group)) : 0;
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
        instrumentBus[(size_t) i] = i < (int) liveSet.instruments.size() ? juce::jmax (0, liveGroupIndex (liveSet.instruments[(size_t) i].group)) : 0;
}

void MainComponent::rebuildLiveGroups()
{
    liveSet.ensureLiveGroups();
    liveGroupViews.clear();   // the strips themselves belong to inputsView

    for (int g = 0; g < (int) liveSet.liveGroups.size() && g < LiveSet::maxLiveGroups; ++g)
    {
        auto& lg = liveSet.liveGroups[(size_t) g];
        lg.engine = g;
        auto& bus = *liveBuses[(size_t) g];
        bus.setGain (dbToGain (lg.faderDb));
        bus.setMuted (lg.muted);
        bus.getFx().setSettings (lg.fx);

        auto* view = liveGroupViews.add (new LiveGroupView());
        view->index = g;
        liveDock.content.addAndMakeVisible (view);

        const auto faderTarget = "live." + lg.uid + ".fader";
        const auto muteTarget = "live." + lg.uid + ".mute";
        auto& strip = view->strip;
        strip.fader.setValue (lg.faderDb, juce::dontSendNotification);
        strip.fader.onValueChange = [this, g]
        {
            auto& group = liveSet.liveGroups[(size_t) g];
            group.faderDb = liveGroupViews[g]->strip.fader.getValue();
            liveBuses[(size_t) g]->setGain (dbToGain (group.faderDb));
            saveSession();
        };
        strip.fader.onDragStart = [this, faderTarget] { takeover[faderTarget].locked = false; };
        strip.fader.onRightClick = [this, faderTarget, g] { showLearnMenu (faderTarget, liveSet.liveGroups[(size_t) g].name + " fader"); };
        strip.muteButton.setToggleState (lg.muted, juce::dontSendNotification);
        strip.muteButton.onClick = [this, g] { setLiveGroupMuted (g, liveGroupViews[g]->strip.muteButton.getToggleState()); };
        strip.muteButton.onRightClick = [this, muteTarget, g] { showLearnMenu (muteTarget, liveSet.liveGroups[(size_t) g].name + " mute"); };

        view->onHeaderMenu = [this, g] { showLiveGroupMenu (g); };
        view->onToggleCollapsed = [this, g] { toggleLiveCollapsed (g); };
        view->onTile = [this, g] (int t)
        {
            // A tile mutes or unmutes its strip.
            const auto members = liveMembers (g);
            if (! juce::isPositiveAndBelow (t, (int) members.size()))
                return;
            const auto [instrument, i] = members[(size_t) t];
            if (instrument)
            {
                liveSet.instruments[(size_t) i].muted = ! liveSet.instruments[(size_t) i].muted;
                applyInstrument (i);
            }
            else
            {
                liveSet.inputs[(size_t) i].muted = ! liveSet.inputs[(size_t) i].muted;
                applyInput (i);
            }
            updateMidiLeds();
            saveSession();
        };
        view->onAdd = [this, g]
        {
            const auto& group = liveSet.liveGroups[(size_t) g];
            if (group.instruments)
                addInstrument (group.uid, &liveGroupViews[g]->addButton);
            else
                addInput (group.uid);
        };
        view->onFx = [this, g]
        {
            const auto& group = liveSet.liveGroups[(size_t) g];
            showFxPanel (*liveGroupViews[g], group.name, group.fx, Theme::rowColour (group.colour), [this, g] (const FxSettings& fx)
            {
                if (g < (int) liveSet.liveGroups.size())
                {
                    liveSet.liveGroups[(size_t) g].fx = fx;
                    liveBuses[(size_t) g]->getFx().setSettings (fx);
                    updateLiveGroupViews();
                    saveSession();
                }
            }, "live." + group.uid);
        };
        view->resizer.onColumnsChanged = [this, g] (int columns)
        {
            if (g < (int) liveSet.liveGroups.size())
            {
                liveSet.liveGroups[(size_t) g].columns = columns;
                layoutLiveDock();
                saveSession();
            }
        };
        disableKeyboardFocus (*view);
    }

    applyLiveRouting();
    updateLiveGroupViews();
    layoutLiveDock();
}

void MainComponent::layoutLiveDock()
{
    // Each group at its own size (one line of strips unless its grid was set), side by side.
    juce::Array<LiveGroupView*> views;
    int inputs = 0, instruments = 0;
    for (int g = 0; g < liveGroupViews.size() && g < (int) liveSet.liveGroups.size(); ++g)
    {
        const auto& lg = liveSet.liveGroups[(size_t) g];
        const auto size = LiveGroupView::preferredSize (liveGroupSize (g), 100000, lg.columns, lg.collapsed || liveDock.isFolded());
        liveGroupViews[g]->setSize (size.x, size.y);
        views.add (liveGroupViews[g]);
        (lg.instruments ? instruments : inputs) += liveGroupSize (g);
    }
    liveDock.setSummary ("Inputs " + juce::String (inputs) + "   -   Instruments " + juce::String (instruments));

    if (liveDock.arrange (views))
        resized();   // taller or shorter: the loops above make room
}

void MainComponent::setLiveDockFolded (bool fold)
{
    liveDock.setFolded (fold);
    settings.getUserSettings()->setValue ("liveDockFolded", fold);
    updateLiveGroupViews();   // every group to tiles, or back as it was
    layoutLiveDock();
    resized();
}

void MainComponent::updateLiveGroupViews()
{
    for (int g = 0; g < liveGroupViews.size() && g < (int) liveSet.liveGroups.size(); ++g)
    {
        const auto& lg = liveSet.liveGroups[(size_t) g];
        juce::Array<juce::Component*> members;
        std::vector<LiveGroupView::Tile> tiles;
        for (const auto& [instrument, i] : liveMembers (g))
        {
            if (instrument && i < inputsView.instrumentStrips.size())
            {
                members.add (inputsView.instrumentStrips[i]);
                tiles.push_back ({ instrumentName (i), ! liveSet.instruments[(size_t) i].muted && ! silencedBySolo (i) });
            }
            else if (! instrument && i < inputsView.inputStrips.size())
            {
                const auto& in = liveSet.inputs[(size_t) i];
                members.add (inputsView.inputStrips[i]);
                tiles.push_back ({ in.name, in.monitor && ! in.muted });
            }
        }

        auto* view = liveGroupViews[g];
        view->setCollapsed (lg.collapsed || liveDock.isFolded());   // a folded dock shows every group as tiles
        view->setStrips (members);
        view->setTiles (tiles);
        view->setContent (lg.name, Theme::rowColour (lg.colour), lg.fx.anyOn(), lg.columns > 0, lg.instruments);
        view->strip.muteButton.setToggleState (lg.muted, juce::dontSendNotification);
        view->addButton.setEnabled (lg.instruments ? (int) liveSet.instruments.size() < LiveSet::maxInstruments
                                                   : (int) liveSet.inputs.size() < LiveSet::maxInputs);
    }
    layoutLiveDock();   // a group with more or fewer strips is wider or narrower
}

void MainComponent::setLiveGroupMuted (int g, bool muted)
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
        return;
    liveSet.liveGroups[(size_t) g].muted = muted;
    liveBuses[(size_t) g]->setMuted (muted);
    if (g < liveGroupViews.size())
        liveGroupViews[g]->strip.muteButton.setToggleState (muted, juce::dontSendNotification);
    updateMidiLeds();
    saveSession();
}

void MainComponent::showAddGroupMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Add a group");
    m.addItem (1, "Loop group", (int) liveSet.rows.size() < LiveSet::maxRows);
    m.addItem (2, "Input group  (mics and other interface inputs)", (int) liveSet.liveGroups.size() < LiveSet::maxLiveGroups);
    m.addItem (3, "Instrument group  (VST3 instruments)", (int) liveSet.liveGroups.size() < LiveSet::maxLiveGroups);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&addRowButton), [this] (int r)
    {
        if (r == 1) addRow();
        if (r == 2 || r == 3) addLiveGroup (r == 3);
    });
}

void MainComponent::addLiveGroup (bool instruments)
{
    if ((int) liveSet.liveGroups.size() >= LiveSet::maxLiveGroups)
    {
        errorMessage = "Up to " + juce::String (LiveSet::maxLiveGroups) + " input and instrument groups";
        repaint();
        return;
    }

    int count = 0;
    for (const auto& lg : liveSet.liveGroups)
        count += lg.instruments == instruments ? 1 : 0;

    askText (instruments ? "Name the new instrument group" : "Name the new input group",
             (instruments ? "Instruments " : "Inputs ") + juce::String (count + 1), [this, instruments] (juce::String name)
    {
        if ((int) liveSet.liveGroups.size() >= LiveSet::maxLiveGroups)
            return;
        LiveSet::LiveGroup lg;
        lg.name = name;
        lg.instruments = instruments;
        lg.colour = freshColour();
        liveSet.liveGroups.push_back (lg);
        rebuildLiveGroups();
        saveSession();
        infoMessage = name + " added - press its + to add " + (instruments ? "an instrument" : "an input")
                    + ", or move one in from its menu";
        repaint();
    });
}

void MainComponent::removeLiveGroup (int g)
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
        return;

    const auto lg = liveSet.liveGroups[(size_t) g];

    // Its strips move to another group of the same kind; without one, it has to be empty.
    juce::String home;
    for (const auto& other : liveSet.liveGroups)
        if (other.uid != lg.uid && other.instruments == lg.instruments && home.isEmpty())
            home = other.uid;

    if (home.isEmpty() && liveGroupSize (g) > 0)
    {
        errorMessage = lg.name + " is the only " + (lg.instruments ? "instrument" : "input")
                     + " group - remove or move its strips first";
        repaint();
        return;
    }

    for (auto& in : liveSet.inputs)
        if (in.group == lg.uid) in.group = home;
    for (auto& inst : liveSet.instruments)
        if (inst.group == lg.uid) inst.group = home;

    midiMap.clear ("live." + lg.uid + ".fader");
    midiMap.clear ("live." + lg.uid + ".mute");
    saveMidiMap();

    liveSet.liveGroups.erase (liveSet.liveGroups.begin() + g);
    liveBuses[(size_t) juce::jmin (g, LiveSet::maxLiveGroups - 1)]->getFx().setSettings ({});
    rebuildLiveGroups();
    updateSourceStrips();
    saveSession();
}

void MainComponent::moveStripToGroup (bool instrument, int i, const juce::String& uid)
{
    // To the end of that group.
    if (const int g = liveGroupIndex (uid); g >= 0)
        moveLiveStrip (instrument, i, g, std::numeric_limits<int>::max() / 2);
}

// ---- Group, input and instrument cards: their right-click menus laid out as cards (MenuCard) ----

void MainComponent::showMenuCard (std::function<MenuCard::Built()> build, std::vector<MenuCard::Tile> tiles,
                                  std::set<int> closing, juce::Colour colour, const juce::String& kind, juce::Component* from)
{
    if (from == nullptr)
        return;
    auto card = std::make_unique<MenuCard> (std::move (build), std::move (tiles), std::move (closing), colour, kind);
    juce::CallOutBox::launchAsynchronously (std::move (card), from->getScreenBounds(), nullptr);
}

std::vector<MenuCard::Tile> MainComponent::rowCardLayout()
{
    using T = MenuCard::Tile;
    return {
        T { "Group", { { {}, { { 1, {}, "Rename..." }, { 0, "Colour" }, { 7 } } },
                       { {}, { { 8 }, { 9, {}, "Collapse all" }, { 10, {}, "Expand all" } } },
                       { {}, { { 6, {}, "Remove group", true } } } } },
        T { "Channels", { { {}, { { 2 }, { 3 } } },
                          { "Switch: one loop at a time, straight in on the beat or bar", { { 23, {}, "Switch" } } },
                          { "One-shots cut each other off (like a drum machine)", { { 20, {}, "Choke" } } },
                          { {}, { { 21 } } } } },
        T { "PERFORM", { { "Dips in time, on the beat or to another part", { { 0, "Duck (PERFORM)" } } },
                         { "Its own beat repeat, filter and wash", { { duckMenuPerform, {}, "PERFORM on this group..." } } } } },
    };
}

void MainComponent::showRowMenu (int row)
{
    if (! juce::isPositiveAndBelow (row, (int) liveSet.rows.size()) || row >= rowViews.size())
        return;
    const auto uid = liveSet.rows[(size_t) row].uid;
    showMenuCard ([this, uid]() -> MenuCard::Built
                  {
                      for (int i = 0; i < (int) liveSet.rows.size(); ++i)
                          if (liveSet.rows[(size_t) i].uid == uid)
                              return rowMenu (i);
                      return {};
                  },
                  rowCardLayout(), { 1, 6, 7, 21, duckMenuPerform }, Theme::rowColour (liveSet.rows[(size_t) row].colour),
                  "GROUP", rowViews[row]);
}

std::vector<MenuCard::Tile> MainComponent::liveGroupCardLayout()
{
    using T = MenuCard::Tile;
    return {
        T { "Group", { { {}, { { 1, {}, "Rename..." }, { 0, "Colour" } } },
                       { {}, { { 8 }, { 9, {}, "Collapse all" }, { 10, {}, "Expand all" } } },
                       { {}, { { 6, {}, "Remove group", true } } } } },
        T { "Strips", { { {}, { { 2 } } } } },
        T { "PERFORM", { { "Dips in time, on the beat or to another part", { { 0, "Duck (PERFORM)" } } },
                         { "Its own beat repeat, filter and wash", { { duckMenuPerform, {}, "PERFORM on this group..." } } } } },
    };
}

void MainComponent::showLiveGroupMenu (int g)
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()) || g >= liveGroupViews.size())
        return;
    const auto uid = liveSet.liveGroups[(size_t) g].uid;
    showMenuCard ([this, uid]() -> MenuCard::Built
                  {
                      for (int i = 0; i < (int) liveSet.liveGroups.size(); ++i)
                          if (liveSet.liveGroups[(size_t) i].uid == uid)
                              return liveGroupMenu (i);
                      return {};
                  },
                  liveGroupCardLayout(), { 1, 2, 6, duckMenuPerform }, liveGroupColour (uid), "GROUP", liveGroupViews[g]);
}

std::vector<MenuCard::Tile> MainComponent::inputCardLayout()
{
    using T = MenuCard::Tile;
    return {
        T { "Input", { { {}, { { 1, {}, "Rename..." } } },
                       { "Comes in on", { { 0, "Mono input" }, { 0, "Stereo pair" } } },
                       { {}, { { 0, "Move to group" } } },
                       { {}, { { 40, {}, "Remove input", true } } } } },
        T { "Effects and recording", { { {}, { { 0, "Plug-in effect" }, { 30 }, { 31 }, { 32 } } },
                                       { "Record loops", { { 20, {}, "With effects" }, { 21, {}, "Dry (change effects later)" } } } } },
        T { "PERFORM", { { "Dips in time, on the beat or to another part", { { 0, "Duck (PERFORM)" } } },
                         { "Its own beat repeat, filter and wash", { { duckMenuPerform, {}, "PERFORM on this input..." } } } } },
    };
}

void MainComponent::showInputMenu (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) liveSet.inputs.size()) || i >= inputsView.inputStrips.size())
        return;
    const auto uid = liveSet.inputs[(size_t) i].uid;
    showMenuCard ([this, uid]() -> MenuCard::Built
                  {
                      const int n = inputIndexOf (uid);
                      return n >= 0 && n < inputsView.inputStrips.size() ? inputMenu (n) : MenuCard::Built {};
                  },
                  inputCardLayout(), { 1, 30, 32, 40, duckMenuPerform }, liveGroupColour (liveSet.inputs[(size_t) i].group),
                  "INPUT", inputsView.inputStrips[i]);
}

std::vector<MenuCard::Tile> MainComponent::instrumentCardLayout()
{
    using T = MenuCard::Tile;
    return {
        T { "Instrument", { { {}, { { 1 }, { 3, {}, "Rename..." }, { 4 } } },
                            { {}, { { 0, "Change instrument" }, { 2 } } },
                            { {}, { { 0, "Move to group" } } },
                            { {}, { { 40, {}, "Remove instrument", true } } } } },
        T { "Playing", { { "Where its notes come from", { { 0, "Play from" } } },
                         { "Notes you draw, made into a sample", { { 5, {}, "Piano roll..." } } },
                         { {}, { { 0, "Sustain pedal" }, { 55 } } },
                         { "Names its loops; lays out a Fire's pads", { { 0, "Key:" } } } } },
        T { "Recording and PERFORM", { { "Record loops", { { 30, {}, "With effects" }, { 31, {}, "Dry (change effects later)" } } },
                                       { "Dips in time, on the beat or to another part", { { 0, "Duck (PERFORM)" } } },
                                       { "Its own beat repeat, filter and wash", { { duckMenuPerform, {}, "PERFORM on this instrument..." } } } } },
    };
}

void MainComponent::showInstrumentMenu (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) liveSet.instruments.size()) || i >= inputsView.instrumentStrips.size())
        return;
    const auto uid = liveSet.instruments[(size_t) i].uid;
    showMenuCard ([this, uid]() -> MenuCard::Built
                  {
                      const int n = instrumentIndexOf (uid);
                      return n >= 0 && n < inputsView.instrumentStrips.size() && instrumentEngines[(size_t) n] != nullptr
                                 ? instrumentMenu (n) : MenuCard::Built {};
                  },
                  instrumentCardLayout(), { 1, 2, 3, 40, duckMenuPerform }, liveGroupColour (liveSet.instruments[(size_t) i].group),
                  "INSTRUMENT", inputsView.instrumentStrips[i]);
}

void MainComponent::addMoveToGroupMenu (juce::PopupMenu& m, const juce::String& currentUid)
{
    juce::PopupMenu groups;
    for (int g = 0; g < (int) liveSet.liveGroups.size(); ++g)
        groups.addItem (900 + g, liveSet.liveGroups[(size_t) g].name, true, liveSet.liveGroups[(size_t) g].uid == currentUid);
    m.addSubMenu ("Move to group", groups, liveSet.liveGroups.size() > 1);
    m.addSeparator();
}

MenuCard::Built MainComponent::liveGroupMenu (int g)
{
    if (! juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()) || g >= liveGroupViews.size())
        return {};

    const auto& lg = liveSet.liveGroups[(size_t) g];

    juce::PopupMenu m;
    m.addSectionHeader (lg.name);
    m.addItem (8, lg.collapsed ? "Expand" : "Collapse");
    m.addItem (9, "Collapse all groups");
    m.addItem (10, "Expand all groups");
    m.addSeparator();
    m.addItem (1, "Rename...");
    m.addItem (2, lg.instruments ? "Add an instrument" : "Add an input");
    std::vector<PerformPanel::Target> duckSourceList;
    addDuckMenu (m, "live." + lg.uid, duckSourceList);

    juce::PopupMenu colours;
    for (int c = 0; c < Theme::numRowColours; ++c)
        colours.addColouredItem (50 + c, Theme::rowColourNames[c], Theme::rowColours[c], true, lg.colour == c);
    m.addSubMenu ("Colour", colours);
    m.addSeparator();
    m.addItem (6, "Remove group");

    return { m, [this, g, duckSourceList] (int choice)
    {
        if (g >= (int) liveSet.liveGroups.size())
            return;
        auto& group = liveSet.liveGroups[(size_t) g];

        if (handleDuckMenu ("live." + group.uid, choice, duckSourceList))
            return;

        if (choice == 1)
            askText ("Rename group", group.name, [this, g] (juce::String name)
            {
                if (g < (int) liveSet.liveGroups.size())
                {
                    liveSet.liveGroups[(size_t) g].name = name;
                    updateLiveGroupViews();
                    saveSession();
                }
            });

        if (choice == 8) toggleLiveCollapsed (g);
        if (choice == 9 || choice == 10) setAllCollapsed (choice == 9);

        if (choice == 2)
        {
            if (group.instruments)
                addInstrument (group.uid, &liveGroupViews[g]->addButton);
            else
                addInput (group.uid);
        }

        if (choice >= 50 && choice < 50 + Theme::numRowColours)
        {
            group.colour = choice - 50;
            updateSourceStrips();
            saveSession();
        }

        if (choice == 6)
        {
            if (liveGroupSize (g) == 0)
                removeLiveGroup (g);
            else
                askChoice ("Remove group", "Remove " + group.name + "? Its strips move to another group of the same kind.",
                           { "Remove", "Cancel" }, [this, g] (int c) { if (c == 1) removeLiveGroup (g); });
        }
    } };
}

void MainComponent::addRow (std::function<void (int)> then)
{
    if ((int) liveSet.rows.size() >= LiveSet::maxRows)
    {
        errorMessage = "Up to " + juce::String (LiveSet::maxRows) + " groups - remove one to add another";
        repaint();
        return;
    }

    askText ("Name the new group", "Group " + juce::String ((int) liveSet.rows.size() + 1), [this, then] (juce::String name)
    {
        const int engine = freeEngine();
        if (engine < 0)
            return;

        auto r = LiveSet::makeRow (name, false);
        r.engine = engine;
        r.colour = freshColour();
        liveSet.rows.push_back (std::move (r));
        rebuildRows();
        saveSession();

        if (then)
            then ((int) liveSet.rows.size() - 1);
    });
}

int MainComponent::freeEngine() const
{
    for (int e = 0; e < (int) engines.size(); ++e)
        if (std::none_of (liveSet.rows.begin(), liveSet.rows.end(), [e] (const Row& r) { return r.engine == e; }))
            return e;
    return -1;
}

void MainComponent::toggleCollapsed (int row)
{
    if (! juce::isPositiveAndBelow (row, (int) liveSet.rows.size()))
        return;

    liveSet.rows[(size_t) row].collapsed = ! liveSet.rows[(size_t) row].collapsed;
    updateRowViews();
    layoutRows();
    saveSession();
}

void MainComponent::setAllCollapsed (bool collapse)
{
    for (auto& r : liveSet.rows)
        r.collapsed = collapse;
    for (auto& lg : liveSet.liveGroups)
        lg.collapsed = collapse;
    updateLiveGroupViews();
    updateRowViews();
    layoutRows();
    saveSession();
}

MenuCard::Built MainComponent::rowMenu (int row)
{
    const auto& r = liveSet.rows[(size_t) row];

    juce::PopupMenu m;
    m.addSectionHeader (r.name);
    m.addItem (8, r.collapsed ? "Expand" : "Collapse");
    m.addItem (9, "Collapse all groups");
    m.addItem (10, "Expand all groups");
    m.addSeparator();
    m.addItem (1, "Rename...");
    m.addItem (2, "Add a channel");
    m.addItem (3, "New channels play once", true, r.newSlotsOneShot);
    m.addItem (20, "One-shots cut each other off (like a drum machine)", true, r.choke);
    m.addItem (21, "Assign to pads... (press the first pad)", ! r.slots.empty());
    m.addItem (23, "Switch: one loop at a time, straight in on the beat or bar (for chords and song parts)", true, r.switchLoops);
    std::vector<PerformPanel::Target> duckSourceList;
    addDuckMenu (m, "grp." + r.uid, duckSourceList);

    juce::PopupMenu colours;
    for (int c = 0; c < Theme::numRowColours; ++c)
        colours.addColouredItem (50 + c, Theme::rowColourNames[c], Theme::rowColours[c], true, r.colour == c);
    m.addSubMenu ("Colour", colours);

    m.addItem (7, r.insert.isEmpty() ? juce::String ("Plug-in effect...") : "Plug-in effect: " + r.insert.name + "...");
    m.addSeparator();
    m.addItem (6, "Remove group");

    return { m, [this, row, duckSourceList] (int choice)
    {
        if (row >= (int) liveSet.rows.size())
            return;

        auto& rw = liveSet.rows[(size_t) row];

        if (choice == 1)
            askText ("Rename group", rw.name, [this, row] (juce::String name)
            {
                if (row < (int) liveSet.rows.size())
                {
                    liveSet.rows[(size_t) row].name = name;
                    updateRowViews();
                    pool.refreshUsage();
                    saveSession();
                }
            });

        if (choice == 2) addChannel (row);
        if (choice == 20)
        {
            rw.choke = ! rw.choke;
            infoMessage = rw.name + (rw.choke ? ": each one-shot now cuts off the one before" : ": one-shots now ring over each other");
            saveSession();
        }
        if (choice == 21) assignChopPads (row);
        if (handleDuckMenu ("grp." + rw.uid, choice, duckSourceList))
            return;
        if (choice == 23)
        {
            rw.switchLoops = ! rw.switchLoops;
            infoMessage = rw.name + (rw.switchLoops ? ": one loop at a time - each comes straight in on the beat or bar (Start), and the others stop"
                                                    : ": loops play together again, fading over the fade time");
            saveSession();
            updateRowViews();
        }
        if (choice == 7) showInsertMenu ("grp." + rw.uid, *rowViews[row]);
        if (choice == 8) toggleCollapsed (row);
        if (choice == 9 || choice == 10) setAllCollapsed (choice == 9);

        if (choice == 3)
        {
            rw.newSlotsOneShot = ! rw.newSlotsOneShot;
            saveSession();
        }

        if (choice >= 50 && choice < 50 + Theme::numRowColours)
        {
            rw.colour = choice - 50;
            updateRowViews();
            saveSession();
        }

        if (choice == 6)
        {
            const bool hasSamples = std::any_of (rw.slots.begin(), rw.slots.end(),
                                                 [] (const Slot& s) { return s.file != juce::File(); });
            if (! hasSamples)
                removeRow (row);
            else
                askChoice ("Remove group", "Remove " + rw.name + " and its channels? The samples stay in the Samples list.",
                           { "Remove", "Cancel" }, [this, row] (int c) { if (c == 1) removeRow (row); });
        }
    } };
}

void MainComponent::removeRow (int row)
{
    if (row >= (int) liveSet.rows.size())
        return;

    auto& engine = engineFor (liveSet.rows[(size_t) row]);
    engine.stopAll (0.5);
    engine.getFx().setSettings ({});
    insertWindows.erase ("grp." + liveSet.rows[(size_t) row].uid);
    engine.getInsert().setPlugin (nullptr);
    liveSet.rows.erase (liveSet.rows.begin() + row);
    rebuildRows();
    pool.refreshUsage();
    saveSession();
}

void MainComponent::addChannel (int row)
{
    auto& r = liveSet.rows[(size_t) row];
    r.slots.push_back ({});
    r.slots.back().oneShot = r.newSlotsOneShot;
    updateRowViews();
    saveSession();
}

juce::PopupMenu MainComponent::channelMenu (int row, int slot, std::vector<double>& tempoChoices,
                                           juce::PopupMenu* tempoOut, juce::PopupMenu* transposeOut,
                                           juce::PopupMenu* chopOut, juce::PopupMenu* remixOut)
{
    tempoChoices.clear();
    const auto& r = liveSet.rows[(size_t) row];
    const auto& s = r.slots[(size_t) slot];
    const bool hasFile = s.file != juce::File();

    juce::PopupMenu m;
    m.addSectionHeader (hasFile ? (s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension()) : juce::String ("Empty channel"));
    m.addItem (1, hasFile ? "Replace sample..." : "Load sample...");
    m.addItem (2, "Rename...", hasFile);
    m.addSeparator();
    m.addItem (3, "Loop", true, ! s.oneShot);
    m.addItem (4, "Play once", true, s.oneShot);

    // For samples that weren't cut as loops: blend the end into the start.
    juce::PopupMenu smooth;
    for (int i = 0; i < (int) std::size (smoothOptions); ++i)
        smooth.addItem (30 + i, smoothOptions[i] == 0.0 ? juce::String ("Off (sample is already a loop)")
                                                        : "Blend over " + juce::String (smoothOptions[i]) + " s",
                        true, std::abs (s.smoothSeconds - smoothOptions[i]) < 0.01);
    m.addSubMenu ("Smooth loop point", smooth, hasFile && ! s.oneShot);
    m.addItem (50, "Play reversed", hasFile, s.reverse);
    m.addItem (60, s.shape.isSet() ? juce::String ("Edit sample... (trimmed / shaped)") : juce::String ("Edit sample... (trim, fades, gain)"), hasFile);

    // Tempo: from a BPM in the file name, or from the loop's length as a whole number of bars.
    juce::PopupMenu tempo;
    if (hasFile && ! s.oneShot)
    {
        if (const double named = TempoGuess::fromName (s.file.getFileNameWithoutExtension()); named > 0.0)
        {
            tempoChoices.push_back (named);
            tempo.addItem (200, "From the name: " + juce::String (named, 2) + " BPM");
            tempo.addSeparator();
        }

        if (auto cached = clipCache.find (clipKey (s)); cached != clipCache.end())
        {
            const double seconds = cached->second->data.getNumSamples() / cached->second->sampleRate;
            for (auto& option : TempoGuess::fromLength (seconds, liveSet.beatsPerBar))
            {
                tempo.addItem (200 + (int) tempoChoices.size(),
                               juce::String (option.bars) + (option.bars == 1 ? " bar" : " bars") + " = " + juce::String (option.bpm, 2) + " BPM",
                               true, std::abs (option.bpm - liveSet.bpm) < 0.01);
                tempoChoices.push_back (option.bpm);
            }
        }
        else
        {
            tempo.addItem (-1, "Loading the loop - try again in a moment", false);
        }
    }
    m.addSubMenu ("Set BPM from this loop", tempo, ! tempoChoices.empty());
    if (tempoOut != nullptr)
        *tempoOut = tempo;
    m.addItem (61, "Follow the tempo (stretch to the BPM)", hasFile && ! s.oneShot, followsTempo (s));
    juce::PopupMenu speed;
    speed.addItem (70, "Half-time (half speed, same pitch)", true, followsTempo (s) && s.speed < 0 && ! s.spreadHits);
    speed.addItem (73, "Half-time for drums (the hits move apart, not stretched)", true, followsTempo (s) && s.speed < 0 && s.spreadHits);
    speed.addItem (71, "Normal", true, ! followsTempo (s) || s.speed == 0);
    speed.addItem (72, "Double-time (twice the speed, same pitch)", true, followsTempo (s) && s.speed > 0);
    m.addSubMenu ("Speed", speed, hasFile && ! s.oneShot);
    // Transpose: to real keys when its key is known, else (and always, in a submenu) by semitones.
    juce::String keyFrom;
    const auto key = keyOf (r, s, &keyFrom);
    auto signedSteps = [] (int st) { return st == 0 ? juce::String ("0") : (st > 0 ? "+" : "") + juce::String (st); };
    juce::PopupMenu bySemitones;
    for (int st = 12; st >= -12; --st)
    {
        if (st == 0)
            bySemitones.addSeparator();
        bySemitones.addItem (312 + st, st == 0 ? juce::String ("Original key") : signedSteps (st)
                                           + (std::abs (st) == 1 ? " semitone" : " semitones") + (std::abs (st) == 12 ? " (an octave)" : ""),
                             true, s.semitones == st);
        if (st == 0)
            bySemitones.addSeparator();
    }
    juce::PopupMenu transpose;
    if (key.valid())
    {
        transpose.addSectionHeader ("Its key: " + MusicKey::name (key) + " (" + keyFrom + ")");
        PadLayout playing;
        const auto setKey = currentKey (playing) ? MusicKey::parse (playing.keyName()) : MusicKey::Key();
        if (setKey.valid())
        {
            const int st = MusicKey::offset (key.root, MusicKey::matchingRoot (key, setKey));
            transpose.addItem (345, "Match the instruments (" + MusicKey::name (setKey) + "):  "
                                    + MusicKey::name (MusicKey::transposed (key, st)) + "  (" + signedSteps (st) + ")",
                               true, false);
            transpose.addSeparator();
        }
        for (int st = 6; st >= -5; --st)
            transpose.addItem (330 + (key.root + st + 12) % 12,
                               MusicKey::name (MusicKey::transposed (key, st)) + (st == 0 ? juce::String ("  (original)") : "  (" + signedSteps (st) + ")"),
                               true, s.semitones == st || (st == 0 && s.semitones == 0));
        transpose.addSeparator();
        transpose.addSubMenu ("By semitones (octaves too)", bySemitones);
    }
    else
    {
        transpose.addSectionHeader ("Set its key (below) to pick keys by name");
        for (int st = 12; st >= -12; --st)
        {
            if (st == 0)
                transpose.addSeparator();
            transpose.addItem (312 + st, st == 0 ? juce::String ("Original key") : signedSteps (st)
                                             + (std::abs (st) == 1 ? " semitone" : " semitones") + (std::abs (st) == 12 ? " (an octave)" : ""),
                               true, s.semitones == st);
            if (st == 0)
                transpose.addSeparator();
        }
    }
    juce::PopupMenu keyMajor, keyMinor, itsKey;
    for (int n = 0; n < 12; ++n)
    {
        keyMajor.addItem (350 + n, juce::String (PadLayout::noteNames[n]) + " major", true, key.valid() && ! key.minor && key.root == n);
        keyMinor.addItem (370 + n, juce::String (PadLayout::noteNames[n]) + " minor", true, key.valid() && key.minor && key.root == n);
    }
    itsKey.addSectionHeader ("The key it was recorded or written in");
    itsKey.addSubMenu ("Major", keyMajor);
    itsKey.addSubMenu ("Minor", keyMinor);
    itsKey.addItem (349, s.keyRoot >= 0 ? "Read it from the name again" : "Read from its name", s.keyRoot >= 0);
    transpose.addSeparator();
    transpose.addSubMenu ("Its key" + juce::String (key.valid() ? ": " + MusicKey::name (key) : juce::String (" (not set)")), itsKey);
    // How long a playing loop takes to move into its new key (for every channel in the set).
    juce::PopupMenu changeOver;
    const int bpb = liveSet.beatsPerBar;
    const double lengths[] = { 0.0, 1.0, 2.0, (double) bpb, 2.0 * bpb, 4.0 * bpb, 8.0 * bpb };
    for (int k = 0; k < (int) std::size (lengths); ++k)
    {
        const double beats = lengths[k];
        const double bars = beats / bpb;
        const auto label = beats == 0.0 ? juce::String ("At once")
                         : beats < bpb   ? juce::String ((int) beats) + (beats == 1.0 ? " beat" : " beats")
                                         : juce::String ((int) bars) + (bars == 1.0 ? " bar" : " bars");
        const double seconds = beats * 60.0 / juce::jmax (20.0, liveSet.bpm);
        changeOver.addItem (390 + k, label + (beats > 0.0 ? "  (" + (seconds < 10.0 ? juce::String (seconds, 1) : juce::String (juce::roundToInt (seconds))) + " s now)" : juce::String()),
                            true, std::abs (liveSet.keyChangeBeats - beats) < 0.01);
    }
    transpose.addSubMenu ("Key changes blend over", changeOver);
    const auto nowKey = MusicKey::transposed (key, s.semitones);
    m.addSubMenu ("Transpose" + juce::String (s.semitones == 0 ? juce::String()
                                              : " (" + (key.valid() ? MusicKey::name (nowKey) + ", " : juce::String()) + signedSteps (s.semitones) + ")"),
                  transpose, hasFile);
    if (transposeOut != nullptr)
        *transposeOut = transpose;
    m.addSeparator();
    juce::PopupMenu chop;
    chop.addSectionHeader ("Single hits, as a kit (drums)");
    chop.addItem (500, "Up to 16 pads");
    chop.addItem (501, "Up to 32 pads");
    chop.addSectionHeader ("Into equal parts (anything)");
    for (int k = 0; k < 4; ++k)
    {
        // How long each part is, when the loop's length in beats is known: 4 parts of an
        // 8-bar loop are 2 bars each, which sounds like the whole loop on a pad.
        juce::String each;
        if (s.beats > 0.0)
        {
            const double beats = s.beats / (4 << k);
            const double bars = beats / juce::jmax (1, bpb);
            auto amount = [] (double v, const char* one, const char* many)
            {
                return v == 0.5 ? juce::String ("half a ") + one
                                : (v == std::floor (v) ? juce::String ((int) v) : juce::String (v, 2)) + " " + (v == 1.0 ? one : many);
            };
            each = "  (" + (bars >= 1.0 && bars == std::floor (bars) ? amount (bars, "bar", "bars") : amount (beats, "beat", "beats")) + " each)";
        }
        chop.addItem (502 + k, juce::String (4 << k) + " parts" + each);
    }
    m.addSubMenu ("Chop to pads", chop, hasFile && (int) liveSet.rows.size() < LiveSet::maxRows);
    if (chopOut != nullptr)
        *chopOut = chop;
    juce::PopupMenu remix;
    if (s.remixPreset >= 0)
    {
        remix.addItem (650, juce::String ("Again: another take of ") + Remix::name (s.remixPreset), s.remixOf.isNotEmpty());
        remix.addSeparator();
    }
    auto presets = [&remix] (const char* header, std::initializer_list<int> list)
    {
        remix.addSectionHeader (header);
        for (int p : list)
            remix.addItem (600 + p, Remix::name (p));
    };
    presets ("Favourites", { Remix::shuffleBar, Remix::surprise, Remix::halfTime, Remix::stutterFill, Remix::reverseTail, Remix::boomBap });
    presets ("Grooves", { Remix::doubleTime, Remix::fourFloor, Remix::jungle, Remix::drumAndBass, Remix::trapHats });
    presets ("Fills (at the end of the loop)", { Remix::snareRoll, Remix::dropOut, Remix::tapeStop });
    presets ("Feel", { Remix::skipSwing, Remix::ghostNotes, Remix::pitched, Remix::reverseSprinkle, Remix::mirror });
    presets ("Vocals, melodies, pads", { Remix::glitch, Remix::stutterVocal, Remix::reverseSwells });
    m.addSubMenu ("Auto-chop (a new loop)", remix, hasFile && ! s.oneShot);
    if (remixOut != nullptr)
        *remixOut = remix;
    m.addItem (40, "Overdub on this loop", hasFile && ! s.oneShot && s.playing);
    m.addItem (41, "Undo last overdub", s.undoClip != nullptr);
    m.addSeparator();
    m.addItem (5, "Move left", slot > 0);
    m.addItem (6, "Move right", slot < (int) r.slots.size() - 1);
    m.addItem (7, "Clear", hasFile);
    m.addItem (8, "Remove channel");

    return m;
}

void MainComponent::showChannelMenu (int row, int slot)
{
    std::vector<double> tempoChoices;
    auto m = channelMenu (row, slot, tempoChoices);
    m.showMenuAsync (juce::PopupMenu::Options(), [this, row, slot, tempoChoices] (int choice)
    {
        channelChoice (row, slot, choice, tempoChoices);
    });
}

bool MainComponent::slotIndices (int slotId, int& row, int& slot) const
{
    for (size_t r = 0; r < liveSet.rows.size(); ++r)
        for (size_t s = 0; s < liveSet.rows[r].slots.size(); ++s)
            if (liveSet.rows[r].slots[s].id == slotId)
            {
                row = (int) r;
                slot = (int) s;
                return true;
            }
    return false;
}

ChannelPanel::State MainComponent::channelPanelState (int row, int slot)
{
    const auto& r = liveSet.rows[(size_t) row];
    const auto& s = r.slots[(size_t) slot];
    ChannelPanel::State st;
    st.hasFile = s.file != juce::File();
    st.title = st.hasFile ? (s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension()) : juce::String ("Empty channel");
    st.oneShot = s.oneShot;
    st.reverse = s.reverse;
    st.follows = followsTempo (s);
    st.speed = followsTempo (s) ? s.speed : 0;
    st.spreadHits = s.spreadHits;
    st.shaped = s.shape.isSet();
    st.playing = s.playing;
    st.canUndoDub = s.undoClip != nullptr;
    st.canChop = (int) liveSet.rows.size() < LiveSet::maxRows;
    st.canMoveLeft = slot > 0;
    st.canMoveRight = slot < (int) r.slots.size() - 1;
    st.semitones = s.semitones;
    for (int i = 0; i < (int) std::size (smoothOptions); ++i)
        if (std::abs (s.smoothSeconds - smoothOptions[i]) < 0.01)
            st.smoothIndex = i;
    st.canSetBpm = st.hasFile && ! s.oneShot;

    auto signedSteps = [] (int n) { return (n > 0 ? "+" : "") + juce::String (n); };
    juce::String keyFrom;
    const auto key = keyOf (r, s, &keyFrom);
    st.keyText = key.valid() ? "in " + MusicKey::name (key) + " (" + keyFrom + ")" : juce::String ("key not set");
    st.transposeText = s.semitones == 0 ? juce::String ("Original")
                     : key.valid() ? MusicKey::name (MusicKey::transposed (key, s.semitones)) + " (" + signedSteps (s.semitones) + ")"
                                   : signedSteps (s.semitones) + (std::abs (s.semitones) == 1 ? " semitone" : " semitones");
    if (key.valid())
    {
        PadLayout playing;
        const auto setKey = currentKey (playing) ? MusicKey::parse (playing.keyName()) : MusicKey::Key();
        if (setKey.valid())
        {
            const int steps = MusicKey::offset (key.root, MusicKey::matchingRoot (key, setKey));
            st.canMatch = true;
            st.matchText = "Match the instruments (" + MusicKey::name (setKey) + "): "
                         + MusicKey::name (MusicKey::transposed (key, steps)) + " (" + signedSteps (steps) + ")";
        }
    }
    if (s.remixPreset >= 0 && s.remixOf.isNotEmpty())
    {
        st.again = true;
        st.againText = juce::String ("Again: another take of ") + Remix::name (s.remixPreset);
    }
    return st;
}

void MainComponent::refreshChannelPanel()
{
    if (openChannelPanel == nullptr)
        return;
    int row = 0, slot = 0;
    if (slotIndices (openChannelSlotId, row, slot))
        openChannelPanel->setState (channelPanelState (row, slot));
    else if (auto* box = openChannelPanel->findParentComponentOfClass<juce::CallOutBox>())
        box->dismiss();   // its channel was removed
}

void MainComponent::showChannelPanel (int row, int slot)
{
    auto* card = rowViews[row]->getCard (slot);
    if (card == nullptr)
        return showChannelMenu (row, slot);

    const auto& r = liveSet.rows[(size_t) row];
    const int id = r.slots[(size_t) slot].id;
    auto panel = std::make_unique<ChannelPanel> (channelPanelState (row, slot), Theme::rowColour (r.colour));
    panel->onChoice = [this, id] (int choice)
    {
        int rw = 0, sl = 0;
        if (! slotIndices (id, rw, sl))
            return;
        std::vector<double> tempoChoices;
        channelChoice (rw, sl, choice, tempoChoices);
        refreshChannelPanel();
    };
    panel->onMore = [this, id] (ChannelPanel::More which, juce::Component& from)
    {
        int rw = 0, sl = 0;
        if (! slotIndices (id, rw, sl))
            return;
        std::vector<double> tempoChoices;
        juce::PopupMenu tempo, transpose, chop, remix;
        auto all = channelMenu (rw, sl, tempoChoices, &tempo, &transpose, &chop, &remix);
        using M = ChannelPanel::More;
        auto menu = which == M::tempo ? tempo : which == M::transpose ? transpose
                  : which == M::chop ? chop : which == M::autoChop ? remix : all;
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&from), [this, id, tempoChoices] (int choice)
        {
            int r2 = 0, s2 = 0;
            if (choice == 0 || ! slotIndices (id, r2, s2))
                return;
            // Choices that change the layout or open a dialog close the card first.
            if (choice == 1 || choice == 2 || choice == 60 || (choice >= 5 && choice <= 8) || (choice >= 500 && choice <= 505))
                if (openChannelPanel != nullptr)
                    if (auto* box = openChannelPanel->findParentComponentOfClass<juce::CallOutBox>())
                        box->dismiss();
            channelChoice (r2, s2, choice, tempoChoices);
            refreshChannelPanel();
        });
    };
    openChannelPanel = panel.get();
    openChannelSlotId = id;
    juce::CallOutBox::launchAsynchronously (std::move (panel), card->getScreenBounds(), nullptr);
}

void MainComponent::channelChoice (int row, int slot, int choice, const std::vector<double>& tempoChoices)
{
    {
        if (row >= (int) liveSet.rows.size() || slot >= (int) liveSet.rows[(size_t) row].slots.size())
            return;

        auto& rw = liveSet.rows[(size_t) row];
        auto& sl = rw.slots[(size_t) slot];

        if (choice == 700)
        {
            performTarget = "ch." + sl.uid;
            if (openChannelPanel != nullptr)
                if (auto* box = openChannelPanel->findParentComponentOfClass<juce::CallOutBox>())
                    box->dismiss();
            showPerformPanel();
            return;
        }

        if (choice >= 200 && choice < 200 + (int) tempoChoices.size())
        {
            setBpm (tempoChoices[(size_t) (choice - 200)]);

            // If it's playing, its start is beat 1: line the beat lights up with it.
            if (sl.playing && sl.anchor >= 0)
                beatAnchor = sl.anchor;

            infoMessage = "BPM " + juce::String (liveSet.bpm, 2) + " from "
                        + (sl.label.isNotEmpty() ? sl.label : sl.file.getFileNameWithoutExtension())
                        + (sl.playing ? " - beat 1 lined up with it" : " - play it to line up beat 1");
            repaint();
            return;
        }

        if (choice == 1)
            browseForFiles ("Choose a sample", false, [this, row, slot] (juce::Array<juce::File> files)
            {
                if (row < (int) liveSet.rows.size())
                    assignToChannels (row, slot, files);
            });

        if (choice == 2)
            askText ("Rename channel", sl.label.isNotEmpty() ? sl.label : sl.file.getFileNameWithoutExtension(),
                     [this, id = sl.id] (juce::String name)
                     {
                         if (auto [r, s] = liveSet.findSlot (id); s != nullptr)
                         {
                             s->label = name;
                             updateRowViews();
                             saveSession();
                         }
                     });

        if (choice == 3 || choice == 4)
        {
            if (choice == 4)
                stopSlot (rw, sl);
            sl.oneShot = choice == 4;
            updateRowViews();
            saveSession();
        }

        if (choice >= 30 && choice < 30 + (int) std::size (smoothOptions))
        {
            sl.smoothSeconds = smoothOptions[choice - 30];
            withClip (sl, nullptr);

            // If it's playing, crossfade from the old version to the new one.
            if (sl.playing)
            {
                stopSlot (rw, sl);
                startLoop (row, slot, false);
            }

            updateRowViews();
            saveSession();
        }

        if (choice >= 390 && choice < 397)   // how long key changes take
        {
            const int bpb = liveSet.beatsPerBar;
            const double lengths[] = { 0.0, 1.0, 2.0, (double) bpb, 2.0 * bpb, 4.0 * bpb, 8.0 * bpb };
            liveSet.keyChangeBeats = lengths[choice - 390];
            infoMessage = liveSet.keyChangeBeats == 0.0 ? juce::String ("Key changes now happen at once")
                        : "Key changes now blend over " + juce::String ((int) liveSet.keyChangeBeats) + (liveSet.keyChangeBeats == 1.0 ? " beat" : " beats")
                              + " (" + juce::String (liveSet.keyChangeBeats * 60.0 / juce::jmax (20.0, liveSet.bpm), 1) + " s at this tempo)";
            saveSession();
            return;
        }
        if (choice >= 330 && choice < 342)   // a key by name: the nearest way there
        {
            if (const auto k = keyOf (rw, sl); k.valid())
            {
                if (sl.id == overdubSlotId)
                    stopOverdubbing();
                setTranspose (sl, MusicKey::offset (k.root, choice - 330));
            }
            return;
        }
        if (choice == 345)   // match the key the instruments are in
        {
            PadLayout playing;
            const auto k = keyOf (rw, sl);
            const auto target = currentKey (playing) ? MusicKey::parse (playing.keyName()) : MusicKey::Key();
            if (k.valid() && target.valid())
            {
                if (sl.id == overdubSlotId)
                    stopOverdubbing();
                setTranspose (sl, MusicKey::offset (k.root, MusicKey::matchingRoot (k, target)));
            }
            return;
        }
        if (choice == 349 || (choice >= 350 && choice < 362) || (choice >= 370 && choice < 382))   // its own key
        {
            sl.keyRoot = choice == 349 ? -1 : (choice - 350) % 20;
            sl.keyMinor = choice >= 370;
            infoMessage = (sl.label.isNotEmpty() ? sl.label : sl.file.getFileNameWithoutExtension()) + " is in "
                        + (keyOf (rw, sl).valid() ? MusicKey::name (keyOf (rw, sl)) : juce::String ("an unknown key"))
                        + " - Transpose now offers keys by name";
            saveSession();
            return;
        }

        if (choice >= 300 && choice <= 324)
        {
            if (sl.id == overdubSlotId)
                stopOverdubbing();
            setTranspose (sl, choice - 312);
            return;
        }

        if (choice >= 600 && choice < 600 + Remix::numPresets)
        {
            autoChop (row, slot, choice - 600);
            return;
        }
        if (choice == 650)
        {
            int sr = -1, ss = -1;
            if (findSlotByUid (sl.remixOf, sr, ss))
                autoChop (sr, ss, sl.remixPreset, sl.id);
            else
            {
                errorMessage = "The loop this was made from isn't in the set any more - Again needs it";
                repaint();
            }
            return;
        }

        if (choice >= 500 && choice <= 505)
        {
            chopToPads (row, slot, choice <= 501, choice == 500 ? 16 : choice == 501 ? 32 : 4 << (choice - 502));
            return;
        }

        if (choice == 61)
        {
            if (sl.id == overdubSlotId)
                stopOverdubbing();
            setFollowsTempo (rw, sl, ! followsTempo (sl));
            return;
        }

        if (choice >= 70 && choice <= 72)
        {
            setSpeed (rw, sl, choice - 71);
            return;
        }
        if (choice == 73)
        {
            setSpeed (rw, sl, -1, true);
            return;
        }

        if (choice == 50)
        {
            if (sl.id == overdubSlotId)
                stopOverdubbing();

            sl.reverse = ! sl.reverse;

            // An edited loop flips in memory; anything else loads its reversed version.
            if (sl.liveClip != nullptr)
            {
                sl.liveClip = makeReversed (*sl.liveClip);
                if (sl.undoClip != nullptr)
                    sl.undoClip = makeReversed (*sl.undoClip);
                clipCache[clipKey (sl)] = sl.liveClip;
            }

            // Short crossfade to the flipped sound, keeping the loop's timing.
            withClip (sl, [this, id = sl.id] (LoopClipPtr clip)
            {
                auto [r, s] = liveSet.findSlot (id);
                if (clip != nullptr && s != nullptr && ! s->oneShot)
                    swapPlayingClip (*r, *s, clip);
            });

            infoMessage = (sl.label.isNotEmpty() ? sl.label : sl.file.getFileNameWithoutExtension())
                        + (sl.reverse ? " plays reversed" : " plays forwards");
            updateRowViews();
            saveSession();
        }

        if (choice == 60)
            showSampleEditor (row, slot);

        if (choice == 40 || choice == 41)
        {
            if (looper.getState() == Looper::State::overdubbing)
                stopOverdubbing();

            dubTargetId = sl.id;
            if (choice == 40) dubPressed();
            else              undoPressed();
        }

        if (choice == 5 || choice == 6) moveChannel (row, slot, choice == 5 ? -1 : 1);

        if (choice == 7)
        {
            stopSlot (rw, sl);
            engineFor (rw).setOwnerFx (sl.id, {});
            sl = {};
            sl.oneShot = rw.newSlotsOneShot;
            updateRowViews();
            pool.refreshUsage();
            saveSession();
        }

        if (choice == 8) removeChannel (row, slot);
    }
}

void MainComponent::removeChannel (int row, int slot)
{
    auto& r = liveSet.rows[(size_t) row];
    stopSlot (r, r.slots[(size_t) slot]);
    engineFor (r).setOwnerFx (r.slots[(size_t) slot].id, {});
    r.slots.erase (r.slots.begin() + slot);
    updateRowViews();
    pool.refreshUsage();
    saveSession();
}

void MainComponent::moveChannel (int row, int slot, int delta)
{
    auto& r = liveSet.rows[(size_t) row];
    std::swap (r.slots[(size_t) slot], r.slots[(size_t) (slot + delta)]);
    updateRowViews();
    saveSession();
}

void MainComponent::assignToChannels (int row, int firstSlot, const juce::Array<juce::File>& files)
{
    auto& r = liveSet.rows[(size_t) row];

    for (int i = 0; i < files.size(); ++i)
    {
        const auto index = (size_t) (firstSlot + i);
        while (r.slots.size() <= index)
        {
            r.slots.push_back ({});
            r.slots.back().oneShot = r.newSlotsOneShot;
        }

        auto& s = r.slots[index];
        if (s.file == juce::File())
            s.oneShot = r.newSlotsOneShot;
        s.file = files[i];
        s.label = files[i].getFileNameWithoutExtension();
        withClip (s, nullptr);   // load now so the first press is instant
    }

    addToPool (files);
    updateRowViews();
    saveSession();
}

void MainComponent::appendToRow (int row, const juce::Array<juce::File>& files)
{
    // Fill empty channels first, then add new ones.
    auto& r = liveSet.rows[(size_t) row];
    size_t next = 0;

    for (auto& f : files)
    {
        while (next < r.slots.size() && r.slots[next].file != juce::File())
            ++next;

        assignToChannels (row, (int) next, { f });
        ++next;
    }
}

void MainComponent::setRowMuted (int row, bool muted)
{
    auto& r = liveSet.rows[(size_t) row];
    r.muted = muted;
    engineFor (r).setMuted (muted);
    rowViews[row]->strip.muteButton.setToggleState (muted, juce::dontSendNotification);
    updateMidiLeds();
    saveSession();
}

//==============================================================================
void MainComponent::setupInputStrip (int i, SourceStrip& s)
{
    const auto faderTarget = "inputFader." + juce::String (i);

    s.strip.fader.onValueChange = [this, i]
    {
        auto& in = liveSet.inputs[(size_t) i];
        in.faderDb = inputsView.inputStrips[i]->strip.fader.getValue();
        inputEngines[(size_t) i]->setGain (dbToGain (in.faderDb));
        saveSession();
    };
    s.strip.fader.onDragStart = [this, faderTarget] { takeover[faderTarget].locked = false; };
    s.strip.fader.onRightClick = [this, faderTarget, i] { showLearnMenu (faderTarget, liveSet.inputs[(size_t) i].name + " fader"); };

    s.strip.muteButton.onClick = [this, i]
    {
        liveSet.inputs[(size_t) i].muted = inputsView.inputStrips[i]->strip.muteButton.getToggleState();
        applyInput (i);
        saveSession();
    };
    s.strip.muteButton.onRightClick = [this, i] { showLearnMenu ("inputMute." + juce::String (i), liveSet.inputs[(size_t) i].name + " mute"); };

    s.onFirstButton = [this, i]
    {
        liveSet.inputs[(size_t) i].monitor = ! liveSet.inputs[(size_t) i].monitor;
        applyInput (i);
        saveSession();
    };

    s.onFx = [this, i]
    {
        const auto& in = liveSet.inputs[(size_t) i];
        showFxPanel (*inputsView.inputStrips[i], in.name, in.fx, liveGroupColour (in.group), [this, i] (const FxSettings& fx)
        {
            liveSet.inputs[(size_t) i].fx = fx;
            applyInput (i);
            saveSession();
        }, "in." + juce::String (i));
    };

    s.onMenu = [this, i] { showInputMenu (i); };
    s.onArm = [this, i] { setArmed (i, ! liveSet.inputs[(size_t) i].armed); };
    disableKeyboardFocus (s);
}

void MainComponent::setupInputs()
{
    looperBar.recButton.onClick = [this] { recPressed(); };
    looperBar.recButton.onRightClick = [this] { showLearnMenu ("rec", "Record"); };
    looperBar.dubButton.onClick = [this] { dubPressed(); };
    looperBar.dubButton.onRightClick = [this] { showLearnMenu ("dub", "Overdub"); };
    looperBar.undoButton.onClick = [this] { undoPressed(); };
    looperBar.undoButton.onRightClick = [this] { showLearnMenu ("undo", "Undo overdub"); };
    looperBar.lengthBox.onChange = [this]
    {
        liveSet.loopLength = (LiveSet::LoopLength) (looperBar.lengthBox.getSelectedId() - 1);
        saveSession();
    };
    looperBar.firstNoteButton.onClick = [this]
    {
        liveSet.recordOnFirstNote = looperBar.firstNoteButton.getToggleState();
        infoMessage = liveSet.recordOnFirstNote ? "REC now waits for your first note and lines the loop up with the beat"
                                                : "REC starts as before (now, or on the next bar)";
        saveSession();
    };

    addAndMakeVisible (looperBar);
}

void MainComponent::applyInput (int i)
{
    const auto& in = liveSet.inputs[(size_t) i];
    auto& engine = *inputEngines[(size_t) i];
    engine.setGain (dbToGain (in.faderDb));
    engine.setMuted (in.muted);
    engine.setMonitor (in.monitor);
    engine.setSource (in.channel, in.stereo);
    engine.setArmed (in.armed);
    engine.setRecordWithFx (in.recordWithFx);
    engine.getFx().setSettings (in.fx);
    activeInputs = (int) liveSet.inputs.size();

    updateSourceStrips();   // makes the strip if the input is new
    auto& strip = inputsView.inputStrips[i]->strip;
    strip.fader.setValue (in.faderDb, juce::dontSendNotification);
    strip.muteButton.setToggleState (in.muted, juce::dontSendNotification);
}

void MainComponent::addInput (const juce::String& groupUid)
{
    if ((int) liveSet.inputs.size() >= LiveSet::maxInputs)
    {
        errorMessage = "Up to " + juce::String (LiveSet::maxInputs) + " inputs in a set";
        repaint();
        return;
    }

    // It takes the first interface input no other strip uses - or, with all of them taken
    // (a two-input interface), input 1 again: the same mic through different effects.
    int available = LiveSet::maxDeviceInputs;
    if (auto* device = deviceManager.getCurrentAudioDevice())
        available = juce::jlimit (1, LiveSet::maxDeviceInputs, device->getInputChannelNames().size());

    juce::Array<int> used;
    for (const auto& in : liveSet.inputs)
    {
        used.add (in.channel);
        if (in.stereo)
            used.add (in.channel + 1);
    }
    int channel = 0;
    while (used.contains (channel))
        ++channel;

    LiveSet::Input in;
    in.group = groupUid.isNotEmpty() ? groupUid : liveSet.firstLiveGroup (false) != nullptr ? liveSet.firstLiveGroup (false)->uid : juce::String();
    in.channel = channel < available ? channel : 0;
    in.name = "Input " + juce::String ((int) liveSet.inputs.size() + 1);
    liveSet.inputs.push_back (in);

    const int i = (int) liveSet.inputs.size() - 1;
    inputPluginWindows[(size_t) i].reset();
    inputEngines[(size_t) i]->setInsert (nullptr);
    applyInput (i);
    saveSession();

    infoMessage = in.name + " added on interface input " + juce::String (in.channel + 1) + " - right-click its name to pick another";
    repaint();
}

void MainComponent::removeInput (int i)
{
    const int count = (int) liveSet.inputs.size();
    if (i >= count || count <= 1)
        return;

    if (liveSet.inputs[(size_t) i].armed)
        setArmed (i, false);

    ++inputGeneration;          // indices are about to shift
    activeInputs = count - 1;   // the audio thread lets go of the last engine first

    for (int j = i; j < count; ++j)
        inputPluginWindows[(size_t) j].reset();

    // Slide the later inputs down one place, plug-ins and all.
    inputEngines[(size_t) i]->setInsert (nullptr);
    for (int j = i + 1; j < count; ++j)
        inputEngines[(size_t) (j - 1)]->setInsert (inputEngines[(size_t) j]->setInsert (nullptr));

    // Their MIDI moves down with them.
    for (const juce::String prefix : { "inputFader.", "inputMute.", "arm." })
    {
        midiMap.clear (prefix + juce::String (i));
        for (int j = i + 1; j < count; ++j)
            if (const auto binding = midiMap.get (prefix + juce::String (j)); binding.isValid())
            {
                midiMap.clear (prefix + juce::String (j));
                midiMap.bind (prefix + juce::String (j - 1), binding);
            }
    }
    // Effect knobs too ("fx.in.<j>.<knob>"): note them all first, then move them.
    std::vector<std::pair<juce::String, MidiBinding>> moving;
    for (auto& t : midiMap.getTargets())
        if (t.startsWith ("fx.in."))
        {
            const int j = t.fromFirstOccurrenceOf ("fx.in.", false, false).upToFirstOccurrenceOf (".", false, false).getIntValue();
            if (j >= i)
            {
                if (j > i)
                    moving.push_back ({ "fx.in." + juce::String (j - 1) + "." + t.fromLastOccurrenceOf (".", false, false), midiMap.get (t) });
                midiMap.clear (t);
            }
        }
    for (auto& [t, binding] : moving)
        midiMap.bind (t, binding);
    saveMidiMap();

    liveSet.inputs.erase (liveSet.inputs.begin() + i);
    for (int j = i; j < (int) liveSet.inputs.size(); ++j)
        applyInput (j);
    updateSourceStrips();
    updateMidiLeds();
    saveSession();
}

MenuCard::Built MainComponent::inputMenu (int i)
{
    const auto& in = liveSet.inputs[(size_t) i];

    // The interface's inputs, by name where the driver gives one: singly, or in stereo pairs.
    juce::StringArray names;
    if (auto* device = deviceManager.getCurrentAudioDevice())
        names = device->getInputChannelNames();
    names.removeRange (LiveSet::maxDeviceInputs, names.size());
    // An input the set was saved with on a bigger interface stays listed, so it can be seen and changed.
    const int available = juce::jmax (2, names.size(), in.channel + (in.stereo ? 2 : 1));

    juce::PopupMenu mono, pairs;
    for (int c = 0; c < available; ++c)
    {
        const auto driverName = c < names.size() ? names[c] : juce::String ("not on this interface");
        const auto label = "Input " + juce::String (c + 1);
        mono.addItem (100 + c, driverName.isNotEmpty() && driverName != label ? label + "  (" + driverName + ")" : label,
                      true, ! in.stereo && in.channel == c);
    }
    for (int c = 0; c + 1 < available; c += 2)
        pairs.addItem (200 + c, "Inputs " + juce::String (c + 1) + " + " + juce::String (c + 2), true, in.stereo && in.channel == c);

    juce::PopupMenu m;
    m.addSectionHeader (in.name);
    m.addItem (1, "Rename...");
    m.addSeparator();
    m.addSubMenu ("Mono input" + (in.stereo ? juce::String() : ":  " + juce::String (in.channel + 1)), mono);
    m.addSubMenu ("Stereo pair" + (in.stereo ? ":  " + juce::String (in.channel + 1) + " + " + juce::String (in.channel + 2) : juce::String()), pairs);
    m.addSeparator();

    // An effect plug-in that runs first: pitch correction, vocoder, anything.
    auto* plugin = inputEngines[(size_t) i]->getInsert();
    const auto effects = effectTypes();
    juce::PopupMenu pluginMenu;
    juce::KnownPluginList::addToMenu (pluginMenu, effects, juce::KnownPluginList::sortByManufacturer,
                                      plugin != nullptr ? plugin->getPluginDescription().createIdentifierString() : juce::String());
    if (effects.isEmpty())
        pluginMenu.addItem (-1, "No effect plug-ins found yet - scan first", false);
    m.addSubMenu (plugin != nullptr ? "Plug-in effect: " + plugin->getName() : juce::String ("Plug-in effect"), pluginMenu);
    m.addItem (30, plugin != nullptr ? "Open " + plugin->getName() : juce::String ("Open plug-in"), plugin != nullptr);
    m.addItem (31, "Remove plug-in", plugin != nullptr || in.insertXml.isNotEmpty());
    m.addItem (32, "Scan for plug-ins...");
    m.addSeparator();

    m.addItem (20, "Record loops with effects", true, in.recordWithFx);
    m.addItem (21, "Record loops dry (change effects later)", true, ! in.recordWithFx);
    m.addSeparator();
    const auto performId = "input." + in.uid;
    std::vector<PerformPanel::Target> duckSourceList;
    addDuckMenu (m, performId, duckSourceList);
    m.addSeparator();
    addMoveToGroupMenu (m, in.group);
    m.addItem (40, "Remove input", liveSet.inputs.size() > 1);

    return { m, [this, i, effects, performId, duckSourceList] (int r)
    {
        if (r == 0)
            return;
        if (handleDuckMenu (performId, r, duckSourceList))
            return;

        if (r >= 900 && r < 900 + (int) liveSet.liveGroups.size())
        {
            moveStripToGroup (false, i, liveSet.liveGroups[(size_t) (r - 900)].uid);
            return;
        }

        if (const int chosen = juce::KnownPluginList::getIndexChosenByMenu (effects, r); chosen >= 0)
        {
            loadInputPlugin (i, effects[chosen], {});
            return;
        }

        if (r == 30) openInputPluginEditor (i);
        if (r == 31) removeInputPlugin (i);
        if (r == 32) showPluginScanner();

        if (r == 1)
            askText ("Rename input", liveSet.inputs[(size_t) i].name, [this, i] (juce::String name)
            {
                liveSet.inputs[(size_t) i].name = name;
                applyInput (i);
                saveSession();
            });

        if (r >= 100 && r < 300)
        {
            liveSet.inputs[(size_t) i].channel = r % 100;
            liveSet.inputs[(size_t) i].stereo = r >= 200;
            applyInput (i);
            saveSession();
        }

        if (r == 40)
            removeInput (i);

        if (r == 20 || r == 21)
        {
            liveSet.inputs[(size_t) i].recordWithFx = r == 20;
            applyInput (i);
            saveSession();
        }
    } };
}

//==============================================================================
void MainComponent::updateSourceStrips()
{
    applyLiveRouting();
    inputsView.update (liveSet, [this] (int i) { return instrumentName (i); },
                                [this] (int i) { return instrumentDetail (i); },
                                [this] (bool instrument, int i)
                                {
                                    return liveGroupColour (instrument ? liveSet.instruments[(size_t) i].group : liveSet.inputs[(size_t) i].group);
                                });
    updateLiveGroupViews();
}

juce::String MainComponent::instrumentName (int i) const
{
    // Your own name for it, else the preset loaded in it, else the plug-in's name.
    const auto& inst = liveSet.instruments[(size_t) i];
    if (auto* plugin = instrumentEngines[(size_t) i]->getPlugin())
        return inst.label.isNotEmpty() ? inst.label : presetNames[(size_t) i].isNotEmpty() ? presetNames[(size_t) i] : plugin->getName();

    if (instrumentLoading[(size_t) i])
        return "Loading " + inst.name + "...";
    return inst.name.isNotEmpty() ? "Missing: " + inst.name : juce::String ("Empty");
}

juce::String MainComponent::instrumentDetail (int i) const
{
    const auto& inst = liveSet.instruments[(size_t) i];
    const auto layout = layoutFor (i);

    // When the strip shows a preset or your name, the plug-in's name leads the line under it.
    juce::String plugin;
    if (auto* p = instrumentEngines[(size_t) i]->getPlugin(); p != nullptr && instrumentName (i) != p->getName())
        plugin = p->getName() + "  -  ";

    const auto source = midiSourceFor (i);
    const auto from = inst.midiSource.isEmpty() ? juce::String ("All keys")
                    : inst.midiSource + (inst.midiSourceId.isNotEmpty() && ! source.connected ? " (unplugged)" : "");
    return plugin + from + "  -  " + (inst.anyKey ? juce::String ("Any key") : layout.describe() + (inst.keyboardsInKey ? " (keyboards too)" : ""))
         + (inst.recordWithFx ? juce::String() : "  -  dry") + (sustainStatus (i).startsWith ("on") ? juce::String() : "  -  no sustain");
}

juce::Array<juce::PluginDescription> MainComponent::instrumentTypes() const
{
    juce::Array<juce::PluginDescription> types;
    for (auto& t : knownPlugins.getTypes())
        if (t.isInstrument)
            types.add (t);
    return types;
}

void MainComponent::setupInstrumentStrip (int i, SourceStrip& s)
{
    const auto faderTarget = "instFader." + juce::String (i);

    s.strip.fader.onValueChange = [this, i]
    {
        auto& inst = liveSet.instruments[(size_t) i];
        inst.faderDb = inputsView.instrumentStrips[i]->strip.fader.getValue();
        instrumentEngines[(size_t) i]->setGain (dbToGain (inst.faderDb));
        saveSession();
    };
    s.strip.fader.onDragStart = [this, faderTarget] { takeover[faderTarget].locked = false; };
    s.strip.fader.onRightClick = [this, faderTarget, i] { showLearnMenu (faderTarget, instrumentName (i) + " fader"); };

    s.strip.muteButton.onClick = [this, i]
    {
        liveSet.instruments[(size_t) i].muted = inputsView.instrumentStrips[i]->strip.muteButton.getToggleState();
        applyInstrument (i);
        saveSession();
    };
    s.strip.muteButton.onRightClick = [this, i] { showLearnMenu ("instMute." + juce::String (i), instrumentName (i) + " mute"); };

    s.strip.setSoloable (true);
    s.strip.soloButton.setTooltip ("Solo: hear only this instrument out of the ones on its MIDI controller (other controllers, loops and inputs carry on). "
                                   "Right-click to assign MIDI.");
    s.strip.soloButton.onClick = [this, i] { setInstrumentSolo (i, inputsView.instrumentStrips[i]->strip.soloButton.getToggleState()); };
    s.strip.soloButton.onRightClick = [this, i] { showLearnMenu ("instSolo." + juce::String (i), instrumentName (i) + " solo"); };

    s.onFirstButton = [this, i] { openEditor (i); };
    s.onArm = [this, i]
    {
        liveSet.instruments[(size_t) i].armed = ! liveSet.instruments[(size_t) i].armed;
        applyInstrument (i);
    };
    s.onFx = [this, i]
    {
        showFxPanel (*inputsView.instrumentStrips[i], instrumentName (i), liveSet.instruments[(size_t) i].fx,
                     liveGroupColour (liveSet.instruments[(size_t) i].group), [this, i] (const FxSettings& fx)
                     {
                         if (i < (int) liveSet.instruments.size())
                         {
                             liveSet.instruments[(size_t) i].fx = fx;
                             applyInstrument (i);
                             saveSession();
                         }
                     }, "inst." + juce::String (i));
    };
    s.onMenu = [this, i] { showInstrumentMenu (i); };

    s.setChoices (keyButtonLabels());
    s.onChoice = [this, i] (int k)
    {
        if (! juce::isPositiveAndBelow (k, (int) liveSet.keyButtons.size()) || i >= (int) liveSet.instruments.size())
            return;
        auto& inst = liveSet.instruments[(size_t) i];
        inst.anyKey = false;
        inst.padRoot = liveSet.keyButtons[(size_t) k].root;
        inst.padScale = liveSet.keyButtons[(size_t) k].scale;
        applyInstrument (i);
        const auto keys = layoutFor (i);
        const auto relative = keys.describeRelative();
        if (fireOutputs.empty())
            infoMessage = "Key: " + keys.describe() + " - loops recorded from it are named and grouped by it";
        else
            infoMessage = "Fire pads: " + keys.describe() + "  -  teal pads are " + PadLayout::noteNames[keys.root]
                        + (relative.isEmpty() ? juce::String()
                                              : ", amber pads are " + relative.upToFirstOccurrenceOf (" ", false, false)
                                                + " (the relative " + relative.fromFirstOccurrenceOf (" ", false, false) + ")");
        saveSession();
    };
    s.onChoiceMenu = [this, i] (int k)
    {
        if (! juce::isPositiveAndBelow (k, (int) liveSet.keyButtons.size()) || i >= inputsView.instrumentStrips.size())
            return;
        const auto& b = liveSet.keyButtons[(size_t) k];
        juce::PopupMenu m;
        m.addSectionHeader (PadLayout::shortName (b.root, b.scale) + " key button (on every instrument)");
        m.addItem (1, "Remove this key button");
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (inputsView.instrumentStrips[i]), [this, k] (int r)
        {
            if (r == 1 && juce::isPositiveAndBelow (k, (int) liveSet.keyButtons.size()))
            {
                liveSet.keyButtons.erase (liveSet.keyButtons.begin() + k);
                refreshKeyButtons();
                saveSession();
            }
        });
    };

    disableKeyboardFocus (s);
}

bool MainComponent::silencedBySolo (int instrument) const
{
    return liveSet.silencedBySolo (instrument);
}

void MainComponent::setInstrumentSolo (int instrument, bool solo)
{
    if (! juce::isPositiveAndBelow (instrument, (int) liveSet.instruments.size()))
        return;
    liveSet.setSolo (instrument, solo);
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)   // the others go quiet, or come back
        applyInstrument (i);
    updateLiveGroupViews();   // a folded group's tiles show who's heard
    saveSession();
}

void MainComponent::applyInstrument (int i)
{
    const auto& inst = liveSet.instruments[(size_t) i];
    auto& engine = *instrumentEngines[(size_t) i];
    engine.setGain (dbToGain (inst.faderDb));
    engine.setMuted (inst.muted || silencedBySolo (i));
    engine.setArmed (inst.armed);
    engine.setRecordWithFx (inst.recordWithFx);
    updateMidiSources();
    engine.getFx().setSettings (inst.fx);

    engine.setLayout (layoutFor (i));

    updateSourceStrips();

    if (i < inputsView.instrumentStrips.size())
    {
        auto& s = *inputsView.instrumentStrips[i];
        s.strip.fader.setValue (inst.faderDb, juce::dontSendNotification);
        s.strip.muteButton.setToggleState (inst.muted, juce::dontSendNotification);
        s.strip.soloButton.setToggleState (inst.soloed, juce::dontSendNotification);
        s.strip.setSoloSilenced (silencedBySolo (i));

        s.setActiveChoice (activeKeyButton (i));
    }
    updateFireLights();
}

void MainComponent::addInstrument (const juce::String& groupUid, juce::Component* menuTarget)
{
    if ((int) liveSet.instruments.size() >= LiveSet::maxInstruments)
    {
        errorMessage = "Up to " + juce::String (LiveSet::maxInstruments) + " instruments in a set";
        repaint();
        return;
    }

    const auto types = instrumentTypes();
    if (types.isEmpty())
    {
        infoMessage = "No instruments yet - get free ones here, or press Find my own plug-ins";
        showFreeInstruments();
        return;
    }

    juce::PopupMenu m;
    m.addSectionHeader ("Add an instrument");
    juce::KnownPluginList::addToMenu (m, types, juce::KnownPluginList::sortByManufacturer);
    m.addSeparator();
    m.addItem (1, "Scan for plug-ins...");
    m.addItem (2, "Free instruments...");

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (menuTarget != nullptr ? menuTarget : &addRowButton),
                     [this, types, groupUid] (int r)
    {
        if (r == 1)
        {
            showPluginScanner();
            return;
        }
        if (r == 2)
        {
            showFreeInstruments();
            return;
        }

        const int chosen = juce::KnownPluginList::getIndexChosenByMenu (types, r);
        if (chosen < 0 || (int) liveSet.instruments.size() >= LiveSet::maxInstruments)
            return;

        LiveSet::Instrument added;
        added.group = groupUid.isNotEmpty() ? groupUid
                    : liveSet.firstLiveGroup (true) != nullptr ? liveSet.firstLiveGroup (true)->uid : juce::String();
        liveSet.instruments.push_back (added);
        const int index = (int) liveSet.instruments.size() - 1;
        updateSourceStrips();
        applyInstrument (index);
        loadInstrumentPlugin (index, types[chosen], {});
        layoutRows();
    });
}

void MainComponent::loadInstrumentPlugin (int i, const juce::PluginDescription& description, const juce::String& state)
{
    auto& inst = liveSet.instruments[(size_t) i];
    if (auto xml = description.createXml())
        inst.pluginXml = xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    inst.name = description.name;
    instrumentLoading[(size_t) i] = true;
    updateSourceStrips();

    juce::Component::SafePointer<MainComponent> safe (this);
    const int generation = instrumentGeneration;

    // One that crashed Airloom while loading last time waits to be tried again (Set menu).
    const auto id = description.createIdentifierString();
    if (PluginGuard::crashedBefore (id))
    {
        instrumentLoading[(size_t) i] = false;
        skippedLoads.push_back ([this, i, description, state, generation]
        {
            if (generation == instrumentGeneration && i < (int) liveSet.instruments.size())
                loadInstrumentPlugin (i, description, state);
        });
        errorMessage = description.name + " wasn't loaded: it crashed Airloom while loading last time. Set > Load plug-ins that crashed, to try again.";
        updateSourceStrips();
        return;
    }
    PluginGuard::loading (id, description.name);

    pluginFormats.createPluginInstanceAsync (description, currentSampleRate, currentBlockSize,
        [safe, i, state, generation, id, name = description.name] (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error)
        {
            PluginGuard::loaded (id);
            auto* self = safe.getComponent();
            if (self == nullptr || generation != self->instrumentGeneration || i >= (int) self->liveSet.instruments.size())
                return;   // the set changed while this was loading

            self->instrumentLoading[(size_t) i] = false;

            if (instance == nullptr)
            {
                self->errorMessage = "Couldn't load " + name + (error.isNotEmpty() ? ": " + error : juce::String());
                self->updateSourceStrips();
                self->repaint();
                return;
            }

            if (state.isNotEmpty())
            {
                juce::MemoryBlock data;
                if (data.fromBase64Encoding (state))
                    instance->setStateInformation (data.getData(), (int) data.getSize());
            }

            self->closeEditor (i);
            auto previous = self->instrumentEngines[(size_t) i]->setPlugin (std::move (instance));
            previous.reset();

            self->presetNames[(size_t) i].clear();
            self->applyInstrument (i);
            self->refreshPresetName (i);
            self->infoMessage = name + (self->fireOutputs.empty() ? " ready - play it from any keyboard" : " ready - play it from the Fire's pads or any keyboard");
            self->saveSession();
            self->repaint();
        });
}

void MainComponent::openEditor (int i)
{
    auto* plugin = instrumentEngines[(size_t) i]->getPlugin();
    if (plugin == nullptr)
        return;

    if (auto& window = editorWindows[(size_t) i]; window != nullptr)
    {
        window->toFront (true);
        return;
    }

    juce::Component::SafePointer<MainComponent> safe (this);
    editorWindows[(size_t) i] = std::make_unique<PluginWindow> (*plugin, [safe, i]
    {
        // Closing from inside the window's own callback: finish the callback first.
        juce::MessageManager::callAsync ([safe, i] { if (auto* self = safe.getComponent()) self->closeEditor (i); });
    });
}

void MainComponent::closeEditor (int i)
{
    const bool wasOpen = editorWindows[(size_t) i] != nullptr;
    editorWindows[(size_t) i].reset();
    if (wasOpen)
        refreshPresetName (i);   // a new preset is usually picked in the window
}

void MainComponent::refreshPresetName (int i)
{
    if (! juce::isPositiveAndBelow (i, LiveSet::maxInstruments))
        return;

    auto* plugin = i < (int) liveSet.instruments.size() ? instrumentEngines[(size_t) i]->getPlugin() : nullptr;
    const auto name = plugin != nullptr ? PresetName::of (*plugin) : juce::String();
    if (name != presetNames[(size_t) i])
    {
        presetNames[(size_t) i] = name;
        if (i < (int) liveSet.instruments.size())
            applyInstrument (i);   // redraws its strip
    }
}

void MainComponent::removeInstrument (int i)
{
    if (i >= (int) liveSet.instruments.size())
        return;

    closePianoRolls();        // they find their instrument by uid, but its preview plays on an engine by index
    ++instrumentGeneration;   // indices are about to shift
    for (int j = i; j < LiveSet::maxInstruments; ++j)
        closeEditor (j);

    instrumentEngines[(size_t) i]->takePlugin();

    // Slide the later instruments down one place, plugins and all.
    for (int j = i + 1; j < (int) liveSet.instruments.size(); ++j)
    {
        instrumentEngines[(size_t) (j - 1)]->setPlugin (instrumentEngines[(size_t) j]->takePlugin());
        instrumentLoading[(size_t) (j - 1)] = instrumentLoading[(size_t) j];
    }
    instrumentLoading[(size_t) liveSet.instruments.size() - 1] = false;

    liveSet.instruments.erase (liveSet.instruments.begin() + i);
    for (int j = i; j + 1 < LiveSet::maxInstruments; ++j)
        presetNames[(size_t) j] = presetNames[(size_t) j + 1];
    presetNames.back().clear();
    updateSourceStrips();
    for (int j = 0; j < (int) liveSet.instruments.size(); ++j)
        applyInstrument (j);

    // Silence the engine that's now unused.
    instrumentEngines[liveSet.instruments.size()]->setArmed (false);
    updateFireLights();
    layoutRows();
    saveSession();
}

MenuCard::Built MainComponent::instrumentMenu (int i)
{
    const auto& inst = liveSet.instruments[(size_t) i];
    auto* plugin = instrumentEngines[(size_t) i]->getPlugin();
    const auto types = instrumentTypes();

    juce::PopupMenu m;
    m.addSectionHeader (instrumentName (i));
    m.addItem (1, "Open editor", plugin != nullptr);
    m.addItem (5, "Piano roll: write notes, make a sample...", plugin != nullptr);

    juce::PopupMenu change;
    juce::KnownPluginList::addToMenu (change, types, juce::KnownPluginList::sortByManufacturer,
                                      plugin != nullptr ? plugin->getPluginDescription().createIdentifierString() : juce::String());
    m.addItem (3, "Rename...");
    if (inst.label.isNotEmpty())
        m.addItem (4, presetNames[(size_t) i].isNotEmpty() ? "Name it after its preset (" + presetNames[(size_t) i] + ")"
                                                           : "Use the plug-in's name (" + (plugin != nullptr ? plugin->getName() : inst.name) + ")");
    m.addSubMenu ("Change instrument", change, ! types.isEmpty());
    m.addItem (2, "Scan for plug-ins...");
    m.addSeparator();

    // Where its notes come from.
    juce::PopupMenu midiFrom;
    midiFrom.addItem (10, fireOutputs.empty() ? "All keyboards" : "All keyboards and the Fire", true, inst.midiSource.isEmpty());
    juce::Array<juce::MidiDeviceInfo> devices;
    for (auto& d : juce::MidiInput::getAvailableDevices())
        if (! d.name.removeCharacters (" ").containsIgnoreCase ("MIDIMix"))
            devices.add (d);
    const auto source = midiSourceFor (i);
    for (int d = 0; d < devices.size(); ++d)
        midiFrom.addItem (11 + d, devices[d].name, true,
                          inst.midiSource.isNotEmpty() && InstrumentChannel::playsFrom (source, devices[d].name, devices[d].identifier));
    if (inst.midiSourceId.isNotEmpty() && ! source.connected)
        midiFrom.addItem (-2, inst.midiSource + " (not plugged in - plays the other " + InstrumentChannel::baseName (inst.midiSource) + ")",
                          false, true);
    m.addSubMenu ("Play from", midiFrom);

    // The sustain pedal: whether it holds this instrument's notes, which controller it's plugged
    // into, and which pedals work backwards. The plug-in itself holds the notes.
    using PedalFrom = InstrumentChannel::Pedal::From;
    juce::Array<juce::MidiDeviceInfo> pedalDevices;
    juce::StringArray pedalNames;
    for (const auto& d : devices)
        if (! d.name.containsIgnoreCase ("FIRE"))
        {
            pedalDevices.add (d);
            pedalNames.addIfNotAlreadyThere (InstrumentChannel::baseName (d.name));
        }
    const auto pedal = pedalFor (i);
    juce::StringArray pedalTargets, pedalUses;
    for (const auto& [target, binding] : pedalControlsFor (i))
    {
        pedalTargets.add (target);
        pedalUses.addIfNotAlreadyThere (describeTarget (target));
    }
    const auto giveBack = "Pedal is on " + pedalUses.joinIntoString (", ") + ": give it back to sustain";

    juce::PopupMenu pedalMenu;
    pedalMenu.addItem (50, "Sustain pedal holds its notes", true, inst.sustain);
    pedalMenu.addSectionHeader ("The pedal is plugged into");
    pedalMenu.addItem (51, "The keyboard that plays it (" + (inst.midiSource.isEmpty() ? juce::String ("any keyboard")
                                                         : inst.midiSource.containsIgnoreCase ("FIRE") ? juce::String ("the Fire, which has no pedal")
                                                                                                        : InstrumentChannel::baseName (inst.midiSource)) + ")",
                       inst.sustain, pedal.from == PedalFrom::ownKeys);
    pedalMenu.addItem (52, "Any controller", inst.sustain, pedal.from == PedalFrom::anyController);
    for (int d = 0; d < pedalDevices.size(); ++d)
        pedalMenu.addItem (200 + d, pedalDevices[d].name, inst.sustain,
                           pedal.from == PedalFrom::device && InstrumentChannel::playsFrom (pedal.source, pedalDevices[d].name, pedalDevices[d].identifier));
    if (pedal.from == PedalFrom::device && inst.pedalSourceId.isNotEmpty() && ! pedal.source.connected)
        pedalMenu.addItem (-3, inst.pedalSource + " (not plugged in - the other " + InstrumentChannel::baseName (inst.pedalSource) + " works)", false, true);
    if (! pedalNames.isEmpty())
    {
        pedalMenu.addSectionHeader ("Works backwards (notes hold until you press)");
        for (int n = 0; n < pedalNames.size(); ++n)
            pedalMenu.addItem (300 + n, "The pedal on " + pedalNames[n] + " works backwards", true, reversedPedals.contains (pedalNames[n], true));
    }
    if (! pedalTargets.isEmpty())
    {
        pedalMenu.addSeparator();
        pedalMenu.addItem (55, giveBack);
    }
    m.addSubMenu ("Sustain pedal: " + sustainStatus (i), pedalMenu);
    if (inst.sustain && ! pedalTargets.isEmpty())
        m.addItem (55, giveBack);

    // Its key: names and groups the loops recorded from it, and lays out a Fire's pads. Keyboards
    // play every note unless "Keep keyboards in key" is on.
    juce::PopupMenu root, scale, octave;
    root.addItem (99, "Any key (every note)", true, inst.anyKey);
    root.addSeparator();
    for (int n = 0; n < 12; ++n)
        root.addItem (100 + n, PadLayout::noteNames[n], true, ! inst.anyKey && inst.padRoot == n);
    for (int s = 0; s < PadLayout::numScales; ++s)
        scale.addItem (120 + s, PadLayout::scaleNames[s], true, ! inst.anyKey && inst.padScale == s);
    const auto bottomLeft = layoutFor (i);
    for (int o = minPadOctave; o <= maxPadOctave; ++o)
        octave.addItem (140 + o, "Octave " + juce::String (o) + "  (bottom-left = " + PadLayout::noteNames[bottomLeft.root] + juce::String (o) + ")",
                        true, inst.padOctave == o);
    juce::PopupMenu fire;
    fire.addSectionHeader ("Names the loops you record from it; an Akai Fire's pads play in it");
    fire.addSubMenu ("Key", root);
    fire.addSubMenu ("Scale", scale);
    fire.addSubMenu (fireOutputs.empty() ? "Octave (of a Fire's pads)" : "Octave", octave);
    const bool hasButton = std::any_of (liveSet.keyButtons.begin(), liveSet.keyButtons.end(),
                                        [&inst] (const auto& b) { return b.root == inst.padRoot && b.scale == inst.padScale; });
    fire.addSeparator();
    fire.addItem (161, "Keep keyboards in key (other notes move to the nearest one in the key)",
                  ! inst.anyKey && inst.padScale != PadLayout::numScales - 1, inst.keyboardsInKey && ! inst.anyKey);
    fire.addItem (160, inst.anyKey ? juce::String ("Add key button (pick a key first)")
                                   : "Add key button: " + PadLayout::shortName (inst.padRoot, inst.padScale),
                  ! inst.anyKey && ! hasButton && (int) liveSet.keyButtons.size() < maxKeyButtons);
    m.addSubMenu ("Key: " + (inst.anyKey ? juce::String ("Any key") : layoutFor (i).describe()), fire);

    m.addSeparator();
    m.addItem (30, "Record loops with effects", true, inst.recordWithFx);
    m.addItem (31, "Record loops dry (change effects later)", true, ! inst.recordWithFx);
    m.addSeparator();
    const auto performId = "instrument." + inst.uid;
    std::vector<PerformPanel::Target> duckSourceList;
    addDuckMenu (m, performId, duckSourceList);
    m.addSeparator();
    addMoveToGroupMenu (m, inst.group);
    m.addItem (40, "Remove instrument");

    return { m, [this, i, types, devices, pedalDevices, pedalNames, pedalTargets, performId, duckSourceList] (int r)
    {
        if (i >= (int) liveSet.instruments.size() || r == 0)
            return;
        if (handleDuckMenu (performId, r, duckSourceList))
            return;

        if (r >= 900 && r < 900 + (int) liveSet.liveGroups.size())
        {
            moveStripToGroup (true, i, liveSet.liveGroups[(size_t) (r - 900)].uid);
            return;
        }

        auto& in = liveSet.instruments[(size_t) i];

        if (const int chosen = juce::KnownPluginList::getIndexChosenByMenu (types, r); chosen >= 0)
        {
            in.label = {};   // a name given to the old instrument doesn't fit the new one
            loadInstrumentPlugin (i, types[chosen], {});
            return;
        }

        if (r == 1) openEditor (i);
        if (r == 5)
        {
            showPianoRoll (i);
            return;
        }
        if (r == 2) showPluginScanner();
        if (r == 3)
        {
            askText ("Rename instrument", instrumentName (i), [this, i] (juce::String name)
            {
                if (i >= (int) liveSet.instruments.size())
                    return;
                auto& inst = liveSet.instruments[(size_t) i];
                auto* plugin = instrumentEngines[(size_t) i]->getPlugin();
                name = name.trim();
                // Typing nothing, the plug-in's name or its preset's goes back to naming it automatically.
                inst.label = name.isEmpty() || (plugin != nullptr && name == plugin->getName()) || name == presetNames[(size_t) i]
                                 ? juce::String() : name;
                applyInstrument (i);
                saveSession();
            });
            return;
        }
        if (r == 4) in.label = {};
        // Played from another controller now: notes the old one was holding would never end.
        if (r == 10 || (r >= 11 && r < 11 + devices.size()))
            instrumentEngines[(size_t) i]->releaseAllNotes();
        if (r == 10) { in.midiSource = {}; in.midiSourceId = {}; }
        if (r >= 11 && r < 11 + devices.size()) { in.midiSource = devices[r - 11].name; in.midiSourceId = devices[r - 11].identifier; }
        if (r == 50) in.sustain = ! in.sustain;
        if (r == 51) in.pedalFrom = 0;
        if (r == 52) in.pedalFrom = 1;
        if (r >= 200 && r < 200 + pedalDevices.size())
        {
            in.pedalFrom = 2;
            in.pedalSource = pedalDevices[r - 200].name;
            in.pedalSourceId = pedalDevices[r - 200].identifier;
        }
        if (r >= 300 && r < 300 + pedalNames.size())
        {
            const auto name = pedalNames[r - 300];
            if (reversedPedals.contains (name, true))
                reversedPedals.removeString (name, true);
            else
                reversedPedals.add (name);
            settings.getUserSettings()->setValue ("reversedPedals", reversedPedals.joinIntoString (";"));
            InstrumentChannel::setReversedPedals (reversedPedals);
            for (auto& e : instrumentEngines)   // turned round while held: start from up
                e->pedalUp();
            infoMessage = "The pedal on " + name + (reversedPedals.contains (name, true) ? " is turned the right way round"
                                                                                      : " is read as it comes");
        }
        if (r == 55)
        {
            for (const auto& t : pedalTargets)
                midiMap.clear (t);
            saveMidiMap();
            infoMessage = "The pedal sustains again (its MIDI assignment is cleared)";
        }
        if (r == 99) in.anyKey = true;
        if (r >= 100 && r < 112) { in.padRoot = r - 100; in.anyKey = false; }
        if (r >= 120 && r < 120 + PadLayout::numScales) { in.padScale = r - 120; in.anyKey = false; }
        if (r == 161) in.keyboardsInKey = ! in.keyboardsInKey;
        if (r == 160)
        {
            liveSet.keyButtons.push_back ({ in.padRoot, in.padScale });
            refreshKeyButtons();
        }
        if (r >= 140 + minPadOctave && r <= 140 + maxPadOctave) in.padOctave = r - 140;
        if (r == 30 || r == 31) in.recordWithFx = r == 30;

        if (r == 40)
        {
            removeInstrument (i);
            return;
        }

        applyInstrument (i);
        saveSession();
    } };
}

//==============================================================================
// The piano roll: notes for an instrument, previewed through it, made into a sample.

namespace
{
    class PianoRollWindow : public juce::DocumentWindow
    {
    public:
        PianoRollWindow (const juce::String& title, PianoRoll* roll, std::function<void()> closed)
            : DocumentWindow (title, Theme::panel, DocumentWindow::allButtons), onClose (std::move (closed))
        {
            setUsingNativeTitleBar (true);
            setContentOwned (roll, true);
            setResizable (true, false);
            setResizeLimits (820, 520, 6000, 4000);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
            TitleBar::tint (*this);
            roll->grabKeyboardFocus();
        }
        void closeButtonPressed() override
        {
            if (onClose)
                onClose();
        }

    private:
        std::function<void()> onClose;
    };
}

int MainComponent::instrumentIndex (const juce::String& uid) const
{
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        if (liveSet.instruments[(size_t) i].uid == uid)
            return i;
    return -1;
}

PianoRoll* MainComponent::pianoRollFor (const juce::String& uid)
{
    if (auto it = pianoRolls.find (uid); it != pianoRolls.end() && it->second != nullptr)
        return dynamic_cast<PianoRoll*> (it->second->getContentComponent());
    return nullptr;
}

void MainComponent::closePianoRolls()
{
    pianoRolls.clear();   // each stops its preview as it goes
}

void MainComponent::showPianoRoll (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) liveSet.instruments.size()))
        return;
    const auto uid = liveSet.instruments[(size_t) i].uid;
    if (auto it = pianoRolls.find (uid); it != pianoRolls.end() && it->second != nullptr)
    {
        it->second->toFront (true);
        return;
    }

    auto* roll = new PianoRoll (NoteClip::fromJson (liveSet.instruments[(size_t) i].notes),
                                liveSet.beatsPerBar, liveSet.beatUnit, liveSet.bpm);
    juce::Component::SafePointer<MainComponent> safe (this);
    roll->onChange = [safe, uid] (const NoteClip& clip)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            if (const int at = self->instrumentIndex (uid); at >= 0)
            {
                self->liveSet.instruments[(size_t) at].notes = clip.isEmpty() && clip.lane.empty() ? juce::String() : clip.toJson();
                self->saveSession();
            }
    };
    roll->onPlay = [safe, uid] (const NoteClip& clip)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            self->previewNotes (uid, clip);
    };
    roll->onStop = [safe, uid]
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            if (const int at = self->instrumentIndex (uid); at >= 0)
            {
                self->instrumentEngines[(size_t) at]->setPreviewRecording (false);
                self->instrumentEngines[(size_t) at]->stopPreview();
            }
    };
    roll->playPosition = [safe, uid]
    {
        auto* self = safe.getComponent();
        const int at = self != nullptr ? self->instrumentIndex (uid) : -1;
        return at >= 0 ? self->instrumentEngines[(size_t) at]->previewPosition() : -1;
    };
    roll->samplesPerBeat = [safe]
    {
        auto* self = safe.getComponent();
        return self != nullptr ? self->currentSampleRate.load() * 60.0 / juce::jmax (1.0, self->liveSet.bpm) : 0.0;
    };
    roll->onAudition = [safe, uid] (int note, int velocity)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            if (const int at = self->instrumentIndex (uid); at >= 0)
                self->instrumentEngines[(size_t) at]->audition (note, velocity);
    };
    roll->onRecord = [safe, uid] (bool on)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            if (const int at = self->instrumentIndex (uid); at >= 0)
                self->instrumentEngines[(size_t) at]->setPreviewRecording (on);
    };
    roll->takePlayed = [safe, uid] (std::vector<NoteClip::Played>& into)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            if (const int at = self->instrumentIndex (uid); at >= 0)
                self->instrumentEngines[(size_t) at]->takePlayed (into);
    };
    roll->soundingNotes = [safe, uid]
    {
        auto* self = safe.getComponent();
        const int at = self != nullptr ? self->instrumentIndex (uid) : -1;
        return at >= 0 ? self->instrumentEngines[(size_t) at]->soundingNotes() : std::bitset<128>();
    };
    roll->onMakeSample = [safe, uid] (const NoteClip& clip)
    {
        if (auto* self = safe.getComponent(); self != nullptr)
            self->makeSampleFromNotes (uid, clip);
    };

    pianoRolls[uid] = std::make_unique<PianoRollWindow> (instrumentName (i) + " - piano roll", roll, [safe, uid]
    {
        // Closed from its own button: let it go once the click is over.
        juce::MessageManager::callAsync ([safe, uid]
        {
            if (auto* self = safe.getComponent(); self != nullptr)
                self->pianoRolls.erase (uid);
        });
    });
}

void MainComponent::previewNotes (const juce::String& uid, const NoteClip& clip)
{
    const int at = instrumentIndex (uid);
    auto* roll = pianoRollFor (uid);
    if (at < 0)
        return;
    auto& engine = *instrumentEngines[(size_t) at];
    if (engine.getPlugin() == nullptr)
    {
        if (roll != nullptr)
            roll->setStatus (instrumentName (at) + " hasn't loaded yet");
        return;
    }
    const double rate = currentSampleRate.load();
    const double samplesPerBeat = rate * 60.0 / juce::jmax (1.0, liveSet.bpm);
    auto preview = std::make_shared<InstrumentChannel::Preview>();
    const auto length = (juce::int64) std::llround (clip.lengthBeats (liveSet.beatsPerBar) * samplesPerBeat);
    preview->length = (int) juce::jmin ((juce::int64) std::numeric_limits<int>::max(), length);
    preview->sampleRate = rate;
    preview->click = roll != nullptr && roll->wantsClick();
    preview->beatLength = samplesPerBeat;
    preview->beatsPerBar = liveSet.beatsPerBar;
    for (const auto& n : clip.notes)
        preview->pitches.set ((size_t) juce::jlimit (0, 127, n.pitch));
    clip.addMidi (preview->events, samplesPerBeat, 0, preview->length, [] (const NoteClip::Note&) { return true; }, true, preview->length);
    engine.startPreview (std::move (preview));
    if (roll != nullptr && liveSet.instruments[(size_t) at].muted)
        roll->setStatus (instrumentName (at) + " is muted: unmute it to hear the notes");
}

void MainComponent::makeSampleFromNotes (const juce::String& uid, const NoteClip& clip)
{
    const int at = instrumentIndex (uid);
    auto* roll = pianoRollFor (uid);
    auto say = [this, uid] (const juce::String& text)
    {
        if (auto* r = pianoRollFor (uid))
            r->setStatus (text);
    };
    if (at < 0)
        return;
    auto* plugin = instrumentEngines[(size_t) at]->getPlugin();
    if (plugin == nullptr)
    {
        say (instrumentName (at) + " hasn't loaded yet");
        return;
    }
    if (roll != nullptr && roll->isPlaying())
        roll->setPlaying (false);

    // A copy of the instrument, with the same sound, plays the notes offline.
    const auto description = plugin->getPluginDescription();
    juce::MemoryBlock state;
    {
        const PluginGuard::Inside inside (PluginGuard::inMain, PluginGuard::nameSlot (plugin->getName()));
        plugin->getStateInformation (state);
    }
    const double rate = currentSampleRate.load(), bpm = liveSet.bpm;
    const int beatsPerBar = liveSet.beatsPerBar;
    const auto name = instrumentName (at);
    const auto file = recordingsFolder().getChildFile ("Piano roll")
                          .getNonexistentChildFile (juce::File::createLegalFileName (name + " notes"), ".wav", false);
    say ("Making the sample...");

    juce::Component::SafePointer<MainComponent> safe (this);
    pluginFormats.createPluginInstanceAsync (description, rate, 512,
        [safe, uid, clip, state, rate, bpm, beatsPerBar, file, name, cancelled = rendersCancelled]
        (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error)
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            auto say = [safe, uid] (const juce::String& text)
            {
                if (auto* s = safe.getComponent())
                    if (auto* r = s->pianoRollFor (uid))
                        r->setStatus (text);
            };
            if (instance == nullptr)
            {
                say ("Couldn't load a copy of " + name + (error.isNotEmpty() ? ": " + error : juce::String()));
                return;
            }
            instance->setStateInformation (state.getData(), (int) state.getSize());
            instance->enableAllBuses();
            std::shared_ptr<juce::AudioPluginInstance> copy (std::move (instance));

            self->renderPool.addJob ([safe, uid, clip, copy, rate, bpm, beatsPerBar, file, name, cancelled, say]
            {
                auto lastShown = std::make_shared<int> (-1);
                auto rendered = clip.render (*copy, rate, bpm, beatsPerBar,
                    [say, lastShown] (float done)
                    {
                        const int percent = juce::roundToInt (done * 100.0f);
                        if (percent / 10 != *lastShown / 10)
                        {
                            *lastShown = percent;
                            juce::MessageManager::callAsync ([say, percent] { say ("Making the sample... " + juce::String (percent) + "%"); });
                        }
                    },
                    [cancelled] { return cancelled->load(); });

                juce::String problem;
                if (! rendered.cancelled)
                {
                    LoopClip out;
                    out.data = std::move (rendered.audio);
                    out.sampleRate = rate;
                    if (out.data.getMagnitude (0, out.data.getNumSamples()) < 1.0e-5f)
                        problem = name + " made no sound with these notes - try other notes, or check its sound in its editor";
                    else if (! writeWav (out, file))
                        problem = "Couldn't save the sample in " + file.getParentDirectory().getFullPathName();
                }
                // The copy goes on the message thread, as plug-ins expect.
                juce::MessageManager::callAsync ([safe, uid, copy, file, problem, cancelledNow = rendered.cancelled, say]() mutable
                {
                    copy.reset();
                    auto* self = safe.getComponent();
                    if (self == nullptr || cancelledNow)
                        return;
                    if (problem.isNotEmpty())
                    {
                        say (problem);
                        return;
                    }
                    self->addToPool ({ file });
                    self->infoMessage = file.getFileNameWithoutExtension() + " is in Samples";
                    say ("Made \"" + file.getFileNameWithoutExtension() + "\": it's in Samples - drag it onto a loop group to play it");
                    self->repaint();
                });
            });
        });
}

void MainComponent::showFreeInstruments (bool installAll)
{
    auto* panel = new FreeInstrumentsPanel();
    panel->isKnown = [this] (const FreeInstruments::Entry& e)
    {
        const auto pattern = juce::String (e.vst3).upToLastOccurrenceOf (".vst3", false, true);
        for (const auto& t : knownPlugins.getTypes())
            if (t.isInstrument && t.name.matchesWildcard (pattern, true))
                return true;
        return false;
    };
    panel->onScan = [this] { showPluginScanner(); };
    panel->addPlugins = [this] (const juce::Array<juce::File>& files)
    {
        for (auto* format : pluginFormats.getFormats())
            if (format->getName() == "VST3")
                for (const auto& f : files)
                {
                    juce::OwnedArray<juce::PluginDescription> found;
                    knownPlugins.scanAndAddFile (f.getFullPathName(), true, found, *format);
                    for (auto* d : found)
                        if (d->isInstrument)
                            infoMessage = d->name + " is ready - press + on an instrument group to add it";
                }
    };

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "Free instruments";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = false;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);
    panel->refresh();
    if (installAll)
        panel->installAll();
}

// Plug-ins skipped because Airloom closed while loading them: load them again (the ones this set uses, now).
void MainComponent::retryCrashedPlugins()
{
    PluginGuard::forgetCrashes();
    auto retries = std::exchange (skippedLoads, {});
    for (auto& retry : retries)
        retry();
    infoMessage = retries.empty() ? juce::String ("Plug-ins will be tried again: scan, or they load the next time a set uses them")
                                  : "Loading " + juce::String ((int) retries.size()) + (retries.size() == 1 ? " plug-in" : " plug-ins") + " again";
}

// For Settings > MIDI: each connected controller and what it does in Airloom.
juce::StringArray MainComponent::midiDeviceLines() const
{
    juce::StringArray lines;
    const auto targets = midiMap.getTargets();
    for (const auto& d : juce::MidiInput::getAvailableDevices())
    {
        juce::StringArray does;
        const auto squashed = d.name.removeCharacters (" ");
        if (d.name.containsIgnoreCase (MidiMap::fireName))
            does.add ("Akai Fire: pads, NOTE / DRUM / PERFORM pages");
        else if (squashed.containsIgnoreCase (juce::String (MidiMap::midiMixName).removeCharacters (" ")))
            does.add ("MIDI Mix: faders, mutes and REC ARM, 3 pages (BANK buttons), on page " + juce::String (midiMap.getMidiMixPage()));
        juce::StringArray plays;
        for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        {
            const auto& inst = liveSet.instruments[(size_t) i];
            if (inst.midiSourceId == d.identifier || (inst.midiSourceId.isEmpty() && inst.midiSource == d.name))
                plays.add (instrumentName (i));
        }
        if (! plays.isEmpty())
            does.add ("plays " + plays.joinIntoString (", "));
        int learned = 0;
        for (const auto& t : targets)
            if (const auto b = midiMap.get (t); b.isValid() && b.device.isNotEmpty()
                                                 && squashed.containsIgnoreCase (b.device.removeCharacters (" ")))
                ++learned;
        if (learned > 0)
            does.add (juce::String (learned) + (learned == 1 ? " learned control" : " learned controls"));
        if (d.identifier == const_cast<juce::ApplicationProperties&> (settings).getUserSettings()->getValue ("clockIn"))
            does.add ("Airloom follows its MIDI clock");
        lines.add (d.name + (does.isEmpty() ? juce::String ("  -  plays any instrument set to All keyboards")
                                            : "  -  " + does.joinIntoString ("; ")));
    }
    return lines;
}

void MainComponent::showPluginScanner()
{
    // The list remembers any plug-in that crashes while scanning and skips it next time.
    const auto crashFile = settings.getUserSettings()->getFile().getSiblingFile ("PluginScanCrashes.txt");
    auto* list = new juce::PluginListComponent (pluginFormats, knownPlugins, crashFile, settings.getUserSettings(), true);
    list->setSize (760, 520);

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (list);
    o.dialogTitle = "Instruments - VST3 plug-ins";
    o.dialogBackgroundColour = Theme::panel;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    if (auto* w = o.launchAsync())
        TitleBar::tint (*w);

    // First time: start scanning straight away.
    if (knownPlugins.getNumTypes() == 0)
        for (auto* format : pluginFormats.getFormats())
            if (format->canScanForPlugins())
                list->scanFor (*format);
}

void MainComponent::captureInstrumentStates()
{
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        if (auto* plugin = instrumentEngines[(size_t) i]->getPlugin())
        {
            juce::MemoryBlock data;
            plugin->getStateInformation (data);
            liveSet.instruments[(size_t) i].state = data.toBase64Encoding();
            if (const auto preset = PresetName::fromState (data); preset.isNotEmpty() && preset != presetNames[(size_t) i])
            {
                presetNames[(size_t) i] = preset;
                applyInstrument (i);
            }
        }
    }

    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
    {
        if (auto* plugin = inputEngines[(size_t) i]->getInsert())
        {
            juce::MemoryBlock data;
            plugin->getStateInformation (data);
            liveSet.inputs[(size_t) i].insertState = data.toBase64Encoding();
        }
    }

    auto capture = [] (PluginInsert& insert, LiveSet::PluginSlot& slot)
    {
        if (auto* plugin = insert.getPlugin())
        {
            juce::MemoryBlock data;
            plugin->getStateInformation (data);
            slot.state = data.toBase64Encoding();
        }
    };
    for (auto& r : liveSet.rows)
        if (r.engine >= 0)
            capture (engineFor (r).getInsert(), r.insert);
    capture (masterInsert, liveSet.masterInsert);

    lastStateCapture = juce::Time::getMillisecondCounter();
}

void MainComponent::updateFireLights (bool allOff)
{
    // Each Fire plays the first instrument listening to it; light that one's scale on its pads.
    for (auto& fire : fireOutputs)
    {
        if (allOff)   // the mode buttons go dark too
        {
            for (int n = MidiMap::fireStepModeNote; n <= MidiMap::firePerformModeNote; ++n)
                fire.output->sendMessageNow (juce::MidiMessage::controllerEvent (1, n, 0));
            fire.output->stopBackgroundThread();
            const auto dark = FireScreen::pack (FireScreen::blank());
            fire.output->sendMessageNow (juce::MidiMessage::createSysExMessage (dark.getData(), (int) dark.getSize()));
        }
        if (! allOff && (lightShowOf (fire).on || firePageOf (fire) != FirePage::note))
            continue;   // showing the light show instead

        PadLayout chosen;
        const PadLayout* layout = ! allOff && currentKey (chosen, fire.name, fire.inputId) ? &chosen : nullptr;

        // Akai Fire pad colours: F0 47 7F 43 65 <length> then (pad, red, green, blue) per pad, 0-127 each.
        juce::MemoryBlock data;
        const juce::uint8 header[] = { 0x47, 0x7f, 0x43, 0x65, (juce::uint8) ((64 * 4) >> 7), (juce::uint8) ((64 * 4) & 0x7f) };
        data.append (header, sizeof (header));

        for (int pad = 0; pad < 64; ++pad)
        {
            juce::uint8 rgb[3] = { 0, 0, 0 };
            if (layout != nullptr)
            {
                if (layout->isRootPad (pad))              { rgb[0] = 20;  rgb[1] = 110; rgb[2] = 100; }   // teal: the key's root
                else if (layout->isRelativeRootPad (pad)) { rgb[0] = 120; rgb[1] = 55;  rgb[2] = 0;   }   // amber: relative major/minor root
                else                              { rgb[0] = 18;  rgb[1] = 18;  rgb[2] = 22;  }   // dim: other scale notes
            }

            const juce::uint8 entry[] = { (juce::uint8) pad, rgb[0], rgb[1], rgb[2] };
            data.append (entry, sizeof (entry));
        }

        fire.output->sendMessageNow (juce::MidiMessage::createSysExMessage (data.getData(), (int) data.getSize()));
    }
}

MainComponent::LightShow& MainComponent::lightShowFor (const FireOutput& fire)
{
    return fireLightShows[fire.inputId.isNotEmpty() ? fire.inputId : fire.name];
}

MainComponent::FireOutput* MainComponent::partnerOf (const FireOutput& fire)
{
    // The other Fire, sitting opposite this one (left/right, top/bottom).
    const int position = lightShowOf (fire).position;
    if (position == separate)
        return nullptr;
    const int opposite = position == left ? right : position == right ? left : position == top ? bottom : top;
    for (auto& other : fireOutputs)
        if (&other != &fire && lightShowOf (other).position == opposite)
            return &other;
    return nullptr;
}

MainComponent::LightShow MainComponent::lightShowOf (const FireOutput& fire) const
{
    const auto it = fireLightShows.find (fire.inputId.isNotEmpty() ? fire.inputId : fire.name);
    return it != fireLightShows.end() ? it->second : LightShow();
}

void MainComponent::sendFirePads (FireOutput& fire, const std::array<juce::Colour, 64>& pads)
{
    // Akai Fire pad colours: F0 47 7F 43 65 <length> then (pad, red, green, blue) per pad, 0-127 each.
    // Curved (power 1.8), since the pads are much brighter at low values than a screen.
    juce::MemoryBlock data;
    const juce::uint8 header[] = { 0x47, 0x7f, 0x43, 0x65, (juce::uint8) ((64 * 4) >> 7), (juce::uint8) ((64 * 4) & 0x7f) };
    data.append (header, sizeof (header));
    auto level = [] (float v) { return (juce::uint8) juce::jlimit (0, 127, juce::roundToInt (std::pow (v, 1.8f) * 127.0f)); };
    for (int pad = 0; pad < 64; ++pad)
    {
        const auto& c = pads[(size_t) pad];
        const juce::uint8 entry[] = { (juce::uint8) pad, level (c.getFloatRed()), level (c.getFloatGreen()), level (c.getFloatBlue()) };
        data.append (entry, sizeof (entry));
    }
    fire.output->sendMessageNow (juce::MidiMessage::createSysExMessage (data.getData(), (int) data.getSize()));
}

void MainComponent::updateFireLightShow()
{
    if (std::none_of (fireOutputs.begin(), fireOutputs.end(), [this] (const FireOutput& f) { return lightShowOf (f).on; }))
        return;

    bool counting = false;
    const double beats = currentBeatPosition (counting);
    fireVisualizer.update (beats, anyLoopPlaying() || looper.getState() != Looper::State::idle);

    // One picture per pattern, palette and shape in use, shared by every Fire showing it. Two
    // joined Fires get one picture across both (32 x 4 side by side, 16 x 8 stacked), each its part.
    std::map<std::tuple<int, int, int>, std::vector<juce::Colour>> frames;
    for (auto& fire : fireOutputs)
    {
        const auto show = lightShowOf (fire);
        if (! show.on || firePageOf (fire) != FirePage::note)
            continue;

        const int shape = partnerOf (fire) != nullptr ? (show.position == left || show.position == right ? 1 : 2) : 0;
        const int width = shape == 1 ? 32 : 16, height = shape == 2 ? 8 : 4;
        const auto key = std::make_tuple (show.pattern, show.palette, shape);
        if (frames.find (key) == frames.end())
            frames[key] = fireVisualizer.render (show.pattern, show.palette, width, height);
        const auto& frame = frames[key];

        const int offsetX = show.position == right && shape == 1 ? 16 : 0;
        const int offsetY = show.position == bottom && shape == 2 ? 4 : 0;
        std::array<juce::Colour, 64> pads;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 16; ++c)
                pads[(size_t) (r * 16 + c)] = frame[(size_t) ((r + offsetY) * width + c + offsetX)];
        sendFirePads (fire, pads);
    }
}

//==============================================================================
juce::File MainComponent::recordingsFolder()
{
    return settings.getUserSettings()->getFile().getParentDirectory().getChildFile ("Recordings");
}

bool MainComponent::anyArmed() const
{
    return std::any_of (liveSet.inputs.begin(), liveSet.inputs.end(), [] (const LiveSet::Input& in) { return in.armed; })
        || std::any_of (liveSet.instruments.begin(), liveSet.instruments.end(), [] (const LiveSet::Instrument& in) { return in.armed; });
}

void MainComponent::setArmed (int input, bool armed)
{
    liveSet.inputs[(size_t) input].armed = armed;
    applyInput (input);
    updateMidiLeds();
}

void MainComponent::recPressed()
{
    const auto state = looper.getState();
    errorMessage.clear();

    if (state == Looper::State::recording)
    {
        // Work out what length to round to, if any.
        juce::int64 unit = 0;
        if (liveSet.loopLength == LiveSet::LoopLength::snapToBars)
            unit = (juce::int64) std::llround (samplesPerBar());
        else if (liveSet.loopLength == LiveSet::LoopLength::matchFirstLoop)
            unit = firstLoopLength;

        looper.stopRecording (unit);
        return;
    }

    if (state == Looper::State::finishing)
        return;   // already rounding off the last bar

    if (state == Looper::State::waiting || state == Looper::State::listening)
    {
        looper.cancelStart();
        recordSources.clear();
        routeAllArmedToTrackZero();
        infoMessage = state == Looper::State::listening ? "Stopped waiting for the first note" : "Count-in called off";
        repaint();
        return;
    }

    if (state == Looper::State::overdubbing)
        stopOverdubbing();

    if (! anyArmed())
    {
        errorMessage = "Arm a source first: press ARM on an input or instrument";
        repaint();
        return;
    }

    // Each armed source on a track of its own, named for its loop channel: an instrument by its
    // name (its preset, usually) and key, an input by its name and the key being played in.
    recordSources.clear();
    PadLayout playing;
    const auto playingKey = currentKey (playing) ? playing.keyName() : juce::String();
    for (int i = 0; i < LiveSet::maxInputs; ++i)
    {
        const bool armed = i < (int) liveSet.inputs.size() && liveSet.inputs[(size_t) i].armed;
        inputTrack[(size_t) i] = armed ? (int) recordSources.size() : -1;
        if (armed)
            recordSources.push_back ({ false, i, liveSet.inputs[(size_t) i].name, playingKey });
    }
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
    {
        const bool armed = i < (int) liveSet.instruments.size() && liveSet.instruments[(size_t) i].armed;
        instrumentTrack[(size_t) i] = armed ? (int) recordSources.size() : -1;
        if (armed)
            recordSources.push_back ({ true, i, instrumentName (i), layoutFor (i).keyName() });
    }
    looper.setTracks ((int) recordSources.size());

    // On the first note: listen, and line the loop up with the grid (on the take's clock, a
    // round trip after the beat the performer plays along to). Nothing playing: no grid yet.
    if (liveSet.recordOnFirstNote)
    {
        double unit = 0.0, early = 0.0;
        if (anyLoopPlaying())
        {
            const double beat = 60.0 / liveSet.bpm * currentSampleRate;
            unit = liveSet.loopStart == LiveSet::LoopStart::beat ? beat : samplesPerBar();
            early = liveSet.loopStart == LiveSet::LoopStart::beat ? beat / 2.0 : beat;   // up to a beat's pickup
        }
        if (! looper.startOnFirstSound (beatAnchor + roundTripLatency, unit, early))
            errorMessage = "Still saving the last loop - press REC again";
        repaint();
        return;
    }

    // On the bar: the take starts a round trip after the bar line, when the note the
    // performer plays on "1" (in time with what they hear) reaches the looper.
    const auto barLine = nextRecordStart();
    if (! looper.startRecording (barLine < 0 ? -1 : barLine + roundTripLatency))
        errorMessage = "Still saving the last loop - press REC again";

    repaint();
}

void MainComponent::nudgeFireVolume (const juce::String& fireName, int steps)
{
    juce::String fireId;
    for (const auto& fire : fireOutputs)
        if (fire.name == fireName)
            fireId = fire.inputId;

    // Each fader has a level the knob tracks, which can go below off: a quiet one held at off
    // while the knob keeps turning down comes back in at its old distance from the others on
    // the way up. Moving a fader any other way (on screen, MidiMix, a scene) starts afresh from there.
    std::vector<int> attached;
    std::vector<double> tracked;
    auto levelOf = [this] (int i) -> KnobLevel& { return knobLevels[liveSet.instruments[(size_t) i].name + "#" + juce::String (i)]; };

    for (int i = 0; i < (int) liveSet.instruments.size() && i < inputsView.instrumentStrips.size(); ++i)
        if (InstrumentChannel::playsFrom (midiSourceFor (i), fireName, fireId))
        {
            auto& level = levelOf (i);
            const double shown = inputsView.instrumentStrips[i]->strip.fader.getValue();
            if (std::abs (level.shown - shown) > 0.01)
                level = { shown, shown };
            attached.push_back (i);
            tracked.push_back (level.tracked);
        }

    MidiMap::nudgeTogether (tracked, steps);

    juce::StringArray levels;
    for (size_t n = 0; n < attached.size(); ++n)
    {
        const int i = attached[n];
        auto& level = levelOf (i);
        level.tracked = tracked[n];
        const double db = juce::jlimit (-60.0, 6.0, level.tracked);
        level.shown = db;
        inputsView.instrumentStrips[i]->strip.fader.setValue (db, juce::sendNotificationSync);   // as if moved on screen
        levels.add (instrumentName (i) + " " + (db <= -60.0 ? juce::String ("off") : juce::String (db, 1) + " dB"));
    }

    if (! attached.empty())
    {
        auto& fader = inputsView.instrumentStrips[attached.front()]->strip.fader;
        juce::StringArray names;
        for (const int i : attached)
            names.add (instrumentName (i));
        showOnFires ({ names.joinIntoString (", "), "Volume", fader.getValue() <= -60.0 ? juce::String ("Off") : juce::String (fader.getValue(), 1) + " dB",
                       {}, (float) fader.valueToProportionOfLength (fader.getValue()) }, fireName);
    }

    infoMessage = levels.isEmpty() ? "No instrument plays from " + fireName
                                   : "Fire volume: " + levels.joinIntoString (",  ");
    repaint();
}

void MainComponent::shiftFireOctave (const juce::String& fireName, int direction)
{
    juce::String fireId;
    for (const auto& fire : fireOutputs)
        if (fire.name == fireName)
            fireId = fire.inputId;

    juce::StringArray moved;
    bool atLimit = false;

    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        auto& inst = liveSet.instruments[(size_t) i];
        if (! InstrumentChannel::playsFrom (midiSourceFor (i), fireName, fireId))
            continue;

        const int octave = juce::jlimit (minPadOctave, maxPadOctave, inst.padOctave + direction);
        if (octave == inst.padOctave)
        {
            atLimit = true;
            continue;
        }

        inst.padOctave = octave;
        applyInstrument (i);

        PadLayout keys;
        keys.root = inst.padRoot;
        keys.octave = inst.padOctave;
        if (moved.isEmpty())
            showOnFires ({ instrumentName (i), "Octave", PadLayout::noteNames[keys.root] + juce::String (keys.octave), "on the bottom-left pad" }, fireName);
        moved.add (instrumentName (i) + ": bottom-left pad is " + PadLayout::noteNames[keys.root] + juce::String (keys.octave));
    }

    if (! moved.isEmpty())
    {
        infoMessage = juce::String (direction > 0 ? "Octave up" : "Octave down") + " - " + moved.joinIntoString (",  ")
                    + "   (GRID < > on the Fire)";
        saveSession();
    }
    else
    {
        infoMessage = atLimit ? juce::String (direction > 0 ? "Already at the highest octave" : "Already at the lowest octave")
                              : "No instrument plays from " + fireName;
    }

    updateFireLights();
    repaint();
}

bool MainComponent::currentKey (PadLayout& key, const juce::String& fireName, const juce::String& fireId) const
{
    // The key of the first instrument the Fire plays: the one being performed in.
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        const auto& inst = liveSet.instruments[(size_t) i];
        const bool fromThisFire = fireName.isEmpty() ? inst.midiSource.isEmpty() || inst.midiSource.containsIgnoreCase ("FIRE")
                                                     : InstrumentChannel::playsFrom (midiSourceFor (i), fireName, fireId);
        if (instrumentEngines[(size_t) i]->getPlugin() != nullptr && fromThisFire)
        {
            key = layoutFor (i);   // Any key: chromatic from C, which has no key name
            return true;
        }
    }
    return false;
}

juce::String MainComponent::nextLoopLabel (const Row& row) const
{
    // Named after the key it was played in and numbered within that key, with "Loop"
    // first so it can't be mistaken for a sample in that key:
    // "Loop A minor 1", "Loop A minor 2", "Loop Bb major 1". "Loop 3" when there's no key.
    PadLayout key;
    const auto keyName = currentKey (key) ? key.keyName() : juce::String();
    const auto name = keyName.isEmpty() ? juce::String ("Loop") : "Loop " + keyName;

    int highest = 0;
    for (const auto& s : row.slots)
        if (s.file != juce::File() && s.label.startsWith (name + " ")
            && s.label.substring (name.length() + 1).containsOnly ("0123456789"))
            highest = juce::jmax (highest, s.label.substring (name.length() + 1).getIntValue());

    return name + " " + juce::String (highest + 1);
}

void MainComponent::routeAllArmedToTrackZero()
{
    for (auto& t : inputTrack)      t = 0;
    for (auto& t : instrumentTrack) t = 0;
}

juce::String MainComponent::nextLoopLabelFor (const Row& row, const juce::String& base) const
{
    int highest = 0;
    for (const auto& s : row.slots)
        if (s.file != juce::File() && s.label.startsWith (base + " ")
            && s.label.substring (base.length() + 1).containsOnly ("0123456789"))
            highest = juce::jmax (highest, s.label.substring (base.length() + 1).getIntValue());
    return base + " " + juce::String (highest + 1);
}

void MainComponent::collectFinishedTake()
{
    juce::AudioBuffer<float> audio;
    juce::int64 takeStart = 0;
    if (! looper.collectTake (audio, takeStart))
        return;

    const auto sources = std::exchange (recordSources, {});
    routeAllArmedToTrackZero();

    const double sr = currentSampleRate;
    if (audio.getNumSamples() < (int) (sr * 0.25))
    {
        infoMessage = "That loop was too short to keep";
        return;
    }

    const int rowIndex = findOrCreateLiveLoopsRow();
    if (rowIndex < 0)
    {
        errorMessage = "No room for a loops group (" + juce::String (LiveSet::maxRows) + " groups max) - remove one to record";
        return;
    }

    // One loop channel per track. With several, a source that stayed silent gets none.
    const int tracks = audio.getNumChannels() / 2;
    std::vector<int> keep;
    for (int t = 0; t < tracks; ++t)
        if (tracks == 1 || juce::jmax (audio.getMagnitude (2 * t, 0, audio.getNumSamples()),
                                       audio.getMagnitude (2 * t + 1, 0, audio.getNumSamples())) > 0.0005f)
            keep.push_back (t);
    if (keep.empty())
        keep.push_back (0);

    auto& row = liveSet.rows[(size_t) rowIndex];
    const bool firstLoop = ! anyLoopPlaying();
    juce::StringArray made;
    std::vector<int> recordedIds;
    int firstId = -1;

    for (int t : keep)
    {
        auto clip = std::make_shared<LoopClip>();
        clip->sampleRate = sr;
        clip->data.setSize (2, audio.getNumSamples());
        clip->data.copyFrom (0, 0, audio, 2 * t, 0, audio.getNumSamples());
        clip->data.copyFrom (1, 0, audio, 2 * t + 1, 0, audio.getNumSamples());

        // The first empty channel in the row, or a new one.
        auto it = std::find_if (row.slots.begin(), row.slots.end(), [] (const Slot& s) { return s.file == juce::File(); });
        if (it == row.slots.end())
        {
            row.slots.push_back ({});
            it = row.slots.end() - 1;
        }

        // Named after its source and key ("Flume Pad A minor 1"); a lone source with no name to go by: "Loop A minor 1".
        auto& slot = *it;
        slot = {};
        if (juce::isPositiveAndBelow (t, (int) sources.size()) && (tracks > 1 || sources[(size_t) t].instrument))
        {
            const auto& src = sources[(size_t) t];
            slot.label = nextLoopLabelFor (row, (src.name + " " + src.key).trim());
        }
        else
        {
            slot.label = nextLoopLabel (row);
        }
        slot.file = recordingsFolder().getNonexistentChildFile (slot.label + " " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H%M%S"), ".wav");
        clip->file = slot.file;
        slot.liveClip = clip;

        clipCache[clipKey (slot)] = clip;

        // All start together, phase-locked to when the performer played the first sample.
        slot.anchor = takeStart - roundTripLatency;
        slot.playingClip = clip;
        if (engineFor (row).startLoop (slot.id, clip, 0.01, dbToGain (slot.volumeDb), slot.anchor))
            slot.playing = true;
        recordedIds.push_back (slot.id);

        if (firstId < 0)
            firstId = slot.id;
        made.add (slot.label);
        persistLiveClip (slot);
        addToPool ({ slot.file });
    }

    auto [firstRow, firstSlot] = liveSet.findSlot (firstId);
    if (firstSlot == nullptr)
        return;
    auto& slot = *firstSlot;
    auto clip = slot.liveClip;

    if (firstLoopLength == 0)
        firstLoopLength = clip->data.getNumSamples();

    // The first loop of free length, with nothing else playing, sets the tempo: the BPM
    // becomes the one (of those a whole number of bars fits) nearest the current one.
    juce::String tempoNote;
    if (firstLoop && liveSet.loopLength == LiveSet::LoopLength::free)
    {
        const auto fit = TempoGuess::nearest (clip->data.getNumSamples() / sr, liveSet.bpm, liveSet.beatsPerBar);
        if (fit.bars > 0 && std::abs (fit.bpm - liveSet.bpm) >= 0.01)
        {
            setBpm (std::round (fit.bpm * 100.0) / 100.0);
            tempoNote = " - BPM " + juce::String (liveSet.bpm, 2) + " to match its " + juce::String (fit.bars)
                      + (fit.bars == 1 ? " bar" : " bars");
        }
    }

    if (firstLoop)
        beatAnchor = slot.anchor;   // the beat grid starts with the first loop

    // Recorded in time, they follow the tempo from now on: each lasts its beats at any BPM.
    for (const int id : recordedIds)
        if (auto [rr, ss] = liveSet.findSlot (id); ss != nullptr && ss->liveClip != nullptr)
            ss->beats = TimeStretch::beatsIn (ss->liveClip->data.getNumSamples(), ss->liveClip->sampleRate, liveSet.bpm);

    dubTargetId = slot.id;
    if (looper.reachedLimit())
        tempoNote << " - it reached the most one take can hold, so it stopped there";
    infoMessage = made.joinIntoString (", ") + " recorded (" + formatTime (clip->data.getNumSamples() / sr) + ")" + tempoNote
                + (made.size() > 1 ? " - each on its own channel" : " - DUB to layer on top");
    updateRowViews();
}

int MainComponent::findOrCreateLiveLoopsRow()
{
    // Each key gets its own loops group ("Loops Bb major"); "Live Loops" when there's no key.
    PadLayout key;
    const auto keyName = currentKey (key) ? key.keyName() : juce::String();
    const auto name = keyName.isEmpty() ? juce::String ("Live Loops") : "Loops " + keyName;

    for (int r = 0; r < (int) liveSet.rows.size(); ++r)
        if (liveSet.rows[(size_t) r].name == name)
            return r;

    if ((int) liveSet.rows.size() >= LiveSet::maxRows || freeEngine() < 0)
    {
        // No room for another group: use any existing loops group instead.
        for (int r = 0; r < (int) liveSet.rows.size(); ++r)
            if (liveSet.rows[(size_t) r].name == "Live Loops" || liveSet.rows[(size_t) r].name.startsWith ("Loops "))
                return r;
        return -1;
    }

    auto r = LiveSet::makeRow (name, false, 0);
    r.engine = freeEngine();

    // A colour no other group is using, starting from rose (like the inputs).
    r.colour = 4;
    for (int c = 0; c < Theme::numRowColours; ++c)
    {
        const int candidate = (4 + c) % Theme::numRowColours;
        if (std::none_of (liveSet.rows.begin(), liveSet.rows.end(), [candidate] (const Row& other) { return other.colour == candidate; }))
        {
            r.colour = candidate;
            break;
        }
    }

    liveSet.rows.push_back (std::move (r));
    rebuildRows();
    infoMessage = "New group for loops in " + (keyName.isEmpty() ? juce::String ("no key") : keyName);
    return (int) liveSet.rows.size() - 1;
}

void MainComponent::swapPlayingClip (Row& row, Slot& slot, LoopClipPtr clip, double fadeSeconds)
{
    // Same phase, a crossfade: very short by default, so the change is inaudible apart from the new
    // material; longer for a key change, so the old key melts into the new one.
    if (! slot.playing)
        return;
    juce::ignoreUnused (row);
    withPlayable (slot, std::move (clip), [this, id = slot.id, fadeSeconds] (LoopClipPtr playable)
    {
        auto [r, s] = liveSet.findSlot (id);
        if (s == nullptr || ! s->playing || playable == nullptr)
            return;
        engineFor (*r).stopLoop (s->id, fadeSeconds);
        engineFor (*r).startLoop (s->id, playable, fadeSeconds, dbToGain (s->volumeDb), s->anchor);
        s->playingClip = playable;
    });
}

void MainComponent::withPlayableClip (const Slot& slot, std::function<void (LoopClipPtr)> then)
{
    withClip (slot, [this, id = slot.id, then] (LoopClipPtr base)
    {
        auto [r, s] = liveSet.findSlot (id);
        if (s == nullptr || base == nullptr)
            then (base);
        else
            withPlayable (*s, base, then);
    });
}

void MainComponent::withPlayable (const Slot& slot, LoopClipPtr base, std::function<void (LoopClipPtr)> then)
{
    if (base == nullptr || ! playsProcessed (slot))
    {
        then (base);
        return;
    }

    const int target = followsTempo (slot) ? TimeStretch::lengthFor (slot.beats, liveSet.bpm, base->sampleRate) : base->data.getNumSamples();
    const int semitones = slot.semitones;
    const bool loop = ! slot.oneShot;
    if (semitones == 0 && std::abs (target - base->data.getNumSamples()) <= 2)
    {
        then (base);   // already this long: nothing to stretch
        return;
    }

    // Each stretch of each version of the audio, by its length and pitch.
    const auto key = clipKey (slot) + "|stretch" + juce::String (target) + "|" + juce::String (semitones) + (loop ? "" : "|once")
                   + (slot.spreadHits ? "|hits|" : "|")
                   + juce::String ((juce::pointer_sized_int) base.get());
    if (auto it = stretchCache.find (key); it != stretchCache.end())
    {
        then (it->second);
        return;
    }

    auto [pending, isNew] = pendingStretches.try_emplace (key);
    pending->second.push_back (std::move (then));
    if (! isNew)
        return;

    juce::Component::SafePointer<MainComponent> safe (this);
    loader.addJob ([safe, base, target, semitones, loop, key, spreadHits = slot.spreadHits && loop, id = slot.id]
    {
        LoopClipPtr stretched;
        if (spreadHits)
        {
            // Moved to its pitch first, at its own length; then the hits apart.
            const LoopClipPtr pitched = semitones != 0 ? TimeStretch::stretchLoop (*base, base->data.getNumSamples(), semitones) : nullptr;
            stretched = HitSpread::spread (pitched != nullptr ? *pitched : *base, target);
            if (stretched == nullptr)
                juce::MessageManager::callAsync ([safe, id]
                {
                    auto* self = safe.getComponent();
                    if (self == nullptr)
                        return;
                    if (auto [r, s] = self->liveSet.findSlot (id); s != nullptr)
                        self->infoMessage = (s->label.isNotEmpty() ? s->label : s->file.getFileNameWithoutExtension())
                                          + " has no clear drum hits to move apart, so its half-time is stretched";
                    self->repaint();
                });
        }
        if (stretched == nullptr)
            stretched = TimeStretch::stretchLoop (*base, target, semitones, loop);
        if (stretched == nullptr)
            stretched = base;   // too short to stretch: it plays as it is
        juce::MessageManager::callAsync ([safe, key, stretched]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->stretchCache[key] = stretched;
            self->trimCache ({}, cacheBudgetBytes);
            std::vector<std::function<void (LoopClipPtr)>> callbacks;
            if (auto node = self->pendingStretches.extract (key); ! node.empty())
                callbacks = std::move (node.mapped());
            for (auto& cb : callbacks)
                cb (stretched);
        });
    });
}

void MainComponent::scheduleRetempo()
{
    const int generation = ++retempoGeneration;
    juce::Component::SafePointer<MainComponent> safe (this);
    juce::Timer::callAfterDelay (250, [safe, generation]
    {
        if (auto* self = safe.getComponent(); self != nullptr && self->retempoGeneration == generation)
            self->retempoPlaying();
    });
}

void MainComponent::retempoPlaying()
{
    // Older stretches won't be wanted again (each playing loop keeps its own until it's replaced).
    stretchCache.clear();

    const int generation = retempoGeneration;
    for (auto& r : liveSet.rows)
        for (auto& s : r.slots)
        {
            if (! s.playing || ! followsTempo (s) || s.id == overdubSlotId)
                continue;

            withPlayableClip (s, [this, id = s.id, generation] (LoopClipPtr playable)
            {
                auto [row, slot] = liveSet.findSlot (id);
                if (generation != retempoGeneration || slot == nullptr || ! slot->playing || playable == nullptr
                    || playable == slot->playingClip || slot->id == overdubSlotId)
                    return;

                // The same point in the loop as now, at the new length: it carries on in time.
                const auto now = LoopPlayer::blockClock.load();
                auto deviceLength = [this] (const LoopClipPtr& c)
                {
                    return c == nullptr || c->sampleRate <= 0.0 ? 0.0 : c->data.getNumSamples() * currentSampleRate / c->sampleRate;
                };
                const double oldLength = deviceLength (slot->playingClip), newLength = deviceLength (playable);
                if (slot->anchor >= 0 && slot->anchor < now && oldLength > 0.0 && newLength > 0.0)
                {
                    const double into = std::fmod ((double) (now - slot->anchor), oldLength) / oldLength;
                    slot->anchor = now - (juce::int64) std::llround (into * newLength);
                }
                engineFor (*row).stopLoop (slot->id, 0.02);
                engineFor (*row).startLoop (slot->id, playable, 0.02, dbToGain (slot->volumeDb), slot->anchor);
                slot->playingClip = playable;
            });
        }
}

void MainComponent::chopToPads (int row, int slot, bool atHits, int count)
{
    if ((int) liveSet.rows.size() >= LiveSet::maxRows || freeEngine() < 0)
    {
        errorMessage = "Up to " + juce::String (LiveSet::maxRows) + " groups - remove one to chop this";
        repaint();
        return;
    }
    const auto& s = liveSet.rows[(size_t) row].slots[(size_t) slot];
    infoMessage = "Chopping " + (s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension()) + "...";
    repaint();

    // The sample as the channel plays it (reversed, if it is), within its trim.
    juce::Component::SafePointer<MainComponent> safe (this);
    loader.addJob ([safe, formats = &formatManager, file = s.file, reversed = s.reverse, shape = s.shape, id = s.id, atHits, count]
    {
        juce::String error;
        auto clip = loadLoopClip (file, *formats, error);
        if (clip != nullptr && reversed)
            clip = makeReversed (*clip);
        std::vector<Chopper::Chop> chops;
        int from = 0, to = 0;
        double sr = 44100.0;
        if (clip != nullptr)
        {
            sr = clip->sampleRate;
            const int length = clip->data.getNumSamples();
            from = juce::jlimit (0, length, (int) std::llround (shape.start * sr));
            to = shape.end > 0.0 ? juce::jlimit (from, length, (int) std::llround (shape.end * sr)) : length;
            chops = atHits ? Chopper::singleHits (clip->data, sr, from, to, count)
                           : Chopper::byParts (clip->data, sr, from, to, count);
        }
        juce::MessageManager::callAsync ([safe, id, chops, sr, region = to - from, atHits, error]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            if (chops.empty())
            {
                self->infoMessage.clear();
                self->errorMessage = error.isNotEmpty() ? error : juce::String ("Couldn't chop it - it's too short, or too quiet to find hits in");
                self->repaint();
                return;
            }
            self->addChops (id, chops, sr, region, atHits);
        });
    });
}

void MainComponent::addChops (int sourceId, const std::vector<Chopper::Chop>& chops, double sampleRate, int regionLength, bool atHits)
{
    auto [sourceRow, source] = liveSet.findSlot (sourceId);
    const int engine = freeEngine();
    if (source == nullptr || engine < 0 || (int) liveSet.rows.size() >= LiveSet::maxRows)
        return;
    juce::ignoreUnused (regionLength);

    const auto name = source->label.isNotEmpty() ? source->label : source->file.getFileNameWithoutExtension();
    auto r = LiveSet::makeRow ("Chops: " + name, true, 0);
    drumRowUid = r.uid;   // the Fire's DRUM page plays the newest chops
    r.engine = engine;
    r.colour = freshColour();
    r.choke = ! atHits;   // a kit's hits ring over each other, like drums; parts of a loop take turns
    r.columns = (int) chops.size() > 8 ? 8 : 0;
    for (size_t i = 0; i < chops.size(); ++i)
    {
        const auto& c = chops[i];
        LiveSet::Slot s;
        s.file = source->file;
        s.oneShot = true;
        s.reverse = source->reverse;
        s.volumeDb = source->volumeDb;
        s.semitones = source->semitones;
        s.keyRoot = source->keyRoot;
        s.keyMinor = source->keyMinor;
        s.label = juce::String ((int) i + 1) + " " + (atHits ? Chopper::kindName (c.kind) : "Part");
        const double length = (c.end - c.start) / sampleRate;
        s.shape.start = c.start / sampleRate;
        s.shape.end = c.end / sampleRate;
        s.shape.fadeIn = 0.001;                                // no click as it starts
        // nor as it ends: a hit fades as if it rang out (its tail was cut where the next hit came in)
        s.shape.fadeOut = atHits ? juce::jmin (0.08, length * 0.4) : juce::jmin (0.006, length * 0.25);
        s.shape.gainDb = source->shape.gainDb;
        r.slots.push_back (std::move (s));
    }
    liveSet.rows.push_back (std::move (r));
    rebuildRows();
    saveSession();

    // Ready straight away: each chop loaded (and transposed, if the loop is) before it's played.
    for (auto& s : liveSet.rows.back().slots)
        withPlayableClip (s, [] (LoopClipPtr) {});

    infoMessage = juce::String ((int) chops.size()) + " chops of " + name
                + " - click them, or right-click the group > Assign to pads and press the first pad";
    repaint();
}

void MainComponent::autoChop (int row, int slot, int preset, int replaceId)
{
    const auto& s = liveSet.rows[(size_t) row].slots[(size_t) slot];
    const auto name = s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension();
    infoMessage = juce::String ("Auto-chop: ") + Remix::name (preset) + " of " + name + "...";
    repaint();

    const auto folder = recordingsFolder().getChildFile ("Auto-chops");
    juce::Component::SafePointer<MainComponent> safe (this);
    loader.addJob ([safe, formats = &formatManager, file = s.file, reversed = s.reverse, shape = s.shape,
                    beats = preset == Remix::drumAndBass ? s.beats / speedFactor (s.speed) : s.beats,   // a fast groove: from the loop at its normal speed
                    bpm = liveSet.bpm, bpb = liveSet.beatsPerBar, id = s.id, preset, replaceId, name, folder,
                    seed = juce::Random::getSystemRandom().nextInt64()]
    {
        juce::String error;
        auto clip = loadLoopClip (file, *formats, error);
        if (clip != nullptr && reversed)
            clip = makeReversed (*clip);
        juce::File written;
        double loopBeats = beats;
        if (clip != nullptr)
        {
            const double sr = clip->sampleRate;
            const int length = clip->data.getNumSamples();
            const int from = juce::jlimit (0, length, (int) std::llround (shape.start * sr));
            const int to = shape.end > 0.0 ? juce::jlimit (from, length, (int) std::llround (shape.end * sr)) : length;
            if (loopBeats <= 0.0)
            {
                // How many beats it is: whole bars at about the set's tempo.
                const double seconds = (to - from) / sr;
                const auto fit = TempoGuess::nearest (seconds, bpm, bpb);
                loopBeats = fit.bars > 0 ? fit.bars * bpb : juce::jmax (1.0, std::round (seconds * bpm / 60.0));
            }
            Remix::Source src;
            src.audio = &clip->data;
            src.sampleRate = sr;
            src.from = from;
            src.to = to;
            src.beats = loopBeats;
            src.beatsPerBar = bpb;
            src.heardBpm = beats > 0.0 ? bpm : 0.0;
            src.hits = Chopper::byHits (clip->data, sr, from, to, 256, 0.06);
            juce::Random rnd (seed);
            LoopClip out;
            out.data = Remix::render (src, Remix::recipe (preset, src, rnd));
            out.sampleRate = sr;
            written = folder.getNonexistentChildFile (juce::File::createLegalFileName (name + " - " + Remix::name (preset)), ".wav");
            if (! writeWav (out, written))
            {
                error = "Couldn't save the new loop in " + folder.getFullPathName();
                written = juce::File();
            }
        }
        juce::MessageManager::callAsync ([safe, id, replaceId, preset, written, loopBeats, error]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            if (written == juce::File())
            {
                self->infoMessage.clear();
                self->errorMessage = error.isNotEmpty() ? error : juce::String ("Auto-chop didn't work on this one");
                self->repaint();
                return;
            }
            self->addRemix (id, replaceId, preset, written, loopBeats);
        });
    });
}

void MainComponent::addRemix (int sourceId, int replaceId, int preset, const juce::File& file, double beats)
{
    if (replaceId >= 0)
    {
        // Again: the same channel, a new take (in time, if it's playing).
        auto [row, slot] = liveSet.findSlot (replaceId);
        if (slot == nullptr)
            return;
        slot->file = file;
        liveSet.addToPool ({ file });
        withClip (*slot, [this, id = slot->id] (LoopClipPtr base)
        {
            if (auto [r, s] = liveSet.findSlot (id); s != nullptr && base != nullptr)
                swapPlayingClip (*r, *s, base);
        });
        infoMessage = juce::String ("Auto-chop: a new take of ") + Remix::name (preset);
        updateRowViews();
        pool.refreshUsage();
        saveSession();
        repaint();
        return;
    }

    auto [row, source] = liveSet.findSlot (sourceId);
    if (source == nullptr)
        return;
    LiveSet::Slot s;
    s.file = file;
    s.label = Remix::name (preset);
    s.volumeDb = source->volumeDb;
    s.semitones = source->semitones;
    s.keyRoot = source->keyRoot;
    s.keyMinor = source->keyMinor;
    s.beats = source->beats > 0.0 ? beats : 0.0;   // follows the tempo if the original does
    s.remixOf = source->uid;
    s.remixPreset = preset;
    const auto at = std::find_if (row->slots.begin(), row->slots.end(), [sourceId] (const LiveSet::Slot& x) { return x.id == sourceId; });
    row->slots.insert (at == row->slots.end() ? at : at + 1, std::move (s));
    liveSet.addToPool ({ file });
    rebuildRows();
    pool.refreshUsage();
    saveSession();
    infoMessage = juce::String ("Auto-chop: ") + Remix::name (preset) + " is next to the original - play it, or right-click it > Again for another take";
    repaint();
}

void MainComponent::assignChopPads (int row)
{
    chopPadsRow = liveSet.rows[(size_t) row].uid;
    infoMessage = "Press the pad (or key) for the first of " + liveSet.rows[(size_t) row].name
                + " - the rest go on the pads after it. Esc cancels.";
    repaint();
}

MusicKey::Key MainComponent::keyOf (const Row& row, const Slot& slot, juce::String* from) const
{
    auto said = [from] (const char* how) { if (from != nullptr) *from = how; };
    if (slot.keyRoot >= 0)
    {
        said ("set by you");
        return { slot.keyRoot, slot.keyMinor };
    }
    if (const auto k = MusicKey::parse (slot.label); k.valid())                              { said ("from its name");       return k; }
    if (const auto k = MusicKey::parse (slot.file.getFileNameWithoutExtension()); k.valid()) { said ("from its file's name"); return k; }
    if (const auto k = MusicKey::parse (row.name); k.valid())                                { said ("from its group's name"); return k; }
    return {};
}

void MainComponent::setTranspose (Slot& slot, int semitones)
{
    slot.semitones = juce::jlimit (-24, 24, semitones);
    const auto name = slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension();
    const auto* slotRow = liveSet.findSlot (slot.id).first;
    const auto k = slotRow != nullptr ? keyOf (*slotRow, slot) : MusicKey::Key();
    if (k.valid())
        infoMessage = name + " now plays in " + MusicKey::name (MusicKey::transposed (k, slot.semitones))
                    + (slot.semitones == 0 ? juce::String (" (its original key)")
                                           : " (" + juce::String (slot.semitones > 0 ? "+" : "") + juce::String (slot.semitones) + ")");
    else
    infoMessage = name + (slot.semitones == 0 ? juce::String (" plays in its original key")
                                              : " transposed " + juce::String (slot.semitones > 0 ? "+" : "") + juce::String (slot.semitones)
                                                    + (std::abs (slot.semitones) == 1 ? " semitone" : " semitones"));
    // A playing loop changes in place, in time; a one-shot is made ready for its next hit.
    withClip (slot, [this, id = slot.id] (LoopClipPtr base)
    {
        auto [r, s] = liveSet.findSlot (id);
        if (s == nullptr || base == nullptr)
            return;
        if (s->playing)   // the new key blends in over Transpose > Key changes blend over (a bar by default)
            swapPlayingClip (*r, *s, base, juce::jlimit (0.02, 60.0, liveSet.keyChangeBeats * 60.0 / juce::jmax (20.0, liveSet.bpm)));
        else
            withPlayable (*s, base, [] (LoopClipPtr) {});
    });
    updateRowViews();
    saveSession();
}

// Half-time plays the loop at half speed (it lasts twice the beats), double-time at twice the speed;
// either way at the same pitch and in time with the set. A loop that doesn't follow the tempo yet
// starts to, so its speed can follow the BPM.
void MainComponent::setSpeed (Row& row, Slot& slot, int speed, bool spreadHits)
{
    speed = juce::jlimit (-1, 1, speed);
    spreadHits = spreadHits && speed < 0;
    if (slot.file == juce::File() || slot.oneShot)
        return;
    if (slot.id == overdubSlotId)
        stopOverdubbing();
    const auto name = slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension();
    const auto said = spreadHits ? " plays half-time, its hits moved apart" : speed < 0 ? " plays half-time" : speed > 0 ? " plays double-time" : " plays at its normal speed";

    if (! followsTempo (slot))
    {
        if (speed == 0)
            return;
        slot.speed = speed;
        slot.spreadHits = spreadHits;
        setFollowsTempo (row, slot, true);   // works out its beats, then the speed applies
        infoMessage = name + said + " (and follows the tempo)";
        return;
    }

    slot.beats = juce::jmax (0.5, slot.beats * speedFactor (speed) / speedFactor (slot.speed));
    slot.speed = speed;
    slot.spreadHits = spreadHits;
    withClip (slot, [this, id = slot.id] (LoopClipPtr base)
    {
        if (auto [r, s] = liveSet.findSlot (id); s != nullptr && base != nullptr)
            swapPlayingClip (*r, *s, base);
    });
    infoMessage = name + said;
    updateRowViews();
    saveSession();
}

void MainComponent::setFollowsTempo (Row& row, Slot& slot, bool follow)
{
    if (! follow)
    {
        slot.beats = 0.0;
        slot.speed = 0;
        slot.spreadHits = false;
        withClip (slot, [this, id = slot.id] (LoopClipPtr base)
        {
            if (auto [r, s] = liveSet.findSlot (id); s != nullptr && base != nullptr)
                swapPlayingClip (*r, *s, base);
        });
        infoMessage = (slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension()) + " keeps its own tempo";
        saveSession();
        return;
    }

    juce::ignoreUnused (row);
    withClip (slot, [this, id = slot.id] (LoopClipPtr base)
    {
        auto [r, s] = liveSet.findSlot (id);
        if (s == nullptr || base == nullptr)
            return;

        // Its length in beats: from a BPM in its name, else the nearest whole number of bars at this tempo.
        const double seconds = base->data.getNumSamples() / base->sampleRate;
        double beats = 0.0;
        if (const double named = TempoGuess::fromName (s->file.getFileNameWithoutExtension()); named > 0.0)
            beats = std::round (seconds * named / 60.0);
        if (beats < 1.0)
        {
            const auto fit = TempoGuess::nearest (seconds, liveSet.bpm, liveSet.beatsPerBar);
            beats = fit.bars > 0 ? (double) (fit.bars * liveSet.beatsPerBar) : std::round (seconds * liveSet.bpm / 60.0);
        }
        s->beats = juce::jmax (1.0, beats) * speedFactor (s->speed);
        swapPlayingClip (*r, *s, base);
        const auto bars = s->beats / liveSet.beatsPerBar;
        infoMessage = (s->label.isNotEmpty() ? s->label : s->file.getFileNameWithoutExtension()) + " follows the tempo: "
                    + (std::abs (bars - std::round (bars)) < 0.01 ? juce::String ((int) std::round (bars)) + (bars == 1.0 ? " bar" : " bars")
                                                                  : juce::String ((int) s->beats) + " beats")
                    + " at any BPM" + (s->speed < 0 ? ", half-time" : s->speed > 0 ? ", double-time" : "");
        updateRowViews();
        saveSession();
    });
}

void MainComponent::showSampleEditor (int row, int slot)
{
    if (! juce::isPositiveAndBelow (row, (int) liveSet.rows.size()) || ! juce::isPositiveAndBelow (slot, (int) liveSet.rows[(size_t) row].slots.size()))
        return;

    // The editor shows the sample as it plays (reversed if so), before its trim: that version is loaded first.
    Slot whole = liveSet.rows[(size_t) row].slots[(size_t) slot];
    whole.shape = {};
    whole.smoothSeconds = 0.0;
    whole.liveClip = nullptr;
    const auto uid = whole.uid;

    withClip (whole, [this, uid] (LoopClipPtr clip)
    {
        int r = -1, s = -1;
        if (clip == nullptr || ! findSlotByUid (uid, r, s) || r >= rowViews.size())
            return;

        const auto& rw = liveSet.rows[(size_t) r];
        const auto& sl = rw.slots[(size_t) s];
        auto* card = rowViews[r]->getCard (s);
        if (card == nullptr)
            return;

        const auto name = sl.label.isNotEmpty() ? sl.label : sl.file.getFileNameWithoutExtension();
        auto editor = std::make_unique<SampleEditor> (name, clip, sl.shape, Theme::rowColour (rw.colour), ! sl.oneShot,
                                                      60.0 / liveSet.bpm, liveSet.beatsPerBar);
        editor->onChange = [this, id = sl.id] (const SampleShape& shape) { applySampleShape (id, shape); };
        editor->onPlay = [this, uid]
        {
            int pr = -1, ps = -1;
            if (findSlotByUid (uid, pr, ps))
                playPressed (pr, ps);
        };
        editor->isPlaying = [this, id = sl.id]
        {
            auto [pr, ps] = liveSet.findSlot (id);
            return ps != nullptr && ps->playing;
        };
        // Where the channel is in the sample right now, on the editor's timeline (-1: not playing).
        editor->playheadSeconds = [this, id = sl.id, whole = clip->data.getNumSamples() / clip->sampleRate]
        {
            auto [pr, ps] = liveSet.findSlot (id);
            const double rate = currentSampleRate.load();
            const auto now = LoopPlayer::blockClock.load();
            if (ps == nullptr || rate <= 0.0)
                return -1.0;
            if (ps->oneShot)
            {
                // From when it was fired, at its own speed, until it's done.
                if (ps->shotAt < 0 || now < ps->shotAt)
                    return -1.0;
                const double into = (double) (now - ps->shotAt) / rate;
                const double end = ps->shape.end > 0.0 ? juce::jmin (ps->shape.end, whole) : whole;
                return into < end - ps->shape.start ? ps->shape.start + into : -1.0;
            }
            const auto played = ps->playingClip;
            if (! ps->playing || ps->loading || played == nullptr || ps->anchor < 0 || now < ps->anchor)
                return -1.0;
            // Loops are phase-locked to their anchor (as LoopPlayer reads them), stretched or not.
            const double length = (double) played->data.getNumSamples();
            if (length <= 0.0)
                return -1.0;
            const double pos = std::fmod ((double) (now - ps->anchor) * played->sampleRate / rate, length);
            return SampleEditor::timelineAt (pos / length, ps->shape, whole, smoothingFor (*ps));
        };
        if (cueActive.load())
        {
            auto* raw = editor.get();
            editor->onCue = [this, clip, raw]
            {
                if (cue.isPlaying())
                {
                    cue.stop();
                    return;
                }
                const auto& shape = raw->getShape();
                cue.play (shape.isSet() ? makeShaped (*clip, shape) : clip);
            };
            editor->isCueing = [this] { return cue.isPlaying(); };
            editor->cueProgress = [this] { return (double) cue.progress(); };
        }
        juce::CallOutBox::launchAsynchronously (std::move (editor), card->getScreenBounds(), nullptr);
    });
}

void MainComponent::applySampleShape (int slotId, const SampleShape& shape)
{
    auto [rw, sl] = liveSet.findSlot (slotId);
    if (sl == nullptr || sl->shape == shape)
        return;

    if (overdubSlotId == slotId)
        stopOverdubbing();

    // An overdubbed loop is saved as a recording by now: edits start from that file again.
    sl->liveClip = nullptr;
    sl->undoClip = nullptr;
    sl->shape = shape;

    // A playing loop crossfades to the new version, keeping its timing; a one-shot uses it next time.
    withClip (*sl, [this, slotId] (LoopClipPtr clip)
    {
        auto [r, s] = liveSet.findSlot (slotId);
        if (clip != nullptr && s != nullptr && ! s->oneShot)
            swapPlayingClip (*r, *s, clip);
    });

    updateRowViews();
    saveSession();
}

void MainComponent::persistLiveClip (Slot& slot)
{
    if (slot.liveClip == nullptr)
        return;

    // The edited loop already has its trim, fades and gain in it: they're done, not to be applied again.
    if (slot.shape.isSet())
    {
        clipCache.erase (clipKey (slot));
        slot.shape = {};
        slot.smoothSeconds = 0.0;
        clipCache[clipKey (slot)] = slot.liveClip;
    }

    // Edited loops are saved as new recordings, never over a sample from elsewhere.
    if (! slot.file.isAChildOf (recordingsFolder()))
    {
        clipCache.erase (clipKey (slot));
        slot.file = recordingsFolder().getNonexistentChildFile (slot.label + " overdub", ".wav");
        slot.smoothSeconds = 0.0;
        clipCache[clipKey (slot)] = slot.liveClip;
        addToPool ({ slot.file });
    }

    // Write a snapshot in the background so playing and overdubbing carry on.
    // Files are always written forwards; a reversed channel stays reversed only in playback.
    std::shared_ptr<const LoopClip> snapshot = slot.reverse ? makeReversed (*slot.liveClip)
                                                            : std::make_shared<const LoopClip> (*slot.liveClip);
    const auto file = slot.file;
    loader.addJob ([snapshot, file] { writeWav (*snapshot, file); });
    saveSession();
}

void MainComponent::dubPressed()
{
    errorMessage.clear();
    const auto state = looper.getState();

    if (state == Looper::State::overdubbing)
    {
        stopOverdubbing();
        return;
    }

    if (state != Looper::State::idle)
    {
        errorMessage = "Finish recording first";
        return;
    }

    if (! anyArmed())
    {
        errorMessage = "Arm an input first: press ARM on Mic or Instrument";
        return;
    }

    auto [row, slot] = liveSet.findSlot (dubTargetId);
    if (slot == nullptr || ! slot->playing || slot->oneShot)
    {
        errorMessage = "Play the loop you want to overdub (or choose \"Overdub on this loop\" on its card)";
        return;
    }

    // A loop playing stretched to the tempo: the stretched version becomes its audio, so what's
    // overdubbed is what's heard (it lasts the same beats, so it still follows the tempo).
    if (playsProcessed (*slot) && slot->playingClip != nullptr
        && slot->playingClip != (slot->liveClip != nullptr ? LoopClipPtr (slot->liveClip) : LoopClipPtr()))
    {
        auto cached = clipCache.find (clipKey (*slot));
        if (cached != clipCache.end() && cached->second != slot->playingClip)
        {
            if (std::abs (slot->playingClip->sampleRate - currentSampleRate) > 1.0)
            {
                errorMessage = "Overdub needs a loop at the interface's sample rate ("
                             + juce::String (currentSampleRate / 1000.0, 1) + " kHz)";
                return;
            }
            auto conformed = std::make_shared<LoopClip> (*slot->playingClip);
            conformed->file = slot->file;
            slot->liveClip = conformed;
            slot->semitones = 0;   // the audio itself is transposed now
            cached->second = conformed;
            swapPlayingClip (*row, *slot, conformed);
        }
    }

    if (slot->liveClip == nullptr)
    {
        // First overdub on this loop: make an editable copy and play that instead.
        auto cached = clipCache.find (clipKey (*slot));
        if (cached == clipCache.end())
        {
            errorMessage = "That loop is still loading - try again";
            return;
        }

        if (std::abs (cached->second->sampleRate - currentSampleRate) > 1.0)
        {
            errorMessage = "Overdub needs a loop at the interface's sample rate ("
                         + juce::String (currentSampleRate / 1000.0, 1) + " kHz); this one is "
                         + juce::String (cached->second->sampleRate / 1000.0, 1) + " kHz";
            return;
        }

        slot->liveClip = std::make_shared<LoopClip> (*cached->second);
        cached->second = slot->liveClip;
        swapPlayingClip (*row, *slot, slot->liveClip);
    }

    slot->undoClip = std::make_shared<LoopClip> (*slot->liveClip);
    routeAllArmedToTrackZero();   // an overdub hears every armed source together
    looper.startOverdub (slot->liveClip, slot->anchor);
    overdubSlotId = slot->id;
}

// A channel's own DUB: overdub onto that loop (starting it first if it's stopped),
// or stop if it's the one overdubbing. Any other overdub stops first. A second press
// always undoes the first: it stops the overdub, or cancels a wait (and the loop it started).
// The main DUB only moves to this loop once an overdub actually begins.
void MainComponent::channelDubPressed (int row, int slot)
{
    if (! juce::isPositiveAndBelow (row, (int) liveSet.rows.size()) || ! juce::isPositiveAndBelow (slot, (int) liveSet.rows[(size_t) row].slots.size()))
        return;

    auto& sl = liveSet.rows[(size_t) row].slots[(size_t) slot];
    const bool overdubbing = looper.getState() == Looper::State::overdubbing;

    if (overdubbing && overdubSlotId == sl.id)
    {
        stopOverdubbing();
        return;
    }

    if (overdubbing)
        stopOverdubbing();

    // Pressed again while waiting: cancel.
    if (pendingDubId == sl.id)
    {
        cancelPendingDub();
        return;
    }

    if (pendingDubId >= 0)
        cancelPendingDub();

    const int oldTarget = dubTargetId;

    // A stopped loop starts first; the overdub begins once it's actually playing
    // (it may be loading or waiting for the beat).
    if (! sl.playing && sl.file != juce::File() && ! sl.oneShot)
    {
        if (! anyArmed())
        {
            errorMessage = "Arm an input first: press ARM on Mic or Instrument";
            return;
        }

        playPressed (row, slot);
        pendingDubId = sl.id;
        pendingDubOldTarget = oldTarget;
        pendingDubSince = juce::Time::getMillisecondCounter();
        startPendingDub();
        return;
    }

    dubTargetId = sl.id;
    dubPressed();
    if (looper.getState() != Looper::State::overdubbing)
        dubTargetId = oldTarget;
    repaint();
}

// Calls off a channel DUB that's waiting, and stops the loop it started.
void MainComponent::cancelPendingDub()
{
    const int id = std::exchange (pendingDubId, -1);
    int r = -1, s = -1;
    for (int i = 0; i < (int) liveSet.rows.size() && r < 0; ++i)
        for (int j = 0; j < (int) liveSet.rows[(size_t) i].slots.size(); ++j)
            if (liveSet.rows[(size_t) i].slots[(size_t) j].id == id) { r = i; s = j; break; }

    if (r >= 0)
    {
        auto& row = liveSet.rows[(size_t) r];
        auto& sl = row.slots[(size_t) s];
        if (sl.playing || engineFor (row).cueFor (sl.id) != LoopChannel::Cue::none)
            playPressed (r, s);   // stops it, or cancels its cue
    }

    dubTargetId = pendingDubOldTarget;
    infoMessage = "Overdub cancelled";
    repaint();
}

// Starts a channel DUB that was waiting for its loop, once the loop is playing.
void MainComponent::startPendingDub()
{
    if (pendingDubId < 0)
        return;

    auto [row, slot] = liveSet.findSlot (pendingDubId);
    if (slot == nullptr || juce::Time::getMillisecondCounter() - pendingDubSince > 20000)
    {
        pendingDubId = -1;
        dubTargetId = pendingDubOldTarget;
        return;
    }

    const bool cued = engineFor (*row).cueFor (slot->id) != LoopChannel::Cue::none;
    if (! slot->playing || slot->loading || cued)
    {
        // Stopped again before it came in: forget it.
        if (! slot->playing && ! slot->loading && ! cued && juce::Time::getMillisecondCounter() - pendingDubSince > 1500)
        {
            pendingDubId = -1;
            dubTargetId = pendingDubOldTarget;
        }
        return;
    }

    pendingDubId = -1;
    if (looper.getState() == Looper::State::idle)
    {
        dubTargetId = slot->id;
        dubPressed();
    }
    if (looper.getState() != Looper::State::overdubbing)
        dubTargetId = pendingDubOldTarget;
}

void MainComponent::stopOverdubbing()
{
    looper.stopOverdub();

    if (auto [row, slot] = liveSet.findSlot (overdubSlotId); slot != nullptr)
    {
        persistLiveClip (*slot);
        infoMessage = "Overdub added to " + slot->label + " - UNDO to remove it";
    }

    overdubSlotId = -1;
    scheduleRetempo();
}

void MainComponent::undoPressed()
{
    if (looper.getState() == Looper::State::overdubbing)
        stopOverdubbing();

    auto [row, slot] = liveSet.findSlot (dubTargetId);
    if (slot == nullptr || slot->undoClip == nullptr)
    {
        infoMessage = "Nothing to undo";
        return;
    }

    slot->liveClip = slot->undoClip;
    slot->undoClip = nullptr;
    clipCache[clipKey (*slot)] = slot->liveClip;
    swapPlayingClip (*row, *slot, slot->liveClip);
    persistLiveClip (*slot);
    infoMessage = "Last overdub removed from " + slot->label;
}

void MainComponent::updateLooperStatus()
{
    startPendingDub();
    const auto state = looper.getState();

    // Each loop's own DUB button.
    for (int i = 0; i < rowViews.size() && i < (int) liveSet.rows.size(); ++i)
        for (int s = 0; s < (int) liveSet.rows[(size_t) i].slots.size(); ++s)
            if (auto* card = rowViews[i]->getChannelCard (s))
            {
                const int id = liveSet.rows[(size_t) i].slots[(size_t) s].id;
                card->setDubState (id == pendingDubId, state == Looper::State::overdubbing && id == overdubSlotId);
            }
    juce::String status;

    juce::StringArray armed;
    for (auto& in : liveSet.inputs)
        if (in.armed)
            armed.add (in.name);
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        if (liveSet.instruments[(size_t) i].armed)
            armed.add (instrumentName (i));

    // Bar and beat since REC, so the end of a bar is easy to see.
    bool recording = false;
    const double beats = currentBeatPosition (recording);
    const int perBar = liveSet.beatsPerBar;
    const auto barBeat = "bar " + juce::String ((int) beats / perBar + 1) + "  -  beat " + juce::String ((int) beats % perBar + 1);

    if (state == Looper::State::listening)
    {
        status = "WAITING FOR THE FIRST NOTE - play when you're ready\nfrom " + armed.joinIntoString (", ") + "   (REC again to call it off)";
    }
    else if (state == Looper::State::waiting)
    {
        const double samplesPerBeat = 60.0 / liveSet.bpm * currentSampleRate;
        const auto barLine = looper.getStartTime() - roundTripLatency;
        const int beatsLeft = (int) std::ceil ((double) (barLine - LoopPlayer::blockClock.load()) / samplesPerBeat);
        status = "COUNT-IN  " + juce::String (juce::jmax (1, beatsLeft)) + "   - play on the next 1\nREC again to call it off";
    }
    else if (state == Looper::State::recording)
    {
        // The last half minute before the recording space runs out counts down, with a warning at 15 s.
        const double left = looper.getMaxSeconds() - looper.getRecordedSeconds();
        status = "RECORDING  " + formatTime (looper.getRecordedSeconds()) + "   " + barBeat
               + (left <= 30.0 ? "   -   " + juce::String (juce::jmax (0, (int) std::ceil (left))) + " s LEFT" : juce::String())
               + "\nfrom " + armed.joinIntoString (", ");
        if (left > 30.0)
            takeLimitWarned = false;
        else if (left <= 15.0 && ! takeLimitWarned)
        {
            takeLimitWarned = true;
            errorMessage = "Recording stops in 15 s - the most one take can hold with " + juce::String ((int) recordSources.size())
                         + (recordSources.size() == 1 ? " source" : " sources") + " armed is " + formatTime (looper.getMaxSeconds())
                         + ". Press STOP to choose where it ends.";
        }
    }
    else if (state == Looper::State::finishing)
        status = "Finishing the bar...   " + barBeat;
    else if (state == Looper::State::overdubbing)
    {
        auto [row, slot] = liveSet.findSlot (overdubSlotId);
        status = "OVERDUBBING  " + (slot != nullptr ? slot->label : juce::String());
    }
    else
    {
        status = armed.isEmpty() ? "Arm an input, then press REC" : "Armed: " + armed.joinIntoString (", ");
        if (auto [row, slot] = liveSet.findSlot (dubTargetId); slot != nullptr)
            status << "\nDUB target: " << slot->label;
    }

    const auto before = looperBar.getStatus();
    looperBar.setLooperStatus (status, state == Looper::State::recording || state == Looper::State::finishing
                                           || state == Looper::State::waiting || state == Looper::State::listening,
                                state == Looper::State::overdubbing);
    if (! looperBar.showsStatus() && looperBar.getStatus() != before)
        repaint (messageArea);
}

juce::Array<juce::PluginDescription> MainComponent::effectTypes() const
{
    juce::Array<juce::PluginDescription> types;
    for (auto& t : knownPlugins.getTypes())
        if (! t.isInstrument)
            types.add (t);
    return types;
}

void MainComponent::loadInputPlugin (int i, const juce::PluginDescription& description, const juce::String& state)
{
    auto& in = liveSet.inputs[(size_t) i];
    if (auto xml = description.createXml())
        in.insertXml = xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    in.insertName = description.name;
    updateSourceStrips();

    juce::Component::SafePointer<MainComponent> safe (this);
    const int generation = inputGeneration;

    const auto id = description.createIdentifierString();
    if (PluginGuard::crashedBefore (id))
    {
        skippedLoads.push_back ([this, i, description, state, generation]
        {
            if (generation == inputGeneration && i < (int) liveSet.inputs.size())
                loadInputPlugin (i, description, state);
        });
        errorMessage = description.name + " wasn't loaded: it crashed Airloom while loading last time. Set > Load plug-ins that crashed, to try again.";
        return;
    }
    PluginGuard::loading (id, description.name);

    pluginFormats.createPluginInstanceAsync (description, currentSampleRate, currentBlockSize,
        [safe, i, state, generation, id, name = description.name] (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error)
        {
            PluginGuard::loaded (id);
            auto* self = safe.getComponent();
            if (self == nullptr || generation != self->inputGeneration || i >= (int) self->liveSet.inputs.size())
                return;   // the set or its inputs changed while this was loading

            if (instance == nullptr)
            {
                self->errorMessage = "Couldn't load " + name + (error.isNotEmpty() ? ": " + error : juce::String());
                self->repaint();
                return;
            }

            if (state.isNotEmpty())
            {
                juce::MemoryBlock data;
                if (data.fromBase64Encoding (state))
                    instance->setStateInformation (data.getData(), (int) data.getSize());
            }

            self->inputPluginWindows[(size_t) i].reset();
            auto previous = self->inputEngines[(size_t) i]->setInsert (std::move (instance));
            previous.reset();

            self->infoMessage = name + " is on " + self->liveSet.inputs[(size_t) i].name + " - open it from the input's menu to set it up";
            self->updateSourceStrips();
            self->saveSession();
            self->repaint();
        });
}

void MainComponent::removeInputPlugin (int i)
{
    inputPluginWindows[(size_t) i].reset();
    inputEngines[(size_t) i]->setInsert (nullptr);

    auto& in = liveSet.inputs[(size_t) i];
    in.insertXml.clear();
    in.insertState.clear();
    in.insertName.clear();
    updateSourceStrips();
    saveSession();
}

void MainComponent::openInputPluginEditor (int i)
{
    auto* plugin = inputEngines[(size_t) i]->getInsert();
    if (plugin == nullptr)
        return;

    if (auto& window = inputPluginWindows[(size_t) i]; window != nullptr)
    {
        window->toFront (true);
        return;
    }

    juce::Component::SafePointer<MainComponent> safe (this);
    inputPluginWindows[(size_t) i] = std::make_unique<PluginWindow> (*plugin, [safe, i]
    {
        juce::MessageManager::callAsync ([safe, i] { if (auto* self = safe.getComponent()) self->inputPluginWindows[(size_t) i].reset(); });
    });
}

void MainComponent::showFxPanel (juce::Component& anchor, const juce::String& title, const FxSettings& fx,
                                 juce::Colour colour, std::function<void (const FxSettings&)> onChange,
                                 const juce::String& owner, FxPanel::Kind kind)
{
    auto panel = std::make_unique<FxPanel> (title, fx, colour, std::move (onChange), kind);
    panel->onKnobRightClick = [this, owner, title] (const juce::String& parameter, const juce::String& label)
    {
        showLearnMenu ("fx." + owner + "." + parameter, title + " " + label);
    };
    panel->onSwitchRightClick = [this, owner, title] (const juce::String& name, const juce::String& label)
    {
        showLearnMenu ("fx." + owner + "." + name, title + " " + label.toLowerCase());
    };
    panel->chain = [this, owner] { return fxChainOf (owner); };
    openFxPanel = panel.get();
    openFxOwner = owner;
    juce::CallOutBox::launchAsynchronously (std::move (panel), anchor.getScreenBounds(), nullptr);
}

// The effects an owner ("space", "in.<j>", "inst.<j>", "live.<uid>", "grp.<uid>", "ch.<uid>") has now.
const FxSettings* MainComponent::fxSettingsOf (const juce::String& owner) const
{
    const auto uid = owner.fromFirstOccurrenceOf (".", false, false);
    if (owner == "space")
        return &liveSet.space;
    if (owner.startsWith ("in."))
        return juce::isPositiveAndBelow (owner.getTrailingIntValue(), (int) liveSet.inputs.size())
                   ? &liveSet.inputs[(size_t) owner.getTrailingIntValue()].fx : nullptr;
    if (owner.startsWith ("inst."))
        return juce::isPositiveAndBelow (owner.getTrailingIntValue(), (int) liveSet.instruments.size())
                   ? &liveSet.instruments[(size_t) owner.getTrailingIntValue()].fx : nullptr;
    if (owner.startsWith ("live."))
        for (const auto& g : liveSet.liveGroups)
            if (g.uid == uid)
                return &g.fx;
    if (owner.startsWith ("grp."))
        for (const auto& r : liveSet.rows)
            if (r.uid == uid)
                return &r.fx;
    if (owner.startsWith ("ch."))
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.uid == uid)
                    return &s.fx;
    return nullptr;
}

// The chain an owner's effects play through (none for Space, or a channel whose effects are all off).
const FxChain* MainComponent::fxChainOf (const juce::String& owner)
{
    const auto uid = owner.fromFirstOccurrenceOf (".", false, false);
    const int index = owner.getTrailingIntValue();
    if (owner.startsWith ("in."))
        return index < (int) liveSet.inputs.size() ? &inputEngines[(size_t) index]->getFx() : nullptr;
    if (owner.startsWith ("inst."))
        return index < (int) liveSet.instruments.size() ? &instrumentEngines[(size_t) index]->getFx() : nullptr;
    if (owner.startsWith ("live."))
    {
        const int g = liveGroupIndex (uid);
        return g >= 0 ? &liveBuses[(size_t) g]->getFx() : nullptr;
    }
    if (owner.startsWith ("grp."))
    {
        for (const auto& r : liveSet.rows)
            if (r.uid == uid)
                return &engineFor (r).getFx();
        return nullptr;
    }
    int r = -1, s = -1;
    if (owner.startsWith ("ch.") && findSlotByUid (uid, r, s))
        return engineFor (liveSet.rows[(size_t) r]).fxOfOwner (liveSet.rows[(size_t) r].slots[(size_t) s].id);
    return nullptr;
}

// "fx.<owner>.<knob or switch>" in words: "Mic reverb on/off", "Drums delay mix".
juce::String MainComponent::describeFxTarget (const juce::String& t) const
{
    const auto who = fxOwnerName (t.fromFirstOccurrenceOf ("fx.", false, false).upToLastOccurrenceOf (".", false, false));
    const auto control = t.fromLastOccurrenceOf (".", false, false);

    if (const auto* sw = findFxSwitch (control))
        return who + " " + juce::String (sw->label).toLowerCase() + " on/off";
    if (const auto* p = findFxParameter (control))
    {
        const auto* section = p->section != nullptr ? findFxSwitch (p->section) : nullptr;
        return who + " " + (section != nullptr ? juce::String (section->label).toLowerCase() + " " : juce::String())
                   + juce::String (p->label).toLowerCase();
    }
    return who + " " + control;
}

juce::String MainComponent::fxOwnerName (const juce::String& owner) const
{
    const auto uid = owner.fromFirstOccurrenceOf (".", false, false);

    juce::String who;
    if (owner == "space")
        who = "Space";
    else if (owner.startsWith ("in.") && juce::isPositiveAndBelow (owner.getTrailingIntValue(), (int) liveSet.inputs.size()))
        who = liveSet.inputs[(size_t) owner.getTrailingIntValue()].name;
    else if (owner.startsWith ("inst.") && juce::isPositiveAndBelow (owner.getTrailingIntValue(), (int) liveSet.instruments.size()))
        who = instrumentName (owner.getTrailingIntValue());
    else if (owner.startsWith ("live."))
    {
        for (const auto& g : liveSet.liveGroups)
            if (g.uid == uid)
                who = g.name;
    }
    else if (owner.startsWith ("grp."))
    {
        for (const auto& r : liveSet.rows)
            if (r.uid == uid)
                who = r.name;
    }
    else if (owner.startsWith ("ch."))
    {
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.uid == uid)
                    who = s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension();
    }
    if (who.isEmpty())
        who = "Effects that are gone";
    return who;
}

bool MainComponent::changeFx (const juce::String& owner, const std::function<void (FxSettings&)>& changeSettings)
{
    // An effect switched on or off by MIDI keeps its place on the card.
    auto change = [&changeSettings] (FxSettings& fx)
    {
        fx.keepOnCard();
        changeSettings (fx);
        fx.keepOnCard();
    };

    const FxSettings* changed = nullptr;

    if (owner == "space")
    {
        change (liveSet.space);
        spaceReverb.setSettings (liveSet.space);
        changed = &liveSet.space;
    }
    else if (owner.startsWith ("in."))
    {
        const int i = owner.getTrailingIntValue();
        if (i >= (int) liveSet.inputs.size())
            return false;
        change (liveSet.inputs[(size_t) i].fx);
        applyInput (i);
        changed = &liveSet.inputs[(size_t) i].fx;
    }
    else if (owner.startsWith ("inst."))
    {
        const int i = owner.getTrailingIntValue();
        if (i >= (int) liveSet.instruments.size())
            return false;
        change (liveSet.instruments[(size_t) i].fx);
        applyInstrument (i);
        changed = &liveSet.instruments[(size_t) i].fx;
    }
    else if (owner.startsWith ("live."))
    {
        const int g = liveGroupIndex (owner.fromFirstOccurrenceOf ("live.", false, false));
        if (g < 0)
            return false;
        auto& lg = liveSet.liveGroups[(size_t) g];
        change (lg.fx);
        liveBuses[(size_t) g]->getFx().setSettings (lg.fx);
        changed = &lg.fx;
        updateLiveGroupViews();
    }
    else if (owner.startsWith ("grp."))
    {
        const auto uid = owner.fromFirstOccurrenceOf ("grp.", false, false);
        const auto it = std::find_if (liveSet.rows.begin(), liveSet.rows.end(), [&uid] (const Row& r) { return r.uid == uid; });
        if (it == liveSet.rows.end())
            return false;
        change (it->fx);
        engineFor (*it).getFx().setSettings (it->fx);
        changed = &it->fx;
    }
    else if (owner.startsWith ("ch."))
    {
        int r = -1, s = -1;
        if (! findSlotByUid (owner.fromFirstOccurrenceOf ("ch.", false, false), r, s))
            return false;
        auto& row = liveSet.rows[(size_t) r];
        auto& slot = row.slots[(size_t) s];
        auto fx = slot.fx;
        change (fx);
        if (! engineFor (row).setOwnerFx (slot.id, fx))
            return false;   // every per-channel effects slot in the row is taken
        slot.fx = fx;
        changed = &slot.fx;
    }

    if (changed == nullptr)
        return false;

    if (openFxPanel != nullptr && openFxOwner == owner)
        openFxPanel->setSettings (*changed);
    updateRowViews();
    saveSession();
    return true;
}

void MainComponent::showSpacePanel()
{
    showFxPanel (spaceButton, "Space", liveSet.space, Theme::accent, [this] (const FxSettings& fx)
    {
        liveSet.space = fx;
        spaceReverb.setSettings (fx);
        saveSession();
    }, "space", FxPanel::Kind::space);
}

PluginInsert* MainComponent::insertFor (const juce::String& key)
{
    if (key == "master")
        return &masterInsert;

    const auto uid = key.fromFirstOccurrenceOf ("grp.", false, false);
    for (auto& r : liveSet.rows)
        if (r.uid == uid && r.engine >= 0)
            return &engineFor (r).getInsert();
    return nullptr;
}

LiveSet::PluginSlot* MainComponent::insertSlotFor (const juce::String& key)
{
    if (key == "master")
        return &liveSet.masterInsert;

    const auto uid = key.fromFirstOccurrenceOf ("grp.", false, false);
    for (auto& r : liveSet.rows)
        if (r.uid == uid)
            return &r.insert;
    return nullptr;
}

juce::String MainComponent::insertTitle (const juce::String& key)
{
    if (key == "master")
        return "the master";

    const auto uid = key.fromFirstOccurrenceOf ("grp.", false, false);
    for (auto& r : liveSet.rows)
        if (r.uid == uid)
            return r.name;
    return {};
}

void MainComponent::showInsertMenu (const juce::String& key, juce::Component& target)
{
    auto* insert = insertFor (key);
    auto* slot = insertSlotFor (key);
    if (insert == nullptr || slot == nullptr)
        return;

    auto* plugin = insert->getPlugin();
    const auto effects = effectTypes();

    juce::PopupMenu m;
    m.addSectionHeader ("Plug-in effect on " + insertTitle (key) + ":  "
                        + (plugin != nullptr ? plugin->getName() : slot->isEmpty() ? juce::String ("none") : slot->name + " (not loaded)"));

    juce::PopupMenu choose;
    juce::KnownPluginList::addToMenu (choose, effects, juce::KnownPluginList::sortByManufacturer,
                                      plugin != nullptr ? plugin->getPluginDescription().createIdentifierString() : juce::String());
    if (effects.isEmpty())
        choose.addItem (-1, "No effect plug-ins found yet - scan first", false);
    m.addSubMenu (plugin != nullptr ? "Change plug-in" : "Choose a plug-in", choose);
    m.addItem (1, plugin != nullptr ? "Open " + plugin->getName() : juce::String ("Open plug-in"), plugin != nullptr);
    m.addItem (2, "Remove plug-in", plugin != nullptr || ! slot->isEmpty());
    m.addItem (3, "Scan for plug-ins...");

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [this, key, effects] (int r)
    {
        if (r == 0)
            return;

        if (const int chosen = juce::KnownPluginList::getIndexChosenByMenu (effects, r); chosen >= 0)
            loadInsertPlugin (key, effects[chosen], {});
        else if (r == 1) openInsertEditor (key);
        else if (r == 2) removeInsertPlugin (key);
        else if (r == 3) showPluginScanner();
    });
}

void MainComponent::loadInsertPlugin (const juce::String& key, const juce::PluginDescription& description, const juce::String& state)
{
    auto* slot = insertSlotFor (key);
    if (slot == nullptr)
        return;

    if (auto xml = description.createXml())
        slot->xml = xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    slot->name = description.name;
    slot->state = state;
    saveSession();

    juce::Component::SafePointer<MainComponent> safe (this);
    const int generation = insertGeneration;

    const auto id = description.createIdentifierString();
    if (PluginGuard::crashedBefore (id))
    {
        skippedLoads.push_back ([this, key, description, state, generation]
        {
            if (generation == insertGeneration)
                loadInsertPlugin (key, description, state);
        });
        errorMessage = description.name + " wasn't loaded: it crashed Airloom while loading last time. Set > Load plug-ins that crashed, to try again.";
        return;
    }
    PluginGuard::loading (id, description.name);

    pluginFormats.createPluginInstanceAsync (description, currentSampleRate, currentBlockSize,
        [safe, key, state, generation, id, name = description.name] (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error)
        {
            PluginGuard::loaded (id);
            auto* self = safe.getComponent();
            if (self == nullptr || generation != self->insertGeneration)
                return;   // the set changed while this was loading

            auto* insert = self->insertFor (key);
            if (insert == nullptr)
                return;   // the group was removed meanwhile

            if (instance == nullptr)
            {
                self->errorMessage = "Couldn't load " + name + (error.isNotEmpty() ? ": " + error : juce::String());
                self->repaint();
                return;
            }

            if (state.isNotEmpty())
            {
                juce::MemoryBlock data;
                if (data.fromBase64Encoding (state))
                    instance->setStateInformation (data.getData(), (int) data.getSize());
            }

            self->insertWindows.erase (key);
            auto previous = insert->setPlugin (std::move (instance));
            previous.reset();

            self->infoMessage = name + " is on " + self->insertTitle (key) + " - open it from the same menu to set it up";
            self->updateMasterButtons();
            self->saveSession();
            self->repaint();
        });
}

void MainComponent::removeInsertPlugin (const juce::String& key)
{
    insertWindows.erase (key);
    if (auto* insert = insertFor (key))
        insert->setPlugin (nullptr);
    if (auto* slot = insertSlotFor (key))
        *slot = {};
    updateMasterButtons();
    saveSession();
}

void MainComponent::openInsertEditor (const juce::String& key)
{
    auto* insert = insertFor (key);
    auto* plugin = insert != nullptr ? insert->getPlugin() : nullptr;
    if (plugin == nullptr)
        return;

    if (auto it = insertWindows.find (key); it != insertWindows.end() && it->second != nullptr)
    {
        it->second->toFront (true);
        return;
    }

    juce::Component::SafePointer<MainComponent> safe (this);
    insertWindows[key] = std::make_unique<PluginWindow> (*plugin, [safe, key]
    {
        juce::MessageManager::callAsync ([safe, key] { if (auto* self = safe.getComponent()) self->insertWindows.erase (key); });
    });
}

void MainComponent::updateMasterButtons()
{
    // FX lights up while a plug-in is on the master.
    const bool on = masterInsert.isLoaded();
    masterFxButton.setColour (juce::TextButton::buttonColourId, on ? Theme::accent : Theme::raised);
    masterFxButton.setColour (juce::TextButton::textColourOffId, on ? Theme::background : Theme::text);
}

//==============================================================================
void MainComponent::playPressed (int row, int slot)
{
    auto& r = liveSet.rows[(size_t) row];
    auto& s = r.slots[(size_t) slot];

    if (s.file == juce::File())
    {
        browseForFiles ("Choose a sample", true, [this, row, slot] (juce::Array<juce::File> files)
        {
            if (row < (int) liveSet.rows.size())
                assignToChannels (row, slot, files);
        });
        return;
    }

    infoMessage.clear();
    errorMessage.clear();

    if (s.oneShot)
    {
        // Callbacks find the channel again by id, in case channels were moved meanwhile.
        withPlayableClip (s, [this, id = s.id] (LoopClipPtr clip)
        {
            auto [rw, sl] = liveSet.findSlot (id);
            if (clip == nullptr || sl == nullptr)
                return;

            if (rw->choke)
                engineFor (*rw).chokeShots (0.008);
            engineFor (*rw).triggerShot (id, clip, dbToGain (sl->volumeDb));
            sl->shotAt = LoopPlayer::blockClock.load();
            sl->flashUntil = juce::Time::getMillisecondCounter()
                           + (juce::uint32) (1000.0 * clip->data.getNumSamples() / clip->sampleRate);
        });
        return;
    }

    if (r.switchLoops)
    {
        switchPressed (row, slot);
        return;
    }

    if (s.playing || s.loading)
        stopSlot (r, s);
    else
        startLoop (row, slot, false);
}

// A Switch group plays one loop at a time: the one pressed comes straight in on the next beat or
// bar (as Start says), from its top, and the others stop at that same moment. Pressing the one
// playing stops it there too.
void MainComponent::switchPressed (int row, int slot)
{
    constexpr double cut = 0.01;   // just long enough not to click
    auto& r = liveSet.rows[(size_t) row];
    auto& s = r.slots[(size_t) slot];

    if (s.playing)
    {
        stopSlot (r, s, nextLoopStart(), cut);
        return;
    }

    // One pressed a moment ago but still loading gives way to this one.
    for (auto& other : r.slots)
        if (other.id != s.id && other.loading)
        {
            other.loading = false;
            ++other.request;
        }

    if (s.loading)
        return;
    startLoop (row, slot, true, cut);
}

void MainComponent::crossfadePressed (int row, int slot)
{
    auto& r = liveSet.rows[(size_t) row];
    auto& s = r.slots[(size_t) slot];

    if (s.file == juce::File() || s.oneShot)
        return;

    infoMessage.clear();
    errorMessage.clear();

    if (r.switchLoops)
    {
        if (! s.playing)
            switchPressed (row, slot);
        return;
    }

    if (s.playing)
    {
        // Already on: just fade the rest of the row out.
        for (auto& other : r.slots)
            if (other.id != s.id)
                stopSlot (r, other);
        return;
    }

    startLoop (row, slot, true);
}

void MainComponent::startLoop (int row, int slot, bool fadeOutOthers, double seconds)
{
    if (seconds < 0.0)
        seconds = fadeTimeSlider.getValue();
    auto& s = liveSet.rows[(size_t) row].slots[(size_t) slot];
    const int id = s.id;
    const int request = ++s.request;
    s.loading = true;
    updateRowViews();

    withPlayableClip (s, [this, id, request, fadeOutOthers, seconds] (LoopClipPtr clip)
    {
        auto [r, sl] = liveSet.findSlot (id);
        if (sl == nullptr || sl->request != request)
            return;   // removed, or pressed again since

        sl->loading = false;

        if (clip != nullptr)
        {
            const auto startAt = nextLoopStart();

            // The other loops fade out over the same time this one fades in.
            if (fadeOutOthers)
                for (auto& other : r->slots)
                    if (other.id != id)
                        stopSlot (*r, other, startAt, seconds);

            // Anchor to the start, so an overdub later lines up with this playback.
            sl->anchor = startAt;
            sl->playingClip = clip;
            if (engineFor (*r).startLoop (id, clip, seconds, dbToGain (sl->volumeDb), sl->anchor, startAt))
                sl->playing = true;
            else
                errorMessage = "Too many loops at once in " + r->name;
        }

        updateRowViews();
        repaint();
    });
}

juce::int64 MainComponent::nextLoopStart()
{
    const auto now = LoopPlayer::blockClock.load();
    if (liveSet.loopStart == LiveSet::LoopStart::now)
        return now;

    // Nothing to keep time with: start now, and the grid follows this loop.
    if (! anyLoopPlaying())
    {
        beatAnchor = now;
        return now;
    }

    const double beat = 60.0 / liveSet.bpm * currentSampleRate;
    const double unit = liveSet.loopStart == LiveSet::LoopStart::bar ? samplesPerBar() : beat;
    return nextGridPoint (now, beatAnchor, unit, (juce::int64) (0.05 * currentSampleRate));
}

juce::int64 MainComponent::nextRecordStart()
{
    if (liveSet.loopStart == LiveSet::LoopStart::now)
        return -1;

    const auto now = LoopPlayer::blockClock.load();
    const double beat = 60.0 / liveSet.bpm * currentSampleRate;

    // Nothing playing: a bar's count-in from the press, and the grid starts with it.
    if (! anyLoopPlaying())
    {
        beatAnchor = now;
        return now + (juce::int64) std::llround (samplesPerBar());
    }

    return nextGridPoint (now + (juce::int64) beat, beatAnchor, samplesPerBar(), 0);
}

bool MainComponent::anyLoopPlaying() const
{
    for (auto& r : liveSet.rows)
        for (auto& s : r.slots)
            if (s.playing)
                return true;
    return false;
}

void MainComponent::stopSlot (Row& row, Slot& slot, juce::int64 startAt, double seconds)
{
    if (seconds < 0.0)
        seconds = fadeTimeSlider.getValue();
    if (slot.id == overdubSlotId)
        stopOverdubbing();

    if (slot.playing)
        engineFor (row).stopLoop (slot.id, seconds, startAt);

    slot.playing = false;
    slot.loading = false;
    ++slot.request;
    updateRowViews();
}

void MainComponent::stopAll (double seconds)
{
    if (looper.getState() == Looper::State::overdubbing)
        stopOverdubbing();

    // Everything stops: instruments' notes too, held or sustained, so nothing rings on.
    for (auto& e : instrumentEngines)
        e->releaseAllNotes();

    for (auto& r : liveSet.rows)
    {
        if (r.engine >= 0)
            engineFor (r).stopAll (seconds);

        for (auto& s : r.slots)
        {
            s.playing = s.loading = false;
            ++s.request;
            s.flashUntil = 0;
        }
    }

    updateRowViews();
}

//==============================================================================
void MainComponent::addToPool (const juce::Array<juce::File>& files)
{
    const int added = liveSet.addToPool (files);
    pool.setFiles (liveSet.pool);

    if (added > 1)
        infoMessage = "Added " + juce::String (added) + " samples";

    saveSession();
    repaint();
}

void MainComponent::showPoolMenu (const juce::Array<juce::File>& files)
{
    if (files.isEmpty())
        return;

    juce::PopupMenu m;
    m.addSectionHeader (files.size() == 1 ? files[0].getFileNameWithoutExtension()
                                          : juce::String (files.size()) + " samples");

    for (int r = 0; r < (int) liveSet.rows.size(); ++r)
        m.addItem (100 + r, "Add to " + liveSet.rows[(size_t) r].name);

    // Into one of the panel's folders (the file itself stays put).
    const auto folders = pool.folderNames();
    juce::PopupMenu moveTo;
    for (int f = 0; f < folders.size(); ++f)
        moveTo.addItem (300 + f, folders[f], true, files.size() == 1 && pool.folderOf (files[0]) == folders[f]);
    moveTo.addSeparator();
    moveTo.addItem (299, "New folder...");
    m.addSeparator();
    m.addSubMenu ("Move to folder", moveTo);

    m.addSeparator();
    m.addItem (1, "Remove from samples");
    m.addItem (2, "Show in Explorer", files.size() == 1);
    m.addItem (3, cue.isPlaying() ? juce::String ("Stop previewing") : juce::String ("Preview in the cue (headphones)"),
               files.size() == 1 && cueActive.load());

    m.showMenuAsync (juce::PopupMenu::Options(), [this, files, folders] (int choice)
    {
        if (choice >= 300 && choice < 300 + folders.size())
            pool.moveToFolder (files, folders[choice - 300]);
        if (choice == 299)
            askText ("New folder", "", [this, files] (juce::String name)
            {
                if (name.trim().isNotEmpty())
                {
                    pool.makeFolder (name.trim());
                    pool.moveToFolder (files, name.trim());
                }
            });

        if (choice >= 100 && choice < 100 + (int) liveSet.rows.size())
            appendToRow (choice - 100, files);

        if (choice == 1)
            removeFromPool (files);

        if (choice == 2) files[0].revealToUser();
        if (choice == 3)
        {
            if (cue.isPlaying()) cue.stop();
            else                 previewInCue (files[0]);
        }
    });
}

void MainComponent::removeFromPool (const juce::Array<juce::File>& files)
{
    if (files.isEmpty())
        return;

    const auto what = files.size() == 1 ? files[0].getFileNameWithoutExtension() : juce::String (files.size()) + " samples";
    askChoice ("Remove from samples", "Remove " + what + " from the samples list?\n\nThe files stay on your computer.",
               { "Remove", "Cancel" }, [this, files] (int choice)
               {
                   if (choice != 1)
                       return;

                   juce::StringArray inUse;
                   for (auto& f : files)
                   {
                       if (liveSet.describeUsage (f).isNotEmpty())
                           inUse.add (f.getFileNameWithoutExtension());
                       else
                           liveSet.pool.removeAllInstancesOf (f);
                   }

                   pool.setFiles (liveSet.pool);
                   if (! inUse.isEmpty())
                       errorMessage = "Still on a channel, clear it there first: " + inUse.joinIntoString (", ");
                   saveSession();
                   repaint();
               });
}

void MainComponent::dropFilesAt (const juce::Array<juce::File>& files, juce::Point<int> pos, bool fromOutside)
{
    if (files.isEmpty())
        return;

    if (auto* hit = getComponentAt (pos))
    {
        auto* card = dynamic_cast<ChannelCard*> (hit);
        if (card == nullptr)
            card = hit->findParentComponentOfClass<ChannelCard>();

        auto* rowView = dynamic_cast<RowView*> (hit);
        if (rowView == nullptr)
            rowView = hit->findParentComponentOfClass<RowView>();

        if (rowView != nullptr && rowView->index < (int) liveSet.rows.size())
        {
            if (card != nullptr)
                assignToChannels (rowView->index, card->index, files);
            else
                appendToRow (rowView->index, files);
            return;
        }

        if (hit == &addRowButton)
        {
            addRow ([this, files] (int r) { appendToRow (r, files); });
            return;
        }
    }

    // Dropped anywhere else: files from outside just go into the samples list.
    if (fromOutside)
        addToPool (files);
}

void MainComponent::browseForFiles (const juce::String& title, bool multiple,
                                    std::function<void (juce::Array<juce::File>)> onChosen)
{
    const juce::File startDir (settings.getUserSettings()->getValue (
        "lastFolder", juce::File::getSpecialLocation (juce::File::userMusicDirectory).getFullPathName()));

    fileChooser = std::make_unique<juce::FileChooser> (title, startDir, formatManager.getWildcardForAllFormats());

    auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    if (multiple)
        chooserFlags |= juce::FileBrowserComponent::canSelectMultipleItems;

    fileChooser->launchAsync (chooserFlags, [this, onChosen] (const juce::FileChooser& fc)
    {
        auto files = fc.getResults();
        if (files.isEmpty())
            return;

        settings.getUserSettings()->setValue ("lastFolder", files[0].getParentDirectory().getFullPathName());
        onChosen (files);
    });
}

//==============================================================================
void MainComponent::withClip (const Slot& slot, std::function<void (LoopClipPtr)> then)
{
    const auto file = slot.file;
    const auto smoothSeconds = smoothingFor (slot);
    const bool reversed = slot.reverse;
    const auto shape = slot.shape;
    const auto key = clipKey (slot);

    if (auto it = clipCache.find (key); it != clipCache.end())
    {
        if (then)
            then (it->second);
        return;
    }

    auto [pending, isNew] = pendingLoads.try_emplace (key);
    if (then)
        pending->second.push_back (std::move (then));

    if (! isNew)
        return;   // already loading

    juce::Component::SafePointer<MainComponent> safe (this);
    auto* formats = &formatManager;

    loader.addJob ([safe, formats, file, key, smoothSeconds, reversed, shape]
    {
        juce::String error;
        auto clip = loadLoopClip (file, *formats, error);

        // In playback order: reversed, then trimmed and shaped, then (for loops) the seam smoothed.
        if (clip != nullptr && reversed)
            clip = makeReversed (*clip);

        if (clip != nullptr && shape.isSet())
            clip = makeShaped (*clip, shape);

        if (clip != nullptr && smoothSeconds > 0.0)
            clip = makeSeamlessLoop (clip, smoothSeconds);

        juce::MessageManager::callAsync ([safe, key, clip, error]
        {
            if (auto* self = safe.getComponent())
                self->clipLoaded (key, clip, error);
        });
    });
}

void MainComponent::clipLoaded (const juce::String& key, LoopClipPtr clip, const juce::String& error)
{
    std::vector<std::function<void (LoopClipPtr)>> callbacks;
    if (auto node = pendingLoads.extract (key); ! node.empty())
        callbacks = std::move (node.mapped());

    if (clip == nullptr)
    {
        errorMessage = error;
    }
    else if (! callbacks.empty() || cachedBytes() + clipBytes (clip) <= cacheBudgetBytes)
    {
        // Background preloads stop at the budget; anything actually pressed is always kept.
        clipCache[key] = clip;
        trimCache (key, cacheBudgetBytes);
    }

    for (auto& cb : callbacks)
        cb (clip);

    repaint();
}

void MainComponent::preloadAll()
{
    // One-shots first: they're short and need to respond instantly.
    for (int pass = 0; pass < 2; ++pass)
        for (auto& r : liveSet.rows)
            for (auto& s : r.slots)
                if (s.file.existsAsFile() && s.oneShot == (pass == 0))
                    withClip (s, nullptr);
}

size_t MainComponent::cachedBytes() const
{
    // Counted afresh each time (it's a short list), so edits that swap a version never leave it off.
    size_t total = 0;
    for (const auto& [key, clip] : clipCache)
        if (clip != nullptr)
            total += clipBytes (clip);
    for (const auto& [key, clip] : stretchCache)
        if (clip != nullptr)
            total += clipBytes (clip);
    return total;
}

void MainComponent::trimCache (const juce::String& keep, size_t budget)
{
    // Drop clips nothing is playing until back under budget: stretched and transposed copies
    // first (each key and tempo tried keeps one, and they're quick to make again), then loaded audio.
    size_t total = cachedBytes();
    for (auto it = stretchCache.begin(); it != stretchCache.end() && total > budget;)
    {
        if (it->second != nullptr && it->second.use_count() == 1)
        {
            total -= clipBytes (it->second);
            it = stretchCache.erase (it);
        }
        else
        {
            ++it;
        }
    }
    for (auto it = clipCache.begin(); it != clipCache.end() && total > budget;)
    {
        if (it->first != keep && it->second.use_count() == 1)
        {
            total -= clipBytes (it->second);
            it = clipCache.erase (it);
        }
        else
        {
            ++it;
        }
    }
}

//==============================================================================
bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    if (key.getModifiers().isCommandDown())
    {
        const float scale = juce::Desktop::getInstance().getGlobalScaleFactor();
        const auto c = key.getTextCharacter();
        const int code = key.getKeyCode();

        if (c == '=' || c == '+' || code == '=' || code == '+')  { setZoom (scale + 0.1f); return true; }
        if (c == '-' || code == '-')                             { setZoom (scale - 0.1f); return true; }
        if (c == '0' || code == '0')                             { setZoom (1.0f); return true; }
        if ((code == 'S' || code == 's') && key.getModifiers().isShiftDown())   { saveSet (true); return true; }
        if (code == 'S' || code == 's')                          { saveSet (! liveSet.file.existsAsFile()); return true; }
        if (code == 'O' || code == 'o')                          { openSet(); return true; }
        if (code == 'N' || code == 'n')                          { newSet(); return true; }
        if (c == ',' || code == ',')                             { showSettings(); return true; }
        if ((code == 'Z' || code == 'z') && key.getModifiers().isShiftDown())   { redo(); return true; }
        if (code == 'Z' || code == 'z')                          { undo(); return true; }
        if (code == 'Y' || code == 'y')                          { redo(); return true; }
    }

    if (key == juce::KeyPress::F1Key)
    {
        showHelp();
        return true;
    }

    if (key == juce::KeyPress::F9Key)
    {
        showFeedback();
        return true;
    }

    // Delete removes the samples selected in the panel (when the list itself doesn't have the key).
    if ((key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) && ! pool.isCollapsed())
        if (const auto selected = pool.getSelectedFiles(); ! selected.isEmpty())
        {
            removeFromPool (selected);
            return true;
        }

    if (key == juce::KeyPress::F11Key)
    {
        setStageMode (! stageMode);
        return true;
    }

    if (key == juce::KeyPress::escapeKey)
    {
        if (learnTarget.isNotEmpty() || chopPadsRow.isNotEmpty())
        {
            learnTarget.clear();
            chopPadsRow.clear();
            infoMessage.clear();
        }
        else
            stopAll (1.5);   // panic: quick fade, not a hard cut

        repaint();
        return true;
    }

    return false;
}

bool MainComponent::isInterestedInFileDrag (const juce::StringArray&)
{
    return true;   // folders too; non-audio files are filtered out on drop
}

void MainComponent::filesDropped (const juce::StringArray& paths, int x, int y)
{
    dropFilesAt (pool.collectAudio (paths), { x, y }, true);
}

bool MainComponent::isInterestedInDragSource (const SourceDetails& details)
{
    const auto text = details.description.toString();
    return text.startsWith (SamplePool::dragPrefix) || text.startsWith (ChannelCard::dragPrefix)
        || text.startsWith (RowView::dragPrefix) || text.startsWith (SourceStrip::dragPrefix);
}

juce::Component* MainComponent::groupViewAt (juce::Point<int> pos)
{
    if (auto* rv = rowViewAt (pos))
        return rv;

    if (auto* hit = getComponentAt (pos))
        if (auto* lv = dynamic_cast<LiveGroupView*> (hit))
            return lv;
        else if (auto* parent = hit->findParentComponentOfClass<LiveGroupView>())
            return parent;

    return nullptr;
}

RowView* MainComponent::rowViewAt (juce::Point<int> pos)
{
    if (auto* hit = getComponentAt (pos))
    {
        if (auto* rv = dynamic_cast<RowView*> (hit))
            return rv;
        return hit->findParentComponentOfClass<RowView>();
    }
    return nullptr;
}

void MainComponent::clearDropMarkers()
{
    for (auto* rv : rowViews)
    {
        rv->setDropMarker (-1);
        rv->setGroupDropSide (0);
    }
    for (auto* lv : liveGroupViews)
    {
        lv->setGroupDropSide (0);
        lv->setDropMarker (-1);
    }
    rowsContent.showGhost ({}, {});
}

void MainComponent::itemDragMove (const SourceDetails& details)
{
    // A live group moves within the dock (dropped there); no outline in the loop area.
    if (details.description.toString().startsWith (LiveGroupView::dragPrefix))
        return;

    // A group being moved: show which side of the group underneath it would land.
    if (details.description.toString().startsWith (RowView::dragPrefix))
    {
        int item = 0;
        const auto pos = droppedGroupPosition (details, item);
        const auto colour = item < 0 ? (juce::isPositiveAndBelow (-item - 1, (int) liveSet.liveGroups.size())
                                           ? Theme::rowColour (liveSet.liveGroups[(size_t) (-item - 1)].colour) : Theme::accent)
                                     : juce::isPositiveAndBelow (item, (int) liveSet.rows.size())
                                         ? Theme::rowColour (liveSet.rows[(size_t) item].colour) : Theme::accent;
        rowsContent.showGhost (arrangeGroups (item, pos)[item], colour);
        return;
    }

    // An input or instrument strip: show where it would land in the live group under it.
    if (details.description.toString().startsWith (SourceStrip::dragPrefix))
    {
        auto* target = liveGroupViewAt (details.localPosition);
        for (auto* lv : liveGroupViews)
            lv->setDropMarker (lv == target ? lv->dropIndexAt (lv->getLocalPoint (this, details.localPosition)) : -1);
        return;
    }

    if (! details.description.toString().startsWith (ChannelCard::dragPrefix))
        return;

    // Show where a dragged channel would land.
    auto* target = rowViewAt (details.localPosition);
    for (auto* rv : rowViews)
        rv->setDropMarker (rv == target ? rv->dropIndexAt (rv->getLocalPoint (this, details.localPosition)) : -1);
}

void MainComponent::itemDragExit (const SourceDetails&)
{
    clearDropMarkers();
}

void MainComponent::itemDropped (const SourceDetails& details)
{
    clearDropMarkers();
    const auto text = details.description.toString();

    if (text.startsWith (LiveGroupView::dragPrefix))
    {
        // Into the dock's row at the place it was dropped.
        const int from = text.fromFirstOccurrenceOf (LiveGroupView::dragPrefix, false, false).getIntValue();
        const auto inDock = liveDock.getLocalPoint (this, details.localPosition);
        if (! liveDock.getLocalBounds().contains (inDock) || ! juce::isPositiveAndBelow (from, (int) liveSet.liveGroups.size()))
            return;

        juce::Array<LiveGroupView*> views;
        for (auto* v : liveGroupViews)
            views.add (v);
        const int to = juce::jlimit (0, (int) liveSet.liveGroups.size() - 1,
                                     liveDock.dropIndexAt (inDock, views, from < liveGroupViews.size() ? liveGroupViews[from] : nullptr));
        if (to != from)
        {
            auto moving = liveSet.liveGroups[(size_t) from];
            liveSet.liveGroups.erase (liveSet.liveGroups.begin() + from);
            liveSet.liveGroups.insert (liveSet.liveGroups.begin() + to, moving);
            rebuildLiveGroups();
            saveSession();
        }
        return;
    }

    if (text.startsWith (RowView::dragPrefix))
    {
        int item = 0;
        const auto pos = droppedGroupPosition (details, item);
        if (item >= (int) liveSet.rows.size())
            return;

        // Keep every group where it now lands, so the arrangement stays as it is.
        std::map<int, juce::Point<int>> wants;
        arrangeGroups (item, pos, &wants);
        for (const auto& [i, p] : wants)
        {
            if (i < 0) { if (-i - 1 < (int) liveSet.liveGroups.size()) liveSet.liveGroups[(size_t) (-i - 1)].position = p; }
            else       liveSet.rows[(size_t) i].position = p;
        }

        layoutRows();
        saveSession();
        return;
    }

    if (text.startsWith (SourceStrip::dragPrefix))
    {
        const auto what = text.fromFirstOccurrenceOf (SourceStrip::dragPrefix, false, false);
        if (auto* lv = liveGroupViewAt (details.localPosition))
            moveLiveStrip (what.startsWith ("inst:"), what.getTrailingIntValue(), lv->index,
                           lv->dropIndexAt (lv->getLocalPoint (this, details.localPosition)));
        return;
    }

    if (text.startsWith (ChannelCard::dragPrefix))
    {
        if (auto* rv = rowViewAt (details.localPosition))
            moveChannelTo (text.fromFirstOccurrenceOf (ChannelCard::dragPrefix, false, false).getIntValue(),
                           rv->index, rv->dropIndexAt (rv->getLocalPoint (this, details.localPosition)));
        return;
    }

    dropFilesAt (SamplePool::filesFromDragDescription (details.description), details.localPosition, false);
}

void MainComponent::moveChannelTo (int slotId, int targetRow, int targetIndex)
{
    if (targetRow >= (int) liveSet.rows.size())
        return;

    // Find where the channel is now.
    int sourceRow = -1, sourceIndex = -1;
    for (int r = 0; r < (int) liveSet.rows.size() && sourceRow < 0; ++r)
        for (int s = 0; s < (int) liveSet.rows[(size_t) r].slots.size(); ++s)
            if (liveSet.rows[(size_t) r].slots[(size_t) s].id == slotId)
            {
                sourceRow = r;
                sourceIndex = s;
                break;
            }

    if (sourceRow < 0)
        return;

    auto& from = liveSet.rows[(size_t) sourceRow].slots;
    const bool changingRow = sourceRow != targetRow;
    const bool wasPlaying = from[(size_t) sourceIndex].playing;

    // A playing loop lives in its row's audio engine, so moving rows means restarting it there.
    if (changingRow)
        stopSlot (liveSet.rows[(size_t) sourceRow], from[(size_t) sourceIndex]);

    // Its own effects live in the row's engine too, so they move with it.
    if (changingRow)
    {
        const auto& moving = from[(size_t) sourceIndex];
        engineFor (liveSet.rows[(size_t) sourceRow]).setOwnerFx (moving.id, {});
        if (! engineFor (liveSet.rows[(size_t) targetRow]).setOwnerFx (moving.id, moving.fx))
            errorMessage = "No room for this channel's own effects in " + liveSet.rows[(size_t) targetRow].name
                         + " (" + juce::String (LoopChannel::numChannelFx) + " per group)";
    }

    auto slot = std::move (from[(size_t) sourceIndex]);
    from.erase (from.begin() + sourceIndex);

    if (! changingRow && targetIndex > sourceIndex)
        --targetIndex;

    auto& to = liveSet.rows[(size_t) targetRow].slots;
    targetIndex = juce::jlimit (0, (int) to.size(), targetIndex);
    to.insert (to.begin() + targetIndex, std::move (slot));

    if (changingRow && wasPlaying)
        startLoop (targetRow, targetIndex, false);

    updateRowViews();
    pool.refreshUsage();
    saveSession();
}

//==============================================================================
void MainComponent::styleDialog (juce::AlertWindow& w)
{
    // The first button is the one Enter presses: it stands out.
    if (auto* primary = w.getButton (0))
    {
        primary->setColour (juce::TextButton::buttonColourId, Theme::accent);
        primary->setColour (juce::TextButton::textColourOffId, Theme::background);
    }
    for (int i = 0; i < w.getNumChildComponents(); ++i)
        if (auto* editor = dynamic_cast<juce::TextEditor*> (w.getChildComponent (i)))
        {
            editor->setColour (juce::TextEditor::backgroundColourId, Theme::background);
            editor->setColour (juce::TextEditor::outlineColourId, Theme::panelEdge.brighter (0.2f));
            editor->setColour (juce::TextEditor::focusedOutlineColourId, Theme::accent);
            editor->setFont (juce::FontOptions (16.0f));
            editor->setIndents (8, 6);
        }
}

void MainComponent::askText (const juce::String& title, const juce::String& initial, std::function<void (juce::String)> onOk)
{
    auto* w = new juce::AlertWindow (title, {}, juce::MessageBoxIconType::NoIcon, this);
    w->addTextEditor ("text", initial);
    w->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    styleDialog (*w);
    if (auto* editor = w->getTextEditor ("text"))
        editor->selectAll();   // typing replaces the old name

    // Modal callbacks run before the window is deleted, so reading it here is safe.
    w->enterModalState (true, juce::ModalCallbackFunction::create ([w, onOk] (int r)
    {
        const auto text = w->getTextEditorContents ("text").trim();
        if (r == 1 && text.isNotEmpty())
            onOk (text);
    }), true);
}

void MainComponent::askChoice (const juce::String& title, const juce::String& message,
                               const juce::StringArray& buttons, std::function<void (int)> onChosen)
{
    auto* w = new juce::AlertWindow (title, message, juce::MessageBoxIconType::NoIcon, this);

    // Buttons return 1, 2, ...; the last one is Cancel and returns 0. Enter takes the first.
    for (int i = 0; i < buttons.size(); ++i)
    {
        const bool isCancel = i == buttons.size() - 1;
        w->addButton (buttons[i], isCancel ? 0 : i + 1,
                      isCancel ? juce::KeyPress (juce::KeyPress::escapeKey)
                               : i == 0 ? juce::KeyPress (juce::KeyPress::returnKey) : juce::KeyPress());
    }
    styleDialog (*w);

    w->enterModalState (true, juce::ModalCallbackFunction::create ([onChosen] (int r) { onChosen (r); }), true);
}

//==============================================================================
void MainComponent::handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& m)
{
    const auto device = source != nullptr ? source->getName() : juce::String();
    const auto deviceId = source != nullptr ? source->getIdentifier() : juce::String();

    // Notes go straight to the instruments from this MIDI thread, for the lowest latency.
    for (auto& inst : instrumentEngines)
        inst->handleMidi (device, deviceId, m);

    // MIDI clock from the input being followed (Settings > Sync).
    if (m.isMidiClock() || m.isMidiStart() || m.isMidiContinue() || m.isMidiStop())
    {
        if (source != nullptr && clockInHash.load() != 0 && source->getIdentifier().hashCode() == clockInHash.load())
        {
            if (m.isMidiClock())       clockFollower.tick (m.getTimeStamp());
            else if (m.isMidiStart())  clockFollower.started();
        }
        return;
    }

    if (! (m.isController() || m.isNoteOnOrOff()))
        return;

    // Controls are handled on the message thread: queue them.
    const juce::SpinLock::ScopedLockType sl (midiWriteLock);
    midiFifo.write (1).forEach ([&] (int index) { midiQueue[(size_t) index] = { device, m }; });
    triggerAsyncUpdate();
}

void MainComponent::handleAsyncUpdate()
{
    if (isTimerRunning())   // not while starting up or closing
        handleQueuedMidi();
}

void MainComponent::handleQueuedMidi()
{
    std::vector<PendingMidi> incoming;
    midiFifo.read (midiFifo.getNumReady()).forEach ([&] (int index) { incoming.push_back (midiQueue[(size_t) index]); });

    // Steps of one knob that arrived together: only where it got to matters. Kept all the same: full and
    // zero (buttons send those), and a Fire's knobs, where each step counts.
    auto superseded = [&incoming] (size_t i)
    {
        if (i + 1 >= incoming.size() || incoming[i].device.containsIgnoreCase (MidiMap::fireName))
            return false;
        const auto& m = incoming[i].message;
        const auto& next = incoming[i + 1].message;
        return m.isController() && next.isController() && incoming[i].device == incoming[i + 1].device
            && m.getChannel() == next.getChannel() && m.getControllerNumber() == next.getControllerNumber()
            && m.getControllerValue() > 0 && m.getControllerValue() < 127;
    };
    for (size_t i = 0; i < incoming.size(); ++i)
        if (! superseded (i))
            handleMidi (incoming[i].device, incoming[i].message);
}

void MainComponent::enableMidiInputs()
{
    juce::StringArray names, ids;

    for (auto& d : juce::MidiInput::getAvailableDevices())
    {
        ids.add (d.identifier);
        if (! deviceManager.isMidiInputDeviceEnabled (d.identifier))
            deviceManager.setMidiInputDeviceEnabled (d.identifier, true);

        if (deviceManager.isMidiInputDeviceEnabled (d.identifier))
            names.add (d.name);
    }

    midiStatus = names.isEmpty() ? "MIDI: no controllers connected" : "MIDI: " + names.joinIntoString (", ");

    // One unplugged mid-performance never sends its note-offs or button releases: notes it was
    // holding would hang, and a beat repeat held on it would never let go.
    const bool unplugged = std::any_of (midiInputIds.begin(), midiInputIds.end(), [&ids] (const juce::String& id) { return ! ids.contains (id); });
    midiInputIds = ids;
    if (unplugged)
    {
        for (auto& e : instrumentEngines)
            e->releaseAllNotes();
        repeatHolds.erase (std::remove_if (repeatHolds.begin(), repeatHolds.end(), [] (const RepeatHold& h) { return h.who != "screen"; }),
                           repeatHolds.end());
        applyPerform();
    }

    // The MidiMix lights its mute buttons when it receives the matching notes back;
    // the Fire's pads light to show the instrument's scale.
    ledOutput.reset();
    fireOutputs.clear();
    fireButtonState.clear();
    fireModeLit.clear();
    firePadsSent.clear();
    fireScreenSent.clear();
    for (auto& d : juce::MidiOutput::getAvailableDevices())
    {
        if (ledOutput == nullptr && d.name.removeCharacters (" ").containsIgnoreCase (juce::String (MidiMap::midiMixName).removeCharacters (" ")))
            ledOutput = juce::MidiOutput::openDevice (d.identifier);
        else if (d.name.containsIgnoreCase ("FIRE"))
            if (auto out = juce::MidiOutput::openDevice (d.identifier))
            {
                // Its input is the one on the same USB port (the path up to the interface GUID), else the same name.
                juce::String inputId;
                const auto port = d.identifier.toLowerCase().upToLastOccurrenceOf ("#{", false, false);
                for (const auto& in : juce::MidiInput::getAvailableDevices())
                    if ((port.isNotEmpty() && in.identifier.toLowerCase().upToLastOccurrenceOf ("#{", false, false) == port)
                        || (inputId.isEmpty() && in.name == d.name))
                        inputId = in.identifier;
                out->startBackgroundThread();   // for its screen
                fireOutputs.push_back ({ d.name, inputId, std::move (out) });
            }
    }

    updateMidiSources();
    updateMidiLeds();
    updateFireLights();
    repaint();
}

InstrumentChannel::MidiSource MainComponent::midiSourceFor (int i) const
{
    const auto devices = juce::MidiInput::getAvailableDevices();
    auto isConnected = [&devices] (const juce::String& id)
    {
        return id.isNotEmpty() && std::any_of (devices.begin(), devices.end(), [&id] (const juce::MidiDeviceInfo& d) { return d.identifier == id; });
    };

    const auto& inst = liveSet.instruments[(size_t) i];
    InstrumentChannel::MidiSource s { inst.midiSource, inst.midiSourceId, isConnected (inst.midiSourceId), {} };
    for (int j = 0; j < (int) liveSet.instruments.size(); ++j)
        if (j != i && isConnected (liveSet.instruments[(size_t) j].midiSourceId))
            s.takenIds.addIfNotAlreadyThere (liveSet.instruments[(size_t) j].midiSourceId);
    return s;
}

void MainComponent::updateMidiSources()
{
    const auto devices = juce::MidiInput::getAvailableDevices();
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        auto& inst = liveSet.instruments[(size_t) i];
        for (const auto& d : devices)
        {
            // A set saved before devices were known by USB path: adopt the device with that exact name.
            if (inst.midiSourceId.isEmpty() && inst.midiSource.isNotEmpty() && d.name == inst.midiSource)
                inst.midiSourceId = d.identifier;
            // Windows renamed it ("FL STUDIO FIRE" -> "3 - FL STUDIO FIRE"): show its name now.
            if (inst.midiSourceId.isNotEmpty() && d.identifier == inst.midiSourceId)
                inst.midiSource = d.name;
            if (inst.pedalSourceId.isNotEmpty() && d.identifier == inst.pedalSourceId)
                inst.pedalSource = d.name;
        }
    }

    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
    {
        instrumentEngines[(size_t) i]->setMidiSource (midiSourceFor (i));
        instrumentEngines[(size_t) i]->setPedal (pedalFor (i));
    }
}

// How the sustain pedal stands for an instrument, as its menu says it: "on (MPK mini 3)",
// "off - the Fire has no pedal". It sustains only when a controller with a pedal plays it,
// or the pedal's controller is picked for it.
juce::String MainComponent::sustainStatus (int i) const
{
    const auto& inst = liveSet.instruments[(size_t) i];
    if (! inst.sustain)
        return "off";
    if (! pedalControlsFor (i).empty())
        return "on, but the pedal works a control";
    if (inst.pedalFrom == 1)
        return "on (any controller)";
    if (inst.pedalFrom == 2 && inst.pedalSource.isNotEmpty())
        return "on (" + InstrumentChannel::baseName (inst.pedalSource) + ")";
    if (inst.midiSource.isEmpty())
        return pedalKeyboards.isEmpty() ? juce::String ("on (a keyboard's pedal)") : "on (" + pedalKeyboards.joinIntoString (", ") + ")";
    const auto keys = InstrumentChannel::baseName (inst.midiSource);
    if (inst.midiSource.containsIgnoreCase ("FIRE"))
        return "off - the Fire has no pedal";
    if (! pedalKeyboards.isEmpty() && ! pedalKeyboards.contains (keys, true))
        return "off - " + keys + " has no pedal";
    return "on (" + keys + ")";
}

InstrumentChannel::Pedal MainComponent::pedalFor (int i) const
{
    const auto devices = juce::MidiInput::getAvailableDevices();
    const auto& inst = liveSet.instruments[(size_t) i];
    InstrumentChannel::Pedal p;
    p.on = inst.sustain;
    p.from = (InstrumentChannel::Pedal::From) juce::jlimit (0, 2, inst.pedalFrom);
    if (p.from == InstrumentChannel::Pedal::device && inst.pedalSource.isEmpty() && inst.pedalSourceId.isEmpty())
        p.from = InstrumentChannel::Pedal::ownKeys;
    const bool connected = inst.pedalSourceId.isNotEmpty()
                        && std::any_of (devices.begin(), devices.end(), [&inst] (const juce::MidiDeviceInfo& d) { return d.identifier == inst.pedalSourceId; });
    p.source = { inst.pedalSource, inst.pedalSourceId, connected, {} };
    return p;
}

void MainComponent::handleMidi (const juce::String& device, const juce::MidiMessage& m)
{
    // Controllers that send a sustain pedal: remembered, so instruments' menus can say where the pedal is.
    if (m.isController() && m.getControllerNumber() == 64 && ! device.containsIgnoreCase ("FIRE")
        && ! device.removeCharacters (" ").containsIgnoreCase ("MIDIMix"))
        if (const auto name = InstrumentChannel::baseName (device); ! pedalKeyboards.contains (name, true))
        {
            pedalKeyboards.add (name);
            settings.getUserSettings()->setValue ("pedalKeyboards", pedalKeyboards.joinIntoString (";"));
            updateSourceStrips();
        }

    const bool pressed = (m.isNoteOn() && m.getVelocity() > 0) || (m.isController() && m.getControllerValue() >= 64);

    // The MIDI Mix's BANK LEFT / RIGHT buttons pick its page (even while learning, to learn on another page).
    if (MidiMap::isMidiMix (device) && m.isNoteOnOrOff()
        && (m.getNoteNumber() == MidiMap::midiMixBankLeftNote || m.getNoteNumber() == MidiMap::midiMixBankRightNote))
    {
        if (pressed)
            setMidiMixPage (midiMap.getMidiMixPage() + (m.getNoteNumber() == MidiMap::midiMixBankRightNote ? 1 : -1));
        // Its lights again, in case the button changed its own light.
        ledState.erase (MidiMap::midiMixBankLeftNote);
        ledState.erase (MidiMap::midiMixBankRightNote);
        updateMidiLeds();
        return;
    }

    // On a Fire, SHIFT + ALT steps its pads through the light show: spectrum, glow, back to the key.
    if (device.containsIgnoreCase (MidiMap::fireName) && m.isNoteOnOrOff())
    {
        if (m.getNoteNumber() == MidiMap::fireShiftNote)
            fireShiftHeld[device] = pressed;

        const int note = m.getNoteNumber();
        const bool lightShowButton = note == MidiMap::fireAltNote || note == MidiMap::fireGridLeftNote || note == MidiMap::fireGridRightNote
                                  || note == MidiMap::firePatternUpNote || note == MidiMap::firePatternDownNote
                                  || note == MidiMap::fireBrowserNote;
        if (lightShowButton && fireShiftHeld[device])
        {
            if (! pressed)
                return;

            for (auto& fire : fireOutputs)
            {
                if (fire.name != device)
                    continue;
                auto& show = lightShowFor (fire);
                const auto wrap = [] (int v, int n) { return (v % n + n) % n; };

                // Where this Fire sits: separate, left, right, top, bottom. The other Fire takes the
                // opposite place, and the two then show one picture across both.
                if (note == MidiMap::fireBrowserNote)
                {
                    show.position = wrap (show.position + 1, numFirePositions);
                    show.on = true;
                    for (auto& other : fireOutputs)
                    {
                        if (&other == &fire)
                            continue;
                        auto& theirs = lightShowFor (other);
                        theirs.position = show.position == separate ? (int) separate
                                        : show.position == left ? (int) right : show.position == right ? (int) left
                                        : show.position == top ? (int) bottom : (int) top;
                        if (show.position != separate)
                            theirs = { true, show.pattern, show.palette, theirs.position };
                        break;
                    }
                    static const char* places[] = { "on its own", "on the LEFT", "on the RIGHT", "on TOP", "BELOW" };
                    infoMessage = device + " light show " + places[show.position]
                                + (show.position == separate ? juce::String() : " - joined with the other Fire")
                                + "   (SHIFT + BROWSER to move it)";
                    continue;
                }

                if (note == MidiMap::fireAltNote)                show.on = ! show.on;
                else if (note == MidiMap::fireGridRightNote)     { show.pattern = wrap (show.pattern + 1, FireVisualizer::numPatterns); show.on = true; }
                else if (note == MidiMap::fireGridLeftNote)      { show.pattern = wrap (show.pattern - 1, FireVisualizer::numPatterns); show.on = true; }
                else if (note == MidiMap::firePatternUpNote)     { show.palette = wrap (show.palette + 1, FireVisualizer::numPalettes); show.on = true; }
                else if (note == MidiMap::firePatternDownNote)   { show.palette = wrap (show.palette - 1, FireVisualizer::numPalettes); show.on = true; }

                // Joined Fires change together.
                if (auto* partner = partnerOf (fire))
                {
                    auto& theirs = lightShowFor (*partner);
                    theirs.on = show.on;
                    theirs.pattern = show.pattern;
                    theirs.palette = show.palette;
                }

                showOnFires ({ {}, "Light show", show.on ? FireVisualizer::patternName (show.pattern) : juce::String ("Off"),
                               show.on ? FireVisualizer::paletteName (show.palette) : juce::String() }, device);
                infoMessage = show.on ? device + " light show: " + FireVisualizer::patternName (show.pattern) + " in "
                                            + FireVisualizer::paletteName (show.palette)
                                            + "   (SHIFT + GRID < > pattern, SHIFT + PATTERN up/down colours, SHIFT + ALT off)"
                                      : device + " light show off - showing the key again";
            }
            updateFireLights();
            repaint();
            return;
        }
    }

    if (chopPadsRow.isNotEmpty() && m.isNoteOn() && pressed && device.containsIgnoreCase (MidiMap::fireName))
    {
        // On a Fire, the chops go on its DRUM page (its pads stay free for the instruments on NOTE).
        drumRowUid = std::exchange (chopPadsRow, juce::String());
        if (auto* fire = fireByName (device))
            setFirePage (*fire, FirePage::drum);
        return;
    }

    // A Fire's NOTE / DRUM / PERFORM / SAMPLES pages.
    if (device.containsIgnoreCase (MidiMap::fireName) && handleFirePage (device, m, pressed))
        return;

    if (chopPadsRow.isNotEmpty() && m.isNoteOn() && pressed)
    {
        const auto uid = std::exchange (chopPadsRow, juce::String());
        const auto it = std::find_if (liveSet.rows.begin(), liveSet.rows.end(), [&uid] (const Row& row) { return row.uid == uid; });
        if (it != liveSet.rows.end())
        {
            // One note after another (on a Fire: along a row of pads, then on to the next row).
            int assigned = 0;
            for (size_t i = 0; i < it->slots.size() && m.getNoteNumber() + (int) i < 128; ++i, ++assigned)
                midiMap.bind ("ch." + it->slots[i].uid + ".play",
                              MidiBinding { device, true, m.getNoteNumber() + (int) i, m.getChannel() });
            saveMidiMap();
            infoMessage = it->name + ": " + juce::String (assigned) + " chops on the pads from "
                        + juce::MidiMessage::getMidiNoteName (m.getNoteNumber(), true, true, 3) + " on " + device;
            repaint();
        }
        return;
    }

    if (learnTarget.isNotEmpty())
    {
        const auto base = learnTarget.upToFirstOccurrenceOf ("@", false, false);   // PERFORM on a group or channel
        const bool isFxSwitch = learnTarget.startsWith ("fx.") && findFxSwitch (learnTarget.fromLastOccurrenceOf (".", false, false)) != nullptr;
        const bool isFader = learnTarget.containsIgnoreCase ("fader") || learnTarget.endsWith (".vol") || (learnTarget.startsWith ("fx.") && ! isFxSwitch)
                          || learnTarget == "bpm" || base == "perf.filter" || base == "perf.wash"
                          || base == "perf.duckDepth";

        // A button learns a pad or key, or a button that sends a controller (full on); a fader or
        // knob passing halfway would otherwise be taken for a button press.
        const bool buttonPress = m.isNoteOn() ? pressed : (m.isController() && m.getControllerValue() == 127);

        if ((isFader && m.isController()) || (! isFader && buttonPress))
        {
            const MidiBinding binding { device, m.isNoteOn(), m.isNoteOn() ? m.getNoteNumber() : m.getControllerNumber(), m.getChannel() };
            midiMap.bind (learnTarget, binding);
            takeover.erase (learnTarget);
            if (learnTarget == "bpm")
                tempoKnobHeld = false;
            infoMessage = learnLabel + " is on " + midiMap.get (learnTarget).describe()
                        + (isFader ? " - it picks up when the control reaches the on-screen position" : juce::String());
            learnTarget.clear();
            saveMidiMap();
            updateMidiLeds();
            repaint();
        }
        return;
    }

    // On a Fire, GRID left/right move its instruments down or up an octave (unless
    // those buttons have been given another job with MIDI learn).
    if (device.containsIgnoreCase (MidiMap::fireName) && m.isNoteOn() && pressed
        && (m.getNoteNumber() == MidiMap::fireGridLeftNote || m.getNoteNumber() == MidiMap::fireGridRightNote)
        && midiMap.findTargets (device, m).isEmpty())
    {
        shiftFireOctave (device, m.getNoteNumber() == MidiMap::fireGridRightNote ? 1 : -1);
        return;
    }

    // The Fire's VOLUME knob turns its instruments' faders up or down together, keeping the
    // balance set between them on screen.
    if (device.containsIgnoreCase (MidiMap::fireName) && m.isController() && m.getControllerNumber() == MidiMap::fireVolumeKnobCC
        && midiMap.findTargets (device, m).isEmpty())
    {
        nudgeFireVolume (device, MidiMap::relativeSteps (m.getControllerValue()));
        return;
    }

    for (auto& target : midiMap.findTargets (device, m))
    {
        const float proportion = (float) m.getControllerValue() / 127.0f;

        // Once it's done what it does, the Fire's screen says where that is now.
        const juce::ScopeGuard readout { [&]
        {
            if (! fireOutputs.empty() && (pressed || m.isController()))
                showOnFires (readoutFor (target), device);
        } };

        // An effect knob: "fx.<owner>.<knob>". Moving it switches its section on, as on screen.
        if (target.startsWith ("fx."))
        {
            // An on/off switch: each press turns it on or off.
            if (const auto* sw = findFxSwitch (target.fromLastOccurrenceOf (".", false, false)))
            {
                if (pressed)
                {
                    const auto owner = target.fromFirstOccurrenceOf ("fx.", false, false).upToLastOccurrenceOf (".", false, false);
                    bool nowOn = false;
                    if (changeFx (owner, [sw, &nowOn] (FxSettings& fx) { nowOn = ! (fx.*(sw->member)); fx.*(sw->member) = nowOn; }))
                        infoMessage = describeTarget (target).upToLastOccurrenceOf (" on/off", false, false) + (nowOn ? ": on" : ": off");
                    updateMidiLeds();
                }
                continue;
            }
            if (m.isController())
            {
                const auto owner = target.fromFirstOccurrenceOf ("fx.", false, false).upToLastOccurrenceOf (".", false, false);
                if (const auto* param = findFxParameter (target.fromLastOccurrenceOf (".", false, false)))
                    changeFx (owner, [param, proportion] (FxSettings& fx)
                    {
                        fx.*(param->member) = midiRangeOf (*param).convertFrom0to1 ((double) proportion);
                        if (param->section != nullptr)
                            fx.*(param->section) = true;
                    });
            }
            continue;
        }

        // A channel: "ch.<uid>.play", ".xf", ".dub" or ".vol".
        if (target.startsWith ("ch."))
        {
            const auto uid = target.fromFirstOccurrenceOf ("ch.", false, false).upToLastOccurrenceOf (".", false, false);
            const auto control = target.fromLastOccurrenceOf (".", false, false);
            int r = -1, s = -1;
            if (! findSlotByUid (uid, r, s))
                continue;

            if (control == "vol")
            {
                if (m.isController() && r < rowViews.size())
                    if (auto* card = rowViews[r]->getChannelCard (s))
                        applyFaderMidi (target, card->getVolumeSlider(), proportion);
            }
            else if (pressed && control == "play") playPressed (r, s);
            else if (pressed && control == "xf")   crossfadePressed (r, s);
            else if (pressed && control == "dub")  channelDubPressed (r, s);
            else if (pressed && control == "duck") toggleDuck (target);
            continue;
        }

        // A group: "grp.<uid>.fader" or ".mute".
        if (target.startsWith ("grp."))
        {
            const auto uid = target.fromFirstOccurrenceOf ("grp.", false, false).upToLastOccurrenceOf (".", false, false);
            const auto control = target.fromLastOccurrenceOf (".", false, false);
            const auto it = std::find_if (liveSet.rows.begin(), liveSet.rows.end(), [&uid] (const Row& row) { return row.uid == uid; });
            const int r = (int) std::distance (liveSet.rows.begin(), it);
            if (it == liveSet.rows.end() || r >= rowViews.size())
                continue;

            if (control == "fader" && m.isController())
                applyFaderMidi (target, rowViews[r]->strip, proportion);
            else if (control == "mute" && pressed)
                setRowMuted (r, ! it->muted);
            else if (control == "duck" && pressed)
                toggleDuck (target);
            continue;
        }

        // An input's or instrument's ducking: "input.<uid>.duck" / "instrument.<uid>.duck".
        if (target.startsWith ("input.") || target.startsWith ("instrument."))
        {
            if (pressed && target.endsWith (".duck"))
                toggleDuck (target);
            continue;
        }

        // A live group: "live.<uid>.fader" or ".mute".
        if (target.startsWith ("live."))
        {
            const int g = liveGroupIndex (target.fromFirstOccurrenceOf ("live.", false, false).upToLastOccurrenceOf (".", false, false));
            const auto control = target.fromLastOccurrenceOf (".", false, false);
            if (g < 0 || g >= liveGroupViews.size())
                continue;

            if (control == "fader" && m.isController())
                applyFaderMidi (target, liveGroupViews[g]->strip, proportion);
            else if (control == "mute" && pressed)
                setLiveGroupMuted (g, ! liveSet.liveGroups[(size_t) g].muted);
            else if (control == "duck" && pressed)
                toggleDuck (target);
            continue;
        }

        if (target.startsWith ("inputFader."))
        {
            if (const int i = target.getTrailingIntValue(); m.isController() && i < inputsView.inputStrips.size())
                applyFaderMidi (target, inputsView.inputStrips[i]->strip, (float) m.getControllerValue() / 127.0f);
            continue;
        }

        if (target.startsWith ("instFader."))
        {
            if (const int i = target.getTrailingIntValue(); m.isController() && i < inputsView.instrumentStrips.size())
                applyFaderMidi (target, inputsView.instrumentStrips[i]->strip, (float) m.getControllerValue() / 127.0f);
            continue;
        }

        if (target.startsWith ("instSolo."))
        {
            if (const int i = target.getTrailingIntValue(); pressed && i < (int) liveSet.instruments.size())
                setInstrumentSolo (i, ! liveSet.instruments[(size_t) i].soloed);
            continue;
        }

        if (target.startsWith ("instMute."))
        {
            if (const int i = target.getTrailingIntValue(); pressed && i < (int) liveSet.instruments.size())
            {
                liveSet.instruments[(size_t) i].muted = ! liveSet.instruments[(size_t) i].muted;
                applyInstrument (i);
                saveSession();
            }
            continue;
        }

        if (target.startsWith ("inputMute."))
        {
            if (const int i = target.getTrailingIntValue(); pressed && i < (int) liveSet.inputs.size())
            {
                liveSet.inputs[(size_t) i].muted = ! liveSet.inputs[(size_t) i].muted;
                applyInput (i);
                saveSession();
            }
            continue;
        }

        if (target == "bpm")
        {
            if (m.isController())
                applyTempoKnob (m.getControllerValue());
            continue;
        }

        if (target.startsWith ("fader."))
        {
            if (! m.isController())
                continue;

            if (target == "fader.master")
                applyFaderMidi (target, masterStrip, proportion);
            continue;
        }

        // Perform: a repeat length held while the button is, the filter, wash and duck depth on knobs.
        if (target.startsWith ("perf."))
        {
            // "perf.filter" is the master's; "perf.filter@grp.<uid>" a group's or channel's.
            const auto base = target.upToFirstOccurrenceOf ("@", false, false);
            const auto on = target.fromFirstOccurrenceOf ("@", false, false);
            if (on.isNotEmpty() && performTargetName (on).isEmpty())
                continue;   // that group or channel is gone
            if (base.startsWith ("perf.repeat."))
                holdRepeatOn (on, "midi:" + target, base.getTrailingIntValue(), pressed);
            else if (m.isController() && base == "perf.filter")    setPerformFilterOn (on, proportion * 2.0f - 1.0f);
            else if (m.isController() && base == "perf.wash")      setPerformWashOn (on, proportion);
            else if (m.isController() && base == "perf.duckDepth") setDuckDepthOn (on, proportion);
            continue;
        }

        if (! pressed)
            continue;

        if (target == "stopAll")
        {
            stopAll (fadeTimeSlider.getValue());
        }
        else if (target == "tap")   tapTempo();
        else if (target == "click") toggleClick();
        else if (target == "rec")   recPressed();
        else if (target == "freeze") toggleFreeze();
        else if (target == "mute")  toggleMute();
        else if (target == "stage") setStageMode (! stageMode);
        else if (target == "sync")  syncLoops (false);
        else if (target == "recSet") toggleSetRecording();
        else if (target == "dub")   dubPressed();
        else if (target == "undo")  undoPressed();
        else if (target == "scene.next") stepScene (1);
        else if (target == "scene.prev") stepScene (-1);
        else if (target.startsWith ("scene."))
        {
            for (int i = 0; i < (int) liveSet.scenes.size(); ++i)
                if (target == "scene." + liveSet.scenes[(size_t) i].uid)
                    recallScene (i);
        }
        else if (target.startsWith ("arm."))
        {
            if (const int i = target.getTrailingIntValue(); i < (int) liveSet.inputs.size())
                setArmed (i, ! liveSet.inputs[(size_t) i].armed);
        }
    }
}

void MainComponent::applyFaderMidi (const juce::String& target, ChannelStrip& strip, float proportion)
{
    applyFaderMidi (target, strip.fader, proportion, [&strip] (float p) { strip.setHardwarePosition (p); });
}

void MainComponent::applyFaderMidi (const juce::String& target, juce::Slider& fader, float proportion,
                                    const std::function<void (float)>& showHardwarePosition)
{
    // Soft takeover (see SoftTakeover): until the hardware reaches the on-screen position, it's shown
    // where it is instead.
    const bool moved = takeover[target].apply (fader, proportion);
    if (showHardwarePosition)
        showHardwarePosition (moved ? -1.0f : proportion);
}

void MainComponent::showLearnMenu (const juce::String& target, const juce::String& label)
{
    const auto binding = midiMap.get (target);

    juce::PopupMenu m;
    m.addSectionHeader (label + ": " + binding.describe());
    m.addItem (1, "Learn MIDI control");
    m.addItem (2, "Clear MIDI", binding.isValid());
    m.addSeparator();
    m.addItem (3, "Clear all MIDI assignments");

    m.showMenuAsync (juce::PopupMenu::Options(), [this, target, label] (int r)
    {
        if (r == 1) { learnTarget = target; learnLabel = label; }
        if (r == 2) { midiMap.clear (target); saveMidiMap(); }
        if (r == 3)
        {
            askChoice ("Clear all MIDI", "Remove every MIDI assignment? Controllers Airloom knows (see the manual) get their ready-made assignments back.",
                       { "Clear", "Cancel" }, [this] (int c)
                       {
                           if (c != 1) return;
                           midiMap.setDefaults();
                           saveMidiMap();
                           updateRowViews();
                       });
        }
        updateMidiLeds();
        repaint();
    });
}

void MainComponent::setMidiMixPage (int page)
{
    const int before = midiMap.getMidiMixPage();
    midiMap.setMidiMixPage (page);
    const int now = midiMap.getMidiMixPage();
    if (now != before)
        takeover.clear();   // its faders and knobs now move other things: each picks up again
    int learned = 0;
    for (const auto& t : midiMap.getTargets())
        if (const auto b = midiMap.get (t); b.isMidiMix() && b.page == now)
            ++learned;
    infoMessage = "MIDI Mix page " + juce::String (now) + " of " + juce::String (MidiMap::midiMixPages) + ": "
                + (learned == 0 ? juce::String ("nothing learned here yet - right-click a control > Learn, then move one")
                                : juce::String (learned) + (learned == 1 ? " control" : " controls"))
                + "   (BANK LEFT / RIGHT change page)";
    updateMidiLeds();
    repaint();
}

void MainComponent::updateMidiLeds (bool allOff)
{
    if (ledOutput == nullptr)
        return;

    // Lights only make sense for buttons on the MidiMix itself.
    std::map<int, bool> wanted;
    const bool blink = (juce::Time::getMillisecondCounter() / 250) % 2 == 0;
    auto want = [&] (const juce::String& target, bool lit)
    {
        const auto b = midiMap.get (target);
        if (b.isValid() && b.isNote && b.onPage (midiMap.getMidiMixPage())
            && (b.device.isEmpty() || b.device.removeCharacters (" ").containsIgnoreCase ("MIDIMix")))
            wanted[b.number] = wanted[b.number] || lit;
    };
    // Its page: 1 lights BANK LEFT, 2 both, 3 BANK RIGHT.
    wanted[MidiMap::midiMixBankLeftNote] = midiMap.getMidiMixPage() <= 2;
    wanted[MidiMap::midiMixBankRightNote] = midiMap.getMidiMixPage() >= 2;

    for (const auto& lg : liveSet.liveGroups)
        want ("live." + lg.uid + ".mute", ! lg.muted);
    for (const auto& row : liveSet.rows)
    {
        want ("grp." + row.uid + ".mute", ! row.muted);   // lit = group is on, like most DAWs
        for (const auto& slot : row.slots)
        {
            // A loop waiting for its beat (to start or to stop) blinks.
            const auto cue = row.engine >= 0 ? engineFor (row).cueFor (slot.id) : LoopChannel::Cue::none;
            want ("ch." + slot.uid + ".play", cue != LoopChannel::Cue::none ? blink : slot.playing);
        }
    }
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        want ("arm." + juce::String (i), liveSet.inputs[(size_t) i].armed);
    want ("mute", outputMuted);
    // An effect's on/off button: lit while the effect is on.
    for (const auto& t : midiMap.getTargets())
        if (t.startsWith ("fx."))
            if (const auto* sw = findFxSwitch (t.fromLastOccurrenceOf (".", false, false)))
                if (const auto* fx = fxSettingsOf (t.fromFirstOccurrenceOf ("fx.", false, false).upToLastOccurrenceOf (".", false, false)))
                    want (t, fx->*(sw->member));

    if (allOff)
        for (auto& [note, lit] : wanted)
            lit = false;

    // Turn off lights for buttons that no longer have a job, then send what changed.
    for (auto& [note, lit] : ledState)
        if (lit && wanted.find (note) == wanted.end())
            wanted[note] = false;

    for (auto& [note, lit] : wanted)
    {
        auto it = ledState.find (note);
        if (it == ledState.end() || it->second != lit)
            ledOutput->sendMessageNow (juce::MidiMessage::noteOn (1, note, (juce::uint8) (lit ? 127 : 0)));
        ledState[note] = lit;
    }
}

void MainComponent::applySetMidi()
{
    // The set brings its own channel and group assignments. It also carries a copy of the rig's
    // (inputs, instruments, master, REC...): those fill in what this computer has nothing for - on
    // another computer, the controller works as it did - never replacing this computer's own.
    midiMap.removeIf ([] (const juce::String& t) { return MidiMap::isSetTarget (t); });
    if (liveSet.midi != nullptr)
    {
        midiMap.addFromXml (*liveSet.midi, [] (const juce::String& t) { return MidiMap::isSetTarget (t); });
        if (const int carried = midiMap.fillGapsFromXml (*liveSet.midi, [] (const juce::String& t) { return ! MidiMap::isSetTarget (t); }); carried > 0)
        {
            settings.getUserSettings()->setValue ("midiMap", midiMap.toXml ([] (const juce::String& t) { return ! MidiMap::isSetTarget (t); }).get());
            infoMessage = juce::String (carried) + (carried == 1 ? " MIDI assignment" : " MIDI assignments")
                        + " came with this set (this computer didn't have them)";
        }
    }
    // And the set's copy is brought up to date with this computer's, so it's ready to travel.
    liveSet.midi = std::shared_ptr<juce::XmlElement> (midiMap.toXml().release());
    takeover.clear();
    updateLearnedPedals();
    updateMidiLeds();
}

bool MainComponent::findSlotByUid (const juce::String& uid, int& row, int& slot) const
{
    for (int r = 0; r < (int) liveSet.rows.size(); ++r)
        for (int i = 0; i < (int) liveSet.rows[(size_t) r].slots.size(); ++i)
            if (liveSet.rows[(size_t) r].slots[(size_t) i].uid == uid)
            {
                row = r;
                slot = i;
                return true;
            }
    return false;
}

void MainComponent::saveMidiMap()
{
    // The computer keeps its own controls; the set keeps its channels' and groups', and a copy of
    // the computer's, to bring them to another computer (see applySetMidi).
    settings.getUserSettings()->setValue ("midiMap", midiMap.toXml ([] (const juce::String& t) { return ! MidiMap::isSetTarget (t); }).get());
    liveSet.midi = std::shared_ptr<juce::XmlElement> (midiMap.toXml().release());
    updateLearnedPedals();
    saveSession();
}

std::vector<std::pair<juce::String, MidiBinding>> MainComponent::pedalControls() const
{
    std::vector<std::pair<juce::String, MidiBinding>> found;
    for (const auto& target : midiMap.getTargets())
        if (const auto b = midiMap.get (target); b.isValid() && ! b.isNote && b.number == 64)
            found.push_back ({ target, b });
    return found;
}

std::vector<std::pair<juce::String, MidiBinding>> MainComponent::pedalControlsFor (int i) const
{
    // The controller its pedal comes from; empty when it could be any.
    const auto& inst = liveSet.instruments[(size_t) i];
    const auto device = inst.pedalFrom == 2 ? inst.pedalSource : inst.pedalFrom == 0 ? inst.midiSource : juce::String();
    auto found = pedalControls();
    found.erase (std::remove_if (found.begin(), found.end(), [&device] (const auto& f)
    {
        return device.isNotEmpty() && f.second.device.isNotEmpty()
            && ! device.removeCharacters (" ").containsIgnoreCase (f.second.device.removeCharacters (" "));
    }), found.end());
    return found;
}

void MainComponent::updateLearnedPedals()
{
    std::vector<MidiBinding> bindings;
    juce::String key;
    for (const auto& [target, b] : pedalControls())
    {
        bindings.push_back (b);
        key << b.device << "|" << b.channel << ";";
    }
    InstrumentChannel::setLearnedPedals (bindings);

    // A pedal just given to a control (or given back) may be down: let it up, so nothing hangs.
    if (std::exchange (learnedPedalsKey, key) != key)
        for (auto& e : instrumentEngines)
            if (e != nullptr && e->pedalHeld())
                e->pedalUp();
}

juce::String MainComponent::describeTarget (const juce::String& t) const
{
    static const std::map<juce::String, juce::String> names {
        { "stopAll", "Stop all" }, { "tap", "Tap tempo" }, { "click", "the click" }, { "rec", "REC" },
        { "freeze", "Freeze" }, { "mute", "Mute" }, { "stage", "Stage view" }, { "sync", "Sync loops" },
        { "recSet", "Record the set" }, { "dub", "Overdub" }, { "undo", "Undo" }, { "scene.next", "Next scene" },
        { "scene.prev", "Previous scene" }, { "bpm", "Tempo" }, { "fader.master", "the master fader" },
        { "perf.filter", "the Perform filter" }, { "perf.wash", "Wash" }, { "perf.duckDepth", "Duck depth" } };
    if (const auto it = names.find (t); it != names.end())
        return it->second;

    if (t.contains ("@"))
        return describeTarget (t.upToFirstOccurrenceOf ("@", false, false)) + " on " + performTargetName (t.fromFirstOccurrenceOf ("@", false, false));
    const int n = t.getTrailingIntValue();
    if (t.startsWith ("perf.repeat."))  return "Beat repeat";
    if (t.startsWith ("instMute.") || t.startsWith ("instSolo.") || t.startsWith ("instFader."))
    {
        const auto what = t.startsWith ("instMute.") ? " mute" : t.startsWith ("instSolo.") ? " solo" : " fader";
        return (juce::isPositiveAndBelow (n, (int) liveSet.instruments.size()) ? instrumentName (n) : juce::String ("an instrument")) + what;
    }
    if (t.startsWith ("inputMute."))  return "Input " + juce::String (n + 1) + " mute";
    if (t.startsWith ("inputFader.")) return "Input " + juce::String (n + 1) + " fader";
    if (t.startsWith ("arm."))        return "Input " + juce::String (n + 1) + " arm";

    const auto uid = t.fromFirstOccurrenceOf (".", false, false).upToLastOccurrenceOf (".", false, false);
    const auto control = t.fromLastOccurrenceOf (".", false, false);
    if (t.startsWith ("ch."))
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.uid == uid)
                    return (s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension())
                         + (control == "play" ? "" : control == "xf" ? " crossfade" : control == "dub" ? " overdub"
                            : control == "duck" ? " ducking" : " volume");
    if (t.startsWith ("input.") || t.startsWith ("instrument."))
    {
        const auto name = performTargetName (t.upToLastOccurrenceOf (".", false, false));
        return (name.isNotEmpty() ? name : juce::String ("an input or instrument that's gone")) + " " + (control == "duck" ? "ducking" : control);
    }
    if (t.startsWith ("grp."))
        for (const auto& r : liveSet.rows)
            if (r.uid == uid)
                return r.name + " " + control;
    if (t.startsWith ("live."))
        for (const auto& g : liveSet.liveGroups)
            if (g.uid == uid)
                return g.name + " " + control;
    if (t.startsWith ("scene."))
        for (const auto& s : liveSet.scenes)
            if ("scene." + s.uid == t)
                return "scene " + s.name;
    if (t.startsWith ("fx."))
        return describeFxTarget (t);
    return t;
}

void MainComponent::syncLoops (bool restart)
{
    struct Playing { LiveSet::Row* row; LiveSet::Slot* slot; };
    std::vector<Playing> playing;
    LiveSet::Slot* reference = nullptr;

    for (auto& r : liveSet.rows)
        for (auto& s : r.slots)
            if (s.playing && ! s.loading && s.anchor >= 0)
            {
                playing.push_back ({ &r, &s });
                if (reference == nullptr || s.anchor < reference->anchor)
                    reference = &s;
            }

    if (playing.empty())
    {
        infoMessage = "No loops playing to sync";
        repaint();
        return;
    }

    // An overdub records against its loop's timing, so that loop stays put.
    if (auto [row, dubbed] = liveSet.findSlot (overdubSlotId); dubbed != nullptr && dubbed->playing)
        reference = dubbed;

    const bool keepReference = ! restart || overdubSlotId >= 0;
    const auto anchor = keepReference ? reference->anchor : LoopPlayer::blockClock.load();
    int moved = 0;

    for (auto& p : playing)
    {
        if (p.slot->anchor == anchor)
            continue;

        p.slot->anchor = anchor;
        engineFor (*p.row).realignLoop (p.slot->id, anchor);
        ++moved;
    }

    beatAnchor = anchor;   // the beat lights count from the loops' shared start
    clockSender.startOnNextBar();

    if (keepReference)
        infoMessage = moved == 0 ? "Loops already in sync"
                                 : "Synced " + juce::String (moved) + (moved == 1 ? " loop" : " loops") + " to " + (reference->label.isNotEmpty() ? reference->label : reference->file.getFileNameWithoutExtension());
    else
        infoMessage = "Restarted " + juce::String (moved) + (moved == 1 ? " loop" : " loops") + " together";

    repaint();
}

void MainComponent::toggleFreeze()
{
    freezeHold.held = ! freezeHold.held.load();
    updateFreezeButton();
}

void MainComponent::updateFreezeButton()
{
    // Ice blue while held; a dim outline while the pad fades away.
    const bool held = freezeHold.held.load();
    const auto ice = juce::Colour (0xff7cc8ff);
    freezeButton.setColour (juce::TextButton::buttonColourId, held ? ice : freezeHold.isSounding() ? ice.withAlpha (0.25f) : Theme::raised);
    freezeButton.setColour (juce::TextButton::textColourOffId, held ? Theme::background : Theme::text);
    freezeButton.setButtonText (held ? "FROZEN" : "FREEZE");
}

void MainComponent::toggleSetRecording()
{
    if (setRecorder.isRecording())
    {
        const auto file = setRecorder.getFile();
        const bool dropped = setRecorder.hasDroppedAudio();
        const double seconds = setRecorder.getSeconds();
        setRecorder.stop();
        infoMessage = "Set saved: " + file.getFileName() + " (" + formatTime (seconds) + ", "
                    + juce::File::descriptionOfSizeInBytes (file.getSize()) + ") - right-click REC SET to find it";
        if (dropped)
            errorMessage = "The disk couldn't keep up, so the set recording has gaps";
    }
    else
    {
        const auto file = recordingsFolder().getChildFile ("Sets")
                              .getNonexistentChildFile ("Set " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H%M"), ".wav");
        if (currentSampleRate <= 0.0 || ! setRecorder.start (file, currentSampleRate))
            errorMessage = "Couldn't start recording the set to " + file.getFullPathName();
        else
            infoMessage = "Recording the set to " + file.getFileName();
    }

    updateRecordSetButton();
    repaint();
}

void MainComponent::updateRecordSetButton()
{
    const bool on = setRecorder.isRecording();
    const auto text = on ? "REC  " + formatTime (setRecorder.getSeconds()) : juce::String ("REC SET");
    if (recordSetButton.getButtonText() != text)
        recordSetButton.setButtonText (text);
    recordSetButton.setColour (juce::TextButton::buttonColourId, on ? Theme::danger : Theme::danger.darker (0.9f));
}

void MainComponent::updateFireButtons (bool allOff)
{
    if (fireOutputs.empty())
        return;

    // The Fire lights its buttons from a CC with the button's number. For REC:
    // 0 off, 1 dim red, 3 bright red, 4 bright amber. For PLAY: 0 off, 3 bright yellow, 4 bright green.
    bool counting = false;
    const double beats = currentBeatPosition (counting);
    const bool onBeat = beats - std::floor (beats) < 0.25;   // the first quarter of each beat
    const auto state = looper.getState();

    std::map<int, int> wanted;
    const auto rec = midiMap.get ("rec");
    if (rec.isValid() && rec.isNote && rec.device.containsIgnoreCase (MidiMap::fireName))
    {
        if (state == Looper::State::waiting)
            wanted[rec.number] = onBeat ? 3 : 1;   // blinks through the count-in
        else
            wanted[rec.number] = state == Looper::State::overdubbing ? 4 : state != Looper::State::idle ? 3 : 1;
    }

    // PLAY is a beat light: green on 1, yellow on the other beats, while anything's in time.
    if (anyLoopPlaying() || state != Looper::State::idle)
        wanted[MidiMap::firePlayNote] = onBeat ? ((int) std::floor (beats) % liveSet.beatsPerBar == 0 ? 4 : 3) : 0;

    // Buttons that no longer have a job go dark.
    for (auto& [number, value] : fireButtonState)
        if (wanted.find (number) == wanted.end())
            wanted[number] = 0;

    for (auto& [number, value] : wanted)
    {
        if (allOff)
            value = 0;
        auto it = fireButtonState.find (number);
        if (it == fireButtonState.end() || it->second != value)
            for (auto& fire : fireOutputs)
                fire.output->sendMessageNow (juce::MidiMessage::controllerEvent (1, number, value));
        fireButtonState[number] = value;
    }
}

double MainComponent::setTimerSeconds() const
{
    const double ms = setTimerRunning ? juce::Time::getMillisecondCounterHiRes() - setTimerStartMs : setTimerElapsedMs;
    return ms * 0.001;
}

void MainComponent::toggleSetTimer()
{
    const double now = juce::Time::getMillisecondCounterHiRes();

    if (setTimerRunning)
        setTimerElapsedMs = now - setTimerStartMs;   // pause, keeping the time so far
    else
        setTimerStartMs = now - setTimerElapsedMs;   // start, or carry on from a pause

    setTimerRunning = ! setTimerRunning;
    setTimerButton.setButtonText (setTimerRunning ? "STOP" : "START");
    Icons::set (setTimerButton, setTimerRunning ? "stop-all" : "transport-go");
    setTimerButton.setColour (juce::TextButton::buttonColourId, setTimerRunning ? Theme::accent.darker (0.2f) : Theme::raised);
    setTimerButton.setColour (juce::TextButton::textColourOffId, setTimerRunning ? Theme::background : Theme::text);
    repaint (setTimerArea);
}

void MainComponent::showSetTimerMenu()
{
    juce::PopupMenu m;
    m.addItem (1, "Reset timer");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&setTimerButton), [this] (int r)
    {
        if (r != 1)
            return;
        setTimerElapsedMs = 0.0;
        setTimerStartMs = juce::Time::getMillisecondCounterHiRes();
        setTimerText = "0:00";
        repaint (setTimerArea);
    });
}

// JUCE 8 draws the window with Direct2D, which window capture (OBS's BitBlt) reads as black and
// white blocks. "Show up in screen capture" switches the window to JUCE's software renderer.
// Checked every tick, as Windows can rebuild the window (and its renderer) at any time.
void MainComponent::updateRenderer()
{
    auto* peer = getPeer();
    if (peer == nullptr)
        return;
    if (defaultRenderer < 0 || peer != rendererPeer)
    {
        rendererPeer = peer;
        defaultRenderer = peer->getCurrentRenderingEngine();   // what JUCE picked for a new window
    }
    const int want = captureFriendly ? peer->getAvailableRenderingEngines().indexOf ("Software Renderer") : defaultRenderer;
    if (want >= 0 && peer->getCurrentRenderingEngine() != want)
    {
        peer->setCurrentRenderingEngine (want);
        repaint();
    }
}

void MainComponent::timerCallback()
{
    updateRenderer();
    stepTempoGlide();
    updatePerform();
    if (openChannelPanel != nullptr && ++channelPanelTicks % 15 == 0)
        refreshChannelPanel();   // its playing / overdub state, and changes made from MIDI
    updateMidiLeds();   // sends only lights that changed (channels starting, groups muting)
    updateFireButtons();
    freezeHold.releaseSeconds = (float) fadeTimeSlider.getValue();
    updateFreezeButton();
    updateRecordSetButton();
    updateMuteButton();
    updatePerfMeter();
    updateMidiClock();
    updateLink();
    updateCue();
    updateFireLightShow();
    updateNotifications();

    const auto sinceChange = juce::Time::getMillisecondCounter() - lastChangeMs;
    if ((setFileDirty || sessionDirty) && sinceChange > autosaveDelayMs)
        saveInBackground();
    if (undoCheckPending && sinceChange > undoSettleMs)
        recordUndoPoint();

    // An effect that ran away was emptied on the audio thread; say so and keep a record.
    if (const int runaways = FxChain::runaways.load(); runaways != runawaysSeen)
    {
        runawaysSeen = runaways;
        const auto who = runawaySources();
        errorMessage = (who.isNotEmpty() ? who : juce::String ("An effect or plug-in")) + " went out of control and was silenced (logged in "
                     + CrashLog::logFile().getFullPathName() + ")";
        CrashLog::writeLine ("Effect runaway caught and reset: " + (who.isNotEmpty() ? who : juce::String ("unknown")) + " (total this run: " + juce::String (runaways) + ")");
        repaint();
    }

    if (juce::Time::getMillisecondCounter() - lastPresetCheck > 2000)
    {
        lastPresetCheck = juce::Time::getMillisecondCounter();
        for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
            if (editorWindows[(size_t) i] != nullptr)
                refreshPresetName (i);
    }
    watchAudioDevice();

    {
        // The set timer reads h:mm:ss once it passes an hour.
        const int total = (int) setTimerSeconds();
        const auto text = total >= 3600 ? juce::String::formatted ("%d:%02d:%02d", total / 3600, (total / 60) % 60, total % 60)
                                        : juce::String::formatted ("%d:%02d", total / 60, total % 60);
        if (text != setTimerText)
        {
            setTimerText = text;
            repaint (setTimerArea);
        }
    }

    handleQueuedMidi();

    const bool feeding = visuals.isEnabled();
    if (feeding)
    {
        bool recording = false;
        visuals.begin (liveSet.bpm, currentBeatPosition (recording), liveSet.beatsPerBar, anyLoopPlaying());
    }

    for (int i = 0; i < rowViews.size() && i < (int) liveSet.rows.size(); ++i)
    {
        auto& row = liveSet.rows[(size_t) i];
        auto& engine = engineFor (row);

        const auto [l, r] = engine.takePeaks();
        rowViews[i]->strip.meter.pushPeak (0, l);
        rowViews[i]->strip.meter.pushPeak (1, r);
        if (feeding)
            visuals.add ("grp:" + row.uid, row.name, {}, "group", juce::jmax (l, r), ! row.muted);

        for (int s = 0; s < (int) row.slots.size(); ++s)
        {
            const auto& slot = row.slots[(size_t) s];
            const float peak = engine.takeOwnerPeak (slot.id);
            rowViews[i]->pushChannelPeak (s, peak);
            if (feeding && slot.file != juce::File())
                visuals.add ("ch:" + slot.uid, slot.label.isNotEmpty() ? slot.label : slot.file.getFileNameWithoutExtension(),
                             row.name, slot.oneShot ? "sample" : "loop", peak, slot.playing || slot.flashUntil > juce::Time::getMillisecondCounter());
        }
    }

    collectFinishedTake();
    updateLooperStatus();

    {
        bool recording = false;
        const double beats = currentBeatPosition (recording);
        beatIndicator.setPosition (beats, recording);
    }
    updateCountIn();
    updateMorph();
    updateSceneBar();
    updateStageView();

    for (size_t i = 0; i < liveSet.instruments.size() && (int) i < inputsView.instrumentStrips.size(); ++i)
    {
        const auto [l, r] = instrumentEngines[i]->takePeaks();
        inputsView.instrumentStrips[(int) i]->strip.meter.pushPeak (0, l);
        inputsView.instrumentStrips[(int) i]->strip.meter.pushPeak (1, r);
        if (feeding)
            visuals.add ("inst:" + juce::String ((int) i), instrumentName ((int) i), {}, "instrument", juce::jmax (l, r), ! liveSet.instruments[i].muted);
    }

    // Keep the instruments' own settings in the autosave (they can change inside their windows).
    const bool anyInputPlugin = std::any_of (liveSet.inputs.begin(), liveSet.inputs.end(),
                                             [] (const LiveSet::Input& in) { return in.insertXml.isNotEmpty(); })
                             || std::any_of (liveSet.rows.begin(), liveSet.rows.end(), [] (const Row& r) { return ! r.insert.isEmpty(); })
                             || ! liveSet.masterInsert.isEmpty();
    // Asking a big plug-in for them takes a moment, so it waits for a pause in what's being moved (two minutes at most).
    const auto sinceCapture = juce::Time::getMillisecondCounter() - lastStateCapture;
    if ((! liveSet.instruments.empty() || anyInputPlugin)
        && sinceCapture > 30000 && (juce::Time::getMillisecondCounter() - lastChangeMs > 1000 || sinceCapture > 120000))
    {
        captureInstrumentStates();
        saveSession();
    }

    for (int i = 0; i < inputsView.inputStrips.size(); ++i)
    {
        const auto [l, r] = inputEngines[(size_t) i]->takePeaks();
        inputsView.inputStrips[i]->strip.meter.pushPeak (0, l);
        inputsView.inputStrips[i]->strip.meter.pushPeak (1, r);
        if (feeding && juce::isPositiveAndBelow (i, (int) liveSet.inputs.size()))
            visuals.add ("in:" + juce::String (i), liveSet.inputs[(size_t) i].name, {}, "input", juce::jmax (l, r), ! liveSet.inputs[(size_t) i].muted);
    }

    for (int g = 0; g < liveGroupViews.size(); ++g)
    {
        const auto [l, r] = liveBuses[(size_t) g]->takePeaks();
        liveGroupViews[g]->strip.meter.pushPeak (0, l);
        liveGroupViews[g]->strip.meter.pushPeak (1, r);
        if (feeding && juce::isPositiveAndBelow (g, (int) liveSet.liveGroups.size()))
            visuals.add ("live:" + liveSet.liveGroups[(size_t) g].uid, liveSet.liveGroups[(size_t) g].name, {}, "livegroup", juce::jmax (l, r),
                         ! liveSet.liveGroups[(size_t) g].muted);
    }

    const float masterL = masterPeakL.exchange (0.0f), masterR = masterPeakR.exchange (0.0f);
    masterStrip.meter.pushPeak (0, masterL);
    masterStrip.meter.pushPeak (1, masterR);
    if (feeding)
    {
        visuals.add ("master", "Master", {}, "master", juce::jmax (masterL, masterR), true);
        visuals.send();
    }

    updateRowViews();

    // Take keyboard focus back after dialogs and menus so Esc always works.
    if (auto* peer = getPeer(); peer != nullptr && peer->isFocused() && ! hasKeyboardFocus (true)
        && juce::Component::getCurrentlyModalComponent() == nullptr)
        grabKeyboardFocus();
}

void MainComponent::toggleMute()
{
    outputMuted = ! outputMuted;
    updateMuteButton();
}

void MainComponent::updateMuteButton()
{
    // Muted: blinks red, so nobody wonders why there's no sound.
    const bool muted = outputMuted;
    const bool on = muted && (juce::Time::getMillisecondCounter() / 400) % 2 == 0;
    muteButton.setButtonText (muted ? "MUTED" : "MUTE OUT");
    muteButton.setColour (juce::TextButton::buttonColourId, on ? Theme::danger : muted ? Theme::danger.darker (1.0f) : Theme::raised);
    muteButton.setColour (juce::TextButton::textColourOffId, muted ? juce::Colours::white : Theme::text);
}

void MainComponent::updatePerfMeter()
{
    const auto now = juce::Time::getMillisecondCounter();
    const int xruns = deviceManager.getXRunCount();

    // Loading the set and plug-ins at startup can stutter once; that isn't a performance problem.
    if (now - startedMs < 8000 || xruns < dropoutBase)
        dropoutBase = xruns;

    const int dropouts = xruns - dropoutBase;
    if (dropouts > lastDropouts)
        lastDropoutMs = now;
    lastDropouts = dropouts;

    perfMeter.setValues (deviceOpen ? deviceManager.getCpuUsage() : 0.0, dropouts,
                         lastDropoutMs != 0 && now - lastDropoutMs < 5000);

    // Memory, every few seconds: on hover over the meter, and a warning when the computer runs low
    // (then loaded audio nothing is playing is let go, to give some back).
    if (now - lastMemoryCheckMs >= 3000)
    {
        lastMemoryCheckMs = now;

        // Which loops are playing, noted so that after a crash they can be offered back.
        juce::StringArray playing;
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.playing && ! s.oneShot)
                    playing.add (s.uid);
        if (const auto text = playing.joinIntoString (","); text != playingNow)
        {
            playingNow = text;
            settings.getUserSettings()->setValue ("playingLoops", text);
        }

        const auto memory = MemoryStats::read();
        if (memory.total > 0)
        {
            perfMeter.setMemoryLine (MemoryBudget::describe (memory.airloom, memory.free, memory.total));
            if (! memoryLow && MemoryBudget::isLow (memory.free, memory.total))
            {
                memoryLow = true;
                trimCache ({}, 0);
                errorMessage = "Memory is running low (" + juce::String ((juce::int64) (memory.free / (1024 * 1024)))
                             + " MB free) - close other programs. Airloom has let go of loaded samples nothing is playing.";
            }
            else if (memoryLow && MemoryBudget::isRecovered (memory.free, memory.total))
            {
                memoryLow = false;
            }

            // Once a minute, a line in memory-log.csv (in Airloom's folder): over a long set it shows
            // whether memory levels off or keeps climbing. About 2 MB is kept, the older half moved aside.
            if (lastMemoryLogMs == 0 || now - lastMemoryLogMs >= 60000)
            {
                lastMemoryLogMs = now;
                const auto log = AppFolder::get().getChildFile ("memory-log.csv");
                if (log.getSize() > 2 * 1024 * 1024)
                    log.moveFileTo (log.withFileExtension ("old.csv"));
                if (! log.existsAsFile())
                    log.appendText ("time,set,airloom MB,free MB,total MB,cached audio MB,loops playing,cpu %\n");
                int playing = 0;
                for (const auto& r : liveSet.rows)
                    for (const auto& s : r.slots)
                        playing += s.playing ? 1 : 0;
                const auto mb = [] (juce::uint64 b) { return juce::String ((juce::int64) (b / (1024 * 1024))); };
                log.appendText (juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S") + ","
                                + liveSet.getName().replaceCharacter (',', ' ') + "," + mb (memory.airloom) + "," + mb (memory.free) + ","
                                + mb (memory.total) + "," + mb (cachedBytes()) + "," + juce::String (playing) + ","
                                + juce::String (juce::roundToInt ((deviceOpen ? deviceManager.getCpuUsage() : 0.0) * 100.0)) + "\n");
            }
        }
    }
}

juce::String MainComponent::runawaySources()
{
    juce::StringArray who;
    auto note = [&who] (int caught, const juce::String& what)
    {
        if (caught > 0)
            who.addIfNotAlreadyThere (what);
    };
    auto plugName = [] (const juce::String& n) { return n.isNotEmpty() ? " (" + n + ")" : juce::String(); };

    for (int e = 0; e < (int) engines.size(); ++e)
    {
        if (engines[(size_t) e] == nullptr)
            continue;
        auto& engine = *engines[(size_t) e];
        juce::String group = "a group";
        for (auto& r : liveSet.rows)
            if (r.engine == e)
                group = "group \"" + r.name + "\"";
        note (engine.getFx().takeCaught(), group + "'s effects");
        note (engine.getInsert().takeCaught(), group + "'s plug-in");
        for (int k = 0; k < LoopChannel::numChannelFx; ++k)
            if (const int caught = engine.channelFxAt (k).takeCaught(); caught > 0)
            {
                auto [row, slot] = liveSet.findSlot (engine.channelFxOwner (k));
                note (caught, slot != nullptr ? "channel \"" + (slot->label.isNotEmpty() ? slot->label : slot->file.getFileNameWithoutExtension()) + "\"'s effects"
                                              : group + ": a channel's effects");
            }
    }
    for (int i = 0; i < LiveSet::maxInputs; ++i)
        if (inputEngines[(size_t) i] != nullptr)
        {
            const auto name = i < (int) liveSet.inputs.size() ? "input \"" + liveSet.inputs[(size_t) i].name + "\"" : juce::String ("an input");
            note (inputEngines[(size_t) i]->getFx().takeCaught(), name + "'s effects");
            note (inputEngines[(size_t) i]->takeInsertCaught(),
                  name + "'s plug-in" + (i < (int) liveSet.inputs.size() ? plugName (liveSet.inputs[(size_t) i].insertName) : juce::String()));
        }
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
        if (instrumentEngines[(size_t) i] != nullptr)
        {
            juce::String name = "an instrument", plugin;
            if (i < (int) liveSet.instruments.size())
            {
                const auto& inst = liveSet.instruments[(size_t) i];
                name = "instrument \"" + (inst.label.isNotEmpty() ? inst.label : inst.name) + "\"";
                plugin = inst.name;
            }
            note (instrumentEngines[(size_t) i]->getFx().takeCaught(), name + "'s effects");
            note (instrumentEngines[(size_t) i]->takePluginCaught(), name + " itself" + plugName (plugin));
        }
    for (int g = 0; g < LiveSet::maxLiveGroups; ++g)
        if (liveBuses[(size_t) g] != nullptr)
            note (liveBuses[(size_t) g]->getFx().takeCaught(),
                  g < (int) liveSet.liveGroups.size() ? "live group \"" + liveSet.liveGroups[(size_t) g].name + "\"'s effects" : juce::String ("a live group's effects"));
    note (masterInsert.takeCaught(), "the master plug-in" + plugName (liveSet.masterInsert.name));

    auto text = who.joinIntoString (", ");
    return text.isNotEmpty() ? text.substring (0, 1).toUpperCase() + text.substring (1) : text;
}

bool MainComponent::deviceAvailable (const juce::String& type, const juce::String& name)
{
    for (auto* t : deviceManager.getAvailableDeviceTypes())
        if (t->getTypeName() == type)
            return t->getDeviceNames (false).contains (name) || t->getDeviceNames (true).contains (name);
    return false;
}

void MainComponent::watchAudioDevice()
{
    const auto now = juce::Time::getMillisecondCounter();

    if (lostDeviceName.isEmpty())
    {
        // Open but silent for 2 s: the driver has stopped (e.g. the interface hung). Close it and
        // reopen it below, the same way as after an unplug.
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device != nullptr && device->isPlaying() && now - lastCallbackMs.load() > 2000)
        {
            lostDeviceName = device->getName();
            deviceManager.closeAudioDevice();
            changeListenerCallback (&deviceManager);
        }
        return;
    }

    if (now - lastRecoveryTry < 1500)
        return;
    lastRecoveryTry = now;

    for (auto* t : deviceManager.getAvailableDeviceTypes())
        if (t->getTypeName() == lastDeviceType)
            t->scanForDevices();

    if (! deviceAvailable (lastDeviceType, lostDeviceName))
        return;

    // It's back: reopen it exactly as it was.
    const auto name = lostDeviceName;
    lostDeviceName.clear();
    if (deviceManager.getCurrentAudioDeviceType() != lastDeviceType)
        deviceManager.setCurrentAudioDeviceType (lastDeviceType, true);
    const auto error = deviceManager.setAudioDeviceSetup (lastSetup, true);

    if (error.isNotEmpty() || deviceManager.getCurrentAudioDevice() == nullptr)
    {
        lostDeviceName = name;   // not ready yet; try again shortly
        deviceManager.closeAudioDevice();
    }
    else
    {
        infoMessage = name + " is back - audio reconnected.";
    }

    changeListenerCallback (&deviceManager);
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (Theme::background);

    // Header and footer bands, a step lighter than the workspace, with a hairline edge.
    const int headerBottom = headerArea.getBottom() + 8, footerTop = messageArea.getY() - 6;
    g.setGradientFill (juce::ColourGradient (Theme::panel.brighter (0.04f), 0.0f, 0.0f,
                                             Theme::panel, 0.0f, (float) headerBottom, false));
    g.fillRect (0, 0, getWidth(), headerBottom);
    g.setColour (Theme::panel);
    g.fillRect (0, footerTop, getWidth(), getHeight() - footerTop);
    g.setColour (juce::Colours::black.withAlpha (0.6f));
    g.drawHorizontalLine (headerBottom, 0.0f, (float) getWidth());
    g.drawHorizontalLine (footerTop, 0.0f, (float) getWidth());

    // The bottom bar's clusters: a frame each, with its name set into the top edge.
    {
        static const char* names[] = { "PLAY", "RECORD", "TEMPO" };
        const auto legendFont = Theme::heading (10.0f, 0.2f);
        for (size_t i = 0; i < clusterAreas.size(); ++i)
        {
            const auto r = clusterAreas[i].toFloat();
            if (r.isEmpty())
                continue;
            g.setColour (Theme::background.withAlpha (0.45f));
            g.fillRoundedRectangle (r, 6.0f);
            g.setColour (Theme::panelEdge);
            g.drawRoundedRectangle (r.reduced (0.5f), 6.0f, 1.0f);
            const auto legendWidth = (float) juce::GlyphArrangement::getStringWidthInt (legendFont, names[i]) + 12.0f;
            const juce::Rectangle<float> legend (r.getX() + 10.0f, r.getY() - 6.0f, legendWidth, 12.0f);
            g.setColour (Theme::panel);
            g.fillRect (legend);
            g.setColour (Theme::textDim);
            g.setFont (legendFont);
            g.drawText (names[i], legend, juce::Justification::centred, false);
        }
    }

    // Header: app name, set name and audio device status.
    auto header = headerArea;
    static const auto logoImage = juce::ImageCache::getFromMemory (BinaryData::AppIcon_png, BinaryData::AppIcon_pngSize);
    g.drawImage (logoImage, header.removeFromLeft (32).withSizeKeepingCentre (32, 32).toFloat(), juce::RectanglePlacement::centred);

    header.removeFromLeft (10);

    // In a narrow window the AIRLOOM wordmark makes way for the set name and the audio device.
    const juce::FontOptions nameFont (16.0f, juce::Font::bold);
    const int nameWidth = juce::jmin (220, juce::GlyphArrangement::getStringWidthInt (nameFont, liveSet.getName()) + 6);
    const int deviceWidth = juce::jmin (260, juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (13.0f), deviceStatus) + 40);
    if (header.getWidth() >= 142 + 17 + nameWidth + 16 + deviceWidth)
    {
        g.setColour (Theme::text);
        g.setFont (Theme::heading (19.0f, 0.34f));
        g.drawText ("AIRLOOM", header.removeFromLeft (142), juce::Justification::centredLeft);

        g.setColour (Theme::panelEdge);
        g.fillRect (header.removeFromLeft (1).reduced (0, 6));
        header.removeFromLeft (16);
    }
    else
    {
        header.removeFromLeft (4);
    }

    g.setColour (liveSet.file.existsAsFile() ? Theme::text : Theme::textDim);
    g.setFont (nameFont);
    g.drawText (liveSet.getName(), header.removeFromLeft (juce::jmin (nameWidth, header.getWidth() - 60)),
                juce::Justification::centredLeft, true);
    header.removeFromLeft (16);

    // The set timer: big enough to read at a glance from the stage.
    {
        const bool started = setTimerRunning || setTimerElapsedMs > 0.0;
        auto area = setTimerArea.toFloat();
        g.setColour (juce::Colour (0xff08090b));
        g.fillRoundedRectangle (area, 5.0f);
        g.setColour (setTimerRunning ? Theme::accent.withAlpha (0.5f) : Theme::panelEdge);
        g.drawRoundedRectangle (area.reduced (0.5f), 5.0f, 1.0f);

        g.setColour (Theme::textDim);
        g.setFont (Theme::heading (9.5f, 0.12f));
        g.drawText ("TIMER", area.removeFromLeft (48.0f), juce::Justification::centred);

        g.setColour (setTimerRunning ? Theme::accent : started ? Theme::warn : Theme::textDim);
        g.setFont (juce::FontOptions (21.0f, juce::Font::bold));
        g.drawText (setTimerText, area.withTrimmedRight (10.0f), juce::Justification::centredRight);
    }

    // Device status as a pill.
    const auto statusColour = deviceOpen ? Theme::accent : Theme::danger;
    g.setFont (juce::FontOptions (13.0f));
    const int pillWidth = juce::jmin (header.getWidth(),
                                      juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), deviceStatus) + 40);
    auto pill = header.removeFromLeft (pillWidth).withSizeKeepingCentre (pillWidth, 26).toFloat();
    g.setColour (statusColour.withAlpha (0.08f));
    g.fillRoundedRectangle (pill, 13.0f);
    g.setColour (statusColour.withAlpha (0.3f));
    g.drawRoundedRectangle (pill.reduced (0.5f), 13.0f, 1.0f);
    auto dot = pill.removeFromLeft (26.0f).withSizeKeepingCentre (8.0f, 8.0f);
    g.setColour (statusColour);
    g.fillEllipse (dot);
    g.setColour (deviceOpen ? Theme::text.withAlpha (0.8f) : Theme::danger);
    g.drawText (deviceStatus, pill.withTrimmedRight (12.0f), juce::Justification::centredLeft, true);

    // One status line: MIDI learn prompt, then errors, then confirmations, then a hint or MIDI devices.
    g.setFont (juce::FontOptions (15.0f));
    juce::String message = midiStatus;
    auto colour = Theme::textDim;

    if (learnTarget.isNotEmpty())
    {
        message = "MIDI LEARN: move or press a control for " + learnLabel
                + (ledOutput != nullptr ? "   (on the MIDI Mix: page " + juce::String (midiMap.getMidiMixPage()) + ", BANK buttons change it)"
                                        : juce::String())
                + "   (Esc to cancel)";
        colour = Theme::warn;
    }
    else if (errorMessage.isNotEmpty())
    {
        message = errorMessage;
        colour = Theme::danger;
    }
    else if (infoMessage.isNotEmpty())
    {
        message = infoMessage;
        colour = Theme::accent;
    }
    else if (! looperBar.showsStatus() && (looperBar.isRecording() || looperBar.isOverdubbing()))
    {
        message = looperBar.getStatus().replace ("\n", "   ");
        colour = looperBar.isRecording() ? Theme::danger : Theme::warn;
    }
    else if (liveSet.pool.isEmpty())
    {
        message = "Load your samples on the left, then drag them onto the channels. Right-click a name for options.";
    }
    else if (! looperBar.showsStatus() && message.isEmpty())
    {
        message = looperBar.getStatus().replace ("\n", "   ");
    }

    g.setColour (colour);
    g.drawText (message, busyText.isEmpty() ? messageArea : messageArea.withRight (busyArea.getX() - 12),
                juce::Justification::centredLeft, true);

    // At the end of the line: what's loading or saving, with a turning arc.
    if (busyText.isNotEmpty())
    {
        auto area = busyArea;
        const auto spin = area.removeFromRight (18).toFloat().withSizeKeepingCentre (14.0f, 14.0f);
        const float angle = (float) (juce::Time::getMillisecondCounter() % 1000) / 1000.0f * juce::MathConstants<float>::twoPi;
        juce::Path arc;
        arc.addCentredArc (spin.getCentreX(), spin.getCentreY(), 6.0f, 6.0f, angle, 0.0f, 4.2f, true);
        g.setColour (Theme::accent);
        g.strokePath (arc, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (14.0f));
        g.drawText (busyText, area.withTrimmedRight (8), juce::Justification::centredRight, true);
    }
}

void MainComponent::resized()
{
    auto area = getLocalBounds().reduced (16);

    headerArea = area.removeFromTop (36);
    helpButton.setBounds (headerArea.removeFromRight (40).reduced (0, 2));
    headerArea.removeFromRight (8);
    settingsButton.setBounds (headerArea.removeFromRight (120).reduced (0, 2));
    headerArea.removeFromRight (8);
    if (updateButton.isVisible())
    {
        updateButton.setBounds (headerArea.removeFromRight (150).reduced (0, 2));
        headerArea.removeFromRight (8);
    }
    setButton.setBounds (headerArea.removeFromRight (90).reduced (0, 2));
    headerArea.removeFromRight (8);
    addRowButton.setBounds (headerArea.removeFromRight (90).reduced (0, 2));
    headerArea.removeFromRight (8);
    stageButton.setBounds (headerArea.removeFromRight (90).reduced (0, 2));
    headerArea.removeFromRight (20);
    setTimerButton.setBounds (headerArea.removeFromRight (92).reduced (0, 2));
    headerArea.removeFromRight (8);
    setTimerArea = headerArea.removeFromRight (120);
    headerArea.removeFromRight (8);
    recordSetButton.setBounds (headerArea.removeFromRight (118).reduced (0, 2));
    headerArea.removeFromRight (12);
    perfMeter.setBounds (headerArea.removeFromRight (176));
    headerArea.removeFromRight (12);
    area.removeFromTop (12);

    // Bottom bar: STOP ALL, then the PLAY, RECORD and TEMPO clusters (see BottomBarLayout.h);
    // in a narrow window RECORD takes a second row. The clusters' frames and names are painted.
    const auto bar = BottomBarLayout::forBar (area.removeFromBottom (BottomBarLayout::heightFor (area.getWidth())));
    bottomBarTwoRows = bar.twoRows;
    performInBottomBar = bar.performShown;
    clusterAreas = bar.clusters;

    looperBar.setTightness (bar.looperTightness);
    fadeTimeLabel.setText (bar.tightness == 0 ? "Fade time" : "Fade", juce::dontSendNotification);
    fadeTimeLabel.setVisible (bar.fadeLabelShown);
    fadeTimeSlider.setTextValueSuffix (bar.fadeLabelShown ? " s" : " s fade");
    fadeTimeSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, bar.fadeTextWidth, 24);

    stopAllButton.setBounds (bar.stop);
    freezeButton.setBounds (bar.freeze);
    if (performInBottomBar)
        performButton.setBounds (bar.perform);
    fadeTimeLabel.setBounds (bar.fadeLabel);
    fadeTimeSlider.setBounds (bar.fadeSlider);
    loopStartBox.setBounds (bar.loopsIn);
    looperBar.setBounds (bar.looper);
    beatIndicator.setBounds (bar.beats);
    bpmLabel.setVisible (bar.bpmLabelShown);
    bpmLabel.setBounds (bar.bpmLabel);
    bpmSlider.setBounds (bar.bpm);
    syncButton.setBounds (bar.sync);
    clickButton.setBounds (bar.click);
    tapButton.setBounds (bar.tap);

    messageArea = area.removeFromBottom (30);
    area.removeFromBottom (6);
    stageArea = area;
    stageView.setBounds (stageArea);

    {
        // MUTE OUT sits under the master fader.
        auto masterColumn = area.removeFromRight (110);
        muteButton.setBounds (masterColumn.removeFromBottom (44));
        masterColumn.removeFromBottom (8);
        if (! performInBottomBar)
        {
            performButton.setBounds (masterColumn.removeFromBottom (36));
            masterColumn.removeFromBottom (8);
        }
        masterStrip.setBounds (masterColumn);
    }
    area.removeFromRight (16);

    // The LIVE dock along the bottom, under the loops and the samples (never more than half the height).
    liveDock.setBounds (area.removeFromBottom (juce::jmin (liveDock.preferredHeight(), area.getHeight() / 2)));
    area.removeFromBottom (10);

    pool.setBounds (area.removeFromLeft (pool.isCollapsed() ? SamplePool::collapsedWidth : 260));
    area.removeFromLeft (16);
    {
        // SPACE and FX sit where the master's (hidden) mute button would be.
        auto buttons = masterStrip.muteButton.getBounds() + masterStrip.getPosition();
        spaceButton.setBounds (buttons.removeFromLeft (buttons.getWidth() / 2 - 2));
        masterFxButton.setBounds (buttons.withTrimmedLeft (4));
    }

    sceneBar.setBounds (area.removeFromTop (36));
    area.removeFromTop (10);
    rowsViewport.setBounds (area);
    countInOverlay.setBounds (stageMode ? stageArea : area);
    toasts.setBounds (getLocalBounds().withTop (headerArea.getBottom() + 14).withHeight (4 * 70).withTrimmedRight (140)
                          .withLeft (getWidth() - 140 - 400));
    toasts.toFront (false);
    busyArea = messageArea.withLeft (messageArea.getRight() - 320);
    alertBanner.setBounds (area.removeFromTop (60).reduced (40, 4));
    layoutRows();
}

//==============================================================================
// Perform: beat repeat, the filter sweep and wash on the master or any group or channel, and
// ducking - on every beat, or to a group or channel as it really plays.

juce::String MainComponent::performTargetName (const juce::String& id) const
{
    if (id.isEmpty())
        return "Master (everything)";
    const auto uid = id.fromFirstOccurrenceOf (".", false, false);
    if (id.startsWith ("grp."))
        for (const auto& r : liveSet.rows)
            if (r.uid == uid)
                return r.name;
    if (id.startsWith ("live."))
        for (const auto& g : liveSet.liveGroups)
            if (g.uid == uid)
                return g.name;
    if (id.startsWith ("ch."))
        for (const auto& r : liveSet.rows)
            for (const auto& s : r.slots)
                if (s.uid == uid && s.file != juce::File())
                    return r.name + ": " + (s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension());
    // An input or instrument: "<its group>: <its name>".
    auto groupName = [this] (const juce::String& g)
    {
        const int k = liveGroupIndex (g);
        return k >= 0 ? liveSet.liveGroups[(size_t) k].name + ": " : juce::String();
    };
    if (id.startsWith ("input."))
        if (const int i = inputIndexOf (uid); i >= 0)
            return groupName (liveSet.inputs[(size_t) i].group) + liveSet.inputs[(size_t) i].name;
    if (id.startsWith ("instrument."))
        if (const int i = instrumentIndexOf (uid); i >= 0)
            return groupName (liveSet.instruments[(size_t) i].group) + instrumentName (i);
    return {};   // gone
}

int MainComponent::inputIndexOf (const juce::String& uid) const
{
    for (int i = 0; i < (int) liveSet.inputs.size(); ++i)
        if (liveSet.inputs[(size_t) i].uid == uid)
            return i;
    return -1;
}

int MainComponent::instrumentIndexOf (const juce::String& uid) const
{
    for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
        if (liveSet.instruments[(size_t) i].uid == uid)
            return i;
    return -1;
}

// What PERFORM can act on: the master, then each group with its channels, then the live groups.
std::vector<PerformPanel::Target> MainComponent::performTargets() const
{
    std::vector<PerformPanel::Target> targets { { {}, performTargetName ({}) } };
    for (const auto& r : liveSet.rows)
    {
        targets.push_back ({ "grp." + r.uid, "Group: " + r.name });
        for (const auto& s : r.slots)
            if (s.file != juce::File())
                targets.push_back ({ "ch." + s.uid, "    " + performTargetName ("ch." + s.uid) });
    }
    for (const auto& g : liveSet.liveGroups)
    {
        targets.push_back ({ "live." + g.uid, "Group: " + g.name });
        // Its inputs and instruments, in their order in the group.
        std::vector<std::pair<int, juce::String>> members;
        for (const auto& in : liveSet.inputs)
            if (in.group == g.uid)
                members.push_back ({ in.order, "input." + in.uid });
        for (const auto& inst : liveSet.instruments)
            if (inst.group == g.uid)
                members.push_back ({ inst.order, "instrument." + inst.uid });
        std::stable_sort (members.begin(), members.end(), [] (const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& m : members)
            targets.push_back ({ m.second, "    " + performTargetName (m.second) });
    }
    return targets;
}

// What a group or channel can duck to: any other group or channel.
std::vector<PerformPanel::Target> MainComponent::duckSources (const juce::String& self) const
{
    auto sources = performTargets();
    sources.erase (std::remove_if (sources.begin(), sources.end(), [&self] (const PerformPanel::Target& t)
    {
        return t.id.isEmpty() || t.id == self;
    }), sources.end());
    for (auto& s : sources)
        s.name = s.name.trim();
    return sources;
}

MainComponent::DuckRef MainComponent::duckRef (const juce::String& id)
{
    const auto uid = id.fromFirstOccurrenceOf (".", false, false);
    if (id.startsWith ("grp."))
        for (auto& r : liveSet.rows)
            if (r.uid == uid)
                return { &r.duck, &r.duckTo, &r.duckDepth };
    if (id.startsWith ("live."))
        for (auto& g : liveSet.liveGroups)
            if (g.uid == uid)
                return { &g.duck, &g.duckTo, &g.duckDepth };
    if (id.startsWith ("ch."))
        for (auto& r : liveSet.rows)
            for (auto& s : r.slots)
                if (s.uid == uid)
                    return { &s.duck, &s.duckTo, &s.duckDepth };
    if (id.startsWith ("input."))
        if (const int i = inputIndexOf (uid); i >= 0)
        {
            auto& in = liveSet.inputs[(size_t) i];
            return { &in.duck, &in.duckTo, &in.duckDepth };
        }
    if (id.startsWith ("instrument."))
        if (const int i = instrumentIndexOf (uid); i >= 0)
        {
            auto& inst = liveSet.instruments[(size_t) i];
            return { &inst.duck, &inst.duckTo, &inst.duckDepth };
        }
    return {};
}

juce::String MainComponent::describeDuck (const juce::String& id) const
{
    auto ref = const_cast<MainComponent*> (this)->duckRef (id);
    if (ref.on == nullptr || ! *ref.on)
        return "off";
    if (ref.to->isEmpty())
        return "on every beat";
    const auto name = performTargetName (*ref.to);
    return name.isEmpty() ? juce::String ("to a group that's gone") : "to " + name;
}

MainComponent::PerformValues MainComponent::performValuesFor (const juce::String& id) const
{
    const auto it = performValues.find (id);
    return it != performValues.end() ? it->second : PerformValues();
}

int MainComponent::heldRepeatFor (const juce::String& target) const
{
    for (auto it = repeatHolds.rbegin(); it != repeatHolds.rend(); ++it)
        if (it->target == target)
            return it->which;
    return -1;
}

float MainComponent::duckDepthOf (const juce::String& id) const
{
    if (id.isNotEmpty())
        if (auto ref = const_cast<MainComponent*> (this)->duckRef (id); ref.depth != nullptr && *ref.depth >= 0.0)
            return (float) *ref.depth;
    return (float) liveSet.duckDepth;
}

void MainComponent::updatePerform()
{
    auto& grid = Perform::grid();
    const double sr = currentSampleRate.load();
    grid.samplesPerBeat = 60.0 / juce::jmax (20.0, liveSet.bpm) * sr;
    grid.anchor = beatAnchor;
    grid.sampleRate = sr;
    mainClick.setBeatsPerBar (liveSet.beatsPerBar);

    // What PERFORM was on has gone (removed, or another set): back to the master.
    if (performTarget.isNotEmpty() && performTargetName (performTarget).isEmpty())
        performTarget = {};

    applyPerform();

    if (++performTicks % 3 == 0)
        updateFirePageLights();
}

// Each tick: every group's and channel's Perform effects and ducking to the audio thread, and
// a Sidechain slot for each group or channel something ducks to.
void MainComponent::applyPerform()
{
    std::vector<juce::String> sources;
    auto duckMode = [&] (const juce::String& self, bool on, const juce::String& to) -> int
    {
        if (! on)
            return Perform::duckOff;
        if (to.isEmpty())
            return Perform::duckBeat;
        if (to == self || performTargetName (to).isEmpty())
            return Perform::duckOff;   // itself, or gone
        if (const auto it = std::find (sources.begin(), sources.end(), to); it != sources.end())
            return (int) std::distance (sources.begin(), it);
        if ((int) sources.size() >= Perform::Sidechain::numSlots)
            return Perform::duckOff;
        sources.push_back (to);
        return (int) sources.size() - 1;
    };
    auto sidechainOf = [&] (const juce::String& id)
    {
        const auto it = std::find (sources.begin(), sources.end(), id);
        return it != sources.end() ? (int) std::distance (sources.begin(), it) : -1;
    };
    auto depthOf = [this] (double d) { return (float) (d >= 0.0 ? d : liveSet.duckDepth); };

    // First every source, so each has its slot before anything is told where it writes.
    for (const auto& r : liveSet.rows)
    {
        duckMode ("grp." + r.uid, r.duck, r.duckTo);
        for (const auto& s : r.slots)
            duckMode ("ch." + s.uid, s.duck, s.duckTo);
    }
    for (const auto& g : liveSet.liveGroups)
        duckMode ("live." + g.uid, g.duck, g.duckTo);
    for (const auto& in : liveSet.inputs)
        duckMode ("input." + in.uid, in.duck, in.duckTo);
    for (const auto& inst : liveSet.instruments)
        duckMode ("instrument." + inst.uid, inst.duck, inst.duckTo);

    const auto master = performValuesFor ({});
    performFx.setRepeat (heldRepeatFor ({}));
    performFx.setFilter (master.filter);
    performFx.setWash (master.wash);

    std::array<bool, LiveSet::maxRows> engineUsed {};
    for (const auto& r : liveSet.rows)
    {
        if (! juce::isPositiveAndBelow (r.engine, LiveSet::maxRows))
            continue;
        engineUsed[(size_t) r.engine] = true;
        auto& e = engineFor (r);
        const auto id = "grp." + r.uid;
        const auto v = performValuesFor (id);
        e.setDuck (duckMode (id, r.duck, r.duckTo), depthOf (r.duckDepth));
        e.setSidechain (sidechainOf (id));
        e.setPerform (heldRepeatFor (id), v.filter, v.wash);

        std::map<int, LoopChannel::Extras> extras;
        for (const auto& s : r.slots)
        {
            const auto cid = "ch." + s.uid;
            const auto cv = performValuesFor (cid);
            LoopChannel::Extras ex;
            ex.repeat = heldRepeatFor (cid);
            ex.filter = cv.filter;
            ex.wash = cv.wash;
            // Its own Perform while it's picked, or anything is on.
            ex.perform = cid == performTarget || ex.repeat >= 0 || cv.filter != 0.0f || cv.wash > 0.0f;
            ex.duck = duckMode (cid, s.duck, s.duckTo);
            ex.duckDepth = depthOf (s.duckDepth);
            ex.sidechain = sidechainOf (cid);
            if (ex.needsSlot())
                extras[s.id] = ex;
        }
        for (const int owner : e.setAllExtras (extras))
            if (performSlotWarned.insert (owner).second)
                errorMessage = r.name + " has no room for another channel's own effects or PERFORM (six at most)";
    }
    for (int k = 0; k < LiveSet::maxRows; ++k)
        if (! engineUsed[(size_t) k] && engines[(size_t) k] != nullptr)
        {
            engines[(size_t) k]->setDuck (Perform::duckOff, 0.0f);
            engines[(size_t) k]->setSidechain (-1);
            engines[(size_t) k]->setPerform (-1, 0.0f, 0.0f);
            engines[(size_t) k]->setAllExtras ({});
        }

    std::array<bool, LiveSet::maxLiveGroups> busUsed {};
    for (const auto& g : liveSet.liveGroups)
    {
        if (! juce::isPositiveAndBelow (g.engine, (int) liveBuses.size()))
            continue;
        busUsed[(size_t) g.engine] = true;
        auto& bus = *liveBuses[(size_t) g.engine];
        const auto id = "live." + g.uid;
        const auto v = performValuesFor (id);
        bus.setDuck (duckMode (id, g.duck, g.duckTo), depthOf (g.duckDepth));
        bus.setSidechain (sidechainOf (id));
        bus.setPerform (heldRepeatFor (id), v.filter, v.wash);
    }
    for (int k = 0; k < LiveSet::maxLiveGroups; ++k)
        if (! busUsed[(size_t) k] && liveBuses[(size_t) k] != nullptr)
        {
            liveBuses[(size_t) k]->setDuck (Perform::duckOff, 0.0f);
            liveBuses[(size_t) k]->setSidechain (-1);
            liveBuses[(size_t) k]->setPerform (-1, 0.0f, 0.0f);
        }

    // Each input and instrument: its own PERFORM and ducking (engines past the end are reset).
    auto applyStrip = [&] (Perform::Strip& strip, const juce::String& id, bool duck, const juce::String& to, double depth)
    {
        const auto v = performValuesFor (id);
        strip.setDuck (duckMode (id, duck, to), depthOf (depth));
        strip.setSidechain (sidechainOf (id));
        strip.setPerform (heldRepeatFor (id), v.filter, v.wash);
    };
    auto resetStrip = [] (Perform::Strip& strip)
    {
        strip.setDuck (Perform::duckOff, 0.0f);
        strip.setSidechain (-1);
        strip.setPerform (-1, 0.0f, 0.0f);
    };
    for (int i = 0; i < LiveSet::maxInputs; ++i)
        if (inputEngines[(size_t) i] != nullptr)
        {
            if (i < (int) liveSet.inputs.size())
            {
                const auto& in = liveSet.inputs[(size_t) i];
                applyStrip (inputEngines[(size_t) i]->getPerform(), "input." + in.uid, in.duck, in.duckTo, in.duckDepth);
            }
            else
            {
                resetStrip (inputEngines[(size_t) i]->getPerform());
            }
        }
    for (int i = 0; i < LiveSet::maxInstruments; ++i)
        if (instrumentEngines[(size_t) i] != nullptr)
        {
            if (i < (int) liveSet.instruments.size())
            {
                const auto& inst = liveSet.instruments[(size_t) i];
                applyStrip (instrumentEngines[(size_t) i]->getPerform(), "instrument." + inst.uid, inst.duck, inst.duckTo, inst.duckDepth);
            }
            else
            {
                resetStrip (instrumentEngines[(size_t) i]->getPerform());
            }
        }
}

void MainComponent::holdRepeat (const juce::String& who, int which, bool down)
{
    holdRepeatOn (performTarget, who, which, down);
}

void MainComponent::holdRepeatOn (const juce::String& target, const juce::String& who, int which, bool down)
{
    if (! juce::isPositiveAndBelow (which, Perform::MasterFx::numRepeats))
        return;
    // Let go wherever it was held (PERFORM may have moved to something else meanwhile).
    repeatHolds.erase (std::remove_if (repeatHolds.begin(), repeatHolds.end(),
                                       [&] (const RepeatHold& h) { return h.who == who && h.which == which; }),
                       repeatHolds.end());
    if (down)
        repeatHolds.push_back ({ who, which, target });
    applyPerform();
    updateFirePageLights();
}

void MainComponent::setPerformFilter (float f)   { setPerformFilterOn (performTarget, f); }
void MainComponent::setPerformWash (float w)     { setPerformWashOn (performTarget, w); }
void MainComponent::setDuckDepth (double depth)  { setDuckDepthOn (performTarget, depth); }

void MainComponent::setPerformFilterOn (const juce::String& target, float f)
{
    f = juce::jlimit (-1.0f, 1.0f, f);
    if (std::abs (f) < 0.03f)
        f = 0.0f;   // near the middle is open
    performValues[target].filter = f;
    applyPerform();
}

void MainComponent::setPerformWashOn (const juce::String& target, float w)
{
    w = juce::jlimit (0.0f, 1.0f, w);
    if (w < 0.01f)
        w = 0.0f;
    performValues[target].wash = w;
    applyPerform();
}

// On the master, the depth for everything that ducks without one of its own; on a group or
// channel, its own.
void MainComponent::setDuckDepthOn (const juce::String& target, double depth)
{
    depth = juce::jlimit (0.0, 1.0, depth);
    if (target.isEmpty())
        liveSet.duckDepth = depth;
    else if (auto ref = duckRef (target); ref.depth != nullptr)
        *ref.depth = depth;
    applyPerform();
    saveSession();
}

juce::StringArray MainComponent::duckTargets() const
{
    juce::StringArray targets;
    for (const auto& r : liveSet.rows)
        targets.add ("grp." + r.uid + ".duck");
    for (const auto& g : liveSet.liveGroups)
        targets.add ("live." + g.uid + ".duck");
    return targets;
}

// "grp.<uid>.duck", "live.<uid>.duck" or "ch.<uid>.duck": on (as it was set: every beat or to its
// source) or off.
void MainComponent::toggleDuck (const juce::String& target)
{
    const auto id = target.upToLastOccurrenceOf (".", false, false);
    auto ref = duckRef (id);
    if (ref.on == nullptr)
        return;
    setDuck (id, ! *ref.on, *ref.to);
}

void MainComponent::setDuck (const juce::String& id, bool on, const juce::String& to)
{
    auto ref = duckRef (id);
    if (ref.on == nullptr)
        return;
    *ref.on = on;
    *ref.to = to == id ? juce::String() : to;
    applyPerform();
    infoMessage = performTargetName (id) + (on ? " ducks " + describeDuck (id) + " (PERFORM > Duck sets how far)" : juce::String (" no longer ducks"));
    saveSession();
    repaint();
}

// The group menus' Duck submenu: off, every beat, or to another group or channel.
void MainComponent::addDuckMenu (juce::PopupMenu& m, const juce::String& id, std::vector<PerformPanel::Target>& sources)
{
    auto ref = duckRef (id);
    if (ref.on == nullptr)
        return;
    sources = duckSources (id);
    juce::PopupMenu duck;
    duck.addItem (duckMenuOff, "Off", true, ! *ref.on);
    duck.addItem (duckMenuBeat, "On every beat (like a sidechained kick)", true, *ref.on && ref.to->isEmpty());
    duck.addSectionHeader ("When this plays (it listens to the kick):");
    for (int k = 0; k < (int) sources.size(); ++k)
        duck.addItem (duckMenuSource + k, sources[(size_t) k].name, true, *ref.on && *ref.to == sources[(size_t) k].id);
    m.addSubMenu ("Duck (PERFORM): " + describeDuck (id), duck);
    m.addItem (duckMenuPerform, "PERFORM on " + performTargetName (id) + "...");
}

bool MainComponent::handleDuckMenu (const juce::String& id, int choice, const std::vector<PerformPanel::Target>& sources)
{
    if (choice == duckMenuOff)   { setDuck (id, false, {}); return true; }
    if (choice == duckMenuBeat)  { setDuck (id, true, {}); return true; }
    if (choice >= duckMenuSource && choice < duckMenuSource + (int) sources.size())
    {
        setDuck (id, true, sources[(size_t) (choice - duckMenuSource)].id);
        return true;
    }
    if (choice == duckMenuPerform)
    {
        performTarget = id;
        showPerformPanel();
        return true;
    }
    return false;
}

PerformPanel::State MainComponent::performState() const
{
    PerformPanel::State s;
    const auto v = performValuesFor (performTarget);
    s.filter = v.filter;
    s.wash = v.wash;
    s.depth = duckDepthOf (performTarget);
    s.repeat = heldRepeatFor (performTarget);
    for (const auto& r : liveSet.rows)
        s.groups.push_back ({ r.name, "grp." + r.uid + ".duck", Theme::rowColour (r.colour), r.duck });
    for (const auto& g : liveSet.liveGroups)
        s.groups.push_back ({ g.name, "live." + g.uid + ".duck", Theme::rowColour (g.colour), g.duck });

    s.targets = performTargets();
    s.target = performTarget;
    s.targetName = performTargetName (performTarget);
    if (performTarget.isNotEmpty())
        if (auto ref = const_cast<MainComponent*> (this)->duckRef (performTarget); ref.on != nullptr)
        {
            s.ducks = *ref.on;
            s.duckTo = *ref.to;
            s.sources = duckSources (performTarget);
        }
    return s;
}

void MainComponent::showPerformPanel()
{
    auto panel = std::make_unique<PerformPanel> (performState());
    panel->onRepeat = [this] (int which, bool down) { holdRepeat ("screen", which, down); };
    panel->onFilter = [this] (float f) { setPerformFilter (f); };
    panel->onWash = [this] (float w) { setPerformWash (w); };
    panel->onDepth = [this] (float d) { setDuckDepth (d); };
    panel->onToggleGroup = [this] (int i)
    {
        const auto targets = duckTargets();
        if (juce::isPositiveAndBelow (i, targets.size()))
            toggleDuck (targets[i]);
    };
    panel->onTarget = [this] (const juce::String& id)
    {
        performTarget = id;
        applyPerform();
        updateFirePageLights();
    };
    panel->onDuck = [this] (bool on, const juce::String& to) { setDuck (performTarget, on, to); };
    panel->onLearn = [this] (const juce::String& target, const juce::String& label)
    {
        // The knobs and repeats learn for what PERFORM is on now; the master's keep their old names.
        if (target.startsWith ("perf.") && performTarget.isNotEmpty())
            showLearnMenu (target + "@" + performTarget, label + " (" + performTargetName (performTarget) + ")");
        else
            showLearnMenu (target, label);
    };
    panel->getState = [this] { return performState(); };
    panel->setSize (PerformPanel::panelWidth, PerformPanel::panelHeight);
    openPerformPanel = panel.get();
    juce::CallOutBox::launchAsynchronously (std::move (panel), performButton.getScreenBounds(), nullptr);
}

//==============================================================================
// The Fire's pages.

MainComponent::FirePage MainComponent::firePageOf (const FireOutput& f) const
{
    const auto it = firePages.find (fireKey (f));
    return it != firePages.end() ? it->second : FirePage::note;
}

MainComponent::FireOutput* MainComponent::fireByName (const juce::String& device)
{
    for (auto& f : fireOutputs)
        if (f.name == device)
            return &f;
    return nullptr;
}

int MainComponent::drumRowIndex() const
{
    for (size_t i = 0; i < liveSet.rows.size(); ++i)
        if (drumRowUid.isNotEmpty() && liveSet.rows[i].uid == drumRowUid)
            return (int) i;
    for (int i = (int) liveSet.rows.size() - 1; i >= 0; --i)   // else the newest chops
        if (liveSet.rows[(size_t) i].name.startsWith ("Chops:"))
            return i;
    for (size_t i = 0; i < liveSet.rows.size(); ++i)           // else a drum-machine group
        if (liveSet.rows[i].choke)
            return (int) i;
    return liveSet.rows.empty() ? -1 : 0;
}

void MainComponent::setFirePage (FireOutput& fire, FirePage page)
{
    firePages[fireKey (fire)] = page;

    juce::StringArray elsewhere;
    for (auto& f : fireOutputs)
        if (firePageOf (f) != FirePage::note && f.inputId.isNotEmpty())
            elsewhere.add (f.inputId);
    InstrumentChannel::setPadsElsewhere (elsewhere);

    firePadsSent.erase (fireKey (fire));
    if (page == FirePage::note)
    {
        infoMessage = fire.name + ": NOTE - the pads play the instruments";
        updateFireLights();
    }
    else if (page == FirePage::drum)
    {
        const int r = drumRowIndex();
        infoMessage = fire.name + ": DRUM - " + (r >= 0 ? "the pads play " + liveSet.rows[(size_t) r].name + " (bottom-left is the first)"
                                                           : juce::String ("no group to play yet - chop a loop to pads"));
    }
    else if (page == FirePage::samples)
    {
        showFireSamplesInfo (fire);
    }
    else
    {
        infoMessage = fire.name + ": PERFORM - top row: hold to repeat (1/4 to 1/32); 2nd row: duck groups; "
                                  "3rd: filter (low-pass left, high-pass right); 4th: wash. Knobs 1-3: filter, wash, duck depth";
    }
    updateFirePageLights();
    repaint();
}

void MainComponent::showFireSamplesInfo (const FireOutput& fire)
{
    const FireSamples page (liveSet.rows);
    const auto names = page.namesShown (fireSamplesLine[fireKey (fire)], liveSet.rows);
    infoMessage = fire.name + ": SAMPLES - " + (names.isEmpty() ? juce::String ("no samples in the set yet") : names.joinIntoString (", "))
                + (page.lastTopLine() > 0 ? "   (turn SELECT for the rest, press it for the top)" : "");
}

bool MainComponent::handleFirePage (const juce::String& device, const juce::MidiMessage& m, bool pressed)
{
    auto* fire = fireByName (device);
    if (fire == nullptr || learnTarget.isNotEmpty())
        return false;

    if (m.isNoteOnOrOff())
    {
        const int note = m.getNoteNumber();
        if (note >= MidiMap::fireStepModeNote && note <= MidiMap::firePerformModeNote && midiMap.findTargets (device, m).isEmpty())
        {
            if (pressed)
                setFirePage (*fire, note == MidiMap::fireStepModeNote ? FirePage::samples
                                  : note == MidiMap::fireNoteModeNote ? FirePage::note
                                  : note == MidiMap::fireDrumModeNote ? FirePage::drum : FirePage::perform);
            return true;
        }

        const auto page = firePageOf (*fire);
        if (page == FirePage::samples && note == MidiMap::fireSelectPressNote && midiMap.findTargets (device, m).isEmpty())
        {
            if (pressed)
                scrollFireSamples (*fire, 0);
            return true;
        }

        const int pad = note - InstrumentChannel::firstFirePadNote;
        if (page == FirePage::note || ! juce::isPositiveAndBelow (pad, 64))
            return false;

        if (page == FirePage::samples)
        {
            const auto place = FireSamples (liveSet.rows).at (pad, fireSamplesLine[fireKey (*fire)], liveSet.rows);
            if (pressed && place.row >= 0)
            {
                playPressed (place.row, place.slot);
                const auto& r = liveSet.rows[(size_t) place.row];
                showOnFires (readoutFor (r, r.slots[(size_t) place.slot]), device);
            }
            updateFirePageLights();
            return true;
        }

        const int row = pad / 16, col = pad % 16;   // row 0 is the top
        if (page == FirePage::drum)
        {
            const int r = drumRowIndex();
            const int slot = (3 - row) * 16 + col;   // like a drum machine: the first pad bottom-left
            if (pressed && r >= 0 && slot < (int) liveSet.rows[(size_t) r].slots.size()
                && liveSet.rows[(size_t) r].slots[(size_t) slot].file != juce::File())
            {
                playPressed (r, slot);
                showOnFires (readoutFor (liveSet.rows[(size_t) r], liveSet.rows[(size_t) r].slots[(size_t) slot]), device);
            }
            return true;
        }

        if (row == 0)
        {
            if (col < Perform::MasterFx::numRepeats)
                holdRepeat ("fire:" + device, col, pressed);
        }
        else if (pressed && row == 1)
        {
            const auto targets = duckTargets();
            if (col < targets.size())
                toggleDuck (targets[col]);
        }
        else if (pressed && row == 2)
        {
            setPerformFilter (col == 7 || col == 8 ? 0.0f : col < 7 ? -(float) (7 - col) / 7.0f : (float) (col - 8) / 7.0f);
        }
        else if (pressed && row == 3)
        {
            setPerformWash ((float) col / 15.0f);
        }
        updateFirePageLights();
        return true;
    }

    // On SAMPLES, SELECT scrolls: a line of pads a click.
    if (m.isController() && firePageOf (*fire) == FirePage::samples && m.getControllerNumber() == MidiMap::fireSelectKnobCC
        && midiMap.findTargets (device, m).isEmpty())
    {
        if (const int steps = MidiMap::relativeSteps (m.getControllerValue()); steps != 0)
            scrollFireSamples (*fire, FireSamples (liveSet.rows).limitTopLine (fireSamplesLine[fireKey (*fire)]) + (steps > 0 ? 1 : -1));
        return true;
    }

    // On PERFORM, its first three knobs turn the filter, wash and duck depth (unless given other jobs).
    if (m.isController() && firePageOf (*fire) == FirePage::perform)
    {
        const int cc = m.getControllerNumber();
        if (cc >= MidiMap::fireVolumeKnobCC && cc <= MidiMap::fireVolumeKnobCC + 2 && midiMap.findTargets (device, m).isEmpty())
        {
            const float step = (float) MidiMap::relativeSteps (m.getControllerValue()) * 0.02f;
            const auto now = performValuesFor (performTarget);
            if (cc == MidiMap::fireVolumeKnobCC)          setPerformFilter (now.filter + step);
            else if (cc == MidiMap::fireVolumeKnobCC + 1) setPerformWash (now.wash + step);
            else                                          setDuckDepth (duckDepthOf (performTarget) + step);
            updateFirePageLights();
            return true;
        }
    }
    return false;
}

void MainComponent::scrollFireSamples (FireOutput& fire, int topLine)
{
    fireSamplesLine[fireKey (fire)] = FireSamples (liveSet.rows).limitTopLine (topLine);
    showFireSamplesInfo (fire);
    updateFirePageLights();
    repaint();
}

void MainComponent::updateFirePageLights()
{
    for (auto& fire : fireOutputs)
    {
        const auto key = fireKey (fire);
        const auto page = firePageOf (fire);

        // The lit mode button shows the page.
        if (fireModeLit.find (key) == fireModeLit.end() || fireModeLit[key] != (int) page)
        {
            fireModeLit[key] = (int) page;
            for (int n = MidiMap::fireStepModeNote; n <= MidiMap::firePerformModeNote; ++n)
                fire.output->sendMessageNow (juce::MidiMessage::controllerEvent (1, n, n == fireModeNote (page) ? 2 : 0));
        }
        if (page == FirePage::note)
            continue;

        std::array<juce::Colour, 64> pads;
        pads.fill (juce::Colours::black);
        if (page == FirePage::drum)
        {
            if (const int r = drumRowIndex(); r >= 0)
            {
                const auto& row = liveSet.rows[(size_t) r];
                const auto colour = Theme::rowColour (row.colour);
                for (int s = 0; s < (int) row.slots.size() && s < 64; ++s)
                    if (row.slots[(size_t) s].file != juce::File())
                        pads[(size_t) ((3 - s / 16) * 16 + s % 16)] = colour.withMultipliedBrightness (row.slots[(size_t) s].playing ? 1.0f : 0.3f);
            }
        }
        else if (page == FirePage::samples)
        {
            // Dim: ready. Bright: playing. Blinking: loading, or waiting for the beat to start or stop.
            const FireSamples samples (liveSet.rows);
            const bool blinkOn = (juce::Time::getMillisecondCounter() / 250) % 2 == 0;
            for (int pad = 0; pad < 64; ++pad)
                if (const auto place = samples.at (pad, fireSamplesLine[key], liveSet.rows); place.row >= 0)
                {
                    const auto& row = liveSet.rows[(size_t) place.row];
                    const auto state = slotStateOf (row, row.slots[(size_t) place.slot]);
                    using State = StageView::State;
                    const float level = state == State::idle ? 0.3f
                                      : state == State::playing || state == State::fadingIn ? 1.0f : blinkOn ? 1.0f : 0.1f;
                    pads[(size_t) pad] = Theme::rowColour (row.colour).withMultipliedBrightness (level);
                }
        }
        else
        {
            const int held = heldRepeat();
            for (int i = 0; i < Perform::MasterFx::numRepeats; ++i)
                pads[(size_t) i] = Theme::warn.withMultipliedBrightness (held == i ? 1.0f : 0.3f);

            const auto state = performState();
            for (int i = 0; i < (int) state.groups.size() && i < 16; ++i)
                pads[(size_t) (16 + i)] = state.groups[(size_t) i].colour.withMultipliedBrightness (state.groups[(size_t) i].on ? 1.0f : 0.2f);

            const auto values = performValuesFor (performTarget);
            const float performFilter = values.filter, performWash = values.wash;
            const int filterPad = performFilter == 0.0f ? -1
                                : performFilter < 0.0f ? juce::jlimit (0, 6, 7 - juce::roundToInt (-performFilter * 7.0f))
                                                       : juce::jlimit (9, 15, 8 + juce::roundToInt (performFilter * 7.0f));
            for (int c = 0; c < 16; ++c)
            {
                const bool middle = c == 7 || c == 8;
                const bool lit = middle ? filterPad < 0 : c == filterPad;
                pads[(size_t) (32 + c)] = (middle ? juce::Colour (0xffeceef2) : juce::Colour (0xff5eaef0)).withMultipliedBrightness (lit ? 1.0f : 0.2f);
            }

            const int washTo = juce::roundToInt (performWash * 15.0f);
            for (int c = 0; c < 16; ++c)
                pads[(size_t) (48 + c)] = juce::Colour (0xffd98ae8).withMultipliedBrightness (performWash > 0.0f && c <= washTo ? 1.0f : 0.15f);
        }

        // Only when something changed (this runs ten times a second).
        juce::String sent;
        for (auto& c : pads)
            sent << juce::String::toHexString ((int) c.getARGB());
        if (firePadsSent[key] != sent)
        {
            firePadsSent[key] = sent;
            sendFirePads (fire, pads);
        }
    }
    updateFireScreens();
}

//==============================================================================
// The Fire's screen.

void MainComponent::showOnFires (const FireScreen::Readout& what, const juce::String& device)
{
    const bool onlyThere = fireByName (device) != nullptr;
    for (auto& fire : fireOutputs)
        if (! onlyThere || fire.name == device)
            fireReadouts[fireKey (fire)] = { what, juce::Time::getMillisecondCounter() + 1500 };
}

void MainComponent::updateFireScreens()
{
    const auto now = juce::Time::getMillisecondCounter();
    for (auto& fire : fireOutputs)
    {
        const auto key = fireKey (fire);
        const auto& readout = fireReadouts[key];
        const auto picture = FireScreen::pack (readout.until > now ? FireScreen::readout (readout.shown) : firePagePicture (fire));

        // When it changes, and now and then anyway in case one went missing.
        auto& sent = fireScreenSent[key];
        if (sent.picture == picture && now - sent.at < 3000)
            continue;
        sent = { picture, now };
        juce::MidiBuffer message;
        message.addEvent (juce::MidiMessage::createSysExMessage (picture.getData(), (int) picture.getSize()), 0);
        fire.output->sendBlockOfMessages (message, (double) now + 1.0, 1000.0);
    }
}

juce::Image MainComponent::firePagePicture (const FireOutput& fire)
{
    const auto page = firePageOf (fire);
    if (page == FirePage::samples)
    {
        const FireSamples samples (liveSet.rows);
        const int top = samples.limitTopLine (fireSamplesLine[fireKey (fire)]);
        std::vector<FireScreen::Cell> cells;
        for (int b = top * FireSamples::blocksPerLine; b < (int) samples.blocks.size() && cells.size() < 8; ++b)
        {
            const auto& block = samples.blocks[(size_t) b];
            const auto& r = liveSet.rows[(size_t) block.row];
            FireScreen::Cell cell { r.name, false };
            if (block.firstSlot > 0)
                cell.name << " (" << (block.firstSlot / FireSamples::perBlock + 1) << ")";
            for (int s = block.firstSlot; s < juce::jmin ((int) r.slots.size(), block.firstSlot + FireSamples::perBlock); ++s)
            {
                const auto state = slotStateOf (r, r.slots[(size_t) s]);
                cell.playing = cell.playing || state == StageView::State::playing || state == StageView::State::fadingIn
                            || state == StageView::State::cuedStop;
            }
            cells.push_back (std::move (cell));
        }
        return FireScreen::samples (cells, top > 0, top < samples.lastTopLine());
    }

    if (page == FirePage::perform)
    {
        const auto values = performValuesFor (performTarget);
        const int held = heldRepeatFor (performTarget);
        return FireScreen::perform (performTarget.isEmpty() ? juce::String ("Master") : performTargetName (performTarget),
                                    held >= 0 ? juce::String (Perform::MasterFx::repeatName (held)) : juce::String(),
                                    values.filter, values.wash, duckDepthOf (performTarget));
    }

    juce::String name, detail;
    if (page == FirePage::drum)
    {
        if (const int r = drumRowIndex(); r >= 0)
        {
            const auto& row = liveSet.rows[(size_t) r];
            const auto count = std::count_if (row.slots.begin(), row.slots.end(), [] (const Slot& s) { return s.file != juce::File(); });
            name = row.name;
            detail = juce::String ((int) count) + (count == 1 ? " sample" : " samples");
        }
    }
    else
    {
        juce::StringArray names;
        for (int i = 0; i < (int) liveSet.instruments.size(); ++i)
            if (instrumentEngines[(size_t) i]->getPlugin() != nullptr
                && InstrumentChannel::playsFrom (midiSourceFor (i), fire.name, fire.inputId))
                names.add (instrumentName (i));
        name = names.isEmpty() ? juce::String ("Airloom") : names.joinIntoString (" + ");
        PadLayout key;
        if (names.isEmpty())
            detail = "No instrument here";
        else if (currentKey (key, fire.name, fire.inputId))
            detail = key.keyName().isEmpty() ? juce::String ("Any key") : key.keyName();
    }

    using Rec = Looper::State;
    const auto rec = looper.getState();
    return FireScreen::playing (name, detail, bpmSlider.getTextFromValue (liveSet.bpm) + " BPM",
                                juce::isPositiveAndBelow (activeScene, (int) liveSet.scenes.size()) ? liveSet.scenes[(size_t) activeScene].name : juce::String(),
                                rec == Rec::recording || rec == Rec::finishing || rec == Rec::overdubbing);
}

FireScreen::Readout MainComponent::readoutFor (const Row& r, const Slot& s)
{
    using State = StageView::State;
    const auto state = slotStateOf (r, s);
    FireScreen::Readout out;
    out.who = r.name;
    out.value = s.label.isNotEmpty() ? s.label : s.file.getFileNameWithoutExtension();
    out.hint = s.oneShot                   ? ""
             : state == State::loading     ? "Loading"
             : state == State::cuedStart   ? "Starts on the beat"
             : state == State::cuedStop    ? "Stops on the beat"
             : state == State::idle        ? "Stopped" : "Playing";
    return out;
}

FireScreen::Readout MainComponent::readoutFor (const juce::String& target)
{
    FireScreen::Readout out;
    const auto onOff = [&out] (bool on) { out.value = on ? "On" : "Off"; };
    const auto percent = [&out] (float v) { out.value = juce::String (juce::roundToInt (v * 100.0f)) + "%"; out.bar = v; };
    const auto fader = [&] (juce::Slider& s)
    {
        const double db = s.getValue();
        out.value = db <= -60.0 ? juce::String ("Off") : (db > 0.0 ? "+" : "") + juce::String (db, 1) + " dB";
        out.bar = (float) s.valueToProportionOfLength (db);
        // Not picked up yet (see SoftTakeover): which way to go to reach it.
        if (const auto it = takeover.find (target); it != takeover.end() && ! it->second.locked)
            out.hint = it->second.last < out.bar ? "Move up to pick it up" : "Move down to pick it up";
    };

    const auto control = target.fromLastOccurrenceOf (".", false, false);
    const auto id = target.upToLastOccurrenceOf (".", false, false);
    const auto uid = id.fromFirstOccurrenceOf (".", false, false);
    const int n = target.getTrailingIntValue();

    out.title = describeTarget (target);
    if (out.title.startsWith ("the "))
        out.title = out.title.substring (4);
    out.title = out.title.substring (0, 1).toUpperCase() + out.title.substring (1);

    if (target.startsWith ("fx."))
    {
        const auto owner = id.fromFirstOccurrenceOf ("fx.", false, false);
        const auto* fx = fxSettingsOf (owner);
        out.who = fxOwnerName (owner);
        if (const auto* sw = findFxSwitch (control))
        {
            out.title = sw->label;
            if (fx != nullptr)
                onOff (fx->*(sw->member));
        }
        else if (const auto* p = findFxParameter (control))
        {
            const auto* section = p->section != nullptr ? findFxSwitch (p->section) : nullptr;
            out.title = section != nullptr ? juce::String (section->label) + " " + juce::String (p->label).toLowerCase() : juce::String (p->label);
            if (fx != nullptr)
            {
                out.value = fxValueText (*p, fx->*(p->member));
                out.bar = (float) rangeOf (*p).convertTo0to1 (juce::jlimit (p->min, p->max, fx->*(p->member)));
                out.fromMiddle = p->min == -p->max;
            }
        }
    }
    else if (control == "duck")
    {
        if (const auto ref = duckRef (id); ref.on != nullptr)
            onOff (*ref.on);
    }
    else if (target.startsWith ("ch."))
    {
        int r = -1, s = -1;
        if (findSlotByUid (uid, r, s))
        {
            if (control == "vol")
            {
                if (r < rowViews.size())
                    if (auto* card = rowViews[r]->getChannelCard (s))
                        fader (card->getVolumeSlider());
            }
            else if (control == "play")
                out = readoutFor (liveSet.rows[(size_t) r], liveSet.rows[(size_t) r].slots[(size_t) s]);
        }
    }
    else if (target.startsWith ("grp."))
    {
        for (int r = 0; r < (int) liveSet.rows.size() && r < rowViews.size(); ++r)
            if (liveSet.rows[(size_t) r].uid == uid)
            {
                if (control == "mute") out.value = liveSet.rows[(size_t) r].muted ? "Muted" : "On";
                else                   fader (rowViews[r]->strip.fader);
            }
    }
    else if (target.startsWith ("live."))
    {
        if (const int g = liveGroupIndex (uid); g >= 0 && g < liveGroupViews.size())
        {
            if (control == "mute") out.value = liveSet.liveGroups[(size_t) g].muted ? "Muted" : "On";
            else                   fader (liveGroupViews[g]->strip.fader);
        }
    }
    else if (target.startsWith ("perf."))
    {
        const auto base = target.upToFirstOccurrenceOf ("@", false, false), on = target.fromFirstOccurrenceOf ("@", false, false);
        const auto values = performValuesFor (on);
        out.who = on.isNotEmpty() ? performTargetName (on) : juce::String ("Master");
        out.title = base == "perf.filter" ? "Filter" : base == "perf.wash" ? "Wash" : base == "perf.duckDepth" ? "Duck depth" : "Beat repeat";
        if (base == "perf.filter")
        {
            out.value = values.filter == 0.0f ? juce::String ("Open") : (values.filter < 0.0f ? "Low " : "High ")
                                                                            + juce::String (juce::roundToInt (std::abs (values.filter) * 100.0f)) + "%";
            out.bar = (values.filter + 1.0f) * 0.5f;
            out.fromMiddle = true;
        }
        else if (base == "perf.wash")       percent (values.wash);
        else if (base == "perf.duckDepth")  percent (duckDepthOf (on));
        else if (const int held = heldRepeatFor (on); held >= 0)
            out.value = Perform::MasterFx::repeatName (held);
        else
            onOff (false);
    }
    else if (target.startsWith ("scene."))
    {
        out.title = "Scene";
        if (juce::isPositiveAndBelow (activeScene, (int) liveSet.scenes.size()))
            out.value = liveSet.scenes[(size_t) activeScene].name;
    }
    else if (target == "fader.master")
        fader (masterStrip.fader);
    else if (target.startsWith ("instFader.") && n < inputsView.instrumentStrips.size())
        fader (inputsView.instrumentStrips[n]->strip.fader);
    else if (target.startsWith ("inputFader.") && n < inputsView.inputStrips.size())
        fader (inputsView.inputStrips[n]->strip.fader);
    else if (target.startsWith ("instMute.") && n < (int) liveSet.instruments.size())
        out.value = liveSet.instruments[(size_t) n].muted ? "Muted" : "On";
    else if (target.startsWith ("inputMute.") && n < (int) liveSet.inputs.size())
        out.value = liveSet.inputs[(size_t) n].muted ? "Muted" : "On";
    else if (target.startsWith ("instSolo.") && n < (int) liveSet.instruments.size())
        onOff (liveSet.instruments[(size_t) n].soloed);
    else if (target.startsWith ("arm.") && n < (int) liveSet.inputs.size())
        onOff (liveSet.inputs[(size_t) n].armed);
    else if (target == "bpm" || target == "tap")
        out.value = bpmSlider.getTextFromValue (liveSet.bpm) + " BPM";
    else if (target == "click")
        onOff (clickButton.getToggleState());
    else if (target == "mute")
        out.value = outputMuted ? "Muted" : "On";
    return out;
}

//==============================================================================
// The metronome in the main mix.

void MainComponent::toggleClick()
{
    const bool on = ! clickButton.getToggleState();
    clickButton.setToggleState (on, juce::dontSendNotification);
    mainClick.setOn (on);
    infoMessage = on ? juce::String ("Click on - through the main output (right-click CLICK for its level)")
                     : juce::String ("Click off");
    repaint();
}

void MainComponent::showClickMenu()
{
    const double level = settings.getUserSettings()->getDoubleValue ("mainClickLevel", 0.5);
    juce::PopupMenu m;
    m.addSectionHeader ("Click (metronome through the main output)");
    juce::PopupMenu levels;
    const double choices[] = { 0.15, 0.3, 0.5, 0.75, 1.0 };
    for (int i = 0; i < (int) std::size (choices); ++i)
        levels.addItem (10 + i, juce::String (juce::roundToInt (choices[i] * 100.0)) + "%", true, std::abs (level - choices[i]) < 0.01);
    m.addSubMenu ("Level", levels);
    m.addItem (1, "Assign MIDI button...");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&clickButton), [this, choices] (int r)
    {
        if (r >= 10 && r < 10 + (int) std::size (choices))
        {
            settings.getUserSettings()->setValue ("mainClickLevel", choices[r - 10]);
            mainClick.setLevel ((float) choices[r - 10]);
        }
        if (r == 1)
            showLearnMenu ("click", "Click");
    });
}
