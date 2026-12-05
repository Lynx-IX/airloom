#pragma once

#include <JuceHeader.h>
#include "Remix.h"
#include "Theme.h"

// The channel card: what a channel's right-click offers, laid out in tiles like the effects panel.
// Settings show their state, and it stays open for several changes in a row. Its buttons report
// the same choice numbers as the channel menu, so MainComponent handles both the same way.
class ChannelPanel : public juce::Component
{
public:
    struct State
    {
        juce::String title, keyText, transposeText, matchText, againText;
        bool hasFile = false, oneShot = false, reverse = false, follows = false, shaped = false;
        bool playing = false, canUndoDub = false, canMatch = false, canChop = false, again = false;
        bool canMoveLeft = false, canMoveRight = false, canSetBpm = false;
        int smoothIndex = 0, semitones = 0;

        juce::String signature() const
        {
            juce::StringArray s { title, keyText, transposeText, matchText, againText };
            for (bool b : { hasFile, oneShot, reverse, follows, shaped, playing, canUndoDub, canMatch,
                            canChop, again, canMoveLeft, canMoveRight, canSetBpm })
                s.add (b ? "1" : "0");
            s.add (juce::String (smoothIndex));
            s.add (juce::String (semitones));
            return s.joinIntoString ("|");
        }
    };

    enum class More { tempo, transpose, everything };

    std::function<void (int choice)> onChoice;                    // the channel menu's numbers
    std::function<void (More, juce::Component& from)> onMore;     // a menu for the rarer settings

    ChannelPanel (const State& initial, juce::Colour colour) : accent (colour)
    {
        setState (initial);
    }

    // Rebuilt only when something it shows has changed (it's refreshed from a timer too).
    void setState (const State& s)
    {
        if (built && s.signature() == state.signature())
            return;
        state = s;
        built = true;
        rebuild();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);
        auto top = getLocalBounds().removeFromTop (pad + headerHeight).reduced (pad, 0).withTrimmedTop (pad - 4);
        g.setColour (accent);
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText (state.title.toUpperCase() + (state.hasFile ? "  CHANNEL" : ""), top, juce::Justification::centredLeft);
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("Changes happen at once. Esc or a click outside closes it.", top, juce::Justification::centredRight);

        for (auto& t : tiles)
        {
            g.setColour (Theme::background.interpolatedWith (accent, 0.05f));
            g.fillRoundedRectangle (t.area.toFloat(), 5.0f);
            auto head = t.area.reduced (inner, 0).withTrimmedTop (inner - 2).withHeight (22);
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (t.name, head, juce::Justification::centredLeft);
            if (t.note.isNotEmpty())
            {
                g.setColour (Theme::textDim);
                g.setFont (juce::FontOptions (12.0f));
                g.drawText (t.note, head.withTrimmedLeft (juce::roundToInt (juce::GlyphArrangement::getStringWidth (
                                        juce::Font (juce::FontOptions (14.0f, juce::Font::bold)), t.name)) + 10),
                            juce::Justification::centredLeft, true);
            }
            g.setColour (Theme::textDim);
            g.setFont (juce::FontOptions (12.0f));
            for (auto& [text, area] : t.labels)
                g.drawText (text, area, juce::Justification::bottomLeft, true);
        }
    }

    void resized() override
    {
        layout();
    }

