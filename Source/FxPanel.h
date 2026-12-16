#pragma once

#include <JuceHeader.h>
#include "ChannelStrip.h"
#include "Effects.h"
#include "EqGraph.h"
#include "Theme.h"

// The range a knob covers, shared by the panel and MIDI control.
inline juce::NormalisableRange<double> rangeOf (const FxParameter& p)
{
    juce::NormalisableRange<double> range (p.min, p.max, p.step);
    if (p.skewMidPoint > p.min && p.skewMidPoint < p.max)
        range.setSkewForCentre (p.skewMidPoint);
    return range;
}

// The range a MIDI control covers: the knob's, but the EQ's mid keeps the sweep it has always had,
// so a controller knob assigned to it lands where it used to.
inline juce::NormalisableRange<double> midiRangeOf (const FxParameter& p)
{
    if (p.member == &FxSettings::eqMidHz)
    {
        juce::NormalisableRange<double> range (200.0, 6000.0, 1.0);
        range.setSkewForCentre (1000.0);
        return range;
    }
    return rangeOf (p);
}

// Pop-up editor for one channel's effects chain - or, as the Space panel, for the shared
// reverb. Every change is reported at once through onChange; right-clicking a knob asks
// (through onKnobRightClick) to assign it to a MIDI control.
//
// A channel's card shows only the effects in use: the rest wait in the list on the left, where a
// click adds one and switches it on. The x on an effect sends it back (its settings are kept).
class FxPanel : public juce::Component
{
public:
    enum class Kind { channel, space };

    std::function<void (const juce::String& parameter, const juce::String& label)> onKnobRightClick;
    // An on/off box right-clicked: its switch's name ("reverbOn") and what to call it.
    std::function<void (const juce::String& name, const juce::String& label)> onSwitchRightClick;
    // The chain these settings play through just now, for the live picture behind the EQ.
    std::function<const FxChain*()> chain;

