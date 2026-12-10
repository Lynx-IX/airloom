#pragma once

#include <JuceHeader.h>
#include <set>
#include "Theme.h"

// A card made from a menu: what a group's, instrument's or input's right-click offers, laid out
// in tiles like the channel card, showing each setting's state and staying open for several
// changes. It's built from the very menu the right-click used to show (and still can, from
// "Everything as a menu..."), and its buttons send that menu's numbers to the menu's own
// handler - so the card and the menu never disagree.
//
// A button mirrors one menu item (its tick, whether it's enabled; its text unless given a
// shorter one). A "more" button pops one of the menu's submenus (found by the start of its
// title, which often says the current setting). Anything in the menu that the layout leaves
// out still appears, in an "Other" tile, so nothing is lost when the menu grows.
class MenuCard : public juce::Component, private juce::Timer
{
public:
    struct Built
    {
        juce::PopupMenu menu;
        std::function<void (int)> handle;
    };

    struct Entry
    {
        int id = 0;                // > 0: mirrors this item of the menu
        juce::String submenu;      // or: pops the submenu whose title starts with this
        juce::String text;         // shown instead of the item's own text (the full text is its tooltip)
        bool danger = false;       // drawn red (removing things)
    };
    struct Line
    {
        juce::String label;        // a line of explanation above the buttons
        std::vector<Entry> entries;
    };
    struct Tile
    {
        juce::String name;
        std::vector<Line> lines;
    };

    // 'build' makes the menu as it is now (called again for every refresh and every choice).
    // Choices in 'closing' open something else (a dialog, another panel) or remove what the card
    // is for, so the card closes first.
    MenuCard (std::function<Built()> buildMenu, std::vector<Tile> layoutTiles, std::set<int> closingIds,
              juce::Colour colour, juce::String kindName)
        : build (std::move (buildMenu)), spec (std::move (layoutTiles)), closing (std::move (closingIds)),
          accent (colour), kind (std::move (kindName))
    {
        refresh();
        startTimer (600);   // picks up changes made elsewhere (MIDI, the Fire, another window)
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);
        auto top = getLocalBounds().removeFromTop (pad + headerHeight).reduced (pad, 0).withTrimmedTop (pad - 4);
        g.setColour (accent);
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText (title.toUpperCase() + "  " + kind, top, juce::Justification::centredLeft, true);
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("Changes happen at once. Esc or a click outside closes it.", top, juce::Justification::centredRight);

        for (auto& t : tiles)
        {
            g.setColour (Theme::background.interpolatedWith (accent, 0.05f));
            g.fillRoundedRectangle (t.area.toFloat(), 5.0f);
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (t.name, t.area.reduced (inner, 0).withTrimmedTop (inner - 2).withHeight (22), juce::Justification::centredLeft);
            g.setColour (Theme::textDim);
            g.setFont (juce::FontOptions (12.0f));
            for (auto& [text, area] : t.labels)
                g.drawText (text, area, juce::Justification::bottomLeft, true);
        }
    }

    void resized() override   { layout(); }

    // Rebuilds the buttons if anything the menu shows has changed.
    void refresh()
    {
        auto now = build();
        if (now.menu.getNumItems() == 0)   // what it was for has gone
        {
            stopTimer();
            if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
                box->dismiss();
            return;
        }
        const auto sig = signature (now.menu);
        if (sig == lastSignature && ! tiles.empty())
            return;
        lastSignature = sig;
        current = std::move (now);
        rebuild();
    }