private:
    static constexpr int panelWidth = 960, pad = 14, headerHeight = 24, gap = 12, inner = 10,
                         lineHeight = 28, labelHeight = 18, itemGap = 6;

    struct Line
    {
        juce::String label;
        std::vector<juce::Component*> items;
    };

    struct Tile
    {
        juce::String name, note;
        bool wide = false;
        std::vector<Line> lines;
        juce::Rectangle<int> area;
        std::vector<std::pair<juce::String, juce::Rectangle<int>>> labels;
    };

    // Choices that change the set's layout or open a dialog: the card closes first.
    static bool closesCard (int id)
    {
        return id == 1 || id == 2 || id == 60 || (id >= 5 && id <= 8) || (id >= 500 && id <= 505);
    }

    juce::TextButton* button (const juce::String& text, int id, bool enabled = true, bool on = false)
    {
        auto* b = buttons.add (new juce::TextButton (text));
        b->setColour (juce::TextButton::buttonColourId, Theme::raised);
        b->setColour (juce::TextButton::buttonOnColourId, accent);
        b->setColour (juce::TextButton::textColourOffId, Theme::text);
        b->setColour (juce::TextButton::textColourOnId, Theme::background);
        b->setToggleState (on, juce::dontSendNotification);
        b->setEnabled (enabled);
        b->onClick = [this, id]
        {
            // Later: the card may rebuild (deleting this button) once the choice is made.
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<ChannelPanel> (this), id]
            {
                if (safe != nullptr)
                    safe->choose (id);
            });
        };
        addAndMakeVisible (b);
        return b;
    }

    juce::TextButton* moreButton (const juce::String& text, More which, bool enabled = true)
    {
        auto* b = button (text, 0, enabled);
        b->onClick = [this, which, b]
        {
            if (onMore)
                onMore (which, *b);
        };
        return b;
    }

    juce::Label* label (const juce::String& text)
    {
        auto* l = texts.add (new juce::Label ({}, text));
        l->setFont (juce::FontOptions (14.0f, juce::Font::bold));
        l->setColour (juce::Label::textColourId, Theme::text);
        l->setJustificationType (juce::Justification::centred);
        addAndMakeVisible (l);
        return l;
    }

    void choose (int id)
    {
        if (closesCard (id))
            if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
                box->dismiss();
        if (onChoice)
            onChoice (id);
    }

    void rebuild()
    {
        buttons.clear();
        texts.clear();
        tiles.clear();
        const auto& s = state;
        const bool loop = s.hasFile && ! s.oneShot;

        // Sample
        {
            Tile t { "Sample" };
            if (s.hasFile)
                t.lines.push_back ({ {}, { button ("Replace...", 1), button ("Rename...", 2),
                                           button (s.shaped ? "Edit sample (shaped)..." : "Edit sample...", 60) } });
            else
                t.lines.push_back ({ {}, { button ("Load sample...", 1) } });
            tiles.push_back (std::move (t));
        }

        // Playback
        {
            Tile t { "Playback" };
            Line l;
            l.items = { button ("Loop", 3, true, ! s.oneShot), button ("Play once", 4, true, s.oneShot) };
            if (s.hasFile)
                l.items.push_back (button ("Reversed", 50, true, s.reverse));
            t.lines.push_back (l);
            if (loop)
            {
                const char* names[] = { "Off", "0.5 s", "1 s", "2 s", "4 s", "8 s" };
                Line smooth { "Smooth loop point (blend the end into the start)" };
                for (int i = 0; i < (int) std::size (names); ++i)
                    smooth.items.push_back (button (names[i], 30 + i, true, s.smoothIndex == i));
                t.lines.push_back (smooth);
            }
            tiles.push_back (std::move (t));
        }

        // Tempo and key
        if (s.hasFile)
        {
            Tile t { "Tempo and key", s.keyText };
            if (loop)
                t.lines.push_back ({ {}, { button ("Follow the tempo", 61, true, s.follows),
                                           moreButton ("Set BPM from it...", More::tempo, s.canSetBpm) } });
            Line tr { "Transpose" };
            tr.items = { button (juce::String::fromUTF8 ("\xe2\x88\x92"), 312 + s.semitones - 1, s.semitones > -12),
                         label (s.transposeText),
                         button ("+", 312 + s.semitones + 1, s.semitones < 12),
                         moreButton ("Keys...", More::transpose) };
            t.lines.push_back (tr);
            if (s.canMatch)
                t.lines.push_back ({ {}, { button (s.matchText, 345) } });
            tiles.push_back (std::move (t));
        }

        // Make something new
        if (s.hasFile)
        {
            Tile t { "Make something new" };
            t.wide = true;
            Line chop { "Chop to pads (a new group of one-shots)" };
            chop.items = { button ("Hits, up to 16", 500, s.canChop), button ("Hits, up to 32", 501, s.canChop) };
            for (int k = 0; k < 4; ++k)
                chop.items.push_back (button (juce::String (4 << k) + " parts", 502 + k, s.canChop));
            t.lines.push_back (chop);

            if (loop)
            {
                if (s.again)
                    t.lines.push_back ({ "Auto-chop (a new loop beside this one)", { button (s.againText, 650) } });
                auto presets = [&] (const juce::String& name, std::initializer_list<int> list)
                {
                    Line l { (t.lines.size() == 1 ? "Auto-chop (a new loop beside this one): " : "") + name };
                    for (int p : list)
                        l.items.push_back (button (Remix::name (p), 600 + p));
                    t.lines.push_back (l);
                };
                presets ("Favourites", { Remix::shuffleBar, Remix::surprise, Remix::halfTime, Remix::stutterFill, Remix::reverseTail, Remix::boomBap });
                presets ("Grooves", { Remix::doubleTime, Remix::fourFloor, Remix::jungle, Remix::trapHats });
                presets ("Fills (at the end of the loop)", { Remix::snareRoll, Remix::dropOut, Remix::tapeStop });
                presets ("Feel", { Remix::skipSwing, Remix::ghostNotes, Remix::pitched, Remix::reverseSprinkle, Remix::mirror });
                presets ("Vocals, melodies, pads", { Remix::glitch, Remix::stutterVocal, Remix::reverseSwells });

                Line dub { "Overdub" };
                dub.items = { button (s.playing ? "Overdub on this loop" : "Overdub (play it first)", 40, s.playing) };
                if (s.canUndoDub)
                    dub.items.push_back (button ("Undo last overdub", 41));
                t.lines.push_back (dub);
            }
            tiles.push_back (std::move (t));
        }

        // Channel
        {
            Tile t { "Channel" };
            t.lines.push_back ({ {}, { button ("< Move left", 5, s.canMoveLeft), button ("Move right >", 6, s.canMoveRight) } });
            Line l;
            if (s.hasFile)
                l.items.push_back (button ("Clear", 7));
            auto* remove = button ("Remove channel", 8);
            remove->setColour (juce::TextButton::textColourOffId, Theme::danger);
            l.items.push_back (remove);
            t.lines.push_back (l);
            t.lines.push_back ({ {}, { moreButton ("Everything as a menu...", More::everything) } });
            tiles.push_back (std::move (t));
        }

        setSize (panelWidth, layout());
        repaint();
    }

    int widthOf (juce::Component* c) const
    {
        if (auto* b = dynamic_cast<juce::TextButton*> (c))
            return juce::roundToInt (juce::GlyphArrangement::getStringWidth (
                       const_cast<ChannelPanel*> (this)->getLookAndFeel().getTextButtonFont (*b, lineHeight), b->getButtonText())) + 22;
        if (auto* l = dynamic_cast<juce::Label*> (c))
            return juce::jmax (96, juce::roundToInt (juce::GlyphArrangement::getStringWidth (l->getFont(), l->getText())) + 16);
        return 80;
    }

    // Places one tile's contents from the top of its area; returns the height it needs.
    int layoutTile (Tile& t)
    {
        t.labels.clear();
        const int x = t.area.getX() + inner, w = t.area.getWidth() - inner * 2;
        int y = t.area.getY() + inner + 24;
        for (auto& line : t.lines)
        {
            if (line.label.isNotEmpty())
            {
                t.labels.push_back ({ line.label, { x, y, w, labelHeight - 3 } });
                y += labelHeight;
            }
            int cx = x;
            for (auto* c : line.items)
            {
                const int iw = juce::jmin (w, widthOf (c));
                if (cx > x && cx + iw > x + w)
                {
                    cx = x;
                    y += lineHeight + itemGap;
                }
                c->setBounds (cx, y, iw, lineHeight);
                cx += iw + itemGap;
            }
            y += lineHeight + 8;
        }
        return y - 8 + inner - t.area.getY();
    }

    // Tiles fill three columns, a row at a time; the tiles in a row share its height.
    int layout()
    {
        const int columnWidth = (panelWidth - pad * 2 - gap * 2) / 3;
        int y = pad + headerHeight + 6, column = 0, rowHeight = 0;
        std::vector<Tile*> row;
        auto finishRow = [&]
        {
            for (auto* t : row)
                t->area.setHeight (rowHeight);
            if (! row.empty())
                y += rowHeight + gap;
            row.clear();
            column = 0;
            rowHeight = 0;
        };

        for (auto& t : tiles)
        {
            const int span = t.wide ? 2 : 1;
            if (column + span > 3)
                finishRow();
            t.area = { pad + column * (columnWidth + gap), y, span * columnWidth + (span - 1) * gap, 0 };
            rowHeight = juce::jmax (rowHeight, layoutTile (t));
            row.push_back (&t);
            column += span;
        }
        finishRow();
        return y - gap + pad;
    }

    State state;
    bool built = false;
    juce::Colour accent;
    juce::OwnedArray<juce::TextButton> buttons;
    juce::OwnedArray<juce::Label> texts;
    std::vector<Tile> tiles;
};
