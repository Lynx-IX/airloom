#pragma once

#include <JuceHeader.h>
#include "ChannelStrip.h"
#include "Perform.h"
#include "Theme.h"

// The PERFORM pop-up: beat repeat (hold a length), the filter sweep and wash on the whole mix,
// and ducking groups on the beat. Right-click any control to give it a MIDI button or knob.
class PerformPanel : public juce::Component, private juce::Timer
{
public:
    struct Group
    {
        juce::String name, target;   // target: "grp.<uid>.duck" or "live.<uid>.duck"
        juce::Colour colour;
        bool on = false;
    };
    struct Target { juce::String id, name; };   // id: "" the master, "grp.<uid>", "live.<uid>" or "ch.<uid>"

    struct State
    {
        float filter = 0.0f, wash = 0.0f, depth = 0.5f;   // of what PERFORM is on
        int repeat = -1;
        std::vector<Group> groups;

        std::vector<Target> targets;   // what PERFORM can act on, the master first
        juce::String target, targetName;
        // The picked group's or channel's ducking (not the master's).
        bool ducks = false;
        juce::String duckTo;           // "" every beat
        std::vector<Target> sources;   // what it can duck to
    };

    std::function<void (int which, bool down)> onRepeat;
    std::function<void (float)> onFilter, onWash, onDepth;
    std::function<void (int group)> onToggleGroup;
    std::function<void (const juce::String& target, const juce::String& label)> onLearn;
    std::function<void (const juce::String& id)> onTarget;          // PERFORM on something else
    std::function<void (bool on, const juce::String& to)> onDuck;   // the picked one's ducking
    std::function<State()> getState;   // polled, so MIDI and the Fire show here too

    explicit PerformPanel (const State& initial)
    {
        for (int i = 0; i < Perform::MasterFx::numRepeats; ++i)
        {
            auto* b = repeats.add (new RightClickable<juce::TextButton> (Perform::MasterFx::repeatName (i)));
            b->setColour (juce::TextButton::buttonColourId, Theme::raised);
            b->setColour (juce::TextButton::buttonOnColourId, Theme::warn);
            b->setColour (juce::TextButton::textColourOnId, Theme::background);
            b->setTooltip ("Hold to repeat the last " + juce::String (Perform::MasterFx::repeatName (i)) + " in time; let go to drop back in");
            b->onStateChange = [this, b, i]
            {
                const bool down = b->isDown();
                if (down == repeatDown[(size_t) i])
                    return;
                repeatDown[(size_t) i] = down;
                if (onRepeat)
                    onRepeat (i, down);
            };
            b->onRightClick = [this, i]
            {
                if (onLearn)
                    onLearn ("perf.repeat." + juce::String (i), juce::String ("Beat repeat ") + Perform::MasterFx::repeatName (i));
            };
            addAndMakeVisible (b);
        }

        setUpKnob (filterKnob, -1.0, 1.0, 0.0, "perf.filter", "Filter sweep", [] (double v)
        {
            const int pc = juce::roundToInt (std::abs (v) * 100.0);
            return pc == 0 ? juce::String ("Open") : (v < 0 ? "Low-pass " : "High-pass ") + juce::String (pc) + "%";
        });
        filterKnob.onValueChange = [this] { if (onFilter) onFilter ((float) filterKnob.getValue()); };
        setUpKnob (washKnob, 0.0, 1.0, 0.0, "perf.wash", "Wash", [] (double v)
        {
            return v <= 0.0 ? juce::String ("Off") : juce::String (juce::roundToInt (v * 100.0)) + "%";
        });
        washKnob.onValueChange = [this] { if (onWash) onWash ((float) washKnob.getValue()); };
        setUpKnob (depthKnob, 0.0, 1.0, 0.5, "perf.duckDepth", "Duck depth", [] (double v)
        {
            return juce::String (juce::roundToInt (v * 100.0)) + "%";
        });
        depthKnob.onValueChange = [this] { if (onDepth) onDepth ((float) depthKnob.getValue()); };

        targetBox.setTooltip ("What the beat repeat, filter, wash and Duck knob act on: the whole mix, a group, or one channel");
        targetBox.onChange = [this]
        {
            const int i = targetBox.getSelectedId() - 1;
            if (! updating && juce::isPositiveAndBelow (i, (int) state.targets.size()) && onTarget)
                onTarget (state.targets[(size_t) i].id);
        };
        addAndMakeVisible (targetBox);

        duckButton.setClickingTogglesState (false);
        duckButton.setColour (juce::TextButton::buttonColourId, Theme::raised);
        duckButton.setColour (juce::TextButton::buttonOnColourId, Theme::accent);
        duckButton.setColour (juce::TextButton::textColourOnId, Theme::background);
        duckButton.onClick = [this] { if (onDuck) onDuck (! state.ducks, state.duckTo); };
        duckButton.onRightClick = [this] { if (onLearn && state.target.isNotEmpty()) onLearn (state.target + ".duck", state.targetName + " duck"); };
        addChildComponent (duckButton);
        duckToBox.setTooltip ("Duck on every beat, or whenever another group or channel hits (it listens to the kick)");
        duckToBox.onChange = [this]
        {
            const int i = duckToBox.getSelectedId() - 2;
            if (! updating && onDuck)
                onDuck (true, juce::isPositiveAndBelow (i, (int) state.sources.size()) ? state.sources[(size_t) i].id : juce::String());
        };
        addChildComponent (duckToBox);
        duckToLabel.setText ("to", juce::dontSendNotification);
        duckToLabel.setColour (juce::Label::textColourId, Theme::textDim);
        duckToLabel.setJustificationType (juce::Justification::centred);
        addChildComponent (duckToLabel);

        for (auto* l : { &filterLabel, &washLabel, &depthLabel })
        {
            l->setJustificationType (juce::Justification::centred);
            l->setColour (juce::Label::textColourId, Theme::textDim);
            l->setFont (juce::FontOptions (12.0f));
            addAndMakeVisible (l);
        }

        setState (initial);
        startTimerHz (15);
    }

