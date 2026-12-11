#include "InstrumentChannel.h"
#include "PluginGuard.h"

InstrumentChannel::InstrumentChannel()
{
    padNotes.fill (-1);
    collector.reset (sampleRate);
}

void InstrumentChannel::prepare (double newSampleRate, int newBlockSize)
{
    sampleRate = newSampleRate;
    blockSize = juce::jmax (32, newBlockSize);
    collector.reset (sampleRate);
    fx.prepare (sampleRate, blockSize);
    perform.prepare (sampleRate, blockSize);
    gain.reset (sampleRate, 0.05);
    gain.setCurrentAndTargetValue (muted ? 0.0f : targetGain.load());
    midi.ensureSize (4096);

    const juce::SpinLock::ScopedLockType sl (pluginLock);
    stereo.setSize (2, blockSize);

    if (plugin != nullptr)
    {
        plugin->prepareToPlay (sampleRate, blockSize);
        pluginBuffer.setSize (juce::jmax (2, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels()), blockSize);
    }
}

void InstrumentChannel::release()
{
    const juce::SpinLock::ScopedLockType sl (pluginLock);
    if (plugin != nullptr)
        plugin->releaseResources();
}

std::unique_ptr<juce::AudioPluginInstance> InstrumentChannel::setPlugin (std::unique_ptr<juce::AudioPluginInstance> newPlugin)
{
    guardName = newPlugin != nullptr ? PluginGuard::nameSlot (newPlugin->getName()) : -1;
    // Prepare the newcomer and its buffers before swapping, so the audio thread never waits long.
    juce::AudioBuffer<float> newPluginBuffer, newStereo (2, blockSize);

    if (newPlugin != nullptr)
    {
        newPlugin->enableAllBuses();
        newPlugin->setPlayHead (&playHead);
        newPlugin->setNonRealtime (false);
        newPlugin->prepareToPlay (sampleRate, blockSize);
        newPluginBuffer.setSize (juce::jmax (2, newPlugin->getTotalNumInputChannels(), newPlugin->getTotalNumOutputChannels()), blockSize);
    }

    {
        const juce::SpinLock::ScopedLockType sl (pluginLock);
        std::swap (plugin, newPlugin);
        std::swap (pluginBuffer, newPluginBuffer);
        std::swap (stereo, newStereo);
    }

    if (newPlugin != nullptr)
        newPlugin->releaseResources();

    // A pedal held down while the instrument changes holds the new one's notes too.
    if (const int held = pedalValue.load(); held > 0 && plugin != nullptr)
    {
        auto m = juce::MidiMessage::controllerEvent (pedalChannel.load(), 64, held);
        m.setTimeStamp (juce::Time::getMillisecondCounterHiRes() * 0.001);
        collector.addMessageToQueue (m);
    }

    return newPlugin;   // the previous plugin; the caller frees it off the audio thread
}

void InstrumentChannel::setMidiSource (const MidiSource& source)
{
    const juce::SpinLock::ScopedLockType sl (configLock);
    midiSource = source;
}

void InstrumentChannel::setPedal (const Pedal& newPedal)
{
    bool changed = false;
    {
        const juce::SpinLock::ScopedLockType sl (configLock);
        changed = pedal.on != newPedal.on || pedal.from != newPedal.from
               || (newPedal.from == Pedal::device && (pedal.source.id != newPedal.source.id || pedal.source.name != newPedal.source.name));
        pedal = newPedal;
    }
    if (changed)
        pedalUp();
}

void InstrumentChannel::pedalUp()
{
    pedalValue = 0;
    const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    for (int ch = 1; ch <= 16; ++ch)
    {
        auto m = juce::MidiMessage::controllerEvent (ch, 64, 0);
        m.setTimeStamp (now);
        collector.addMessageToQueue (m);
    }
}