    FxPanel (const juce::String& panelTitle, const FxSettings& initial, juce::Colour accentColour,
             std::function<void (const FxSettings&)> onSettingsChanged, Kind panelKind = Kind::channel)
        : title (panelTitle), settings (initial), accent (accentColour), onChange (std::move (onSettingsChanged)), kind (panelKind)
    {
        using F = FxSettings;

        board.onPaint = [this] (juce::Graphics& g) { paintBoard (g); };
        viewport.setViewedComponent (&board, false);
        viewport.setScrollBarsShown (true, false);
        viewport.setScrollBarThickness (10);
        addAndMakeVisible (viewport);

        if (kind == Kind::space)
        {
            auto& space = addSection ("Space reverb", nullptr);
            addKnob (space, "reverbDecay", [] (double v) { return juce::String (v, 1) + " s"; });
            addKnob (space, "reverbSize", formatPercent);
            addKnob (space, "reverbDamping", formatTone);
            addKnob (space, "reverbPredelayMs", formatMs);
            addKnob (space, "reverbMod", formatPercent);
            addKnob (space, "reverbShimmer", formatPercent);
            addKnob (space, "reverbMix", formatPercent, "Return");
            updateLooks();
            setSize (720, 210);
            return;
        }

        auto& channel = addSection ("Channel", nullptr);
        addKnob (channel, "gainDb", formatDb);
        addKnob (channel, "pan", formatPan);
        addKnob (channel, "spaceSend", formatPercent);

        auto& gate = addSection ("Gate", &F::gateOn);
        addKnob (gate, "gateThresholdDb", formatDb);

        auto& swell = addSection ("Swell", &F::swellOn);
        addKnob (swell, "swellAttackMs", formatMs);
        addKnob (swell, "swellThresholdDb", formatDb);

        auto& lowCut = addSection ("Low cut", &F::lowCutOn);
        addKnob (lowCut, "lowCutHz", formatHz);

        auto& eq = addSection ("EQ", &F::eqOn);
        eqSection = &eq;
        eqGraph = std::make_unique<EqGraph> (settings, accent);
        eqGraph->onEdit = [this] { switchOn (*eqSection); showEqPoint(); changed(); };
        eqGraph->onSelect = [this] (int) { showEqPoint(); };
        eqGraph->chain = [this] { return chain ? chain() : nullptr; };
        board.addAndMakeVisible (*eqGraph);
        listenButton.setButtonText ("Listen");
        listenButton.setTooltip ("While this is lit, holding a point plays only its range: drag it to find the sound you're after");
        listenButton.setClickingTogglesState (true);
        listenButton.setColour (juce::TextButton::buttonOnColourId, accent);
        listenButton.onClick = [this] { eqGraph->setListening (listenButton.getToggleState()); };
        board.addAndMakeVisible (listenButton);
        // The chosen point's knobs (see showEqPoint).
        addKnob (eq, "eqMidHz", formatHz, "Freq");
        addKnob (eq, "eqMidDb", formatDb, "Gain");
        addKnob (eq, "eqMidWidth", [] (double v) { return juce::String (v, 2) + " oct"; }, "Width");

        auto& comp = addSection ("Compressor", &F::compOn);
        addKnob (comp, "compThresholdDb", formatDb);
        addKnob (comp, "compRatio", [] (double v) { return juce::String (v, 1) + ":1"; });
        addKnob (comp, "compReleaseMs", formatMs);
        addKnob (comp, "compMakeupDb", formatDb);

        auto& tape = addSection ("Tape", &F::tapeOn);
        addKnob (tape, "tapeDrive", formatPercent);
        addKnob (tape, "tapeWow", formatPercent);
        addKnob (tape, "tapeTone", formatTone);

        auto& filter = addSection ("Filter", &F::filterOn);
        highPassButton.setButtonText ("High-pass");
        addToggle (filter, highPassButton, &F::filterHighPass);
        addKnob (filter, "filterCutoffHz", formatHz);
        addKnob (filter, "filterResonance", formatPercent);
        addKnob (filter, "filterLfoRate", [] (double v) { return v <= 0.0 ? juce::String ("Still") : juce::String (v, 2) + " Hz"; });
        addKnob (filter, "filterLfoDepth", [] (double v) { return juce::String (v, 1) + " oct"; });

        auto& octave = addSection ("Octave", &F::octaveOn);
        for (int i = 0; i < numShiftIntervals; ++i)
            intervalBox.addItem (shiftIntervals[i].name, i + 1);
        intervalBox.setSelectedId (settings.octaveInterval + 1, juce::dontSendNotification);
        intervalBox.onChange = [this, &octave] { settings.octaveInterval = intervalBox.getSelectedId() - 1; switchOn (octave); changed(); };
        addExtra (octave, intervalBox);
        addKnob (octave, "octaveMix", formatPercent);

        auto& chorus = addSection ("Chorus", &F::chorusOn);
        addKnob (chorus, "chorusRate", [] (double v) { return juce::String (v, 2) + " Hz"; });
        addKnob (chorus, "chorusDepth", formatPercent);
        addKnob (chorus, "chorusMix", formatPercent);

        auto& delay = addSection ("Delay", &F::delayOn);
        syncButton.setButtonText ("Sync to BPM");
        addToggle (delay, syncButton, &F::delaySync);
        for (int i = 0; i < numDelayDivisions; ++i)
            divisionBox.addItem (delayDivisions[i].name, i + 1);
        divisionBox.setSelectedId (settings.delayDivision + 1, juce::dontSendNotification);
        divisionBox.onChange = [this, &delay] { settings.delayDivision = divisionBox.getSelectedId() - 1; switchOn (delay); changed(); };
        addExtra (delay, divisionBox);
        pingPongButton.setButtonText ("Ping-pong");
        addToggle (delay, pingPongButton, &F::delayPingPong);
        timeKnob = &addKnob (delay, "delayMs", formatMs);
        addKnob (delay, "delayFeedback", formatPercent);
        addKnob (delay, "delayTone", formatPercent);
        addKnob (delay, "delayMix", formatPercent);

        auto& reverb = addSection ("Reverb", &F::reverbOn);
        addKnob (reverb, "reverbDecay", [] (double v) { return juce::String (v, 1) + " s"; });
        addKnob (reverb, "reverbSize", formatPercent);
        addKnob (reverb, "reverbDamping", formatTone);
        addKnob (reverb, "reverbPredelayMs", formatMs);
        addKnob (reverb, "reverbMod", formatPercent);
        addKnob (reverb, "reverbShimmer", formatPercent);
        addKnob (reverb, "reverbMix", formatPercent);
        addKnob (reverb, "reverbDry", formatPercent);

        auto& motion = addSection ("Motion", &F::motionOn);
        addKnob (motion, "motionWidth", formatPercent);
        addKnob (motion, "motionPanRate", [] (double v) { return juce::String (v, 2) + " Hz"; });
        addKnob (motion, "motionPanDepth", formatPercent);

        for (const auto& section : fxSections)
        {
            auto* add = addButtons.add (new AddButton (section.name, accent));
            add->setTooltip (juce::String ("Add ") + section.name + " and switch it on (right-click for MIDI)");
            add->onClick = [this, on = section.on] { addToCard (on); };
            add->onRightClick = [this, on = section.on] { askForSwitchMidi (on); };
            addChildComponent (add);
        }

        settings.keepOnCard();
        showEqPoint();
        updateLooks();

        // Tall enough for what's on it, within reason and the screen; more than that scrolls. It stays
        // this size while it's open, so the list doesn't move under the mouse.
        int height = juce::jlimit (minHeight, maxHeight, layoutBoard (cardWidth - 3 * margin - listWidth) + headerHeight + margin);
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
            height = juce::jmin (height, juce::jmax (360, display->userArea.getHeight() - 60));
        setSize (cardWidth, height);
    }

