#pragma once

#include <JuceHeader.h>

// Assignment of one hardware control (a CC or a note) to an app control.
struct MidiBinding
{
    juce::String device;    // substring of the MIDI device name; empty = any device
    bool isNote = false;
    int number = -1;        // CC or note number
    int channel = 0;        // 1-16, or 0 = any
    // The MIDI Mix's page (1-3, picked with its BANK buttons) this works on; 0 = every page (and
    // every other controller). -1 = not said: bind() makes it the page the MIDI Mix is on now.
    int page = -1;

    bool isValid() const    { return number >= 0; }
    bool isMidiMix() const;
    bool onPage (int midiMixPage) const   { return page <= 0 || page == midiMixPage; }
    bool matches (const juce::String& deviceName, const juce::MidiMessage& m) const;
    juce::String describe() const;
};

// Maps MIDI controls to named targets such as "fader.master", "stopAll" or
// "ch.<uid>.play". Nothing is assigned to groups or channels automatically:
// right-click a control to learn one. Only the MidiMix master fader, the
// first two REC ARM buttons and the Fire's REC button start assigned.
//
// The MidiMix has three pages, picked with its BANK LEFT / RIGHT buttons (page 1: LEFT lit,
// page 2: both, page 3: RIGHT). A control learned on it works on the page it was learned on,
// so each knob, fader and button can do three jobs; its master fader works on every page.
//
// Targets for a set's channels and groups ("ch." and "grp.") are saved with
// the set, as are effect knobs on them and on Space ("fx.ch.<uid>.reverbMix",
// "fx.grp.<uid>...", "fx.space..."); the rest (master, inputs and their effects,
// instruments, looper, tempo) belong to the computer.
class MidiMap
{
public:
    MidiMap() { setDefaults(); }

    void setDefaults();

    static bool isSetTarget (const juce::String& target)
    {
        return target.startsWith ("ch.") || target.startsWith ("grp.")
            || target.startsWith ("fx.ch.") || target.startsWith ("fx.grp.") || target.startsWith ("fx.space.")
            || (target.startsWith ("scene.") && target != "scene.next" && target != "scene.prev")
            || target.startsWith ("input.") || target.startsWith ("instrument.")   // a strip's ducking
            || target.contains ("@");   // PERFORM on one of its groups or channels
    }

    void removeIf (const std::function<bool (const juce::String&)>& shouldRemove);
    std::unique_ptr<juce::XmlElement> toXml (const std::function<bool (const juce::String&)>& include) const;
    void addFromXml (const juce::XmlElement& xml);
    void addFromXml (const juce::XmlElement& xml, const std::function<bool (const juce::String&)>& include);

    // Adds the assignments in 'xml' (those 'include' picks) that this map has nothing for - for a
    // target it doesn't have, on a control it doesn't already use. Returns how many it added.
    int fillGapsFromXml (const juce::XmlElement& xml, const std::function<bool (const juce::String&)>& include);
    bool usesControl (const MidiBinding& b) const;   // some target is already on this control

    void bind (const juce::String& target, MidiBinding binding);
    void clear (const juce::String& target)    { bindings.erase (target); }
    MidiBinding get (const juce::String& target) const;
    juce::StringArray getTargets() const
    {
        juce::StringArray targets;
        for (auto& [target, binding] : bindings)
            targets.add (target);
        return targets;
    }

    juce::StringArray findTargets (const juce::String& deviceName, const juce::MidiMessage& m) const;

    std::unique_ptr<juce::XmlElement> toXml() const;
    void fromXml (const juce::XmlElement& xml);

    static constexpr const char* midiMixName = "MIDI Mix";
    static constexpr int midiMixBankLeftNote = 25, midiMixBankRightNote = 26;   // lights: the same notes back
    static constexpr int midiMixPages = 3;
    static bool isMidiMix (const juce::String& deviceName)
    {
        return deviceName.removeCharacters (" ").containsIgnoreCase (juce::String (midiMixName).removeCharacters (" "));
    }
    int getMidiMixPage() const   { return midiMixPage; }
    void setMidiMixPage (int page)   { midiMixPage = juce::jlimit (1, midiMixPages, page); }
    static constexpr const char* fireName = "FIRE";
    static constexpr int fireRecNote = 53;   // the Akai Fire's REC button (its light is CC 53)
    static constexpr int firePlayNote = 51;  // its PLAY button: Airloom's beat light (CC 51)
    // With SHIFT held, these run the pads' light show: ALT on/off, GRID < > pattern, PATTERN up/down palette.
    static constexpr int fireShiftNote = 48, fireAltNote = 49, fireGridLeftNote = 34, fireGridRightNote = 35,
                         firePatternUpNote = 31, firePatternDownNote = 32,
                         fireBrowserNote = 33;
    // Its STEP, NOTE, DRUM and PERFORM buttons pick what the pads do (lights: CC of the same number).
    static constexpr int fireStepModeNote = 44;
    // The SELECT knob turns endlessly like the others (see relativeSteps) and can be pressed.
    static constexpr int fireSelectKnobCC = 118, fireSelectPressNote = 25;
    static constexpr int fireNoteModeNote = 45, fireDrumModeNote = 46, firePerformModeNote = 47;   // SHIFT + BROWSER: where this Fire sits beside the other (joined light show)

    // The Fire's top-left knob (VOLUME). Its knobs turn endlessly and send steps, not positions:
    // 1..63 clockwise, 127..65 anticlockwise (bigger numbers for a faster turn).
    static constexpr int fireVolumeKnobCC = 16;
    static int relativeSteps (int ccValue)   { return ccValue < 64 ? ccValue : ccValue - 128; }

    // A fader moved by knob steps: half a dB a step, bigger steps down where the fader is quiet
    // (so it doesn't take forever to come up from silence). -60 is off.
    static double nudgeDb (double db, int steps)
    {
        for (int i = 0; i < std::abs (steps); ++i)
            db += (steps > 0 ? 1.0 : -1.0) * (db < -30.0 ? 2.0 : 0.5);
        return juce::jlimit (-60.0, 6.0, db);
    }

    // Moves several levels by the same dB, set by the loudest, so their balance holds. Levels
    // may sit below off (-60): one held at off comes back at its old distance on the way up.
    // The loudest stops at +6 and at off. Show each as jlimit (-60, 6, level).
    static void nudgeTogether (std::vector<double>& levels, int steps)
    {
        if (levels.empty())
            return;
        const double loudest = juce::jmax (-60.0, *std::max_element (levels.begin(), levels.end()));
        const double change = nudgeDb (loudest, steps) - loudest;
        for (auto& l : levels)
            l += change;
    }

private:
    std::map<juce::String, MidiBinding> bindings;
    int midiMixPage = 1;

    // A binding read from a file: one saved before pages works on page 1 (the master fader on all).
    static MidiBinding fromXmlElement (const juce::XmlElement& e);
    static bool isBankButton (const MidiBinding& b)
    {
        return b.isNote && b.isMidiMix() && (b.number == midiMixBankLeftNote || b.number == midiMixBankRightNote);
    }
};