void InstrumentChannel::handlePedal (const juce::String& deviceName, const juce::String& deviceId, const juce::MidiMessage& m,
                                     const MidiSource& keys, const Pedal& settings)
{
    // A Fire has no pedal socket, and its controls have other jobs.
    if (! settings.on || deviceName.containsIgnoreCase ("FIRE"))
        return;

    const bool keysHere = playsFrom (keys, deviceName, deviceId);
    const bool fromHere = settings.from == Pedal::anyController ? true
                        : settings.from == Pedal::device        ? playsFrom (settings.source, deviceName, deviceId)
                                                                : keysHere;
    if (! fromHere)
        return;

    int value = m.getControllerValue();
    {
        const juce::SpinLock::ScopedLockType sl (pedalLock());
        for (const auto& b : learnedPedals())
            if (b.matches (deviceName, m))
                return;   // this pedal works an Airloom control instead
        if (reversedPedals().contains (baseName (deviceName), true))
            value = 127 - value;
    }

    // On the keys' own channel; a pedal on another controller follows the channel the keys play on.
    const int channel = keysHere ? m.getChannel() : noteChannel.load();
    pedalValue = value;
    pedalChannel = channel;
    auto out = juce::MidiMessage::controllerEvent (channel, 64, value);
    out.setTimeStamp (m.getTimeStamp());
    collector.addMessageToQueue (out);
}

void InstrumentChannel::setLayout (const PadLayout& newLayout)
{
    const juce::SpinLock::ScopedLockType sl (configLock);
    layout = newLayout;
}

void InstrumentChannel::handleMidi (const juce::String& deviceName, const juce::String& deviceId, const juce::MidiMessage& m)
{
    // The MidiMix is a mixer, never a keyboard.
    if (deviceName.removeCharacters (" ").containsIgnoreCase ("MIDIMix"))
        return;

    MidiSource source;
    PadLayout pads;
    Pedal pedalSettings;
    {
        const juce::SpinLock::ScopedLockType sl (configLock);
        source = midiSource;
        pads = layout;
        pedalSettings = pedal;
    }

    // The sustain pedal may come from a controller other than the keys.
    if (m.isController() && m.getControllerNumber() == 64)
    {
        handlePedal (deviceName, deviceId, m, source, pedalSettings);
        return;
    }

    if (! playsFrom (source, deviceName, deviceId))
        return;

    if (deviceName.containsIgnoreCase ("FIRE"))
    {
        // Only the 64 pads play notes; the Fire's buttons stay free for other jobs.
        if (! m.isNoteOnOrOff())
            return;

        const int pad = m.getNoteNumber() - firstFirePadNote;
        if (! juce::isPositiveAndBelow (pad, 64))
            return;

        // On the DRUM or PERFORM page the pads do other jobs - but a note already playing still ends.
        if (padsElsewhere (deviceId) && (m.isNoteOn() || padNotes[(size_t) pad] < 0))
            return;

        juce::MidiMessage out;
        if (m.isNoteOn())
        {
            const int note = pads.noteForPad (pad);
            padNotes[(size_t) pad] = note;
            out = juce::MidiMessage::noteOn (1, note, m.getVelocity());
        }
        else
        {
            // Release the note this pad actually started, even if the layout changed meanwhile.
            const int note = padNotes[(size_t) pad] >= 0 ? padNotes[(size_t) pad] : pads.noteForPad (pad);
            padNotes[(size_t) pad] = -1;
            out = juce::MidiMessage::noteOff (1, note);
        }

        out.setTimeStamp (m.getTimeStamp());
        collector.addMessageToQueue (out);
        return;
    }

    if (m.isNoteOnOrOff())
    {
        // Through KeyboardNotes, so notes can follow the key and never hang when it changes.
        int note = -1;
        {
            const juce::SpinLock::ScopedLockType sl (keyboardLock);
            note = m.isNoteOn() ? keyboardNotes.noteOn (m.getChannel(), m.getNoteNumber(), pads)
                                : keyboardNotes.release (m.getChannel(), m.getNoteNumber());
        }
        if (note < 0)
            return;
        noteChannel = m.getChannel();
        auto out = m.isNoteOn() ? juce::MidiMessage::noteOn (m.getChannel(), note, m.getVelocity())
                                : juce::MidiMessage::noteOff (m.getChannel(), note, m.getVelocity());
        out.setTimeStamp (m.getTimeStamp());
        collector.addMessageToQueue (out);
        return;
    }

    if (m.isController() || m.isPitchWheel() || m.isAftertouch() || m.isChannelPressure())
        collector.addMessageToQueue (m);
}

