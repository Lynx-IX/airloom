#pragma once

#include <JuceHeader.h>
#include "LoopPlayer.h"

// The cue: what the performer hears in headphones on outputs 3-4 and the audience doesn't - a
// click on the beat grid, a sample being previewed, and as much of the main mix as wanted.
//
// Thread model: play/stop/setClick/setMainLevel from the message thread; render() from the audio thread.
class CueMix
{
public:
    // Previews 'clip' from its start, once (replacing any preview playing).
    void play (LoopClipPtr clip)
    {
        LoopClipPtr old;
        {
            const juce::SpinLock::ScopedLockType sl (lock);
            old = std::exchange (preview, std::move (clip));
            position = 0;
        }
        playing = preview != nullptr;
        progressNow = playing.load() ? 0.0f : -1.0f;
    }   // 'old' is let go here, on the message thread, never in the audio callback

    void stop()                    { play (nullptr); }
    bool isPlaying() const         { return playing.load(); }
    // How far through the preview it is (0 to 1), or -1 when nothing is previewing.
    float progress() const         { return playing.load() ? progressNow.load() : -1.0f; }

    // The click: on while 'on', a beat every 'samplesPerBeat' from 'anchor', beat 1 of each bar accented.
    void setClick (bool on, juce::int64 anchor, double samplesPerBeat, int beatsPerBar, float level)
    {
        clickOn = on;
        clickAnchor = anchor;
        beatSamples = samplesPerBeat;
        barBeats = juce::jmax (1, beatsPerBar);
        clickLevel = level;
    }

    void setMainLevel (float level)   { mainLevel = level; }

    // Audio thread: writes the cue into 'left' and 'right' (replacing what's there), from the main
    // mix in 'mainL' / 'mainR', for 'n' samples starting at sample clock 'clock'.
    void render (float* left, float* right, const float* mainL, const float* mainR, int n, juce::int64 clock, double sampleRate)
    {
        const float main = mainLevel.load();
        for (int i = 0; i < n; ++i)
        {
            left[i] = mainL != nullptr ? mainL[i] * main : 0.0f;
            right[i] = mainR != nullptr ? mainR[i] * main : 0.0f;
        }

        renderClick (left, right, n, clock, sampleRate);

        const juce::SpinLock::ScopedTryLockType sl (lock);
        if (! sl.isLocked() || preview == nullptr)
            return;
        const auto& data = preview->data;
        const int count = juce::jmin (n, data.getNumSamples() - position);
        for (int i = 0; i < count; ++i)
        {
            left[i] += data.getSample (0, position + i);
            right[i] += data.getSample (data.getNumChannels() > 1 ? 1 : 0, position + i);
        }
        position += juce::jmax (0, count);
        progressNow = (float) position / (float) juce::jmax (1, data.getNumSamples());
        if (position >= data.getNumSamples())
        {
            playing = false;   // done (the clip itself is let go on the next play or stop)
            progressNow = -1.0f;
        }
    }

private:
    void renderClick (float* left, float* right, int n, juce::int64 clock, double sampleRate)
    {
        const double spb = beatSamples.load();
        if (! clickOn.load() || spb <= 0.0 || sampleRate <= 0.0)
        {
            lastBeat = std::numeric_limits<juce::int64>::min();
            return;
        }

        const auto anchor = clickAnchor.load();
        const float level = clickLevel.load();
        const int length = (int) (0.03 * sampleRate);   // 30 ms
        for (int i = 0; i < n; ++i)
        {
            // A new beat starts a click: higher and louder on beat 1.
            const auto beat = (juce::int64) std::floor ((double) (clock + i - anchor) / spb);
            if (beat != lastBeat)
            {
                const bool first = lastBeat != std::numeric_limits<juce::int64>::min();
                lastBeat = beat;
                if (first || (clock + i - anchor) - (double) beat * spb < 1.0)
                {
                    const bool accent = ((beat % barBeats) + barBeats) % barBeats == 0;
                    clickLeft = length;
                    clickPhase = 0.0;
                    clickStep = juce::MathConstants<double>::twoPi * (accent ? 1600.0 : 1000.0) / sampleRate;
                    clickGain = accent ? 1.0f : 0.6f;
                }
            }
            if (clickLeft > 0)
            {
                const float envelope = (float) clickLeft / (float) length;
                const float s = (float) std::sin (clickPhase) * envelope * envelope * clickGain * level;
                left[i] += s;
                right[i] += s;
                clickPhase += clickStep;
                --clickLeft;
            }
        }
    }

    juce::SpinLock lock;
    LoopClipPtr preview;                       // swapped under lock
    int position = 0;                          // audio thread (reset under lock)
    std::atomic<float> progressNow { -1.0f };   // position / length, for the editor's needle
    std::atomic<bool> playing { false }, clickOn { false };
    std::atomic<juce::int64> clickAnchor { 0 };
    std::atomic<double> beatSamples { 0.0 };
    std::atomic<int> barBeats { 4 };
    std::atomic<float> clickLevel { 0.5f }, mainLevel { 0.5f };

    // The click being sounded (audio thread).
    juce::int64 lastBeat = std::numeric_limits<juce::int64>::min();
    int clickLeft = 0;
    double clickPhase = 0.0, clickStep = 0.0;
    float clickGain = 1.0f;
};