    ~PerformPanel() override
    {
        // Closed while a repeat was held: let it go.
        for (int i = 0; i < (int) repeatDown.size(); ++i)
            if (repeatDown[(size_t) i] && onRepeat)
                onRepeat (i, false);
    }

    void setState (const State& s)
    {
        const juce::ScopedValueSetter<bool> quiet (updating, true);

        // The PERFORM on list, rebuilt only when it changes (and never while it's open).
        juce::String targetList;
        for (auto& t : s.targets)
            targetList << t.id << "|" << t.name << ";";
        if (! targetBox.isPopupActive())
        {
            if (targetList != targetNames)
            {
                targetNames = targetList;
                targetBox.clear (juce::dontSendNotification);
                for (int i = 0; i < (int) s.targets.size(); ++i)
                {
                    if (i == 1)
                        targetBox.addSeparator();
                    targetBox.addItem (s.targets[(size_t) i].name, i + 1);
                }
            }
            for (int i = 0; i < (int) s.targets.size(); ++i)
                if (s.targets[(size_t) i].id == s.target)
                    targetBox.setSelectedId (i + 1, juce::dontSendNotification);
        }

        // The picked group's or channel's own ducking.
        const bool picked = s.target.isNotEmpty();
        duckButton.setVisible (picked);
        duckToLabel.setVisible (picked);
        duckToBox.setVisible (picked);
        duckButton.setButtonText (s.ducks ? "Ducks" : "Doesn't duck");
        duckButton.setToggleState (s.ducks, juce::dontSendNotification);
        if (! duckToBox.isPopupActive())
        {
            juce::String sources;
            for (auto& t : s.sources)
                sources << t.id << "|" << t.name << ";";
            if (sources != sourceNames)
            {
                sourceNames = sources;
                duckToBox.clear (juce::dontSendNotification);
                duckToBox.addItem ("every beat", 1);
                duckToBox.addSeparator();
                for (int i = 0; i < (int) s.sources.size(); ++i)
                    duckToBox.addItem (s.sources[(size_t) i].name, i + 2);
            }
            int selected = 1;
            for (int i = 0; i < (int) s.sources.size(); ++i)
                if (s.sources[(size_t) i].id == s.duckTo && s.duckTo.isNotEmpty())
                    selected = i + 2;
            duckToBox.setSelectedId (selected, juce::dontSendNotification);
        }
        depthLabel.setText (picked ? "how far it dips" : "how far groups dip", juce::dontSendNotification);
        const bool targetChanged = s.target != state.target;
        state = s;
        if (targetChanged)
            resized();

        filterKnob.setValue (s.filter, juce::dontSendNotification);
        washKnob.setValue (s.wash, juce::dontSendNotification);
        depthKnob.setValue (s.depth, juce::dontSendNotification);
        for (int i = 0; i < repeats.size(); ++i)
            repeats[i]->setToggleState (s.repeat == i, juce::dontSendNotification);

        // The group buttons, rebuilt only when the groups change.
        juce::String names;
        for (auto& g : s.groups)
            names << g.target << "|" << g.name << "|" << (int) g.colour.getARGB() << ";";
        if (names != groupNames)
        {
            groupNames = names;
            groupButtons.clear();
            for (int i = 0; i < (int) s.groups.size(); ++i)
            {
                const auto& g = s.groups[(size_t) i];
                auto* b = groupButtons.add (new RightClickable<juce::TextButton> (g.name));
                b->setColour (juce::TextButton::buttonColourId, Theme::raised);
                b->setColour (juce::TextButton::buttonOnColourId, g.colour);
                b->setColour (juce::TextButton::textColourOnId, Theme::background);
                b->setTooltip ("Duck " + g.name + " on every beat");
                b->onClick = [this, i] { if (onToggleGroup) onToggleGroup (i); };
                b->onRightClick = [this, target = g.target, name = g.name] { if (onLearn) onLearn (target, name + " duck"); };
                addAndMakeVisible (b);
            }
            resized();
        }
        for (int i = 0; i < groupButtons.size() && i < (int) s.groups.size(); ++i)
            groupButtons[i]->setToggleState (s.groups[(size_t) i].on, juce::dontSendNotification);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);
        auto top = getLocalBounds().removeFromTop (38).reduced (14, 0);
        g.setColour (Theme::accent);
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText ("PERFORM on", top, juce::Justification::centredLeft);
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("Right-click anything for MIDI. A Fire's PERFORM button puts these on its pads.",
                    top, juce::Justification::centredRight);