void InstrumentChannel::releaseAllNotes()
{
    {
        const juce::SpinLock::ScopedLockType sl (keyboardLock);
        keyboardNotes = KeyboardNotes();
    }
    pedalValue = 0;
    const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    auto send = [&] (juce::MidiMessage m)
    {
        m.setTimeStamp (now);
        collector.addMessageToQueue (m);
    };
    for (int ch = 1; ch <= 16; ++ch)
    {
        send (juce::MidiMessage::controllerEvent (ch, 64, 0));   // sustain pedal up
        send (juce::MidiMessage::allNotesOff (ch));
    }
    // Some instruments ignore "all notes off": every note on channel 1 (the Fire's, and most keyboards') ends too.
    for (int note = 0; note < 128; ++note)
        send (juce::MidiMessage::noteOff (1, note));
}

void InstrumentChannel::startPreview (std::shared_ptr<const Preview> newPreview)
{
    if (newPreview == nullptr || newPreview->length <= 0)
    {
        stopPreview();
        return;
    }
    std::shared_ptr<const Preview> old;
    {
        const juce::SpinLock::ScopedLockType sl (previewLock);
        old = std::exchange (preview, std::move (newPreview));
        if (old == nullptr)
            previewAt = 0;
        // A new version while playing carries on from where it was (the loop may have got shorter).
        previewAt = previewAt % preview->length;
        if (old == nullptr || old->length != preview->length)
            previewClock = previewAt;
        // Notes from the old version mustn't hang (only its own: a key held on the keyboard sounds on).
        if (old != nullptr)
        {
            endedPitches |= old->pitches;
            previewEnded = true;
        }
    }
    previewPos = previewAt;
}

void InstrumentChannel::stopPreview()
{
    std::shared_ptr<const Preview> old;
    {
        const juce::SpinLock::ScopedLockType sl (previewLock);
        old = std::exchange (preview, nullptr);
        if (old != nullptr)
        {
            endedPitches |= old->pitches;
            previewEnded = true;
        }
    }
    previewPos = -1;
}   // 'old' is freed here, on the message thread

void InstrumentChannel::audition (int note, int velocity)
{
    auto m = velocity > 0 ? juce::MidiMessage::noteOn (1, juce::jlimit (0, 127, note), (juce::uint8) juce::jlimit (1, 127, velocity))
                          : juce::MidiMessage::noteOff (1, juce::jlimit (0, 127, note));
    m.setTimeStamp (juce::Time::getMillisecondCounterHiRes() * 0.001);
    collector.addMessageToQueue (m);
}

void InstrumentChannel::addPreviewMidi (int numSamples)
{
    clickFrom = -1;
    const juce::SpinLock::ScopedTryLockType sl (previewLock);
    if (! sl.isLocked())
        return;

    // Notes played on the keyboard (already in 'midi'), kept with where in the loop they came.
    if (previewRecording.load() && preview != nullptr)
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            NoteClip::Played p { previewClock + meta.samplePosition, 0, 0 };
            if (m.isNoteOn())                                                  { p.note = m.getNoteNumber(); p.velocity = m.getVelocity(); }
            else if (m.isNoteOff())                                            { p.note = m.getNoteNumber(); p.velocity = 0; }
            else if (m.isController() && m.getControllerNumber() == 64)        { p.note = -1; p.velocity = m.getControllerValue(); }
            else continue;
            const auto scope = playedFifo.write (1);
            if (scope.blockSize1 > 0)
                playedNotes[(size_t) scope.startIndex1] = p;
        }

    if (previewEnded.exchange (false))
    {
        for (int note = 0; note < 128; ++note)
            if (endedPitches[(size_t) note])
                midi.addEvent (juce::MidiMessage::noteOff (1, note), 0);
        endedPitches.reset();
        midi.addEvent (juce::MidiMessage::pitchWheel (1, 8192), 0);
    }
    if (preview == nullptr || preview->length <= 0)
        return;
    if (preview->click && preview->beatLength > 0.0)
    {
        clickFrom = previewAt;
        clickBeat = preview->beatLength;
        clickBar = preview->beatsPerBar;
        clickLength = preview->length;
    }

    // This block's stretch of the loop, in one or two pieces where it comes round.
    const int length = preview->length;
    int done = 0;
    while (done < numSamples)
    {
        const int n = juce::jmin (numSamples - done, length - previewAt);
        for (auto it = preview->events.findNextSamplePosition (previewAt); it != preview->events.cend(); ++it)
        {
            const auto e = *it;
            if (e.samplePosition >= previewAt + n)
                break;
            midi.addEvent (e.getMessage(), done + e.samplePosition - previewAt);
        }
        done += n;
        previewAt = (previewAt + n) % length;
    }
    previewClock += numSamples;
    previewPos = previewAt;
}

