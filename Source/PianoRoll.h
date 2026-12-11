#pragma once

#include <JuceHeader.h>
#include <bitset>
#include "NoteClip.h"
#include "Theme.h"

// The piano roll: notes for an instrument drawn on a grid, with each note's velocity and volume
// envelope, and one controller lane (a CC or pitch bend). PLAY loops it through the instrument;
// MAKE SAMPLE renders it (with the envelopes) into the Samples list. Every key has its name, and
// keys light up while the instrument plays them (from a keyboard, or the loop).
//
//   Grid: click to add a note (drag to set its length), drag a note to move it, drag its right
//   end to change its length, right-click (or double-click) to delete; shift-drag to select.
//   Keys: Delete, Ctrl+A, Ctrl+Z / Ctrl+Y, Ctrl+D (duplicate), arrows (move; shift: octave), Space (play),
//   R (record). REC loops the notes with a click and adds what's played on the instrument's keyboards.
class PianoRoll : public juce::Component, private juce::Timer
{
public:
    // Set by the owner.
    std::function<void (const NoteClip&)> onChange;        // every edit: keep it (saved with the set)
    std::function<void (const NoteClip&)> onPlay;          // start, or update while playing
    std::function<void()> onStop;
    std::function<int()> playPosition;                     // samples into the loop, or -1
    std::function<double()> samplesPerBeat;                // at the device's rate and the set's tempo
    std::function<void (int note, int velocity)> onAudition;
    std::function<void (const NoteClip&)> onMakeSample;
    std::function<void (bool)> onRecord;                   // start or stop keeping what the keyboards play
    std::function<void (std::vector<NoteClip::Played>&)> takePlayed;   // what they played since last asked
    std::function<std::bitset<128>()> soundingNotes;       // the notes the instrument is playing now

    static constexpr int keysWidth = 56, rowHeight = 14, toolbarHeight = 38, envelopeHeight = 34,
                         velocityHeight = 70, laneHeaderHeight = 26, laneHeight = 86;

    PianoRoll (const NoteClip& startClip, int beatsPerBarToUse, int beatUnitToUse, double bpmToUse)
        : clip (startClip), beatsPerBar (juce::jmax (1, beatsPerBarToUse)), beatUnit (juce::jmax (1, beatUnitToUse)), bpm (bpmToUse)
    {
        clip.tidy (beatsPerBar);
        setWantsKeyboardFocus (true);

        for (int bars : { 1, 2, 4, 8, 16 })
            lengthBox.addItem (juce::String (bars) + (bars == 1 ? " bar" : " bars"), bars);
        lengthBox.setSelectedId (clip.bars, juce::dontSendNotification);
        if (lengthBox.getSelectedId() == 0)
        {
            lengthBox.addItem (juce::String (clip.bars) + " bars", clip.bars);
            lengthBox.setSelectedId (clip.bars, juce::dontSendNotification);
        }
        lengthBox.setTooltip ("How long the sample is");
        lengthBox.onChange = [this]
        {
            const int bars = lengthBox.getSelectedId();
            if (bars <= 0 || bars == clip.bars)
                return;
            const auto before = clip;
            clip.bars = bars;
            if (std::any_of (clip.notes.begin(), clip.notes.end(), [&] (const NoteClip::Note& n) { return n.start >= totalBeats(); }))
                setStatus ("Notes after bar " + juce::String (bars) + " are gone (Ctrl+Z brings them back)");
            clip.tidy (beatsPerBar);
            pushUndo (before);
            commit();
            resized();
        };

        int id = 1;
        for (const auto& [name, wholeNotes] : snaps())
            snapBox.addItem (name, id++);
        snapBox.setSelectedId (3, juce::dontSendNotification);   // 1/16
        snapBox.setTooltip ("What new notes, moves and lengths line up to");
        snapBox.onChange = [this] { repaintAll(); };

        playButton.setClickingTogglesState (true);
        playButton.setColour (juce::TextButton::buttonOnColourId, Theme::accent);
        playButton.setColour (juce::TextButton::textColourOnId, Theme::background);
        playButton.setTooltip ("Play the notes round and round through the instrument (Space). Envelopes are heard in the sample.");
        playButton.onClick = [this] { setPlaying (playButton.getToggleState()); };

        recordButton.setClickingTogglesState (true);
        recordButton.setColour (juce::TextButton::buttonColourId, Theme::danger.darker (0.9f));
        recordButton.setColour (juce::TextButton::buttonOnColourId, Theme::danger);
        recordButton.setTooltip ("Record from the keyboard (R): the notes loop with a click on the beat, and what you play on this "
                                 "instrument's keyboard or Fire is added where you play it. Press again to stop.");
        recordButton.onClick = [this] { setRecording (recordButton.getToggleState()); };

        quantizeButton.setTooltip ("Move the selected notes (or all of them) to the nearest Snap line, keeping their lengths");
        quantizeButton.onClick = [this] { quantize(); };

        loopButton.setToggleState (clip.loop, juce::dontSendNotification);
        loopButton.setTooltip ("On: the sample is exactly the length above, and what rings on past the end comes round at the start, "
                               "so it loops smoothly. Off: a one-shot that keeps its tail.");
        loopButton.onClick = [this]
        {
            const auto before = clip;
            clip.loop = loopButton.getToggleState();
            pushUndo (before);
            commit();
        };

        makeButton.setColour (juce::TextButton::buttonColourId, Theme::accent.darker (0.3f));
        makeButton.setColour (juce::TextButton::textColourOffId, Theme::background);
        makeButton.setTooltip ("Play the notes through a copy of the instrument and put the result in Samples");
        makeButton.onClick = [this]
        {
            if (clip.isEmpty())
            {
                setStatus ("Add some notes first: click on the grid");
                return;
            }
            if (onMakeSample)
                onMakeSample (clip);
        };

        status.setColour (juce::Label::textColourId, Theme::textDim);
        status.setFont (juce::FontOptions (13.0f));
        status.setJustificationType (juce::Justification::centredRight);
        setStatus (hint());

        envelopeLabel.setColour (juce::Label::textColourId, Theme::textDim);
        envelopeLabel.setFont (juce::FontOptions (13.0f));
        envelopeLabel.setTooltip ("A volume shape Airloom puts on each note, on top of the instrument's own. "
                                  "It changes the selected notes, or every note when none are selected.");
        setUpSlider (attack, "Attack", 0.0, 2000.0, 0.0, " ms");
        setUpSlider (decay, "Decay", 0.0, 2000.0, 0.0, " ms");
        setUpSlider (sustain, "Sustain", 0.0, 100.0, 100.0, " %");
        setUpSlider (release, "Release", 0.0, releaseOwn, releaseOwn, {});   // its text says " ms" itself
        attack.slider.setSkewFactorFromMidPoint (250.0);
        decay.slider.setSkewFactorFromMidPoint (300.0);
        release.slider.setSkewFactorFromMidPoint (500.0);
        release.slider.textFromValueFunction = [] (double v) { return v >= releaseOwn ? juce::String ("instrument's") : juce::String (juce::roundToInt (v)) + " ms"; };
        release.slider.valueFromTextFunction = [] (const juce::String& t) { return t.containsIgnoreCase ("instr") ? releaseOwn : t.getDoubleValue(); };
        release.slider.setTooltip ("How long a note fades after it ends. At the far right the instrument's own release rings on untouched.");
        release.slider.updateText();
        plainButton.setTooltip ("No envelope: the instrument's sound as it is");
        plainButton.onClick = [this]
        {
            const auto before = clip;
            forEachTarget ([] (NoteClip::Note& n) { n.attackMs = 0.0f; n.decayMs = 0.0f; n.sustain = 1.0f; n.releaseMs = -1.0f; });
            newNote = {};
            pushUndo (before);
            commit();
            updateEnvelopeControls();
        };

        for (const auto& c : NoteClip::controllers())
            controllerBox.addItem (c.name, c.number + 2);   // ids can't be 0 or negative
        controllerBox.setSelectedId (clip.controller + 2, juce::dontSendNotification);
        controllerBox.setTooltip ("What the lane below sends to the instrument as the notes play");
        controllerBox.onChange = [this]
        {
            const auto before = clip;
            clip.controller = controllerBox.getSelectedId() - 2;
            pushUndo (before);
            commit();
            lane.repaint();
        };
        laneHint.setText ("Draw on the lane; right-click it to clear", juce::dontSendNotification);
        laneHint.setColour (juce::Label::textColourId, Theme::textDim);
        laneHint.setFont (juce::FontOptions (12.0f));

        for (auto* c : std::initializer_list<juce::Component*> { &recordButton, &quantizeButton,
                                                                 &lengthBox, &snapBox, &playButton, &loopButton, &makeButton, &status,
                                                                 &envelopeLabel, &plainButton, &controllerBox, &laneHint,
                                                                 &viewport, &velocity, &lane })
            addAndMakeVisible (c);
        for (auto* s : { &attack, &decay, &sustain, &release })
        {
            addAndMakeVisible (s->label);
            addAndMakeVisible (s->slider);
        }
        for (auto* c : std::initializer_list<juce::Component*> { &recordButton, &quantizeButton,
                                                                 &lengthBox, &snapBox, &playButton, &loopButton, &makeButton,
                                                                 &plainButton, &controllerBox })
            c->setWantsKeyboardFocus (false);

        viewport.setViewedComponent (&grid, false);
        viewport.setScrollBarsShown (true, false);
        updateEnvelopeControls();
        setSize (1100, 720);
        startTimerHz (30);   // lights the keys being played, even when the loop isn't
    }

