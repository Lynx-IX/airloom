#pragma once

#include <JuceHeader.h>
#include "LoopPlayer.h"
#include "Theme.h"

// Edit sample: a channel's sample as a waveform, with handles to trim its start and end and
// shape its fade in and out, its gain, Normalise and Reset. Nothing is written into the file:
// each change goes to onChange, which saves it with the channel and plays the new version.
// The waveform is the sample as it plays (reversed if the channel is), before its trim.
// It zooms (wheel, + / -, or straight to a handle) down to a few milliseconds across, where
// the wave itself shows; the arrow keys then nudge the last handle touched by 1 ms.
// A ruler along the top shows the time, and needles show where the channel (white) and the
// CUE preview (orange) are in the sample as they play, so cuts can be put on the right spot.
class SampleEditor : public juce::Component, private juce::Timer
{
public:
    std::function<void (const SampleShape&)> onChange;
    std::function<void()> onPlay;          // PLAY / STOP: the channel itself
    std::function<void()> onCue;           // CUE: hear the trimmed sample in the cue output only (set when there is one)
    std::function<bool()> isCueing;
    std::function<bool()> isPlaying;
    std::function<double()> playheadSeconds;   // where the channel is, on this timeline (< 0: not playing)
    std::function<double()> cueProgress;       // how far through the CUE preview (0 to 1; < 0: none)

    // Where a loop playing 'fraction' of the way through is on the editor's timeline: inside the
    // trim, less the bit a smoothed loop point blends into its start (as makeSeamlessLoop does).
    static double timelineAt (double fraction, const SampleShape& shape, double wholeSeconds, double seamSeconds)
    {
        const double end = shape.end > 0.0 ? juce::jmin (shape.end, wholeSeconds) : wholeSeconds;
        const double trimmed = juce::jmax (0.0, end - shape.start);
        const double seam = juce::jlimit (0.0, trimmed / 3.0, seamSeconds);
        return shape.start + juce::jlimit (0.0, 1.0, fraction) * (trimmed - seam);
    }

    // beatSeconds > 0 and isLoop: the end can snap so the loop is a whole number of beats.
    SampleEditor (const juce::String& name, LoopClipPtr sample, const SampleShape& initial, juce::Colour accent,
                  bool isLoop, double beatSeconds, int beatsPerBar)
        : title (name), clip (std::move (sample)), shape (initial), colour (accent),
          loop (isLoop), beat (beatSeconds), barBeats (juce::jmax (1, beatsPerBar))
    {
        length = clip != nullptr ? clip->data.getNumSamples() / clip->sampleRate : 0.0;

        for (auto* b : { &playButton, &normaliseButton, &resetButton })
        {
            addAndMakeVisible (b);
            b->setWantsKeyboardFocus (false);
        }
        playButton.onClick = [this] { if (onPlay) onPlay(); };
        addChildComponent (cueButton);
        cueButton.setWantsKeyboardFocus (false);
        cueButton.setTooltip ("Hear the trimmed sample in your headphones (the cue output) only - the audience doesn't");
        cueButton.onClick = [this] { cuedShape = shape; if (onCue) onCue(); };
        normaliseButton.setTooltip ("Gain that brings the loudest moment to just under full scale");
        normaliseButton.onClick = [this] { normalise(); };
        resetButton.setTooltip ("Back to the whole sample, no fades, no gain");
        resetButton.onClick = [this] { shape = {}; gain.setValue (0.0, juce::dontSendNotification); changed (true); };

        addAndMakeVisible (snapButton);
        snapButton.setButtonText ("Snap to beats");
        snapButton.setToggleState (loop && beat > 0.0, juce::dontSendNotification);
        snapButton.setVisible (loop && beat > 0.0);
        snapButton.setWantsKeyboardFocus (false);
        snapButton.setColour (juce::ToggleButton::tickColourId, colour);

        addAndMakeVisible (gainLabel);
        gainLabel.setText ("Gain", juce::dontSendNotification);
        gainLabel.setColour (juce::Label::textColourId, Theme::textDim);
        addAndMakeVisible (gain);
        gain.setSliderStyle (juce::Slider::LinearHorizontal);
        gain.setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 22);
        gain.setRange (-24.0, 18.0, 0.1);
        gain.setDoubleClickReturnValue (true, 0.0);
        gain.textFromValueFunction = [] (double v) { return (v > 0 ? "+" : "") + juce::String (v, 1) + " dB"; };
        gain.setColour (juce::Slider::trackColourId, colour);
        gain.setValue (shape.gainDb, juce::dontSendNotification);
        gain.onValueChange = [this] { shape.gainDb = gain.getValue(); repaint(); if (! gain.isMouseButtonDown()) changed (true); };
        gain.onDragEnd = [this] { changed (true); };