private:
    static constexpr int panelWidth = 960, pad = 14, headerHeight = 24, gap = 12, inner = 10,
                         lineHeight = 28, labelHeight = 18, itemGap = 6;

    struct PlacedLine
    {
        juce::String label;
        std::vector<juce::Component*> items;
    };
    struct PlacedTile
    {
        juce::String name;
        std::vector<PlacedLine> lines;
        juce::Rectangle<int> area;
        std::vector<std::pair<juce::String, juce::Rectangle<int>>> labels;
    };

    void timerCallback() override   { refresh(); }

    static juce::String signature (const juce::PopupMenu& menu)
    {
        juce::String s;
        juce::PopupMenu::MenuItemIterator it (menu, true);
        while (it.next())
        {
            const auto& item = it.getItem();
            s << item.itemID << '|' << item.text << '|' << (int) item.isTicked << (int) item.isEnabled << '\n';
        }
        return s;
    }

    static const juce::PopupMenu::Item* findItem (const juce::PopupMenu& menu, int id)
    {
        juce::PopupMenu::MenuItemIterator it (menu);
        while (it.next())
            if (it.getItem().itemID == id && it.getItem().subMenu == nullptr)
                return &it.getItem();
        return nullptr;
    }

    static const juce::PopupMenu::Item* findSubmenu (const juce::PopupMenu& menu, const juce::String& start)
    {
        juce::PopupMenu::MenuItemIterator it (menu);
        while (it.next())
            if (it.getItem().subMenu != nullptr && it.getItem().text.startsWith (start))
                return &it.getItem();
        return nullptr;
    }

    juce::TextButton* makeButton (const juce::String& text, const juce::String& tooltip, bool enabled, bool on, bool danger)
    {
        auto* b = buttons.add (new juce::TextButton (text));
        b->setColour (juce::TextButton::buttonColourId, Theme::raised);
        b->setColour (juce::TextButton::buttonOnColourId, accent);
        b->setColour (juce::TextButton::textColourOffId, danger ? Theme::danger : Theme::text);
        b->setColour (juce::TextButton::textColourOnId, Theme::background);
        b->setToggleState (on, juce::dontSendNotification);
        b->setEnabled (enabled);
        b->setWantsKeyboardFocus (false);
        if (tooltip != text)
            b->setTooltip (tooltip);
        addAndMakeVisible (b);
        return b;
    }

    // A button for one menu item.
    juce::TextButton* itemButton (const juce::PopupMenu::Item& item, const juce::String& text, bool danger)
    {
        auto* b = makeButton (text.isNotEmpty() ? text : item.text, item.text, item.isEnabled, item.isTicked, danger);
        b->onClick = [this, id = item.itemID]
        {
            // Later: the card rebuilds (deleting this button) once the choice is made.
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MenuCard> (this), id]
            {
                if (safe != nullptr)
                    safe->choose (id);
            });
        };
        return b;
    }

    // A button that pops a submenu (or, with no title, the whole menu).
    juce::TextButton* submenuButton (const juce::String& start, const juce::String& text, bool enabled)
    {
        auto* b = makeButton (text, text, enabled, false, false);
        b->onClick = [this, start, b]
        {
            auto fresh = build();
            juce::PopupMenu sub;
            if (start.isEmpty())
                sub = fresh.menu;
            else if (auto* item = findSubmenu (fresh.menu, start))
                sub = *item->subMenu;
            else
                return;
            auto handle = fresh.handle;
            sub.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (b),
                               [safe = juce::Component::SafePointer<MenuCard> (this), handle] (int r)
            {
                if (r == 0)
                    return;
                if (safe != nullptr)
                    safe->choose (r, handle);
                else if (handle)
                    handle (r);
            });
        };
        return b;
    }

    void choose (int id, std::function<void (int)> handle = {})
    {
        if (! handle)
            handle = build().handle;   // the menu as it is now, as the right-click would be
        const bool closes = closing.count (id) > 0;
        if (closes)
            if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
                box->dismiss();
        if (handle)
            handle (id);
        if (! closes)
            refresh();
    }

    void rebuild()
    {
        buttons.clear();
        tiles.clear();
        const auto& menu = current.menu;

        // The title: the menu's heading.
        {
            juce::PopupMenu::MenuItemIterator it (menu);
            if (it.next() && it.getItem().isSectionHeader)
                title = it.getItem().text;
        }

        std::set<int> placedIds;
        juce::StringArray placedSubmenus;
        for (const auto& t : spec)
        {
            PlacedTile placed { t.name };
            for (const auto& line : t.lines)
            {
                PlacedLine pl { line.label };
                for (const auto& e : line.entries)
                {
                    if (e.id > 0)
                    {
                        if (auto* item = findItem (menu, e.id))
                        {
                            pl.items.push_back (itemButton (*item, e.text, e.danger));
                            placedIds.insert (e.id);
                        }
                    }
                    else if (auto* item = findSubmenu (menu, e.submenu))
                    {
                        pl.items.push_back (submenuButton (e.submenu, (e.text.isNotEmpty() ? e.text : item->text) + "...", item->isEnabled));
                        placedSubmenus.add (item->text);
                    }
                }
                if (! pl.items.empty())
                    placed.lines.push_back (std::move (pl));
            }
            if (! placed.lines.empty())
                tiles.push_back (std::move (placed));
        }

        // Whatever the layout didn't place, so nothing in the menu is out of reach.
        PlacedLine rest;
        juce::PopupMenu::MenuItemIterator it (menu);
        while (it.next())
        {
            const auto& item = it.getItem();
            if (item.isSectionHeader || item.isSeparator || item.text.isEmpty())
                continue;
            if (item.subMenu != nullptr && ! placedSubmenus.contains (item.text))
                rest.items.push_back (submenuButton (item.text, item.text + "...", item.isEnabled));
            else if (item.subMenu == nullptr && item.itemID > 0 && placedIds.count (item.itemID) == 0)
                rest.items.push_back (itemButton (item, {}, false));
        }
        if (rest.items.empty() && ! tiles.empty())
            tiles.back().lines.push_back ({ {}, { submenuButton ({}, "Everything as a menu...", true) } });
        else
        {
            rest.items.push_back (submenuButton ({}, "Everything as a menu...", true));
            tiles.push_back ({ "Other", { rest } });
        }

        setSize (panelWidth, layout());
        repaint();
    }

    int widthOf (juce::Component* c) const
    {
        if (auto* b = dynamic_cast<juce::TextButton*> (c))
            return juce::roundToInt (juce::GlyphArrangement::getStringWidth (
                       const_cast<MenuCard*> (this)->getLookAndFeel().getTextButtonFont (*b, lineHeight), b->getButtonText())) + 22;
        return 80;
    }

    // Places one tile's contents from the top of its area; returns the height it needs.
    int layoutTile (PlacedTile& t)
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
        std::vector<PlacedTile*> row;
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
            if (column == 3)
                finishRow();
            t.area = { pad + column * (columnWidth + gap), y, columnWidth, 0 };
            rowHeight = juce::jmax (rowHeight, layoutTile (t));
            row.push_back (&t);
            ++column;
        }
        finishRow();
        return y - gap + pad;
    }

    std::function<Built()> build;
    std::vector<Tile> spec;
    std::set<int> closing;
    juce::Colour accent;
    juce::String kind, title, lastSignature;
    Built current;
    juce::OwnedArray<juce::TextButton> buttons;
    std::vector<PlacedTile> tiles;
};