    ~PianoRoll() override
    {
        stopTimer();
        if (playing && onStop)
            onStop();
    }

    const NoteClip& getClip() const   { return clip; }
    void setStatus (const juce::String& text)   { status.setText (text, juce::dontSendNotification); }
    bool isPlaying() const   { return playing; }
    void setPlaying (bool shouldPlay)
    {
        if (! shouldPlay && recording)
            setRecording (false);
        playing = shouldPlay;
        playButton.setToggleState (playing, juce::dontSendNotification);
        playButton.setButtonText (playing ? "STOP" : "PLAY");
        if (playing)
        {
            if (onPlay) onPlay (clip);
            startTimerHz (30);
        }
        else
        {
            if (onStop) onStop();
            repaintAll();
        }
    }

    bool isRecording() const   { return recording; }
    bool wantsClick() const    { return recording; }   // the loop clicks on the beat while recording

    void setRecording (bool shouldRecord)
    {
        if (shouldRecord == recording)
            return;
        if (shouldRecord)
        {
            recordBefore = clip;
            for (auto& n : clip.notes)
                n.selected = false;
            held.clear();
            pedalDown = false;
            recordedCount = 0;
            lastPosition = -1;
            recordedSinceUpdate = false;
            std::vector<NoteClip::Played> stale;
            if (takePlayed)
                takePlayed (stale);   // nothing from before counts
            recording = true;
            if (onRecord)
                onRecord (true);
            lengthBox.setEnabled (false);
            if (playing)
            {
                if (onPlay) onPlay (clip);   // now with the click
            }
            else
            {
                setPlaying (true);
            }
            setStatus ("Recording: play on your keyboard - the loop goes round until you press REC again");
        }
        else
        {
            pollRecording();
            // Keys still held end where the loop is now.
            const double spb = samplesPerBeat ? samplesPerBeat() : 0.0;
            if (spb > 0.0)
            {
                const auto loopLength = (juce::int64) std::llround (totalBeats() * spb);
                const juce::int64 now = playPosition ? playPosition() : -1;
                for (const auto& [note, h] : std::map<int, Held> (held))
                {
                    const auto from = h.at % juce::jmax ((juce::int64) 1, loopLength);
                    const auto to = now > from ? now : loopLength;
                    finish (note, h.at + (to - from), spb, loopLength);
                }
            }
            held.clear();
            recording = false;
            if (onRecord)
                onRecord (false);
            lengthBox.setEnabled (true);
            if (recordedCount > 0)
            {
                pushUndo (recordBefore);
                commit();
                updateEnvelopeControls();
                setStatus ("Recorded " + juce::String (recordedCount) + (recordedCount == 1 ? " note" : " notes")
                           + " - they're selected: Quantize lines them up, Ctrl+Z takes them out");
            }
            else
            {
                if (playing && onPlay) onPlay (clip);   // without the click
                setStatus ("Nothing was played - is the keyboard set to play this instrument? (its menu > Play from)");
            }
        }
        recordButton.setToggleState (recording, juce::dontSendNotification);
        repaintAll();
    }

    // What the keyboards played since last time, made into notes (the timer calls it while recording).
    void pollRecording()
    {
        if (! recording || ! takePlayed)
            return;
        std::vector<NoteClip::Played> events;
        takePlayed (events);
        const double spb = samplesPerBeat ? samplesPerBeat() : 0.0;
        if (spb <= 0.0)
            return;
        const auto loopLength = (juce::int64) std::llround (totalBeats() * spb);
        for (const auto& e : events)
        {
            if (e.note < 0)   // the sustain pedal: notes let go while it's down end when it comes up
            {
                pedalDown = e.velocity >= 64;
                if (! pedalDown)
                    for (const auto& [note, h] : std::map<int, Held> (held))
                        if (h.released)
                            finish (note, e.at, spb, loopLength);
                continue;
            }
            if (e.velocity > 0)
            {
                if (held.count (e.note) > 0)
                    finish (e.note, e.at, spb, loopLength);   // struck again while the pedal held it
                held[e.note] = { e.at, e.velocity, false };
            }
            else if (auto it = held.find (e.note); it != held.end())
            {
                if (pedalDown)
                    it->second.released = true;
                else
                    finish (e.note, e.at, spb, loopLength);
            }
        }
        // Once round the loop, the notes just played are heard in it too.
        const int position = playPosition ? playPosition() : -1;
        if (position >= 0 && position < lastPosition && recordedSinceUpdate)
        {
            recordedSinceUpdate = false;
            clip.tidy (beatsPerBar);
            if (onPlay) onPlay (clip);
        }
        lastPosition = position;
    }