        for (auto* b : { &zoomOutButton, &zoomInButton, &wholeButton, &toStartButton, &toEndButton })
        {
            addAndMakeVisible (b);
            b->setWantsKeyboardFocus (false);
        }
        zoomOutButton.setTooltip ("Zoom out (mouse wheel down)");
        zoomInButton.setTooltip ("Zoom in (mouse wheel up, over the waveform)");
        wholeButton.setTooltip ("Show the whole sample (or double-click the waveform)");
        toStartButton.setTooltip ("Zoom in close on the start of the trim");
        toEndButton.setTooltip ("Zoom in close on the end of the trim");
        zoomOutButton.onClick = [this] { zoomAround (viewStart + viewLength / 2.0, 2.0); };
        zoomInButton.onClick = [this] { zoomAround (focusTime(), 0.5); };
        wholeButton.onClick = [this] { setView (0.0, length); };
        toStartButton.onClick = [this] { lastHandle = Handle::start; setView (shape.start - 0.05, 0.1); };
        toEndButton.onClick = [this] { lastHandle = Handle::end; setView (endSeconds() - 0.05, 0.1); };

        setWantsKeyboardFocus (true);
        buildOverview();
        viewLength = length;
        buildPeaks();
        setSize (760, 322);
        startTimerHz (30);   // the needles move smoothly
    }

    // What the waveform shows: from 'start', 'seconds' long (kept inside the sample, and at least
    // a few milliseconds across).
    void setView (double start, double seconds)
    {
        viewLength = juce::jlimit (juce::jmin (length, minViewSeconds), juce::jmax (minViewSeconds, length), seconds);
        viewStart = juce::jlimit (0.0, juce::jmax (0.0, length - viewLength), start);
        buildPeaks();
        repaint();
    }

    // Zooms by 'factor' (below 1 is in), keeping 'centre' where it is on screen.
    void zoomAround (double centre, double factor)
    {
        const double fraction = viewLength > 0.0 ? (centre - viewStart) / viewLength : 0.5;
        const double newLength = viewLength * factor;
        setView (centre - fraction * newLength, newLength);
    }

    double getViewStart() const    { return viewStart; }
    double getViewLength() const   { return viewLength; }
    float xAtTime (double t) const        { return xAt (t); }
    double timeAtX (float x) const        { return secondsAt (x); }
    float minAt (int pixel) const   { return juce::isPositiveAndBelow (pixel, (int) lows.size()) ? lows[(size_t) pixel] : 0.0f; }
    float maxAt (int pixel) const   { return juce::isPositiveAndBelow (pixel, (int) peaks.size()) ? peaks[(size_t) pixel] : 0.0f; }

    // Moves the start or end of the trim by 'seconds' (the arrow keys).
    void nudge (bool end, double seconds)
    {
        if (end)
        {
            const double e = juce::jlimit (shape.start + 0.05, length, endSeconds() + seconds);
            shape.end = e >= length - 0.0005 ? 0.0 : e;
        }
        else
        {
            shape.start = juce::jlimit (0.0, endSeconds() - 0.05, shape.start + seconds);
        }
        shape.fadeIn = juce::jmin (shape.fadeIn, trimmedLength());
        shape.fadeOut = juce::jmin (shape.fadeOut, trimmedLength() - shape.fadeIn);
        changed (true);
    }

    const SampleShape& getShape() const   { return shape; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Theme::panel);

        // Title and what the trim adds up to.
        g.setColour (colour);
        g.setFont (Theme::heading (14.0f, 0.1f));
        g.drawText ("EDIT SAMPLE  -  " + title.toUpperCase(), titleArea, juce::Justification::centredLeft);
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (13.0f));
        g.drawText ("Start " + juce::String (shape.start, 3) + " s   -   End " + juce::String (endSeconds(), 3) + " s   -   "
                        + describeLength(), titleArea, juce::Justification::centredRight);

        // The waveform: dim outside the trim, inside it as it will sound (gain and fades).
        const auto r = wave.toFloat();
        Theme::drawSurface (g, r, Theme::background, 6.0f);
        const float mid = r.getCentreY(), half = r.getHeight() * 0.46f;
        const float gainNow = juce::Decibels::decibelsToGain ((float) shape.gainDb);
        const double s0 = shape.start, s1 = endSeconds();

        // Each pixel shows the highest and lowest the wave goes there, so zoomed in it's the wave
        // itself: where a note starts, where it crosses zero.
        g.setColour (Theme::panelEdge.withAlpha (0.5f));
        g.fillRect (r.getX(), mid, r.getWidth(), 1.0f);
        for (int x = 0; x < (int) peaks.size(); ++x)
        {
            const double t = secondsAt ((float) wave.getX() + (float) x + 0.5f);
            const bool inside = t >= s0 && t <= s1;
            float hi = peaks[(size_t) x], lo = lows[(size_t) x];
            if (inside)
            {
                const float scale = gainNow * envelopeAt (t);
                hi = juce::jlimit (-1.0f, 1.0f, hi * scale);
                lo = juce::jlimit (-1.0f, 1.0f, lo * scale);
            }
            g.setColour (inside ? colour.withAlpha (0.85f) : Theme::textDim.withAlpha (0.25f));
            g.fillRect ((float) wave.getX() + (float) x, mid - hi * half, 1.0f, juce::jmax (1.0f, (hi - lo) * half));
        }

        drawRuler (g, s0, s1);

        // Where the view is in the whole sample, when zoomed in.
        if (viewLength < length - 0.0005)
        {
            const auto bar = r.withTop (r.getBottom() - 3.0f).withTrimmedLeft (2.0f).withTrimmedRight (2.0f);
            g.setColour (Theme::panelEdge);
            g.fillRect (bar);
            g.setColour (colour.withAlpha (0.7f));
            g.fillRect (bar.withX (bar.getX() + (float) (viewStart / length) * bar.getWidth())
                           .withWidth (juce::jmax (3.0f, (float) (viewLength / length) * bar.getWidth())));
        }

        // Beat lines for loops, from the trim's start - held where they were while the start is
        // dragged, so they don't slide under the cut (they count from the new start once it's let go).
        const double g0 = gridFrom >= 0.0 ? gridFrom : s0;
        if (loop && beat > 0.0)
            for (int n = (int) std::floor ((juce::jmax (viewStart, s0) - g0) / beat); g0 + n * beat < juce::jmin (length, viewStart + viewLength); ++n)
            {
                const double t = g0 + n * beat;
                if (t < viewStart || t <= s0 + 1.0e-6)
                    continue;
                const float x = xAt (t);
                g.setColour (Theme::panelEdge.withAlpha (n % barBeats == 0 ? 0.9f : 0.4f));
                g.fillRect (x, r.getY() + 2.0f, 1.0f, r.getHeight() - 4.0f);
                if (n % barBeats == 0 && n >= 0)   // bar numbers, counted from the trim's start
                {
                    g.setColour (colour.withAlpha (0.8f));
                    g.setFont (juce::FontOptions (10.5f, juce::Font::bold));
                    g.drawText (juce::String (n / barBeats + 1), juce::Rectangle<float> (x + 3.0f, r.getY() + 14.0f, 30.0f, 12.0f),
                                juce::Justification::centredLeft);
                }
            }

        // Fade curves, then the handles (only what's in view).
        g.saveState();
        g.reduceClipRegion (wave.expanded (6, 0));
        juce::Path fades;
        fades.startNewSubPath (xAt (s0), r.getBottom() - 2.0f);
        for (int i = 0; i <= 24; ++i)
        {
            const double t = s0 + shape.fadeIn * i / 24.0;
            fades.lineTo (xAt (t), r.getBottom() - 2.0f - (r.getHeight() - 4.0f) * envelopeAt (t));
        }
        for (int i = 0; i <= 24; ++i)
        {
            const double t = s1 - shape.fadeOut + shape.fadeOut * i / 24.0;
            fades.lineTo (xAt (t), r.getBottom() - 2.0f - (r.getHeight() - 4.0f) * envelopeAt (t));
        }
        g.setColour (Theme::text.withAlpha (0.55f));
        g.strokePath (fades, juce::PathStrokeType (1.2f));

        auto drawEdge = [&] (double t, bool active)
        {
            const float x = xAt (t);
            g.setColour (active ? Theme::text : colour);
            g.fillRect (x - 1.0f, r.getY(), 2.0f, r.getHeight());
            g.fillRoundedRectangle (x - 5.0f, r.getBottom() - 14.0f, 10.0f, 14.0f, 3.0f);
        };
        drawEdge (s0, dragging == Handle::start);
        drawEdge (s1, dragging == Handle::end);

        auto drawFadeHandle = [&] (double t, bool active)
        {
            g.setColour (active ? Theme::text : Theme::text.withAlpha (0.75f));
            g.fillEllipse (xAt (t) - 5.0f, r.getY() + 3.0f, 10.0f, 10.0f);
        };
        drawFadeHandle (s0 + shape.fadeIn, dragging == Handle::fadeIn);
        drawFadeHandle (s1 - shape.fadeOut, dragging == Handle::fadeOut);

        g.restoreState();

        // Where it's playing: the channel (white) and the CUE preview (orange).
        drawNeedle (g, cueNeedle, Theme::warn);
        drawNeedle (g, needle, Theme::text);

        // The hint under the waveform.
        g.setColour (Theme::textDim);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("Drag the edge bars to trim, the dots to fade. Wheel zooms; arrow keys nudge 1 ms. The file is never changed.",
                    hintArea, juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (12);
        titleArea = area.removeFromTop (24);
        area.removeFromTop (6);
        ruler = area.removeFromTop (20);
        area.removeFromTop (2);
        auto controls = area.removeFromBottom (30);
        area.removeFromBottom (4);
        auto hintRow = area.removeFromBottom (22);
        area.removeFromBottom (4);
        wave = area;
        for (auto* b : { &toEndButton, &toStartButton, &wholeButton, &zoomInButton, &zoomOutButton })
        {
            b->setBounds (hintRow.removeFromRight (b == &zoomInButton || b == &zoomOutButton ? 28 : 56));
            hintRow.removeFromRight (4);
        }
        hintArea = hintRow;

        playButton.setBounds (controls.removeFromLeft (80));
        if (onCue)
        {
            controls.removeFromLeft (6);
            cueButton.setBounds (controls.removeFromLeft (64));
        }
        cueButton.setVisible (onCue != nullptr);
        controls.removeFromLeft (12);
        resetButton.setBounds (controls.removeFromRight (80));
        controls.removeFromRight (8);
        normaliseButton.setBounds (controls.removeFromRight (100));
        controls.removeFromRight (16);
        if (snapButton.isVisible())
        {
            snapButton.setBounds (controls.removeFromLeft (130));
            controls.removeFromLeft (8);
        }
        gainLabel.setBounds (controls.removeFromLeft (40));
        gain.setBounds (controls);

        buildPeaks();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = handleAt (e.position);
        if (dragging == Handle::start || dragging == Handle::end)
            lastHandle = dragging;
        gridFrom = dragging == Handle::start ? shape.start : -1.0;
        panFrom = viewStart;
        grabKeyboardFocus();
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (wave.contains (e.getPosition()) && handleAt (e.position) == Handle::none)
            setView (0.0, length);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (! wave.contains (e.getPosition()))
            return;
        if (e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY))
        {
            const float amount = std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY;
            setView (viewStart - amount * viewLength * 0.5, viewLength);
        }
        else if (w.deltaY != 0.0f)
        {
            zoomAround (secondsAt (e.position.x), w.deltaY > 0 ? 0.7 : 1.0 / 0.7);
        }
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        const bool left = key.isKeyCode (juce::KeyPress::leftKey), right = key.isKeyCode (juce::KeyPress::rightKey);
        if ((! left && ! right) || (lastHandle != Handle::start && lastHandle != Handle::end))
            return false;
        const double step = key.getModifiers().isShiftDown() ? 0.01 : 0.001;
        nudge (lastHandle == Handle::end, left ? -step : step);
        return true;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        // Dragging the waveform itself (not a handle) scrolls it, when zoomed in.
        if (dragging == Handle::none && wave.contains (e.getMouseDownPosition()))
        {
            setView (panFrom - e.getDistanceFromDragStartX() / (double) juce::jmax (1, wave.getWidth()) * viewLength, viewLength);
            return;
        }
        if (dragging == Handle::none || clip == nullptr)
            return;

        const double t = juce::jlimit (0.0, length, secondsAt (e.position.x));
        const double minLength = 0.05;

        switch (dragging)
        {
            case Handle::start:
                shape.start = juce::jlimit (0.0, endSeconds() - minLength, nearZero (t));
                break;
            case Handle::end:
            {
                double end = juce::jlimit (shape.start + minLength, length, t);
                if (snapButton.getToggleState() && snapButton.isVisible())
                {
                    // A whole number of beats from the start, never past the sample's end.
                    const double beats = juce::jmax (1.0, std::round ((end - shape.start) / beat));
                    end = shape.start + beats * beat;
                    while (end > length + 0.0005 && end - beat > shape.start)
                        end -= beat;
                    end = juce::jmin (end, length);
                }
                else
                {
                    end = nearZero (end);
                }
                shape.end = end >= length - 0.0005 ? 0.0 : end;
                break;
            }
            case Handle::fadeIn:   shape.fadeIn = juce::jlimit (0.0, juce::jmax (0.0, trimmedLength() - shape.fadeOut), t - shape.start); break;
            case Handle::fadeOut:  shape.fadeOut = juce::jlimit (0.0, juce::jmax (0.0, trimmedLength() - shape.fadeIn), endSeconds() - t); break;
            case Handle::none:     break;
        }

        // The fades never add up to more than what's left.
        shape.fadeIn = juce::jmin (shape.fadeIn, trimmedLength());
        shape.fadeOut = juce::jmin (shape.fadeOut, trimmedLength() - shape.fadeIn);
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        gridFrom = -1.0;
        if (dragging != Handle::none)
        {
            dragging = Handle::none;
            changed (true);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const auto h = handleAt (e.position);
        setMouseCursor (h == Handle::none ? juce::MouseCursor::NormalCursor : juce::MouseCursor::LeftRightResizeCursor);
    }

