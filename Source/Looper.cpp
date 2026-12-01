#include "Looper.h"

void Looper::prepare (double newSampleRate, double maxSeconds)
{
    sampleRate = newSampleRate;
    maxTakeSeconds = maxSeconds;
    seamSamples = (int) (0.03 * sampleRate);
    take.setSize (2, (int) (sampleRate * maxSeconds) + seamSamples);
    state = (int) State::idle;
    length = loopLength = 0;
    dubTarget = nullptr;
}

void Looper::setTracks (int tracks)
{
    tracks = juce::jmax (1, tracks);
    if (tracks == getTracks() || getState() != State::idle || startRequested)
        return;

    const double seconds = juce::jmax (minSecondsPerTrack, maxTakeSeconds / tracks);
    take.setSize (2 * tracks, (int) (sampleRate * seconds) + seamSamples);
}

bool Looper::startRecording (juce::int64 at)
{
    if (getState() == State::finished)
        return false;

    dubTarget = nullptr;
    startAt = at;
    cancelRequested = false;
    startRequested = true;
    return true;
}

void Looper::cancelStart()
{
    cancelRequested = true;
}

bool Looper::startOnFirstSound (juce::int64 gridStart, double gridUnit, double earlyWindow)
{
    if (getState() == State::finished)
        return false;

    // Long enough to reach back a bar at slow tempos (a bar of 4/4 at 30 BPM is 8 s).
    const int wanted = (int) (12.0 * sampleRate);
    if (preRoll.getNumChannels() != take.getNumChannels() || preRoll.getNumSamples() != wanted)
        preRoll.setSize (take.getNumChannels(), wanted);

    dubTarget = nullptr;
    listenGridStart = gridStart;
    listenGridUnit = gridUnit;
    listenEarly = earlyWindow;
    cancelRequested = false;
    startRequested = false;
    listenRequested = true;
    return true;
}

void Looper::stopRecording (juce::int64 unitSamples)
{
    stopUnit = unitSamples;
    stopRequested = true;
}

void Looper::startOverdub (std::shared_ptr<LoopClip> clip, juce::int64 anchor)
{
    dubClip = std::move (clip);
    dubAnchor = anchor;
    dubTarget = dubClip.get();
    state = (int) State::overdubbing;
}

void Looper::stopOverdub()
{
    dubTarget = nullptr;
    if (getState() == State::overdubbing)
        state = (int) State::idle;
}

bool Looper::collectTake (juce::AudioBuffer<float>& destination, juce::int64& startClock)
{
    if (getState() != State::finished)
        return false;

    const int len = loopLength;
    const int lead = juce::jlimit (0, len, leadIn.load());
    const int recorded = length - lead;
    const int seam = juce::jmax (0, juce::jmin (seamSamples, recorded - len, len / 3));
    destination.setSize (take.getNumChannels(), len);

    for (int ch = 0; ch < take.getNumChannels(); ++ch)
    {
        const float* pickup = take.getReadPointer (ch);
        const float* src = pickup + lead;   // the loop proper starts after the pickup
        float* dst = destination.getWritePointer (ch);
        std::copy (src, src + len, dst);

        // Fade the start in under the sound that continued past the end (equal power).
        for (int i = 0; i < seam; ++i)
        {
            const float t = ((float) i + 0.5f) / (float) seam * juce::MathConstants<float>::halfPi;
            dst[i] = src[i] * std::sin (t) + src[len + i] * std::cos (t);
        }

        // A pickup played just before the loop's first line comes round at its end.
        for (int i = 0; i < lead; ++i)
            dst[len - lead + i] += pickup[i];
    }

    startClock = takeStart;
    leadIn = 0;
    length = loopLength = 0;
    state = (int) State::idle;
    return true;
}

void Looper::finishAt (int newLoopLength)
{
    // Keep recording a little past the end for the seam blend.
    loopLength = newLoopLength;
    targetLength = juce::jmin (take.getNumSamples(), leadIn.load() + newLoopLength + seamSamples);
    state = (int) (length >= targetLength ? State::finished : State::finishing);
}