    // Lights up the keys the instrument is playing now (the timer calls it).
    void pollSounding()
    {
        if (! soundingNotes)
            return;
        const auto now = soundingNotes();
        const auto changed = now ^ lit;
        if (changed.none())
            return;
        lit = now;
        for (int pitch = 0; pitch < 128; ++pitch)
            if (changed[(size_t) pitch])
                grid.repaint (0, (127 - pitch) * rowHeight, grid.getWidth(), rowHeight);
    }
    bool isLit (int pitch) const   { return juce::isPositiveAndBelow (pitch, 128) && lit[(size_t) pitch]; }

    // The vertical scroll: these pitches in the middle (the notes', or around middle C).
    void centreOnNotes()
    {
        int low = 127, high = 0;
        for (const auto& n : clip.notes)
        {
            low = juce::jmin (low, n.pitch);
            high = juce::jmax (high, n.pitch);
        }
        const int middle = clip.notes.empty() ? 62 : (low + high) / 2;
        viewport.setViewPosition (0, juce::jlimit (0, juce::jmax (0, grid.getHeight() - viewport.getHeight()),
                                                   (127 - middle) * rowHeight - viewport.getHeight() / 2));
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);
        g.setColour (Theme::panelEdge);
        g.drawHorizontalLine (toolbarHeight + envelopeHeight - 1, 0.0f, (float) getWidth());
    }

    void resized() override
    {
        auto area = getLocalBounds();
        auto bar = area.removeFromTop (toolbarHeight).reduced (8, 5);
        lengthBox.setBounds (bar.removeFromLeft (96));
        bar.removeFromLeft (6);
        snapBox.setBounds (bar.removeFromLeft (120));
        bar.removeFromLeft (10);
        playButton.setBounds (bar.removeFromLeft (80));
        bar.removeFromLeft (6);
        recordButton.setBounds (bar.removeFromLeft (70));
        bar.removeFromLeft (10);
        quantizeButton.setBounds (bar.removeFromLeft (84));
        bar.removeFromLeft (10);
        loopButton.setBounds (bar.removeFromLeft (70));
        bar.removeFromLeft (10);
        makeButton.setBounds (bar.removeFromRight (130));
        bar.removeFromRight (10);
        status.setBounds (bar);

        auto env = area.removeFromTop (envelopeHeight).reduced (8, 5);
        envelopeLabel.setBounds (env.removeFromLeft (160));
        plainButton.setBounds (env.removeFromRight (64));
        env.removeFromRight (8);
        // The four share what's left; Release gets a little more, for "instrument's".
        const int each = (env.getWidth() - 30) / 4;
        for (auto* s : { &attack, &decay, &sustain, &release })
        {
            s->label.setBounds (env.removeFromLeft (56));
            s->slider.setBounds (env.removeFromLeft (each - 64 + (s == &release ? 30 : 0)));
            env.removeFromLeft (8);
        }

        auto laneArea = area.removeFromBottom (laneHeight);
        auto laneHeader = area.removeFromBottom (laneHeaderHeight).reduced (0, 2);
        auto velocityArea = area.removeFromBottom (velocityHeight);
        viewport.setBounds (area);
        const int gridWidth = area.getWidth() - viewport.getScrollBarThickness();
        grid.setSize (gridWidth, 128 * rowHeight);
        velocity.setBounds (velocityArea.withWidth (gridWidth));
        laneHeader.removeFromLeft (keysWidth);
        controllerBox.setBounds (laneHeader.removeFromLeft (200));
        laneHeader.removeFromLeft (10);
        laneHint.setBounds (laneHeader.withWidth (400));
        lane.setBounds (laneArea.withWidth (gridWidth));
        if (! centredOnce && getHeight() > 0)
        {
            centredOnce = true;
            centreOnNotes();
        }
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        const auto mods = key.getModifiers();
        const int code = key.getKeyCode();
        if (code == juce::KeyPress::spaceKey)                                        { setPlaying (! playing); return true; }
        if ((code == 'R' || code == 'r') && ! mods.isCommandDown())                   { setRecording (! recording); return true; }
        if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { deleteSelected(); return true; }
        if (mods.isCommandDown() && (code == 'A' || code == 'a'))                     { selectAll (true); return true; }
        if (mods.isCommandDown() && (code == 'Z' || code == 'z'))                     { mods.isShiftDown() ? redo() : undo(); return true; }
        if (mods.isCommandDown() && (code == 'Y' || code == 'y'))                     { redo(); return true; }
        if (mods.isCommandDown() && (code == 'D' || code == 'd'))                     { duplicateSelected(); return true; }
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)
        {
            const int by = (code == juce::KeyPress::upKey ? 1 : -1) * (mods.isShiftDown() ? 12 : 1);
            nudge (0.0, by);
            return true;
        }
        if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey)
        {
            nudge ((code == juce::KeyPress::rightKey ? 1.0 : -1.0) * juce::jmax (snapBeats(), 1.0 / 16.0), 0);
            return true;
        }
        return false;
    }

    //==============================================================================
    // For the self-test: a click or drag on the grid, by beat and pitch.
    void clickAt (double beat, int pitch, const juce::ModifierKeys& mods = {})
    {
        const auto p = grid.pointFor (beat, pitch);
        grid.press (p, mods);
        grid.release();
    }
    void dragOnGrid (juce::Point<int> from, juce::Point<int> to, const juce::ModifierKeys& mods = {})
    {
        grid.press (from, mods);
        grid.dragTo (to);
        grid.release();
    }
    juce::Point<int> gridPointFor (double beat, int pitch) const   { return grid.pointFor (beat, pitch); }
    void setSnap (int id)                                          { snapBox.setSelectedId (id, juce::sendNotificationSync); }
    void quantizeSelected()                                        { quantize(); }
    void setEnvelope (double attackMs, double decayMs, double sustainPercent, double releaseMs)
    {
        attack.slider.setValue (attackMs, juce::sendNotificationSync);
        decay.slider.setValue (decayMs, juce::sendNotificationSync);
        sustain.slider.setValue (sustainPercent, juce::sendNotificationSync);
        release.slider.setValue (releaseMs < 0.0 ? releaseOwn : releaseMs, juce::sendNotificationSync);
    }
    void drawLane (const std::vector<juce::Point<int>>& path)
    {
        if (path.empty())
            return;
        lane.press (path.front());
        for (size_t i = 1; i < path.size(); ++i)
            lane.dragTo (path[i]);
        lane.release();
    }
    void setVelocityAt (double beat, int value)
    {
        const auto x = grid.xFor (beat);
        velocity.press ({ x, velocity.yFor (value) });
        velocity.release();
    }
    void selectAll (bool select)
    {
        for (auto& n : clip.notes)
            n.selected = select;
        selectionChanged();
    }
    void undo()
    {
        if (undoStack.empty())
            return;
        redoStack.push_back (clip);
        clip = undoStack.back();
        undoStack.pop_back();
        afterUndo();
    }
    void redo()
    {
        if (redoStack.empty())
            return;
        undoStack.push_back (clip);
        clip = redoStack.back();
        redoStack.pop_back();
        afterUndo();
    }