void InstrumentChannel::noteSounding (const juce::MidiBuffer& buffer)
{
    for (const auto meta : buffer)
    {
        const auto m = meta.getMessage();
        if (m.isNoteOn() || m.isNoteOff())
        {
            const int note = m.getNoteNumber();
            auto& bits = note < 64 ? soundingLow : soundingHigh;
            const auto bit = (juce::uint64) 1 << (note & 63);
            if (m.isNoteOn())
                bits.fetch_or (bit, std::memory_order_relaxed);
            else
                bits.fetch_and (~bit, std::memory_order_relaxed);
        }
        else if (m.isAllNotesOff() || m.isAllSoundOff())
        {
            noneSounding();
        }
    }
}

std::bitset<128> InstrumentChannel::soundingNotes() const
{
    const juce::uint64 low = soundingLow.load (std::memory_order_relaxed), high = soundingHigh.load (std::memory_order_relaxed);
    std::bitset<128> notes;
    for (int i = 0; i < 64; ++i)
    {
        notes[(size_t) i] = ((low >> i) & 1) != 0;
        notes[(size_t) (i + 64)] = ((high >> i) & 1) != 0;
    }
    return notes;
}

void InstrumentChannel::takePlayed (std::vector<NoteClip::Played>& into)
{
    const auto scope = playedFifo.read (playedFifo.getNumReady());
    for (int i = 0; i < scope.blockSize1; ++i) into.push_back (playedNotes[(size_t) (scope.startIndex1 + i)]);
    for (int i = 0; i < scope.blockSize2; ++i) into.push_back (playedNotes[(size_t) (scope.startIndex2 + i)]);
}

// A short tick on every beat of the loop, higher on the bar: to play in time while recording.
// Straight to the speakers - never into a recording.
void InstrumentChannel::addPreviewClick (juce::AudioBuffer<float>& out, int startSample, int numSamples)
{
    if (clickFrom < 0 || clickBeat <= 0.0 || clickLength <= 0)
        return;
    const double tick = 0.03 * sampleRate;
    for (int i = 0; i < numSamples; ++i)
    {
        const int pos = (clickFrom + i) % clickLength;
        const double beat = std::floor (pos / clickBeat);
        const double t = pos - beat * clickBeat;
        if (t >= tick)
            continue;
        const bool bar = (int) beat % juce::jmax (1, clickBar) == 0;
        const float s = 0.22f * (float) (std::sin (juce::MathConstants<double>::twoPi * (bar ? 1500.0 : 1000.0) * t / sampleRate) * (1.0 - t / tick));
        for (int ch = 0; ch < juce::jmin (2, out.getNumChannels()); ++ch)
            out.addSample (ch, startSample + i, s);
    }
}

