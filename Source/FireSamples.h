#pragma once

#include <JuceHeader.h>
#include "LiveSet.h"

// The Akai Fire's SAMPLES page: every group's samples on its 16 x 4 pads, in the order on screen.
// Each group takes a block of eight pads, two blocks to a line (a bigger group goes on into the
// next blocks); groups without samples are left out. Four lines show at a time.
struct FireSamples
{
    using Row = LiveSet::Row;
    static constexpr int perBlock = 8, blocksPerLine = 2, linesShown = 4;

    struct Block { int row = -1, firstSlot = 0; };
    struct Place { int row = -1, slot = -1; };

    std::vector<Block> blocks;

    explicit FireSamples (const std::vector<Row>& rows)
    {
        for (size_t r = 0; r < rows.size(); ++r)
        {
            int used = 0;   // up to the last channel with a sample
            for (size_t s = 0; s < rows[r].slots.size(); ++s)
                if (rows[r].slots[s].file != juce::File())
                    used = (int) s + 1;
            for (int first = 0; first < used; first += perBlock)
                blocks.push_back ({ (int) r, first });
        }
    }

    int numLines() const               { return ((int) blocks.size() + blocksPerLine - 1) / blocksPerLine; }
    int lastTopLine() const            { return juce::jmax (0, numLines() - linesShown); }
    int limitTopLine (int line) const  { return juce::jlimit (0, lastTopLine(), line); }

    // What a pad (0 is top-left, 16 to a line) plays with this line at the top; row -1: nothing.
    Place at (int pad, int topLine, const std::vector<Row>& rows) const
    {
        const int line = limitTopLine (topLine) + pad / 16, col = pad % 16;
        const int b = line * blocksPerLine + col / perBlock;
        if (pad < 0 || pad >= 64 || b >= (int) blocks.size())
            return {};

        const auto& block = blocks[(size_t) b];
        const auto& slots = rows[(size_t) block.row].slots;
        const int slot = block.firstSlot + col % perBlock;
        if (slot >= (int) slots.size() || slots[(size_t) slot].file == juce::File())
            return {};
        return { block.row, slot };
    }

    // The groups showing, in order, each once.
    juce::StringArray namesShown (int topLine, const std::vector<Row>& rows) const
    {
        juce::StringArray names;
        const int first = limitTopLine (topLine) * blocksPerLine;
        for (int b = first, lastRow = -1; b < juce::jmin ((int) blocks.size(), first + linesShown * blocksPerLine); ++b)
            if (const int r = blocks[(size_t) b].row; r != lastRow)
            {
                names.add (rows[(size_t) r].name);
                lastRow = r;
            }
        return names;
    }
};