private:
    static constexpr double releaseOwn = 4000.0;

    NoteClip clip;
    int beatsPerBar, beatUnit;
    double bpm;
    bool playing = false, centredOnce = false;
    std::vector<NoteClip> undoStack, redoStack;
    NoteClip::Note newNote;               // what a new note starts as: its length and envelope

    // Recording from the keyboard: keys down now, by note, from where in the loop they started.
    struct Held { juce::int64 at = 0; int velocity = 100; bool released = false; };
    bool recording = false, pedalDown = false, recordedSinceUpdate = false;
    std::map<int, Held> held;
    std::bitset<128> lit;   // keys the instrument is playing now
    NoteClip recordBefore;
    int recordedCount = 0, lastPosition = -1;

    void finish (int note, juce::int64 at, double spb, juce::int64 loopLength)
    {
        const auto it = held.find (note);
        if (it == held.end())
            return;
        auto n = newNote;   // the envelope new notes get
        n.pitch = note;
        n.start = (double) (it->second.at % juce::jmax ((juce::int64) 1, loopLength)) / spb;
        n.length = juce::jmax (1.0 / 64.0, (double) (at - it->second.at) / spb);
        n.velocity = juce::jlimit (1, 127, it->second.velocity);
        n.selected = true;
        held.erase (it);
        if (n.start < totalBeats())
        {
            clip.notes.push_back (n);
            ++recordedCount;
            recordedSinceUpdate = true;
        }
    }

    void quantize()
    {
        if (snapBeats() <= 0.0)
        {
            setStatus ("Pick a Snap first: Quantize moves notes to its lines");
            return;
        }
        const auto before = clip;
        bool moved = false;
        forEachTarget ([&] (NoteClip::Note& n)
        {
            const double to = juce::jlimit (0.0, totalBeats() - gridStep(), snapNearest (n.start));
            moved = moved || to != n.start;
            n.start = to;
        });
        if (! moved)
            return;
        pushUndo (before);
        commit();
    }
    bool sliderDragging = false;
    NoteClip sliderBefore;

    juce::ComboBox lengthBox, snapBox, controllerBox;
    juce::TextButton playButton { "PLAY" }, makeButton { "MAKE SAMPLE" }, plainButton { "Plain" },
                     recordButton { "REC" }, quantizeButton { "Quantize" };
    juce::ToggleButton loopButton { "Loop" };
    juce::Label status, envelopeLabel, laneHint;

    struct LabelledSlider { juce::Label label; juce::Slider slider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight }; };
    LabelledSlider attack, decay, sustain, release;

    static const std::vector<std::pair<juce::String, double>>& snaps()
    {
        // In whole notes; 0 = off (1/64 beat).
        static const std::vector<std::pair<juce::String, double>> list {
            { "Snap: 1/4", 0.25 }, { "Snap: 1/8", 0.125 }, { "Snap: 1/16", 0.0625 }, { "Snap: 1/32", 0.03125 },
            { "Snap: 1/8 triplet", 1.0 / 12.0 }, { "Snap: 1/16 triplet", 1.0 / 24.0 }, { "Snap: off", 0.0 }
        };
        return list;
    }
    double snapBeats() const
    {
        const auto& list = snaps();
        const int i = juce::jlimit (0, (int) list.size() - 1, snapBox.getSelectedId() - 1);
        return list[(size_t) i].second * beatUnit;   // a whole note is 'beatUnit' beats (4 in 4/4, 8 in 6/8)
    }
    double gridStep() const   { const double s = snapBeats(); return s > 0.0 ? s : 1.0 / 64.0; }
    double snapDown (double beat) const   { const double s = gridStep(); return std::floor (beat / s + 1.0e-6) * s; }
    double snapNearest (double beat) const   { const double s = gridStep(); return std::round (beat / s) * s; }
    double totalBeats() const   { return clip.lengthBeats (beatsPerBar); }

    juce::String hint() const
    {
        return "Click to add a note, drag it to move, drag its end to lengthen, right-click to delete";
    }

    void setUpSlider (LabelledSlider& s, const juce::String& name, double low, double high, double value, const juce::String& suffix)
    {
        s.label.setText (name, juce::dontSendNotification);
        s.label.setColour (juce::Label::textColourId, Theme::text);
        s.label.setFont (juce::FontOptions (13.0f));
        s.label.setJustificationType (juce::Justification::centredRight);
        s.slider.setRange (low, high, 1.0);
        s.slider.setValue (value, juce::dontSendNotification);
        s.slider.setTextValueSuffix (suffix);
        s.slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 78, 22);
        s.slider.setWantsKeyboardFocus (false);
        s.slider.onDragStart = [this] { sliderDragging = true; sliderBefore = clip; };
        s.slider.onDragEnd = [this]
        {
            sliderDragging = false;
            pushUndo (sliderBefore);
            commit();
        };
        s.slider.onValueChange = [this]
        {
            if (updatingControls)
                return;
            const auto before = clip;
            applyEnvelope();
            if (! sliderDragging)
            {
                pushUndo (before);
                commit();
            }
        };
    }
    bool updatingControls = false;

    // The notes an envelope or "Plain" changes: the selected ones, or all when none are.
    template <typename Fn>
    void forEachTarget (Fn&& fn)
    {
        const bool any = std::any_of (clip.notes.begin(), clip.notes.end(), [] (const NoteClip::Note& n) { return n.selected; });
        for (auto& n : clip.notes)
            if (n.selected || ! any)
                fn (n);
    }
    void applyEnvelope()
    {
        const float a = (float) attack.slider.getValue(), d = (float) decay.slider.getValue(), s = (float) sustain.slider.getValue() / 100.0f;
        const float r = release.slider.getValue() >= releaseOwn ? -1.0f : (float) release.slider.getValue();
        forEachTarget ([&] (NoteClip::Note& n) { n.attackMs = a; n.decayMs = d; n.sustain = s; n.releaseMs = r; });
        if (! std::any_of (clip.notes.begin(), clip.notes.end(), [] (const NoteClip::Note& n) { return n.selected; }))
        {
            newNote.attackMs = a; newNote.decayMs = d; newNote.sustain = s; newNote.releaseMs = r;
        }
        repaintAll();
    }
    void updateEnvelopeControls()
    {
        int count = 0;
        const NoteClip::Note* first = nullptr;
        for (const auto& n : clip.notes)
            if (n.selected)
            {
                ++count;
                if (first == nullptr)
                    first = &n;
            }
        const auto& shown = first != nullptr ? *first : (! clip.notes.empty() ? clip.notes.front() : newNote);
        envelopeLabel.setText (count > 0 ? "Envelope: " + juce::String (count) + (count == 1 ? " selected note" : " selected notes")
                                         : juce::String ("Envelope: every note"), juce::dontSendNotification);
        const juce::ScopedValueSetter<bool> busy (updatingControls, true);
        attack.slider.setValue (shown.attackMs, juce::dontSendNotification);
        decay.slider.setValue (shown.decayMs, juce::dontSendNotification);
        sustain.slider.setValue (shown.sustain * 100.0, juce::dontSendNotification);
        release.slider.setValue (shown.releaseMs < 0.0f ? releaseOwn : shown.releaseMs, juce::dontSendNotification);
    }
    void selectionChanged()
    {
        updateEnvelopeControls();
        repaintAll();
    }

    void pushUndo (const NoteClip& before)
    {
        undoStack.push_back (before);
        if (undoStack.size() > 200)
            undoStack.erase (undoStack.begin());
        redoStack.clear();
    }
    void afterUndo()
    {
        lengthBox.setSelectedId (clip.bars, juce::dontSendNotification);
        loopButton.setToggleState (clip.loop, juce::dontSendNotification);
        controllerBox.setSelectedId (clip.controller + 2, juce::dontSendNotification);
        commit();
        updateEnvelopeControls();
        resized();
    }
    // After an edit: tidy, keep it, and play the new version.
    void commit()
    {
        clip.tidy (beatsPerBar);
        if (onChange)
            onChange (clip);
        if (playing && onPlay)
            onPlay (clip);
        repaintAll();
    }
    void repaintAll()
    {
        grid.repaint();
        velocity.repaint();
        lane.repaint();
    }

    void deleteSelected()
    {
        const auto before = clip;
        const auto old = clip.notes.size();
        clip.notes.erase (std::remove_if (clip.notes.begin(), clip.notes.end(), [] (const NoteClip::Note& n) { return n.selected; }),
                          clip.notes.end());
        if (clip.notes.size() == old)
            return;
        pushUndo (before);
        commit();
        updateEnvelopeControls();
    }
    void duplicateSelected()
    {
        double from = 1.0e9, to = 0.0;
        std::vector<NoteClip::Note> copies;
        for (const auto& n : clip.notes)
            if (n.selected)
            {
                from = juce::jmin (from, n.start);
                to = juce::jmax (to, n.end());
                copies.push_back (n);
            }
        if (copies.empty())
            return;
        // Straight after the selection, on the grid.
        const double shift = juce::jmax (gridStep(), std::ceil ((to - from) / gridStep() - 1.0e-6) * gridStep());
        const auto before = clip;
        for (auto& n : clip.notes)
            n.selected = false;
        for (auto n : copies)
        {
            n.start += shift;
            n.selected = true;
            if (n.start < totalBeats())
                clip.notes.push_back (n);
        }
        pushUndo (before);
        commit();
        updateEnvelopeControls();
    }
    void nudge (double beats, int semitones)
    {
        const auto before = clip;
        bool any = false;
        for (const auto& n : clip.notes)
            any = any || n.selected;
        if (! any)
            return;
        for (const auto& n : clip.notes)
            if (n.selected && (n.start + beats < 0.0 || n.start + beats >= totalBeats() || n.pitch + semitones < 0 || n.pitch + semitones > 127))
                return;
        for (auto& n : clip.notes)
            if (n.selected)
            {
                n.start += beats;
                n.pitch += semitones;
            }
        pushUndo (before);
        commit();
    }

    //==============================================================================
    // Where beats and pitches are on screen (shared by the grid and the lanes below it).
    double pixelsPerBeat (int width) const   { return (width - keysWidth) / juce::jmax (1.0, totalBeats()); }

    void drawBeatLines (juce::Graphics& g, int width, int top, int height) const
    {
        const double ppb = pixelsPerBeat (width);
        const double step = gridStep();
        if (step * ppb >= 6.0)
            for (double b = 0.0; b < totalBeats() - 1.0e-6; b += step)
            {
                g.setColour (Theme::panelEdge.withAlpha (0.35f));
                g.drawVerticalLine (keysWidth + (int) std::round (b * ppb), (float) top, (float) (top + height));
            }
        for (int b = 0; b <= (int) std::round (totalBeats()); ++b)
        {
            const bool barLine = b % beatsPerBar == 0;
            g.setColour (barLine ? Theme::textDim.withAlpha (0.6f) : Theme::panelEdge.withAlpha (0.9f));
            g.drawVerticalLine (keysWidth + (int) std::round (b * ppb), (float) top, (float) (top + height));
        }
    }
    void drawPlayhead (juce::Graphics& g, int width, int height) const
    {
        if (! playing || ! playPosition || ! samplesPerBeat)
            return;
        const int pos = playPosition();
        const double spb = samplesPerBeat();
        if (pos < 0 || spb <= 0.0)
            return;
        const int x = keysWidth + (int) std::round (pos / spb * pixelsPerBeat (width));
        g.setColour (Theme::accent);
        g.fillRect (x - 1, 0, 2, height);
    }
    juce::Colour noteColour (const NoteClip::Note& n) const
    {
        // Louder notes are brighter.
        return Theme::accent.withMultipliedBrightness (0.45f + 0.55f * (float) n.velocity / 127.0f);
    }

    //==============================================================================
    struct Grid : juce::Component
    {
        explicit Grid (PianoRoll& o) : owner (o) { setWantsKeyboardFocus (false); }
        PianoRoll& owner;

        enum class Drag { none, create, move, resize, select, erase, keys } drag = Drag::none;
        juce::Point<int> downAt, lastAt;
        int hitIndex = -1, auditioning = -1;
        NoteClip before;
        bool changed = false;
        struct Original { double start, length; int pitch; };
        std::vector<Original> originals;
        juce::Rectangle<int> band;

        double ppb() const                     { return owner.pixelsPerBeat (getWidth()); }
        int xFor (double beat) const           { return keysWidth + (int) std::round (beat * ppb()); }
        double beatAt (int x) const            { return (x - keysWidth) / ppb(); }
        int pitchAt (int y) const              { return juce::jlimit (0, 127, 127 - y / rowHeight); }
        juce::Point<int> pointFor (double beat, int pitch) const   { return { xFor (beat) + 2, (127 - pitch) * rowHeight + rowHeight / 2 }; }
        juce::Rectangle<int> rectFor (const NoteClip::Note& n) const
        {
            const int x = xFor (n.start);
            return { x, (127 - n.pitch) * rowHeight, juce::jmax (4, xFor (n.end()) - x), rowHeight - 1 };
        }
        int noteAt (juce::Point<int> p) const
        {
            for (int i = (int) owner.clip.notes.size(); --i >= 0;)
                if (rectFor (owner.clip.notes[(size_t) i]).contains (p))
                    return i;
            return -1;
        }
        static bool isBlack (int pitch)   { const int k = pitch % 12; return k == 1 || k == 3 || k == 6 || k == 8 || k == 10; }

        void audition (int pitch, int velocity)
        {
            if (auditioning >= 0 && owner.onAudition)
                owner.onAudition (auditioning, 0);
            auditioning = velocity > 0 ? pitch : -1;
            if (velocity > 0 && owner.onAudition && ! owner.playing)
                owner.onAudition (pitch, velocity);
        }

        void paint (juce::Graphics& g) override
        {
            const auto clipBox = g.getClipBounds();
            const int firstRow = juce::jmax (0, clipBox.getY() / rowHeight), lastRow = juce::jmin (127, clipBox.getBottom() / rowHeight);
            g.fillAll (Theme::background);
            for (int row = firstRow; row <= lastRow; ++row)
            {
                const int pitch = 127 - row;
                const int y = row * rowHeight;
                const bool black = isBlack (pitch), keyLit = owner.isLit (pitch);
                g.setColour (black ? Theme::background.darker (0.25f) : Theme::background.brighter (0.04f));
                g.fillRect (keysWidth, y, getWidth() - keysWidth, rowHeight);
                if (keyLit)   // being played: its row lights faintly too, to see where it goes
                {
                    g.setColour (Theme::accent.withAlpha (0.14f));
                    g.fillRect (keysWidth, y, getWidth() - keysWidth, rowHeight);
                }
                if (pitch % 12 == 0)
                {
                    g.setColour (Theme::panelEdge);
                    g.drawHorizontalLine (y + rowHeight - 1, (float) keysWidth, (float) getWidth());
                }
                // The keyboard, with every key's name (C bold) and the keys being played lit up.
                const int keyWidth = black ? keysWidth - 18 : keysWidth;
                g.setColour (keyLit ? (black ? Theme::accent.darker (0.35f) : Theme::accent)
                                 : (black ? juce::Colour (0xff1a1a1a) : juce::Colour (0xffd8d8d8)));
                g.fillRect (0, y, keyWidth, rowHeight - (black ? 0 : 1));
                const bool isC = pitch % 12 == 0;
                g.setColour (keyLit ? juce::Colour (0xff101010)
                                 : black ? juce::Colour (0xff9a9a9a) : juce::Colour (isC ? 0xff303030 : 0xff6a6a6a));
                g.setFont (juce::FontOptions (isC ? 10.0f : 9.0f, isC ? juce::Font::bold : juce::Font::plain));
                g.drawText (noteName (pitch), 0, y, keyWidth - 4, rowHeight, juce::Justification::centredRight, false);
            }
            owner.drawBeatLines (g, getWidth(), clipBox.getY(), clipBox.getHeight());

            // Where the loop is, in beats (or -1): the notes it's playing now light up.
            double nowBeat = -1.0;
            if (owner.playing && owner.playPosition && owner.samplesPerBeat)
                if (const int position = owner.playPosition(); position >= 0)
                    if (const double spb = owner.samplesPerBeat(); spb > 0.0)
                        nowBeat = position / spb;

            for (const auto& n : owner.clip.notes)
            {
                const auto r = rectFor (n);
                if (! r.intersects (clipBox))
                    continue;
                const bool sounding = nowBeat >= n.start && nowBeat < n.end();
                g.setColour (sounding ? owner.noteColour (n).brighter (0.7f) : owner.noteColour (n));
                g.fillRoundedRectangle (r.toFloat(), 3.0f);
                if (n.hasEnvelope())
                    drawEnvelope (g, n, r);
                g.setColour (n.selected ? juce::Colours::white : juce::Colours::black.withAlpha (0.5f));
                g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 3.0f, n.selected ? 1.5f : 1.0f);
                if (r.getWidth() > 22)
                {
                    g.setColour (Theme::background.withAlpha (0.85f));
                    g.setFont (juce::FontOptions (10.0f));
                    g.drawText (noteName (n.pitch), r.reduced (3, 0), juce::Justification::centredLeft, false);
                }
            }
            // Keys held while recording, growing to where the loop is now.
            if (owner.recording && owner.samplesPerBeat && owner.playPosition)
                if (const double spb = owner.samplesPerBeat(); spb > 0.0)
                {
                    const auto loopLength = (juce::int64) std::llround (owner.totalBeats() * spb);
                    const auto now = (juce::int64) owner.playPosition();
                    for (const auto& [note, h] : owner.held)
                    {
                        const auto from = h.at % juce::jmax ((juce::int64) 1, loopLength);
                        const double startBeat = from / spb, endBeat = (now > from ? now : loopLength) / spb;
                        const int x = xFor (startBeat);
                        const juce::Rectangle<int> r (x, (127 - note) * rowHeight, juce::jmax (4, xFor (endBeat) - x), rowHeight - 1);
                        g.setColour (Theme::danger.withAlpha (0.85f));
                        g.fillRoundedRectangle (r.toFloat(), 3.0f);
                    }
                }
            if (! band.isEmpty())
            {
                g.setColour (Theme::text.withAlpha (0.15f));
                g.fillRect (band);
                g.setColour (Theme::text.withAlpha (0.6f));
                g.drawRect (band);
            }
            owner.drawPlayhead (g, getWidth(), getHeight());
        }

        // The note's volume shape, as a line over it (and its fade after it ends).
        void drawEnvelope (juce::Graphics& g, const NoteClip::Note& n, juce::Rectangle<int> r) const
        {
            const double msPerBeat = 60000.0 / juce::jmax (1.0, owner.bpm);
            const double pxPerMs = ppb() / msPerBeat;
            const double held = n.length * msPerBeat;
            const double releaseMs = n.releaseMs >= 0.0f ? n.releaseMs : 0.0;
            juce::Path p;
            const float top = (float) r.getY() + 2.0f, height = (float) r.getHeight() - 4.0f;
            const int steps = 40;
            for (int i = 0; i <= steps; ++i)
            {
                const double ms = (held + releaseMs) * i / steps;
                const float level = NoteClip::envelopeAt (n, 1000.0, held, ms);   // a "sample rate" of 1000: samples are ms
                const float x = (float) (r.getX() + ms * pxPerMs), y = top + height * (1.0f - level);
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            g.setColour (Theme::background.withAlpha (0.8f));
            g.strokePath (p, juce::PathStrokeType (1.4f));
        }
        static juce::String noteName (int pitch)   { return juce::String (PadNames[pitch % 12]) + juce::String (pitch / 12 - 1); }
        static inline const char* const PadNames[12] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };

        void mouseDown (const juce::MouseEvent& e) override   { owner.grabKeyboardFocus(); press (e.getPosition(), e.mods); }
        void mouseDrag (const juce::MouseEvent& e) override   { dragTo (e.getPosition()); }
        void mouseUp (const juce::MouseEvent&) override       { release(); }
        void mouseMove (const juce::MouseEvent& e) override
        {
            const int i = noteAt (e.getPosition());
            setMouseCursor (i >= 0 && e.x >= rectFor (owner.clip.notes[(size_t) i]).getRight() - 6 ? juce::MouseCursor::LeftRightResizeCursor
                          : i >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        }
        void mouseDoubleClick (const juce::MouseEvent& e) override
        {
            if (const int i = noteAt (e.getPosition()); i >= 0 && e.x >= keysWidth)
            {
                const auto old = owner.clip;
                owner.clip.notes.erase (owner.clip.notes.begin() + i);
                owner.pushUndo (old);
                owner.commit();
                owner.updateEnvelopeControls();
            }
        }

        void press (juce::Point<int> p, const juce::ModifierKeys& mods)
        {
            downAt = lastAt = p;
            before = owner.clip;
            changed = false;
            band = {};
            auto& notes = owner.clip.notes;

            if (p.x < keysWidth)
            {
                drag = Drag::keys;
                audition (pitchAt (p.y), 100);
                return;
            }
            if (mods.isPopupMenu())
            {
                drag = Drag::erase;
                eraseAt (p);
                return;
            }
            hitIndex = noteAt (p);
            if (hitIndex >= 0)
            {
                auto& hit = notes[(size_t) hitIndex];
                if (mods.isShiftDown())
                {
                    hit.selected = ! hit.selected;
                    drag = Drag::none;
                    owner.selectionChanged();
                    return;
                }
                if (! hit.selected)
                {
                    for (auto& n : notes)
                        n.selected = false;
                    hit.selected = true;
                    owner.selectionChanged();
                }
                originals.clear();
                for (const auto& n : notes)
                    originals.push_back ({ n.start, n.length, n.pitch });
                drag = p.x >= rectFor (hit).getRight() - 6 ? Drag::resize : Drag::move;
                if (drag == Drag::move)
                    audition (hit.pitch, hit.velocity);
                return;
            }
            if (mods.isShiftDown() || mods.isCommandDown())
            {
                drag = Drag::select;
                return;
            }
            // A new note, from the grid line at or before the click.
            for (auto& n : notes)
                n.selected = false;
            const double start = owner.snapDown (beatAt (p.x));
            if (start < 0.0 || start >= owner.totalBeats())
            {
                drag = Drag::none;
                owner.selectionChanged();
                return;
            }
            auto n = owner.newNote;
            n.pitch = pitchAt (p.y);
            n.start = start;
            n.length = juce::jmin (juce::jmax (owner.gridStep(), n.length), owner.totalBeats() - start);
            n.selected = true;
            notes.push_back (n);
            hitIndex = (int) notes.size() - 1;
            changed = true;
            drag = Drag::create;
            audition (n.pitch, n.velocity);
            owner.selectionChanged();
        }

        void dragTo (juce::Point<int> p)
        {
            auto& notes = owner.clip.notes;
            const auto from = lastAt;
            lastAt = p;
            switch (drag)
            {
                case Drag::keys:
                    if (pitchAt (p.y) != auditioning)
                        audition (pitchAt (p.y), 100);
                    return;
                case Drag::erase:
                    for (int i = 0; i <= 8; ++i)
                        eraseAt (from + (p - from) * i / 8);
                    return;
                case Drag::select:
                {
                    band = juce::Rectangle<int>::leftTopRightBottom (juce::jmin (downAt.x, p.x), juce::jmin (downAt.y, p.y),
                                                                     juce::jmax (downAt.x, p.x), juce::jmax (downAt.y, p.y));
                    for (auto& n : notes)
                        n.selected = rectFor (n).intersects (band);
                    owner.selectionChanged();
                    return;
                }
                case Drag::create:
                {
                    if (! juce::isPositiveAndBelow (hitIndex, (int) notes.size()))
                        return;
                    auto& n = notes[(size_t) hitIndex];
                    const double end = std::ceil (beatAt (p.x) / owner.gridStep() - 1.0e-6) * owner.gridStep();
                    n.length = juce::jlimit (owner.gridStep(), owner.totalBeats() - n.start, end - n.start);
                    repaint();
                    owner.velocity.repaint();
                    return;
                }
                case Drag::move:
                {
                    if (! juce::isPositiveAndBelow (hitIndex, (int) notes.size()) || originals.size() != notes.size())
                        return;
                    double beats = owner.snapNearest (beatAt (p.x) - beatAt (downAt.x));
                    int semitones = pitchAt (p.y) - pitchAt (downAt.y);
                    // Everything selected stays on the clip and the keyboard.
                    for (size_t i = 0; i < notes.size(); ++i)
                        if (notes[i].selected)
                        {
                            beats = juce::jmax (beats, -originals[i].start);
                            beats = juce::jmin (beats, owner.totalBeats() - owner.gridStep() * 0.5 - originals[i].start);
                            semitones = juce::jlimit (-originals[i].pitch, 127 - originals[i].pitch, semitones);
                        }
                    for (size_t i = 0; i < notes.size(); ++i)
                        if (notes[i].selected)
                        {
                            notes[i].start = originals[i].start + beats;
                            notes[i].pitch = originals[i].pitch + semitones;
                        }
                    changed = changed || beats != 0.0 || semitones != 0;
                    if (notes[(size_t) hitIndex].pitch != auditioning && auditioning >= 0)
                        audition (notes[(size_t) hitIndex].pitch, notes[(size_t) hitIndex].velocity);
                    owner.repaintAll();
                    return;
                }
                case Drag::resize:
                {
                    if (! juce::isPositiveAndBelow (hitIndex, (int) notes.size()) || originals.size() != notes.size())
                        return;
                    const double by = owner.snapNearest (beatAt (p.x) - beatAt (downAt.x));
                    for (size_t i = 0; i < notes.size(); ++i)
                        if (notes[i].selected)
                            notes[i].length = juce::jlimit (owner.gridStep(), owner.totalBeats() - notes[i].start, originals[i].length + by);
                    changed = changed || by != 0.0;
                    owner.repaintAll();
                    return;
                }
                case Drag::none:
                    return;
            }
        }

        void release()
        {
            audition (-1, 0);
            if ((drag == Drag::create || drag == Drag::resize) && juce::isPositiveAndBelow (hitIndex, (int) owner.clip.notes.size()))
                owner.newNote.length = owner.clip.notes[(size_t) hitIndex].length;   // the next note is as long
            if (changed)
            {
                owner.pushUndo (before);
                owner.commit();
                owner.updateEnvelopeControls();
            }
            drag = Drag::none;
            band = {};
            repaint();
        }

        void eraseAt (juce::Point<int> p)
        {
            if (const int i = noteAt (p); i >= 0)
            {
                owner.clip.notes.erase (owner.clip.notes.begin() + i);
                changed = true;
                owner.repaintAll();
            }
        }
    };

    //==============================================================================
    // Each note's velocity, as a stem at its start: drag up and down (or across) to set them.
    struct VelocityLane : juce::Component
    {
        explicit VelocityLane (PianoRoll& o) : owner (o) {}
        PianoRoll& owner;
        NoteClip before;
        bool changed = false;
        int lastX = 0;

        int yFor (int velocity) const   { return 6 + (int) std::round ((getHeight() - 12) * (1.0 - velocity / 127.0)); }
        int velocityAt (int y) const    { return juce::jlimit (1, 127, (int) std::round (127.0 * (1.0 - (y - 6) / (double) juce::jmax (1, getHeight() - 12)))); }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (Theme::background.darker (0.15f));
            owner.drawBeatLines (g, getWidth(), 0, getHeight());
            g.setColour (Theme::panel);
            g.fillRect (0, 0, keysWidth, getHeight());
            g.setColour (Theme::textDim);
            g.setFont (Theme::heading (10.0f, 0.15f));
            g.drawText ("VELOCITY", 0, 0, keysWidth - 4, getHeight(), juce::Justification::centredRight, false);
            for (const auto& n : owner.clip.notes)
            {
                const int x = owner.grid.xFor (n.start), y = yFor (n.velocity);
                g.setColour (n.selected ? juce::Colours::white : owner.noteColour (n));
                g.fillRect (x, y, 3, getHeight() - y);
                g.fillEllipse ((float) x - 2.5f, (float) y - 3.0f, 8.0f, 6.0f);
            }
            g.setColour (Theme::panelEdge);
            g.drawHorizontalLine (0, 0.0f, (float) getWidth());
        }
        void mouseDown (const juce::MouseEvent& e) override   { press (e.getPosition()); }
        void mouseDrag (const juce::MouseEvent& e) override   { dragTo (e.getPosition()); }
        void mouseUp (const juce::MouseEvent&) override       { release(); }

        void press (juce::Point<int> p)
        {
            before = owner.clip;
            changed = false;
            lastX = p.x;
            setAt (p.x - 4, p.x + 4, p.y);
        }
        void dragTo (juce::Point<int> p)
        {
            setAt (juce::jmin (lastX, p.x) - 4, juce::jmax (lastX, p.x) + 4, p.y);
            lastX = p.x;
        }
        void release()
        {
            if (changed)
            {
                owner.pushUndo (before);
                owner.commit();
            }
        }
        // Notes starting between x1 and x2 (only the selected ones, if any are).
        void setAt (int x1, int x2, int y)
        {
            const bool any = std::any_of (owner.clip.notes.begin(), owner.clip.notes.end(), [] (const NoteClip::Note& n) { return n.selected; });
            const int v = velocityAt (y);
            for (auto& n : owner.clip.notes)
                if ((n.selected || ! any) && juce::isPositiveAndBelow (owner.grid.xFor (n.start) - x1, x2 - x1 + 1) && n.velocity != v)
                {
                    n.velocity = v;
                    changed = true;
                }
            owner.repaintAll();
        }
    };

    //==============================================================================
    // The controller lane: drawn freehand, sent to the plug-in as the notes play.
    struct ControllerLane : juce::Component
    {
        explicit ControllerLane (PianoRoll& o) : owner (o) {}
        PianoRoll& owner;
        NoteClip before;
        bool changed = false;
        double lastBeat = 0.0;

        float valueAt (int y) const   { return juce::jlimit (0.0f, 1.0f, 1.0f - (y - 4) / (float) juce::jmax (1, getHeight() - 8)); }
        float yFor (float value) const   { return 4.0f + (getHeight() - 8) * (1.0f - value); }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (Theme::background.darker (0.15f));
            owner.drawBeatLines (g, getWidth(), 0, getHeight());
            g.setColour (Theme::panel);
            g.fillRect (0, 0, keysWidth, getHeight());
            g.setColour (Theme::textDim);
            g.setFont (Theme::heading (10.0f, 0.15f));
            g.drawText (owner.clip.controller == NoteClip::pitchBend ? "BEND" : "CC", 0, 0, keysWidth - 4, getHeight(),
                        juce::Justification::centredRight, false);
            if (owner.clip.controller == NoteClip::pitchBend)
            {
                g.setColour (Theme::panelEdge);
                g.drawHorizontalLine ((int) yFor (0.5f), (float) keysWidth, (float) getWidth());
            }
            if (owner.clip.controller < 0)
            {
                g.setColour (Theme::textDim);
                g.setFont (juce::FontOptions (13.0f));
                g.drawText ("Pick a controller above to draw a lane for it", getLocalBounds().withTrimmedLeft (keysWidth + 10),
                            juce::Justification::centredLeft, false);
            }
            else if (! owner.clip.lane.empty())
            {
                juce::Path line, fill;
                const double ppb = owner.pixelsPerBeat (getWidth());
                const int right = getWidth();
                for (int x = keysWidth; x <= right; x += 2)
                {
                    const float y = yFor (owner.clip.laneValueAt ((x - keysWidth) / ppb));
                    if (x == keysWidth) { line.startNewSubPath ((float) x, y); fill.startNewSubPath ((float) x, (float) getHeight()); }
                    line.lineTo ((float) x, y);
                    fill.lineTo ((float) x, y);
                }
                fill.lineTo ((float) right, (float) getHeight());
                fill.closeSubPath();
                g.setColour (Theme::warn.withAlpha (0.18f));
                g.fillPath (fill);
                g.setColour (Theme::warn);
                g.strokePath (line, juce::PathStrokeType (1.6f));
            }
            owner.drawPlayhead (g, getWidth(), getHeight());
            g.setColour (Theme::panelEdge);
            g.drawHorizontalLine (0, 0.0f, (float) getWidth());
        }
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu())
            {
                if (! owner.clip.lane.empty())
                {
                    const auto old = owner.clip;
                    owner.clip.lane.clear();
                    owner.pushUndo (old);
                    owner.commit();
                }
                return;
            }
            press (e.getPosition());
        }
        void mouseDrag (const juce::MouseEvent& e) override   { if (! e.mods.isPopupMenu()) dragTo (e.getPosition()); }
        void mouseUp (const juce::MouseEvent& e) override     { if (! e.mods.isPopupMenu()) release(); }

        double beatAt (int x) const   { return juce::jlimit (0.0, owner.totalBeats(), (x - keysWidth) / owner.pixelsPerBeat (getWidth())); }
        void press (juce::Point<int> p)
        {
            before = owner.clip;
            changed = false;
            if (owner.clip.controller < 0)
                return;
            lastBeat = beatAt (p.x);
            auto& points = owner.clip.lane;
            const double near = 1.0 / 128.0;
            points.erase (std::remove_if (points.begin(), points.end(), [&] (const NoteClip::Point& q) { return std::abs (q.beat - lastBeat) < near; }),
                          points.end());
            write (lastBeat, lastBeat, valueAt (p.y));
        }
        void dragTo (juce::Point<int> p)
        {
            if (owner.clip.controller < 0)
                return;
            const double b = beatAt (p.x);
            write (lastBeat, b, valueAt (p.y));
            lastBeat = b;
        }
        void release()
        {
            if (changed)
            {
                owner.pushUndo (before);
                owner.commit();
            }
        }
        // The line from the last point drawn to this one replaces whatever was under it.
        void write (double fromBeat, double toBeat, float value)
        {
            auto& points = owner.clip.lane;
            const double lo = juce::jmin (fromBeat, toBeat) - 1.0e-6, hi = juce::jmax (fromBeat, toBeat) + 1.0e-6;
            const bool first = points.empty();
            points.erase (std::remove_if (points.begin(), points.end(), [&] (const NoteClip::Point& q)
                                          { return q.beat > lo && q.beat < hi && std::abs (q.beat - fromBeat) > 1.0e-6; }),
                          points.end());
            points.push_back ({ toBeat, value });
            if (first && toBeat > 0.0)
                points.push_back ({ 0.0, value });   // the first stroke holds back to the start
            std::stable_sort (points.begin(), points.end(), [] (const NoteClip::Point& a, const NoteClip::Point& b) { return a.beat < b.beat; });
            changed = true;
            repaint();
        }
    };

    Grid grid { *this };
    juce::Viewport viewport;
    VelocityLane velocity { *this };
    ControllerLane lane { *this };

    void timerCallback() override
    {
        if (recording)
            pollRecording();
        pollSounding();
        if (playing)
            repaintAll();
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRoll)
};