        for (auto& [name, area] : tiles)
        {
            g.setColour (Theme::background.interpolatedWith (Theme::accent, 0.05f));
            g.fillRoundedRectangle (area.toFloat(), 5.0f);
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (name, area.reduced (10, 0).withTrimmedTop (6).withHeight (20), juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        tiles.clear();
        auto area = getLocalBounds().reduced (14);
        targetBox.setBounds (area.getX() + 108, area.getY() - 2, 250, 26);
        area.removeFromTop (28);
        auto row = area.removeFromTop (150);

        auto tile = [&] (juce::Rectangle<int> r, const char* name)
        {
            tiles.push_back ({ name, r });
            return r.reduced (10).withTrimmedTop (24);
        };

        auto repeatArea = tile (row.removeFromLeft (250), "Beat repeat (hold)");
        const int each = (repeatArea.getWidth() - 3 * 6) / 4;
        for (int i = 0; i < repeats.size(); ++i)
            repeats[i]->setBounds (repeatArea.getX() + i * (each + 6), repeatArea.getY() + 10, each, 56);
        row.removeFromLeft (12);

        auto knobTile = [&] (juce::Rectangle<int> r, const char* name, juce::Slider& knob, juce::Label& label, const char* text)
        {
            auto a = tile (r, name);
            label.setText (text, juce::dontSendNotification);
            label.setBounds (a.removeFromBottom (16));
            knob.setBounds (a);
        };
        knobTile (row.removeFromLeft (130), "Filter", filterKnob, filterLabel, "double-click: open");
        row.removeFromLeft (12);
        knobTile (row.removeFromLeft (130), "Wash", washKnob, washLabel, "reverb + echo");
        row.removeFromLeft (12);
        knobTile (row, "Duck", depthKnob, depthLabel, "how far groups dip");

        area.removeFromTop (12);
        auto duckTile = area;
        if (state.target.isNotEmpty())
        {
            auto own = tile (duckTile.removeFromRight (300), "Its ducking");
            auto line = own.withHeight (30).translated (0, 4);
            duckButton.setBounds (line.removeFromLeft (110));
            duckToLabel.setBounds (line.removeFromLeft (30));
            duckToBox.setBounds (line);
            duckTile.removeFromRight (12);
        }
        auto duckArea = tile (duckTile, "Groups that duck (every beat, or to what they're set to)");
        int x = duckArea.getX(), y = duckArea.getY() + 4;
        for (auto* b : groupButtons)
        {
            const int w = juce::jlimit (70, 200, juce::roundToInt (juce::GlyphArrangement::getStringWidth (
                              getLookAndFeel().getTextButtonFont (*b, 30), b->getButtonText())) + 24);
            if (x > duckArea.getX() && x + w > duckArea.getRight())
            {
                x = duckArea.getX();
                y += 36;
            }
            b->setBounds (x, y, w, 30);
            x += w + 6;
        }
    }

    static constexpr int panelWidth = 760, panelHeight = 300;

private:
    void timerCallback() override
    {
        if (getState)
        {
            auto s = getState();
            // Don't fight a knob being turned with the mouse.
            if (filterKnob.isMouseButtonDown()) s.filter = (float) filterKnob.getValue();
            if (washKnob.isMouseButtonDown())   s.wash = (float) washKnob.getValue();
            if (depthKnob.isMouseButtonDown())  s.depth = (float) depthKnob.getValue();
            setState (s);
        }
    }

    void setUpKnob (RightClickable<juce::Slider>& knob, double lo, double hi, double reset, const juce::String& target,
                    const juce::String& label, std::function<juce::String (double)> text)
    {
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 100, 18);
        knob.setRange (lo, hi, 0.0);
        knob.setDoubleClickReturnValue (true, reset);
        knob.setColour (juce::Slider::rotarySliderFillColourId, Theme::accent);
        knob.textFromValueFunction = std::move (text);
        knob.onRightClick = [this, target, label] { if (onLearn) onLearn (target, label); };
        addAndMakeVisible (knob);
        knob.updateText();
    }

    juce::OwnedArray<RightClickable<juce::TextButton>> repeats, groupButtons;
    std::array<bool, Perform::MasterFx::numRepeats> repeatDown {};
    RightClickable<juce::Slider> filterKnob, washKnob, depthKnob;
    juce::Label filterLabel, washLabel, depthLabel;
    juce::String groupNames, targetNames, sourceNames;
    juce::ComboBox targetBox, duckToBox;
    RightClickable<juce::TextButton> duckButton { "Ducks" };
    juce::Label duckToLabel;
    State state;
    bool updating = false;
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> tiles;
};