    // Shows settings changed from elsewhere (a MIDI knob), without reporting them back.
    void setSettings (const FxSettings& newSettings)
    {
        const auto wasOnCard = settings.card;
        settings = newSettings;
        settings.keepOnCard();

        for (auto* s : sections)
        {
            if (s->toggle != nullptr)
                s->toggle->setToggleState (settings.*(s->onFlag), juce::dontSendNotification);
            for (int k = 0; k < s->knobs.size(); ++k)
                s->knobs[k]->setValue (settings.*(s->parameters[(size_t) k]->member), juce::dontSendNotification);
        }
        for (auto& [button, member] : toggles)
            button->setToggleState (settings.*member, juce::dontSendNotification);
        intervalBox.setSelectedId (settings.octaveInterval + 1, juce::dontSendNotification);
        divisionBox.setSelectedId (settings.delayDivision + 1, juce::dontSendNotification);
        if (eqGraph != nullptr)
            eqGraph->repaint();
        updateLooks();
        if (settings.card != wasOnCard)   // an effect switched on from elsewhere takes its place on the card
        {
            resized();
            repaint();
        }
    }

    // Takes an effect from the list, switched on, or puts it back there.
    void addToCard (bool FxSettings::* section)
    {
        settings.setOnCard (section, true);
        settings.*section = true;
        cardChanged();
        if (auto* s = sectionOf (section))
            viewport.setViewPosition (0, juce::jlimit (0, juce::jmax (0, board.getHeight() - viewport.getHeight()), s->area.getY()));
    }

    void takeOffCard (bool FxSettings::* section)
    {
        settings.setOnCard (section, false);
        settings.*section = false;
        cardChanged();
    }

    EqGraph* getEqGraph() const   { return eqGraph.get(); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);
        g.setColour (accent);
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText (title.toUpperCase() + (kind == Kind::space ? juce::String() : "  EFFECTS"),
                    getLocalBounds().removeFromTop (34).reduced (14, 0), juce::Justification::centredLeft);

        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (kind == Kind::space ? "Channels send to it with their Space knob. Right-click a knob for MIDI."
                                        : "Double-click a knob or an EQ point to reset it. Right-click a knob or an effect's name for MIDI.",
                    getLocalBounds().removeFromTop (34).reduced (14, 0), juce::Justification::centredRight);

