#pragma once

#include <JuceHeader.h>
#include "LoopPlayer.h"

// Loops that follow the tempo: a loop knows how many beats long it is, and at another BPM it's
// played from a copy stretched (or squeezed) to that many beats there, at the same pitch. The copy
// is made once, in the background, so playing it costs no more than any other loop.
namespace TimeStretch
{
    // The loop made 'targetSamples' long (at its own sample rate), moved 'semitones' up or down
    // (0: the same pitch), seamless across its wrap. A one-shot ('loop' false) isn't wrapped: it
    // starts and ends in silence. nullptr if it's too short to stretch.
    std::shared_ptr<LoopClip> stretchLoop (const LoopClip& source, int targetSamples, int semitones = 0, bool loop = true);

    // How long 'beats' beats last at 'bpm', in samples at 'sampleRate'.
    inline int lengthFor (double beats, double bpm, double sampleRate)
    {
        return bpm > 0.0 ? (int) std::llround (beats * 60.0 / bpm * sampleRate) : 0;
    }

    // The whole number of beats a loop of 'samples' lasts at 'bpm', or 0 when it isn't within 3%
    // of a whole number of beats (it wasn't cut or recorded in time).
    inline double beatsIn (int samples, double sampleRate, double bpm)
    {
        if (samples <= 0 || sampleRate <= 0.0 || bpm <= 0.0)
            return 0.0;
        const double exact = samples / sampleRate * bpm / 60.0;
        const double whole = std::round (exact);
        return whole >= 1.0 && std::abs (exact - whole) <= 0.03 * whole ? whole : 0.0;
    }
}