private:
    enum class Handle { none, start, end, fadeIn, fadeOut };

    void timerCallback() override
    {
        refreshNeedles();
        const bool cueing = isCueing && isCueing();
        cueButton.setColour (juce::TextButton::buttonColourId, cueing ? Theme::warn : Theme::raised);
        cueButton.setColour (juce::TextButton::textColourOffId, cueing ? Theme::background : Theme::text);
        const bool on = isPlaying && isPlaying();
        playButton.setButtonText (on ? "STOP" : "PLAY");
        playButton.setColour (juce::TextButton::buttonColourId, on ? colour : Theme::raised);
        playButton.setColour (juce::TextButton::textColourOffId, on ? Theme::background : Theme::text);
    }

public:
    // Asks where the channel and the CUE preview are, and moves the needles (30 times a second).
    void refreshNeedles()
    {
        // Repaint only when one moves (or comes or goes).
        const double now = playheadSeconds ? playheadSeconds() : -1.0;
        const double p = cueProgress ? cueProgress() : -1.0;
        const double cueAt = p >= 0.0 ? timelineAt (p, cuedShape, length, 0.0) : -1.0;
        auto moved = [this] (double a, double b) { return (a < 0.0) != (b < 0.0) || std::abs (xAt (a) - xAt (b)) >= 0.5f; };
        if (moved (now, needle) || moved (cueAt, cueNeedle))
        {
            needle = now;
            cueNeedle = cueAt;
            repaint (ruler.getUnion (wave).expanded (40, 2));
        }
    }