        if (kind == Kind::channel)
        {
            const bool anyLeft = std::any_of (addButtons.begin(), addButtons.end(), [] (auto* b) { return b->isVisible(); });
            g.drawText (anyLeft ? "Add an effect" : "All on the card", margin, headerHeight, listWidth, 20, juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().withTrimmedTop (headerHeight).withTrimmedBottom (margin).reduced (margin, 0);

        if (kind == Kind::space)
        {
            viewport.setBounds (area);
            board.setSize (area.getWidth(), area.getHeight());
            placeSection (*sections[0], board.getLocalBounds());
            return;
        }

        auto list = area.removeFromLeft (listWidth).withTrimmedTop (24);
        area.removeFromLeft (margin);
        for (int i = 0; i < addButtons.size(); ++i)
        {
            const bool waiting = ! settings.isOnCard (fxSections[(size_t) i].on);
            addButtons[i]->setVisible (waiting);
            if (waiting)
            {
                addButtons[i]->setBounds (list.removeFromTop (28));
                list.removeFromTop (4);
            }
        }

        viewport.setBounds (area);
        int width = area.getWidth();
        int height = layoutBoard (width);
        if (height > area.getHeight())
        {
            width -= viewport.getScrollBarThickness() + 4;
            height = layoutBoard (width);
        }
        board.setSize (width, juce::jmax (height, area.getHeight()));
        board.repaint();
    }

private:
    static constexpr int cardWidth = 1180, minHeight = 520, maxHeight = 720, headerHeight = 38, margin = 14, listWidth = 148;
    static constexpr int knobWidth = 70, extraWidth = 112, sectionPad = 10;

    // Holds the effects; taller than its window when there are many.
    struct Board : public juce::Component
    {
        std::function<void (juce::Graphics&)> onPaint;
        void paint (juce::Graphics& g) override   { if (onPaint) onPaint (g); }
    };

    // One effect waiting in the list.
    class AddButton : public RightClickable<juce::Button>
    {
    public:
        AddButton (const juce::String& effect, juce::Colour colour) : RightClickable<juce::Button> (effect), accent (colour) {}

        void paintButton (juce::Graphics& g, bool over, bool down) override
        {
            auto r = getLocalBounds().toFloat();
            g.setColour (down ? accent.withAlpha (0.35f) : over ? Theme::raised.brighter (0.12f) : Theme::raised);
            g.fillRoundedRectangle (r, 4.0f);
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (13.5f));
            g.drawText (getName(), r.reduced (10.0f, 0.0f), juce::Justification::centredLeft);
            const auto plus = r.removeFromRight (r.getHeight()).withSizeKeepingCentre (9.0f, 9.0f);
            g.setColour (over ? Theme::text : accent);
            g.drawLine (plus.getX(), plus.getCentreY(), plus.getRight(), plus.getCentreY(), 1.6f);
            g.drawLine (plus.getCentreX(), plus.getY(), plus.getCentreX(), plus.getBottom(), 1.6f);
        }

    private:
        juce::Colour accent;
    };

    class RemoveButton : public juce::Button
    {
    public:
        RemoveButton() : juce::Button ("Take off the card")
        {
            setTooltip ("Switch off and put back in the list (its settings are kept)");
        }