void Looper::process (const juce::AudioBuffer<float>& bus, int numSamples, juce::int64 clock, int latencySamples)
{
    if (cancelRequested.exchange (false))
    {
        startRequested = false;
        listenRequested = false;
        if (getState() == State::waiting || getState() == State::listening)
            state = (int) State::idle;
    }

    if (listenRequested.exchange (false))
    {
        preRollFilled = 0;
        quietRun = 0;
        state = (int) State::listening;
    }

    if (getState() == State::listening)
    {
        listen (bus, numSamples, clock);
        return;
    }

    // A start in this block begins part-way into it; a later one waits.
    int skip = 0;
    if (startRequested)
    {
        const auto at = startAt.load();

        if (at >= clock + numSamples)
        {
            state = (int) State::waiting;
        }
        else
        {
            startRequested = false;
            skip = at > clock ? (int) (at - clock) : 0;
            stopRequested = false;
            length = loopLength = 0;
            leadIn = 0;
            hitLimit = false;
            targetLength = 0;
            takeStart = clock + skip;
            state = (int) State::recording;
        }
    }

    if (getState() == State::recording && stopRequested.exchange (false))
    {
        const int recorded = juce::jmax (1, length - leadIn.load());   // from the loop's first line
        const auto unit = stopUnit.load();

        if (unit <= 0)
        {
            finishAt (recorded);
        }
        else
        {
            // Round to the nearest whole number of units (at least one): shorter is
            // trimmed, longer keeps recording until the unit is complete.
            const auto units = juce::jmax ((juce::int64) 1, (juce::int64) std::llround ((double) recorded / (double) unit));
            finishAt ((int) juce::jmin ((juce::int64) (take.getNumSamples() - seamSamples - leadIn.load()), units * unit));
        }
    }

    const auto current = getState();

    if (current == State::recording || current == State::finishing)
    {
        const int start = length;
        const int limit = current == State::finishing ? targetLength : take.getNumSamples() - seamSamples;
        const int n = juce::jmax (0, juce::jmin (numSamples - skip, limit - start));

        for (int ch = 0; ch < take.getNumChannels(); ++ch)
            take.copyFrom (ch, start, bus, ch % bus.getNumChannels(), skip, n);

        length = start + n;

        if (current == State::finishing && length >= targetLength)
            state = (int) State::finished;
        else if (current == State::recording && length >= limit)
        {
            hitLimit = true;
            finishAt (limit - leadIn.load());   // reached the maximum length
        }
        return;
    }

    if (current == State::overdubbing)
    {
        auto* clip = dubTarget.load();
        if (clip == nullptr)
            return;

        // Write where the loop was playing when the performer heard it: the input
        // arrives 'latencySamples' after the sound left the speakers.
        const int len = clip->data.getNumSamples();
        auto pos = (clock - dubAnchor.load() - latencySamples) % len;
        if (pos < 0)
            pos += len;

        for (int i = 0; i < numSamples; ++i)
        {
            for (int ch = 0; ch < clip->data.getNumChannels(); ++ch)
                clip->data.getWritePointer (ch)[pos] += bus.getSample (ch % bus.getNumChannels(), i);

            if (++pos >= len)
                pos = 0;
        }
    }
}

void Looper::listen (const juce::AudioBuffer<float>& bus, int numSamples, juce::int64 clock)
{
    const int ring = preRoll.getNumSamples();
    if (ring == 0 || numSamples <= 0)
        return;

    // Keep the last few seconds, by clock time (sample t sits at t % ring).
    auto copyIn = [&] (juce::AudioBuffer<float>& to, juce::int64 t, const juce::AudioBuffer<float>& from, int fromStart, int n)
    {
        while (n > 0)
        {
            const int at = (int) (t % ring), chunk = juce::jmin (n, ring - at);
            for (int ch = 0; ch < to.getNumChannels(); ++ch)
                to.copyFrom (ch, at, from, ch % from.getNumChannels(), fromStart, chunk);
            t += chunk; fromStart += chunk; n -= chunk;
        }
    };
    copyIn (preRoll, clock, bus, 0, numSamples);
    preRollEnd = clock + numSamples;
    preRollFilled = juce::jmin (ring, preRollFilled + numSamples);

    // The first sound after a moment of quiet (a tail still ringing from before doesn't count).
    const int quietNeeded = (int) (0.05 * sampleRate);
    int onset = -1;
    for (int i = 0; i < numSamples && onset < 0; ++i)
    {
        float peak = 0.0f;
        for (int ch = 0; ch < bus.getNumChannels(); ++ch)
            peak = juce::jmax (peak, std::abs (bus.getSample (ch, i)));

        if (peak < quietLevel)
            ++quietRun;
        else if (peak >= onsetLevel && quietRun >= quietNeeded)
            onset = i;
        else
            quietRun = 0;
    }
    if (onset < 0)
        return;

    // Where the loop starts: the grid line nearest the sound - the next one if the sound came
    // just before it (early, a pickup), else the one before. No grid: at the sound itself.
    const auto soundAt = clock + onset;
    const auto preNote = (juce::int64) (0.015 * sampleRate);   // keep the very start of the note
    const auto oldest = preRollEnd - preRollFilled;
    juce::int64 line = soundAt - preNote;
    if (listenGridUnit > 0.0)
    {
        const double k = std::floor ((double) (soundAt - listenGridStart) / listenGridUnit);
        const auto before = listenGridStart + (juce::int64) std::llround (k * listenGridUnit);
        const auto after = listenGridStart + (juce::int64) std::llround ((k + 1.0) * listenGridUnit);
        line = (double) (after - soundAt) <= listenEarly ? after : before;
        if (line < oldest)
            line = soundAt - preNote;   // further back than the pre-roll reaches: start at the sound
    }
    const auto from = juce::jmax (oldest, juce::jmin (line, soundAt - preNote));

    // The take starts where the pickup does; the loop's own start (takeStart) is the line.
    const int have = (int) juce::jmin ((juce::int64) (take.getNumSamples() - seamSamples), preRollEnd - from);
    for (int n = 0; n < have; )
    {
        const auto t = from + n;
        const int at = (int) (t % ring), chunk = juce::jmin (have - n, ring - at);
        for (int ch = 0; ch < take.getNumChannels(); ++ch)
            take.copyFrom (ch, n, preRoll, ch, at, chunk);
        n += chunk;
    }

    stopRequested = false;
    hitLimit = false;
    leadIn = (int) juce::jmax ((juce::int64) 0, line - from);
    takeStart = line;
    loopLength = 0;
    targetLength = 0;
    length = have;
    state = (int) State::recording;
}
