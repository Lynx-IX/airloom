#pragma once

#include <JuceHeader.h>
#include "ChannelStrip.h"
#include "Theme.h"

// The looper's controls in the bottom bar: REC, DUB, UNDO, how long a new loop
// is, and a line or two saying what the looper is doing.
class LooperBar : public juce::Component
{
public:
    RightClickable<juce::TextButton> recButton { "REC" }, dubButton { "DUB" }, undoButton { "UNDO" };
    juce::ComboBox lengthBox;
    juce::TextButton firstNoteButton { "1ST NOTE" };

    // REC to the 1ST NOTE switch: full size, or tighter (1) and tightest (2) for narrow windows.
    struct Widths { int rec, dub, undo, beforeLength, length, firstNote; };
    static Widths widthsFor (int tightness)
    {
        return tightness >= 2 ? Widths { 76, 56, 56, 6, 116, 60 }
             : tightness == 1 ? Widths { 84, 58, 58, 8, 136, 64 }
                              : Widths { 100, 64, 64, 10, 156, 84 };
    }
    static int buttonsWidthFor (int tightness)
    {
        const auto w = widthsFor (tightness);
        return w.rec + 6 + w.dub + 6 + w.undo + w.beforeLength + w.length + 6 + w.firstNote;
    }
    void setTightness (int t)
    {
        if (t != tightness)
        {
            tightness = t;
            resized();
        }
    }

    LooperBar()
    {
        for (auto* b : { &recButton, &dubButton, &undoButton })
        {
            addAndMakeVisible (b);
            b->setWantsKeyboardFocus (false);
        }

        recButton.setTooltip ("Record a new loop from the armed sources. Press again to stop - it starts looping straight away.");
        dubButton.setTooltip ("Overdub: record on top of the latest loop (or the one chosen from a loop's menu). Press again to stop.");
        undoButton.setTooltip ("Remove the last overdub");
        Icons::set (recButton, "record");
        Icons::set (dubButton, "overdub");
        Icons::set (undoButton, "undo");

        lengthBox.addItem ("Free length", 1);
        lengthBox.addItem ("Snap to bars (BPM)", 2);
        lengthBox.addItem ("Match first loop", 3);
        lengthBox.setTooltip ("How long a new loop is when you stop recording");
        lengthBox.setWantsKeyboardFocus (false);
        addAndMakeVisible (lengthBox);

        firstNoteButton.setClickingTogglesState (true);
        firstNoteButton.setWantsKeyboardFocus (false);
        firstNoteButton.setColour (juce::TextButton::buttonOnColourId, Theme::accent);
        firstNoteButton.setColour (juce::TextButton::textColourOnId, Theme::background);
        firstNoteButton.setTooltip ("Record from the first note: REC waits until you play, then starts the loop on the nearest bar "
                                    "(or beat) - a note just before it counts as a pickup and comes round at the loop's end");
        addAndMakeVisible (firstNoteButton);

        setLooperStatus ({}, false, false);
    }

    // Shows the looper's state: what's recording, for how long, and what's armed.
    void setLooperStatus (const juce::String& text, bool isRecording, bool isOverdubbing)
    {
        if (text != status || isRecording != recording || isOverdubbing != overdubbing)
        {
            status = text;
            recording = isRecording;
            overdubbing = isOverdubbing;
            repaint (statusArea);
        }

        recButton.setButtonText (recording ? "STOP" : "REC");
        Icons::set (recButton, recording ? "stop-all" : "record");
        recButton.setColour (juce::TextButton::buttonColourId, recording ? Theme::danger : Theme::danger.darker (0.9f));
        dubButton.setColour (juce::TextButton::buttonColourId, overdubbing ? Theme::warn : Theme::raised);
        dubButton.setColour (juce::TextButton::textColourOffId, overdubbing ? Theme::background : Theme::text);
    }

    // Too narrow for the status (a small window): it's shown on the main status line instead.
    bool showsStatus() const                 { return statusArea.getWidth() >= 110; }
    const juce::String& getStatus() const    { return status; }
    bool isRecording() const                 { return recording; }
    bool isOverdubbing() const               { return overdubbing; }

    void paint (juce::Graphics& g) override
    {
        if (! showsStatus())
            return;
        g.setColour (recording ? Theme::danger : overdubbing ? Theme::warn : Theme::textDim);
        g.setFont (juce::FontOptions (13.0f, recording || overdubbing ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText (status, statusArea, juce::Justification::centredLeft, 2, 0.9f);
    }

    void resized() override
    {
        auto w = widthsFor (tightness);
        // Narrower than even that (a small window): the length box gives way, so every button stays.
        w.length = juce::jmax (64, w.length - juce::jmax (0, buttonsWidthFor (tightness) - getWidth()));
        auto area = getLocalBounds();
        recButton.setBounds (area.removeFromLeft (w.rec));
        area.removeFromLeft (6);
        dubButton.setBounds (area.removeFromLeft (w.dub));
        area.removeFromLeft (6);
        undoButton.setBounds (area.removeFromLeft (w.undo));
        area.removeFromLeft (w.beforeLength);
        lengthBox.setBounds (area.removeFromLeft (w.length).reduced (0, 4));
        area.removeFromLeft (6);
        firstNoteButton.setBounds (area.removeFromLeft (w.firstNote).reduced (0, 4));
        area.removeFromLeft (12);
        statusArea = area;
    }

private:
    juce::String status;
    bool recording = false, overdubbing = false;
    int tightness = 0;
    juce::Rectangle<int> statusArea;
};