        void paintButton (juce::Graphics& g, bool over, bool down) override
        {
            if (over || down)
            {
                g.setColour (Theme::text.withAlpha (down ? 0.18f : 0.1f));
                g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);
            }
            const auto r = getLocalBounds().toFloat().withSizeKeepingCentre (8.0f, 8.0f);
            g.setColour (over ? Theme::text : Theme::textDim);
            g.drawLine ({ r.getTopLeft(), r.getBottomRight() }, 1.5f);
            g.drawLine ({ r.getTopRight(), r.getBottomLeft() }, 1.5f);
        }
    };

    struct Section
    {
        juce::String name;
        std::unique_ptr<juce::ToggleButton> toggle;
        std::unique_ptr<RemoveButton> remove;
        bool FxSettings::* onFlag = nullptr;
        juce::OwnedArray<juce::Slider> knobs;
        juce::OwnedArray<juce::Label> labels;
        std::vector<const FxParameter*> parameters;
        std::vector<juce::Component*> extras;   // toggles and choices, stacked in a column before the knobs
        juce::Rectangle<int> area;
    };

    static juce::String formatDb (double v)      { return (v > 0 ? "+" : "") + juce::String (v, 1) + " dB"; }
    static juce::String formatMs (double v)      { return juce::String (juce::roundToInt (v)) + " ms"; }
    static juce::String formatPercent (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; }
    static juce::String formatHz (double v)      { return v >= 1000.0 ? juce::String (v / 1000.0, v < 10000.0 ? 2 : 1) + " kHz" : juce::String (juce::roundToInt (v)) + " Hz"; }
    static juce::String formatTone (double v)    { return v < 0.34 ? juce::String ("Bright") : v < 0.67 ? juce::String ("Warm") : juce::String ("Dark"); }
    static juce::String formatPan (double v)
    {
        const int amount = juce::roundToInt (std::abs (v) * 100.0);
        return amount == 0 ? juce::String ("C") : (v < 0 ? "L" : "R") + juce::String (amount);
    }

    // What was typed into a knob's box: "4k" and "4 kHz" are 4000, "30" and "30%" are 0.3, "L20" is left.
    static double parseValue (const juce::String& text, const std::function<juce::String (double)>& format)
    {
        const auto t = text.trim().toLowerCase();
        const double number = t.trimCharactersAtStart ("lrc+ ").getDoubleValue();
        if (format (100.0) == "100 Hz")
            return t.containsChar ('k') ? number * 1000.0 : number;
        if (format (0.5) == "50%")
            return number / 100.0;
        if (format (0.0) == "C")
            return t.startsWithChar ('l') ? -number / 100.0 : number / 100.0;
        return number;
    }

    void askForSwitchMidi (bool FxSettings::* member)
    {
        if (auto* sw = findFxSwitch (member); sw != nullptr && onSwitchRightClick)
            onSwitchRightClick (sw->name, juce::String (sw->label) + " on/off");
    }

    Section* sectionOf (bool FxSettings::* onFlag) const
    {
        for (auto* s : sections)
            if (s->onFlag == onFlag)
                return s;
        return nullptr;
    }

    bool isShown (const Section& s) const   { return s.onFlag == nullptr || settings.isOnCard (s.onFlag); }

    void cardChanged()
    {
        for (auto* s : sections)
            if (s->toggle != nullptr)
                s->toggle->setToggleState (settings.*(s->onFlag), juce::dontSendNotification);
        updateLooks();
        resized();
        repaint();
        changed();
    }

    // Points the EQ's three knobs at the chosen point.
    void showEqPoint()
    {
        const auto& point = eqPoints[(size_t) eqGraph->getSelected()];
        const FxSettings fresh;
        double FxSettings::* const members[] { point.hz, point.db, point.width };
        for (int k = 0; k < 3; ++k)
        {
            const bool has = members[k] != nullptr;   // the shelves have no width
            eqSection->knobs[k]->setVisible (has);
            eqSection->labels[k]->setVisible (has);
            if (! has)
                continue;
            if (const auto* p = findFxParameter (members[k]); p != eqSection->parameters[(size_t) k])
            {
                eqSection->parameters[(size_t) k] = p;
                eqSection->knobs[k]->setNormalisableRange (rangeOf (*p));
                eqSection->knobs[k]->setDoubleClickReturnValue (true, fresh.*(p->member));
            }
            eqSection->knobs[k]->setValue (settings.*members[k], juce::dontSendNotification);
        }
        board.repaint();
    }

    Section& addSection (const juce::String& name, bool FxSettings::* onFlag)
    {
        auto* s = sections.add (new Section());
        s->name = name;

        if (onFlag != nullptr)
        {
            auto toggle = std::make_unique<RightClickable<juce::ToggleButton>> (name);
            toggle->onRightClick = [this, onFlag] { askForSwitchMidi (onFlag); };
            s->toggle = std::move (toggle);
            s->toggle->setToggleState (settings.*onFlag, juce::dontSendNotification);
            s->toggle->setColour (juce::ToggleButton::tickColourId, accent);
            s->onFlag = onFlag;
            s->toggle->onClick = [this, s, onFlag]
            {
                settings.setOnCard (onFlag, true);   // switched off, it stays on the card
                settings.*onFlag = s->toggle->getToggleState();
                updateLooks();
                changed();
            };
            board.addAndMakeVisible (*s->toggle);

            s->remove = std::make_unique<RemoveButton>();
            s->remove->onClick = [this, onFlag] { takeOffCard (onFlag); };
            board.addAndMakeVisible (*s->remove);
        }

        return *s;
    }

    juce::Slider& addKnob (Section& s, const char* parameterName, std::function<juce::String (double)> format,
                           const juce::String& labelOverride = {})
    {
        const auto* p = findFxParameter (parameterName);
        jassert (p != nullptr);
        const auto labelText = labelOverride.isNotEmpty() ? labelOverride : juce::String (p->label);

        auto* label = s.labels.add (new juce::Label ({}, labelText));
        label->setJustificationType (juce::Justification::centred);
        label->setColour (juce::Label::textColourId, Theme::textDim);
        label->setFont (juce::FontOptions (12.0f));
        board.addAndMakeVisible (label);

        auto* knob = new RightClickable<juce::Slider> (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
        s.knobs.add (knob);
        s.parameters.push_back (p);
        knob->setNormalisableRange (rangeOf (*p));
        knob->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 64, 18);
        knob->setColour (juce::Slider::rotarySliderFillColourId, accent);
        knob->textFromValueFunction = format;
        knob->valueFromTextFunction = [format] (const juce::String& text) { return parseValue (text, format); };
        knob->setDoubleClickReturnValue (true, (kind == Kind::space ? SpaceReverb::defaults() : FxSettings{}).*(p->member));
        knob->setValue (settings.*(p->member), juce::dontSendNotification);
        knob->updateText();

        // Looked up when it's used: the EQ's knobs change what they're for.
        const auto index = s.parameters.size() - 1;
        knob->onValueChange = [this, &s, knob, index]
        {
            settings.*(s.parameters[index]->member) = knob->getValue();
            switchOn (s);
            if (&s == eqSection)
                eqGraph->repaint();
            changed();
        };
        knob->onRightClick = [this, index, labelText, &s]
        {
            if (onKnobRightClick)
                onKnobRightClick (s.parameters[index]->name,
                                  s.name + " " + (&s == eqSection ? juce::String (s.parameters[index]->label) : labelText).toLowerCase());
        };
        board.addAndMakeVisible (knob);
        return *knob;
    }

    void addToggle (Section& s, RightClickable<juce::ToggleButton>& button, bool FxSettings::* member)
    {
        button.onRightClick = [this, member] { askForSwitchMidi (member); };
        button.setToggleState (settings.*member, juce::dontSendNotification);
        button.setColour (juce::ToggleButton::tickColourId, accent);
        button.onClick = [this, &s, &button, member] { settings.*member = button.getToggleState(); switchOn (s); updateLooks(); changed(); };
        toggles.push_back ({ &button, member });
        addExtra (s, button);
    }

    void addExtra (Section& s, juce::Component& c)
    {
        s.extras.push_back (&c);
        board.addAndMakeVisible (c);
    }

    static int naturalWidth (const Section& s)
    {
        return juce::jmax (110, s.knobs.size() * knobWidth + (s.extras.empty() ? 0 : extraWidth)) + 2 * sectionPad;
    }

    // Puts what's on the card onto the board at this width, and returns how tall that is: Channel
    // first, beside the EQ when it's there, then the rest in signal order, as many as fit on a line.
    int layoutBoard (int width)
    {
        constexpr int gap = 12, lineHeight = 142, eqHeight = 262;

        for (auto* s : sections)
        {
            const bool shown = isShown (*s);
            if (s->toggle != nullptr)
            {
                s->toggle->setVisible (shown);
                s->remove->setVisible (shown);
            }
            for (int k = 0; k < s->knobs.size(); ++k)
            {
                s->knobs[k]->setVisible (shown);
                s->labels[k]->setVisible (shown);
            }
            for (auto* c : s->extras)
                c->setVisible (shown);
        }
        const bool eqShown = isShown (*eqSection);
        eqGraph->setVisible (eqShown);
        listenButton.setVisible (eqShown);

        int y = 0;
        if (eqShown)
        {
            const int channelWidth = naturalWidth (*sections[0]);
            placeSection (*sections[0], { 0, y, channelWidth, eqHeight });
            placeEq ({ channelWidth + gap, y, width - channelWidth - gap, eqHeight });
            showEqPoint();   // a shelf has no width knob
            y += eqHeight + gap;
        }

        std::vector<Section*> line;
        int natural = 0;
        auto finishLine = [&]
        {
            if (line.empty())
                return;
            const float scale = juce::jmin (1.25f, (float) (width - gap * ((int) line.size() - 1)) / (float) natural);
            int x = 0;
            for (auto* s : line)
            {
                const int w = (int) ((float) naturalWidth (*s) * scale);
                placeSection (*s, { x, y, w, lineHeight });
                x += w + gap;
            }
            y += lineHeight + gap;
            line.clear();
            natural = 0;
        };

        for (auto* s : sections)
        {
            if (! isShown (*s) || s == eqSection || (eqShown && s == sections[0]))
                continue;
            if (natural + naturalWidth (*s) + gap * (int) line.size() > width)
                finishLine();
            natural += naturalWidth (*s);
            line.push_back (s);
        }
        finishLine();
        return y - gap;
    }

    // The name and switch across the top, the x at the end. Returns what's left underneath.
    juce::Rectangle<int> placeHeader (Section& s, juce::Rectangle<int> area)
    {
        s.area = area;
        auto a = area.reduced (sectionPad, 8);
        auto header = a.removeFromTop (22);
        if (s.remove != nullptr)
            s.remove->setBounds (header.removeFromRight (20).withSizeKeepingCentre (20, 20));
        if (&s == eqSection)
            listenButton.setBounds (header.removeFromRight (84).withTrimmedRight (12));
        if (s.toggle != nullptr)
            s.toggle->setBounds (header);
        a.removeFromTop (6);
        return a;
    }

    static void placeKnobs (Section& s, juce::Rectangle<int> a)
    {
        const int each = a.getWidth() / juce::jmax (1, s.knobs.size());
        for (int k = 0; k < s.knobs.size(); ++k)
        {
            auto cell = a.removeFromLeft (each);
            s.labels[k]->setBounds (cell.removeFromTop (16));
            s.knobs[k]->setBounds (cell.removeFromTop (juce::jmin (cell.getHeight(), 96)));
        }
    }

    void placeSection (Section& s, juce::Rectangle<int> area)
    {
        auto a = placeHeader (s, area);
        if (! s.extras.empty())
        {
            auto column = a.removeFromLeft (extraWidth);
            for (auto* c : s.extras)
            {
                c->setBounds (column.removeFromTop (24).withTrimmedRight (8));
                column.removeFromTop (6);
            }
        }
        placeKnobs (s, a);
    }

    void placeEq (juce::Rectangle<int> area)
    {
        auto a = placeHeader (*eqSection, area);
        auto side = a.removeFromRight (3 * knobWidth + 12).withTrimmedLeft (12);
        eqGraph->setBounds (a);
        eqPointArea = side.removeFromTop (56);
        side.removeFromTop (8);
        placeKnobs (*eqSection, side);
    }

    void paintBoard (juce::Graphics& g)
    {
        for (auto* s : sections)
        {
            if (! isShown (*s))
                continue;
            g.setColour (Theme::background.interpolatedWith (accent, 0.05f));
            g.fillRoundedRectangle (s->area.toFloat(), 5.0f);

            if (s->toggle == nullptr)
            {
                g.setColour (Theme::text);
                g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
                g.drawText (s->name, s->area.reduced (sectionPad, 8).withHeight (22), juce::Justification::centredLeft);
            }
        }

        if (kind == Kind::channel && std::none_of (fxSections.begin(), fxSections.end(), [this] (auto& s) { return settings.isOnCard (s.on); }))
        {
            g.setColour (Theme::textDim);
            g.setFont (juce::FontOptions (14.0f));
            g.drawText ("Pick an effect on the left to add it.", sections[0]->area.withX (sections[0]->area.getRight() + 24).withWidth (320),
                        juce::Justification::centredLeft);
        }

        if (eqSection != nullptr && isShown (*eqSection))
        {
            const int i = eqGraph->getSelected();
            auto a = eqPointArea;
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (juce::String (i + 1) + "  " + eqPoints[(size_t) i].name, a.removeFromTop (22), juce::Justification::centredLeft);
            g.setColour (Theme::textDim);
            g.setFont (juce::FontOptions (12.0f));
            g.drawFittedText (i == 0 ? "Turns everything below it up or down."
                              : i == numEqPoints - 1 ? "Turns everything above it up or down."
                                                     : "Drag it on the curve. Scroll on it to make it wider or narrower.",
                              a, juce::Justification::topLeft, 2, 1.0f);
        }
    }

    // Turning a knob means you want to hear it: switch its section on if it was off.
    void switchOn (Section& s)
    {
        if (s.onFlag == nullptr || settings.*(s.onFlag))
            return;

        settings.setOnCard (s.onFlag, true);
        settings.*(s.onFlag) = true;
        s.toggle->setToggleState (true, juce::dontSendNotification);
        updateLooks();
    }

    // Sections that are off fade back, so it's obvious they aren't doing anything.
    void updateLooks()
    {
        for (auto* s : sections)
        {
            const float alpha = (s->onFlag == nullptr || settings.*(s->onFlag)) ? 1.0f : 0.4f;
            for (auto* k : s->knobs)  k->setAlpha (alpha);
            for (auto* l : s->labels) l->setAlpha (alpha);
            for (auto* c : s->extras) c->setAlpha (alpha);
        }
        if (eqGraph != nullptr)
            eqGraph->repaint();

        // Synced delay: pick a note length. Free: set the time in milliseconds.
        if (timeKnob != nullptr)
        {
            divisionBox.setEnabled (settings.delaySync);
            timeKnob->setEnabled (! settings.delaySync);
            if (settings.delaySync)
                timeKnob->setAlpha (0.35f);
        }
    }

    void changed()
    {
        if (onChange)
            onChange (settings);
    }

    juce::String title;
    FxSettings settings;
    juce::Colour accent;
    std::function<void (const FxSettings&)> onChange;
    Kind kind;

    Board board;
    juce::Viewport viewport;
    juce::OwnedArray<Section> sections;
    juce::OwnedArray<AddButton> addButtons;  // in the order of fxSections
    Section* eqSection = nullptr;
    std::unique_ptr<EqGraph> eqGraph;
    juce::TextButton listenButton;
    juce::Rectangle<int> eqPointArea;        // the chosen point's name, above its knobs
    std::vector<std::pair<juce::ToggleButton*, bool FxSettings::*>> toggles;
    juce::Slider* timeKnob = nullptr;
    RightClickable<juce::ToggleButton> syncButton, pingPongButton, highPassButton;
    juce::ComboBox divisionBox, intervalBox;
};
