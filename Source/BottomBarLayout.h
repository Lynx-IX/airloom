#pragma once

#include <JuceHeader.h>
#include "LooperBar.h"

// Where everything in the bottom bar goes for a given width: STOP ALL, then three labelled
// clusters - PLAY (freeze, perform, fade time, when loops come in), RECORD (the looper) and
// TEMPO. Full size if it all fits; then tighter; then PERFORM moves under the master fader;
// then tightest (the "BPM" and "Fade" labels go, the fade time says it instead). Narrower
// still (under about 1220 px of bar), RECORD gets a row of its own under PLAY and TEMPO.
// Kept apart from MainComponent so the self-test can try every window width.
struct BottomBarLayout
{
    static constexpr int oneRowHeight = 60, twoRowHeight = 116;

    int height = oneRowHeight;
    bool twoRows = false, performShown = true;
    int tightness = 0;          // PLAY and TEMPO: 0 full, 1 tighter, 2 tightest
    int looperTightness = 0;    // the RECORD buttons (full size on a row of their own)
    int fadeTextWidth = 60;
    bool fadeLabelShown = true, bpmLabelShown = true;

    juce::Rectangle<int> stop, freeze, perform, fadeLabel, fadeSlider, loopsIn, looper,
                         beats, bpmLabel, bpm, sync, click, tap;
    std::array<juce::Rectangle<int>, 3> clusters;   // PLAY, RECORD, TEMPO frames

    // `bar` is the strip along the bottom, `height` tall (see heightFor).
    static int heightFor (int width)    { return choose (width).twoRows ? twoRowHeight : oneRowHeight; }

    static BottomBarLayout forBar (juce::Rectangle<int> bar)
    {
        const auto c = choose (bar.getWidth());
        const auto& z = *c.sizes;

        BottomBarLayout l;
        l.height = c.twoRows ? twoRowHeight : oneRowHeight;
        l.twoRows = c.twoRows;
        l.performShown = c.perform;
        l.tightness = z.tightness;
        l.looperTightness = c.twoRows ? 0 : z.tightness;
        l.fadeTextWidth = z.fadeText;
        l.fadeLabelShown = z.fadeLabel > 0;
        l.bpmLabelShown = z.bpmLabel > 0;

        auto bottom = bar;
        juce::Rectangle<int> recordRow;
        if (c.twoRows)
        {
            recordRow = bottom.removeFromBottom (52);
            bottom.removeFromBottom (4);
        }

        l.stop = bottom.removeFromLeft (z.stop);
        bottom.removeFromLeft (z.clusterGap);
        auto play = bottom.removeFromLeft (playWidthOf (z, c.perform));
        auto tempo = bottom.removeFromRight (tempoWidthOf (z));
        bottom.removeFromLeft (z.clusterGap);
        bottom.removeFromRight (z.clusterGap);
        // RECORD sits between them; it widens for the looper's status line, then stays centred.
        // On a row of its own it takes the whole row, so the status line has room.
        const int recordMin = z.pad * 2 + LooperBar::buttonsWidthFor (z.tightness);
        auto record = c.twoRows ? recordRow
                                : bottom.withSizeKeepingCentre (juce::jmin (bottom.getWidth(), recordMin + 380), bottom.getHeight());
        l.clusters = { play.reduced (0, 2), record.reduced (0, 2), tempo.reduced (0, 2) };
        auto row = [&z] (juce::Rectangle<int> r) { return r.reduced (z.pad, 0).withSizeKeepingCentre (r.getWidth() - z.pad * 2, 40); };

        auto p = row (play);
        l.freeze = p.removeFromLeft (z.freeze);
        p.removeFromLeft (z.gap);
        if (c.perform)
        {
            l.perform = p.removeFromLeft (z.perform);
            p.removeFromLeft (z.gap);
        }
        l.fadeLabel = p.removeFromLeft (z.fadeLabel);
        l.fadeSlider = p.removeFromLeft (z.fadeSlider);
        p.removeFromLeft (z.gap);
        l.loopsIn = p.removeFromLeft (z.loopsIn).reduced (0, 4);

        l.looper = row (record);

        auto t = row (tempo);
        l.beats = t.removeFromLeft (z.beats).reduced (0, 8);
        t.removeFromLeft (z.gap);
        l.bpmLabel = t.removeFromLeft (z.bpmLabel).withTrimmedRight (6);
        l.bpm = t.removeFromLeft (z.bpm);
        t.removeFromLeft (z.gap);
        l.sync = t.removeFromLeft (z.sync);
        t.removeFromLeft (z.gap);
        l.click = t.removeFromLeft (z.click);
        t.removeFromLeft (z.gap);
        l.tap = t.removeFromLeft (z.tap);
        return l;
    }

private:
    struct Sizes { int tightness, pad, gap, clusterGap, stop, freeze, perform, fadeLabel, fadeSlider, fadeText,
                   loopsIn, beats, bpmLabel, bpm, sync, click, tap; };
    static constexpr Sizes full     { 0, 8, 8, 14, 130, 104, 104, 72, 150, 60, 130, 110, 40, 104, 62, 68, 62 },
                           tighter  { 1, 8, 6, 10, 100, 84, 90, 40, 124, 48, 120, 92, 0, 84, 56, 60, 54 },
                           tightest { 2, 6, 4, 6, 88, 74, 90, 0, 136, 74, 108, 76, 0, 80, 54, 58, 52 };

    static int playWidthOf (const Sizes& z, bool withPerform)
    {
        return z.pad * 2 + z.freeze + z.gap + (withPerform ? z.perform + z.gap : 0) + z.fadeLabel + z.fadeSlider + z.gap + z.loopsIn;
    }
    static int tempoWidthOf (const Sizes& z)
    {
        return z.pad * 2 + z.beats + z.gap + z.bpmLabel + z.bpm + z.gap + z.sync + z.gap + z.click + z.gap + z.tap;
    }
    static int oneRowNeeds (const Sizes& z, bool withPerform)
    {
        return z.stop + z.clusterGap * 3 + playWidthOf (z, withPerform) + z.pad * 2 + LooperBar::buttonsWidthFor (z.tightness) + tempoWidthOf (z);
    }
    static int topRowNeeds (const Sizes& z, bool withPerform)
    {
        return z.stop + z.clusterGap * 2 + playWidthOf (z, withPerform) + tempoWidthOf (z);
    }

    struct Choice { const Sizes* sizes; bool twoRows, perform; };
    static Choice choose (int width)
    {
        if (oneRowNeeds (tightest, false) <= width)
        {
            const Sizes* z = oneRowNeeds (full, true) <= width ? &full : oneRowNeeds (tighter, false) <= width ? &tighter : &tightest;
            return { z, false, oneRowNeeds (*z, true) <= width };
        }
        // Two rows: the top one holds STOP ALL, PLAY and TEMPO, at the roomiest size that fits.
        const Choice tries[] = { { &full, true, true }, { &tighter, true, true }, { &tighter, true, false },
                                 { &tightest, true, true }, { &tightest, true, false } };
        for (const auto& t : tries)
            if (topRowNeeds (*t.sizes, t.perform) <= width)
                return t;
        return { &tightest, true, false };
    }
};
