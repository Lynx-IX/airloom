#pragma once

#include <JuceHeader.h>

// Ableton Link: tempo and bar phase shared with Ableton Live, Bitwig, iPad apps and anything else
// using Link on the same network. The Link library stays inside LinkSync.cpp (its networking
// headers don't mix with JUCE's), so this is all the rest of Airloom sees.
//
// Thread model: enable/setTempo/peers/tempo from the message thread; audio() from the audio thread.
class LinkSync
{
public:
    LinkSync();
    ~LinkSync();

    void setEnabled (bool on);
    bool isEnabled() const;
    int peers() const;                 // other apps in the session

    // The session's tempo (quarter notes a minute), as last seen by the audio thread; 0 while off.
    double tempo() const               { return sessionTempo.load(); }

    // Airloom's own tempo changed: the session takes it.
    void setTempo (double quarterBpm);

    // Audio thread, every block: the session's tempo, and where in its bar ('quantum' quarter
    // notes long) the sound of this block's first sample is when it reaches the speakers.
    void audio (double quantum, int outputLatencySamples, double sampleRate);
    double barPhase() const            { return phase.load(); }   // in quarter notes, 0..quantum

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::atomic<double> sessionTempo { 0.0 }, phase { 0.0 };
};

// The bar phase the session gives, as an anchor for Airloom's beat grid: the sample-clock time of
// a bar's first beat, the one nearest 'current' (so the grid only moves when it's really off).
inline juce::int64 linkAnchor (juce::int64 blockClock, double phaseQuarters, double samplesPerQuarter,
                               double barSamples, juce::int64 current)
{
    const auto anchor = blockClock - (juce::int64) std::llround (phaseQuarters * samplesPerQuarter);
    if (barSamples <= 0.0)
        return anchor;
    const double bars = std::round ((double) (current - anchor) / barSamples);
    return anchor + (juce::int64) std::llround (bars * barSamples);
}