private:

    void changed (bool notify)
    {
        repaint();
        if (notify && onChange && ! (shape == lastSent))
        {
            lastSent = shape;
            onChange (shape);
        }
    }

    void normalise()
    {
        if (clip == nullptr)
            return;
        const double sr = clip->sampleRate;
        const int from = (int) (shape.start * sr), to = (int) (endSeconds() * sr);
        float peak = 0.0f;
        for (int ch = 0; ch < clip->data.getNumChannels(); ++ch)
            peak = juce::jmax (peak, clip->data.getMagnitude (ch, from, juce::jmax (1, to - from)));
        if (peak <= 0.0f)
            return;
        shape.gainDb = juce::jlimit (-24.0, 18.0, std::round ((-0.3 - juce::Decibels::gainToDecibels (peak)) * 10.0) / 10.0);
        gain.setValue (shape.gainDb, juce::dontSendNotification);
        changed (true);
    }

    double endSeconds() const      { return shape.end > 0.0 ? juce::jmin (shape.end, length) : length; }
    double trimmedLength() const   { return juce::jmax (0.0, endSeconds() - shape.start); }

    // Fade level at a time inside the trim (raised cosine, as the sound will have it).
    float envelopeAt (double t) const
    {
        float e = 1.0f;
        if (shape.fadeIn > 0.0 && t < shape.start + shape.fadeIn)
            e *= 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * (float) ((t - shape.start) / shape.fadeIn));
        if (shape.fadeOut > 0.0 && t > endSeconds() - shape.fadeOut)
            e *= 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * (float) ((endSeconds() - t) / shape.fadeOut));
        return juce::jlimit (0.0f, 1.0f, e);
    }

    // The time along the top: seconds, a label every 70 pixels or more, small ticks between;
    // the trim marked in the group's colour underneath.
    void drawRuler (juce::Graphics& g, double s0, double s1) const
    {
        const auto rr = ruler.toFloat();
        Theme::drawSurface (g, rr, Theme::background.withAlpha (0.55f), 4.0f);
        g.saveState();
        g.reduceClipRegion (ruler);

        g.setColour (colour.withAlpha (0.6f));
        const float t0 = juce::jmax (rr.getX(), xAt (s0)), t1 = juce::jmin (rr.getRight(), xAt (s1));
        if (t1 > t0)
            g.fillRect (t0, rr.getBottom() - 2.0f, t1 - t0, 2.0f);

        const double perSecond = wave.getWidth() / juce::jmax (1.0e-6, viewLength);
        static constexpr double steps[] = { 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0 };
        double step = steps[std::size (steps) - 1];
        for (double candidate : steps)
            if (candidate * perSecond >= 70.0) { step = candidate; break; }
        const double minor = step / 5.0;
        const int decimals = step >= 1.0 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3;

        g.setFont (juce::FontOptions (10.5f));
        for (auto i = (juce::int64) std::floor (viewStart / minor); (double) i * minor <= viewStart + viewLength; ++i)
        {
            const double t = (double) i * minor;
            const float x = xAt (t);
            const bool major = i % 5 == 0;
            g.setColour (Theme::textDim.withAlpha (major ? 0.9f : 0.45f));
            g.fillRect (x, rr.getBottom() - (major ? 8.0f : 4.0f), 1.0f, major ? 8.0f : 4.0f);
            if (major)
            {
                const auto text = t >= 60.0 && step >= 1.0
                                    ? juce::String ((int) t / 60) + ":" + juce::String ((int) t % 60).paddedLeft ('0', 2)
                                    : juce::String (t, decimals) + " s";
                g.drawText (text, juce::Rectangle<float> (x + 3.0f, rr.getY(), 66.0f, rr.getHeight() - 5.0f), juce::Justification::centredLeft);
            }
        }
        g.restoreState();
    }

    // A needle down the ruler and waveform at 't', its time in a tag on the ruler.
    void drawNeedle (juce::Graphics& g, double t, juce::Colour c) const
    {
        if (t < 0.0 || t < viewStart || t > viewStart + viewLength)
            return;
        const float x = xAt (t);
        const auto rr = ruler.toFloat();
        g.setColour (c);
        g.fillRect (x - 0.75f, rr.getY(), 1.5f, (float) wave.getBottom() - rr.getY());

        g.setFont (juce::FontOptions (10.5f, juce::Font::bold));
        const auto text = juce::String (t, viewLength < 2.0 ? 3 : 2) + " s";
        const float w = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), text) + 10.0f;
        auto tag = juce::Rectangle<float> (x + 2.0f, rr.getY() + 1.0f, w, rr.getHeight() - 2.0f);
        if (tag.getRight() > (float) wave.getRight())
            tag.setX (x - 2.0f - w);
        g.fillRoundedRectangle (tag, 3.0f);
        g.setColour (Theme::background);
        g.drawText (text, tag, juce::Justification::centred);
    }

    float xAt (double t) const        { return (float) wave.getX() + (float) ((t - viewStart) / juce::jmax (1.0e-6, viewLength)) * (float) wave.getWidth(); }
    double secondsAt (float x) const  { return viewStart + (double) (x - (float) wave.getX()) / juce::jmax (1, wave.getWidth()) * viewLength; }

    // Where + zooms in: the handle last touched, if it's in view, else the middle.
    double focusTime() const
    {
        const double t = lastHandle == Handle::end ? endSeconds() : lastHandle == Handle::start ? shape.start : -1.0;
        return t >= viewStart && t <= viewStart + viewLength ? t : viewStart + viewLength / 2.0;
    }

    // The nearest point within 3 ms where the sound crosses zero, so a cut doesn't click.
    double nearZero (double t) const
    {
        if (clip == nullptr)
            return t;
        const double sr = clip->sampleRate;
        const auto* d = clip->data.getReadPointer (0);
        const double pixel = viewLength / juce::jmax (1, wave.getWidth());   // zoomed in, it stays within a few pixels
        const int n = clip->data.getNumSamples(), centre = juce::jlimit (0, n - 1, (int) (t * sr)),
                  reach = (int) (juce::jmin (0.003, 3.0 * pixel) * sr);
        for (int k = 0; k <= reach; ++k)
            for (int i : { centre - k, centre + k })
                if (i > 0 && i < n && (d[i - 1] <= 0.0f) != (d[i] <= 0.0f))
                    return i / sr;
        return t;
    }

    Handle handleAt (juce::Point<float> p) const
    {
        if (! wave.toFloat().expanded (6.0f).contains (p))
            return Handle::none;
        const float tolerance = 8.0f;
        if (p.y < (float) wave.getY() + 18.0f)
        {
            if (std::abs (p.x - xAt (shape.start + shape.fadeIn)) < tolerance)  return Handle::fadeIn;
            if (std::abs (p.x - xAt (endSeconds() - shape.fadeOut)) < tolerance) return Handle::fadeOut;
        }
        const float toStart = std::abs (p.x - xAt (shape.start)), toEnd = std::abs (p.x - xAt (endSeconds()));
        if (juce::jmin (toStart, toEnd) < tolerance)
            return toStart <= toEnd ? Handle::start : Handle::end;
        return Handle::none;
    }

    juce::String describeLength() const
    {
        juce::String text = "Length " + juce::String (trimmedLength(), 2) + " s";
        if (loop && beat > 0.0)
        {
            const double beats = trimmedLength() / beat;
            const bool whole = std::abs (beats - std::round (beats)) < 0.02;
            text << "   -   " << (whole ? juce::String ((int) std::round (beats)) : juce::String (beats, 1)) << " beats";
            if (whole && (int) std::round (beats) % barBeats == 0)
                text << " (" << (int) std::round (beats) / barBeats << (std::round (beats) == barBeats ? " bar)" : " bars)");
        }
        if (shape.isSet())
            text << "   -   of " << juce::String (length, 2) << " s";
        return text;
    }

    // The highest and lowest of every block of 'overviewBlock' samples, once: drawing a wide view
    // reads these instead of every sample.
    void buildOverview()
    {
        overviewHigh.clear();
        overviewLow.clear();
        if (clip == nullptr)
            return;
        const int n = clip->data.getNumSamples();
        for (int from = 0; from < n; from += overviewBlock)
        {
            float hi = 0.0f, lo = 0.0f;
            for (int ch = 0; ch < clip->data.getNumChannels(); ++ch)
            {
                const auto range = juce::FloatVectorOperations::findMinAndMax (clip->data.getReadPointer (ch, from), juce::jmin (overviewBlock, n - from));
                hi = juce::jmax (hi, range.getEnd());
                lo = juce::jmin (lo, range.getStart());
            }
            overviewHigh.push_back (hi);
            overviewLow.push_back (lo);
        }
    }

    void buildPeaks()
    {
        const auto width = (size_t) juce::jmax (0, wave.getWidth());
        peaks.assign (width, 0.0f);
        lows.assign (width, 0.0f);
        if (clip == nullptr || width == 0)
            return;

        const double sr = clip->sampleRate;
        const int n = clip->data.getNumSamples();
        const double first = viewStart * sr, perPixel = viewLength * sr / (double) width;
        for (size_t x = 0; x < width; ++x)
        {
            const int from = juce::jlimit (0, n - 1, (int) (first + (double) x * perPixel));
            const int to = juce::jlimit (from + 1, n, (int) (first + (double) (x + 1) * perPixel));
            float hi = 0.0f, lo = 0.0f;
            if (perPixel >= overviewBlock * 2 && ! overviewHigh.empty())
            {
                for (int b = from / overviewBlock; b <= (to - 1) / overviewBlock && b < (int) overviewHigh.size(); ++b)
                {
                    hi = juce::jmax (hi, overviewHigh[(size_t) b]);
                    lo = juce::jmin (lo, overviewLow[(size_t) b]);
                }
            }
            else
            {
                for (int ch = 0; ch < clip->data.getNumChannels(); ++ch)
                {
                    const auto range = juce::FloatVectorOperations::findMinAndMax (clip->data.getReadPointer (ch, from), to - from);
                    hi = juce::jmax (hi, range.getEnd());
                    lo = juce::jmin (lo, range.getStart());
                }
                if (perPixel < 1.0)   // fewer samples than pixels: the line between them, not a flat step
                    hi = lo = clip->data.getSample (0, from);
            }
            peaks[x] = hi;
            lows[x] = lo;
        }
    }

    juce::String title;
    LoopClipPtr clip;
    SampleShape shape, lastSent = shape;
    juce::Colour colour;
    bool loop;
    double beat, length = 0.0;
    int barBeats;

    juce::Rectangle<int> titleArea, hintArea, wave, ruler;
    SampleShape cuedShape;                   // the shape the CUE preview was made with
    double needle = -1.0, cueNeedle = -1.0;  // where they're playing, in seconds (< 0: not)
    double gridFrom = -1.0;                  // while the start is dragged: where the beat lines count from
    std::vector<float> peaks, lows;          // per pixel of the view: highest and lowest
    std::vector<float> overviewHigh, overviewLow;
    static constexpr int overviewBlock = 256;
    static constexpr double minViewSeconds = 0.005;   // the furthest in: 5 ms across
    double viewStart = 0.0, viewLength = 0.0, panFrom = 0.0;
    Handle dragging = Handle::none, lastHandle = Handle::none;
    juce::TextButton zoomOutButton { "-" }, zoomInButton { "+" }, wholeButton { "WHOLE" }, toStartButton { "START" }, toEndButton { "END" };

    juce::TextButton playButton { "PLAY" }, normaliseButton { "NORMALISE" }, resetButton { "RESET" }, cueButton { "CUE" };
    juce::ToggleButton snapButton;
    juce::Label gainLabel;
    juce::Slider gain;
};