void InstrumentChannel::process (juce::AudioBuffer<float>& out, int startSample, int numSamples, juce::AudioBuffer<float>& recordBus,
                                 juce::AudioBuffer<float>* sendBus, bool silencedAfter)
{
    const juce::SpinLock::ScopedTryLockType sl (pluginLock);
    const auto clock = LoopPlayer::blockClock.load();

    if (! sl.isLocked() || plugin == nullptr)
    {
        perform.silent (numSamples, clock);
        // Nothing to play: drop the queued notes so they don't all fire later.
        midi.clear();
        collector.removeNextBlockOfMessages (midi, juce::jmax (1, numSamples));
        midi.clear();
        noneSounding();
        return;
    }

    gain.setTargetValue (muted ? 0.0f : targetGain.load());
    const bool record = armed, wet = recordWithFx;
    const int pluginChannels = pluginBuffer.getNumChannels();

    // Muted and faded out (here or in its group), and not recording: nothing would be heard, so the
    // plug-in isn't run at all. Notes played meanwhile are dropped; waking up, it gets "all notes
    // off" so nothing held from before hangs, and its effects start without an old tail.
    const bool fadedOut = muted && ! gain.isSmoothing() && gain.getCurrentValue() <= 0.0f;
    if (! record && (silencedAfter || fadedOut))
    {
        if (! resting.exchange (true))
            fx.requestClear();
        perform.silent (numSamples, clock);
        midi.clear();
        collector.removeNextBlockOfMessages (midi, juce::jmax (1, numSamples));
        midi.clear();
        noneSounding();
        gain.skip (numSamples);
        return;
    }
    const bool waking = resting.exchange (false);

    for (int done = 0; done < numSamples;)
    {
        const int n = juce::jmin (numSamples - done, blockSize);

        midi.clear();
        collector.removeNextBlockOfMessages (midi, n);
        addPreviewMidi (n);

        if (waking && done == 0)
            for (int ch = 1; ch <= 16; ++ch)
            {
                midi.addEvent (juce::MidiMessage::controllerEvent (ch, 64, 0), 0);   // sustain pedal up
                midi.addEvent (juce::MidiMessage::allNotesOff (ch), 0);
            }

        // Woken with the pedal still down: it holds from here on.
        if (waking && done == 0)
            if (const int held = pedalValue.load(); held > 0)
                midi.addEvent (juce::MidiMessage::controllerEvent (pedalChannel.load(), 64, held), 0);

        noteSounding (midi);

        // A view onto the preallocated buffer at this chunk's length: no allocation.
        juce::AudioBuffer<float> view (pluginBuffer.getArrayOfWritePointers(), pluginChannels, n);
        view.clear();
        {
            const PluginGuard::Inside inside (PluginGuard::inAudio, guardName.load (std::memory_order_relaxed));
            plugin->processBlock (view, midi);
        }
        silenceRunaway (view, 0, n, &pluginCaught);

        stereo.copyFrom (0, 0, view, 0, 0, n);
        stereo.copyFrom (1, 0, view, plugin->getTotalNumOutputChannels() > 1 ? 1 : 0, 0, n);

        const int recordable = juce::jmax (0, juce::jmin (n, recordBus.getNumSamples() - done));
        // Recorded at the fader level, so a new loop matches what you were hearing.
        auto addToRecording = [&]
        {
            for (int ch = 0; ch < juce::jmin (2, recordBus.getNumChannels()); ++ch)
                recordBus.addFrom (ch, done, stereo, ch, 0, recordable, targetGain.load());
        };

        if (record && ! wet)
            addToRecording();

        if (fx.isActive())
            fx.process (stereo, 0, n);
        perform.process (stereo, n, clock + done);   // its own PERFORM, after its effects

        if (record && wet)
            addToRecording();

        for (int i = 0; i < n; ++i)
        {
            const float g = gain.getNextValue();
            for (int ch = 0; ch < 2; ++ch)
                stereo.setSample (ch, i, stereo.getSample (ch, i) * g);
        }
        perform.duck (stereo, n, clock + done);

        // The meter shows what you hear: after the effects, fader and mute.
        peakL = juce::jmax (peakL.load(), stereo.getMagnitude (0, 0, n));
        peakR = juce::jmax (peakR.load(), stereo.getMagnitude (1, 0, n));

        // To the speakers, and (after the fader) to the shared Space reverb.
        for (int ch = 0; ch < juce::jmin (2, out.getNumChannels()); ++ch)
            out.addFrom (ch, startSample + done, stereo, ch, 0, n);
        addPreviewClick (out, startSample + done, n);
        for (int ch = 0; ch < 2; ++ch)
            if (sendBus != nullptr)
            {
                if (done + n <= sendBus->getNumSamples())
                    sendBus->addFrom (ch, done, stereo, ch, 0, n, fx.getSpaceSend());
            }
            else
            {
                SpaceReverb::addToBus (ch, done, stereo.getReadPointer (ch), n, fx.getSpaceSend());
            }

        done += n;
    }
}
