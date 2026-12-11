#pragma once

#include <JuceHeader.h>

// Notes written in the piano roll for an instrument, and how they become a sample.
//
// Times are in beats of the set (its beat unit), so a clip follows the set's tempo. Each note has
// a velocity and may have its own volume envelope (attack, decay, sustain, release), which
// Airloom applies on top of the plug-in's sound; a note with an envelope is rendered on its own
// so its shape touches nobody else. One controller lane (a CC, or pitch bend) is drawn under the
// notes and sent to the plug-in as it plays.
struct NoteClip
{
    struct Note
    {
        int pitch = 60;
        double start = 0.0, length = 1.0;   // beats
        int velocity = 100;                 // 1-127
        float attackMs = 0.0f, decayMs = 0.0f, sustain = 1.0f;
        float releaseMs = -1.0f;            // below 0: the plug-in's own release, untouched
        bool selected = false;              // the piano roll's selection (not saved)

        bool hasEnvelope() const   { return attackMs > 0.0f || sustain < 1.0f || releaseMs >= 0.0f; }
        double end() const         { return start + length; }
    };

    // A note event played on a keyboard while the piano roll records: 'at' counts samples since the
    // loop first started (so the loop position is at % its length). 'note' -1 is the sustain pedal,
    // with 'velocity' its value; otherwise velocity 0 lets the note go.
    struct Played { juce::int64 at = 0; int note = 0; int velocity = 0; };

    // A point on the controller lane: 'value' 0..1 at 'beat'. Straight lines between points.
    struct Point { double beat = 0.0; float value = 0.0f; };

    static constexpr int pitchBend = 128;   // the lane's controller: a CC number, pitchBend, or -1 for none
    static constexpr int maxBars = 16;

    int bars = 2;
    std::vector<Note> notes;
    int controller = -1;
    std::vector<Point> lane;
    bool loop = true;                       // the tail wraps round to the start (a loop) or follows the end (a one-shot)

    double lengthBeats (int beatsPerBar) const   { return bars * juce::jmax (1, beatsPerBar); }
    bool isEmpty() const                         { return notes.empty(); }

    // The lane's value at 'beat' (straight lines between points, flat before the first and after the last).
    float laneValueAt (double beat) const
    {
        if (lane.empty())
            return controller == pitchBend ? 0.5f : 0.0f;
        if (beat <= lane.front().beat)
            return lane.front().value;
        for (size_t i = 1; i < lane.size(); ++i)
            if (beat <= lane[i].beat)
            {
                const auto& a = lane[i - 1];
                const auto& b = lane[i];
                const double span = b.beat - a.beat;
                return span <= 0.0 ? b.value : (float) (a.value + (b.value - a.value) * (beat - a.beat) / span);
            }
        return lane.back().value;
    }
    bool laneIsOn() const   { return controller >= 0 && ! lane.empty(); }

    // The controller's names, for menus and the lane's box.
    struct Controller { int number; const char* name; };
    static const std::vector<Controller>& controllers()
    {
        static const std::vector<Controller> list {
            { -1, "No controller lane" }, { 1, "Mod wheel (CC 1)" }, { pitchBend, "Pitch bend" }, { 11, "Expression (CC 11)" },
            { 7, "Volume (CC 7)" }, { 10, "Pan (CC 10)" }, { 74, "Filter cutoff (CC 74)" }, { 71, "Resonance (CC 71)" },
            { 73, "Attack (CC 73)" }, { 72, "Release (CC 72)" }, { 2, "Breath (CC 2)" }, { 91, "Reverb (CC 91)" }, { 93, "Chorus (CC 93)" }
        };
        return list;
    }

    // Keeps the clip sensible: notes inside the clip and the keyboard, the lane in order.
    void tidy (int beatsPerBar)
    {
        bars = juce::jlimit (1, maxBars, bars);
        const double total = lengthBeats (beatsPerBar);
        for (auto& n : notes)
        {
            n.pitch = juce::jlimit (0, 127, n.pitch);
            n.velocity = juce::jlimit (1, 127, n.velocity);
            n.length = juce::jmax (1.0 / 64.0, n.length);
            n.attackMs = juce::jlimit (0.0f, 10000.0f, n.attackMs);
            n.decayMs = juce::jlimit (0.0f, 10000.0f, n.decayMs);
            n.sustain = juce::jlimit (0.0f, 1.0f, n.sustain);
            n.releaseMs = n.releaseMs < 0.0f ? -1.0f : juce::jmin (10000.0f, n.releaseMs);
        }
        notes.erase (std::remove_if (notes.begin(), notes.end(), [total] (const Note& n) { return n.start < 0.0 || n.start >= total; }),
                     notes.end());
        for (auto& n : notes)
            n.length = juce::jmin (n.length, total - n.start);
        std::stable_sort (notes.begin(), notes.end(), [] (const Note& a, const Note& b) { return a.start < b.start; });
        for (auto& p : lane)
            p.value = juce::jlimit (0.0f, 1.0f, p.value);
        std::stable_sort (lane.begin(), lane.end(), [] (const Point& a, const Point& b) { return a.beat < b.beat; });
    }

    //==============================================================================
    // Saved with the set as JSON.
    juce::String toJson() const
    {
        auto* root = new juce::DynamicObject();
        root->setProperty ("bars", bars);
        root->setProperty ("loop", loop);
        root->setProperty ("controller", controller);
        juce::Array<juce::var> ns;
        for (const auto& n : notes)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("p", n.pitch);
            o->setProperty ("s", n.start);
            o->setProperty ("l", n.length);
            o->setProperty ("v", n.velocity);
            if (n.hasEnvelope())
            {
                o->setProperty ("a", n.attackMs);
                o->setProperty ("d", n.decayMs);
                o->setProperty ("su", n.sustain);
                o->setProperty ("r", n.releaseMs);
            }
            ns.add (juce::var (o));
        }
        root->setProperty ("notes", ns);
        juce::Array<juce::var> ps;
        for (const auto& p : lane)
            ps.add (juce::Array<juce::var> { p.beat, p.value });
        root->setProperty ("lane", ps);
        return juce::JSON::toString (juce::var (root), true);
    }

    static NoteClip fromJson (const juce::String& text)
    {
        NoteClip c;
        const auto v = juce::JSON::parse (text);
        if (! v.isObject())
            return c;
        c.bars = (int) v.getProperty ("bars", 2);
        c.loop = (bool) v.getProperty ("loop", true);
        c.controller = (int) v.getProperty ("controller", -1);
        if (auto* ns = v.getProperty ("notes", {}).getArray())
            for (const auto& o : *ns)
            {
                Note n;
                n.pitch = (int) o.getProperty ("p", 60);
                n.start = (double) o.getProperty ("s", 0.0);
                n.length = (double) o.getProperty ("l", 1.0);
                n.velocity = (int) o.getProperty ("v", 100);
                n.attackMs = (float) (double) o.getProperty ("a", 0.0);
                n.decayMs = (float) (double) o.getProperty ("d", 0.0);
                n.sustain = (float) (double) o.getProperty ("su", 1.0);
                n.releaseMs = (float) (double) o.getProperty ("r", -1.0);
                c.notes.push_back (n);
            }
        if (auto* ps = v.getProperty ("lane", {}).getArray())
            for (const auto& p : *ps)
                if (auto* pair = p.getArray(); pair != nullptr && pair->size() == 2)
                    c.lane.push_back ({ (double) (*pair)[0], (float) (double) (*pair)[1] });
        return c;
    }

    //==============================================================================
    // MIDI for samples [from, to) of the clip (0 = its start), at 'samplesPerBeat'. 'which' picks the
    // notes; the lane is sent too when 'withLane', starting with its value at 'from'. Positions are
    // relative to 'from'. With 'wrapAt' > 0 (a looping preview) note-offs stay before it.
    template <typename Which>
    void addMidi (juce::MidiBuffer& out, double samplesPerBeat, juce::int64 from, juce::int64 to, Which&& which,
                  bool withLane, juce::int64 wrapAt = 0) const
    {
        auto at = [samplesPerBeat] (double beat) { return (juce::int64) std::llround (beat * samplesPerBeat); };
        auto add = [&] (const juce::MidiMessage& m, juce::int64 pos)
        {
            if (pos >= from && pos < to)
                out.addEvent (m, (int) (pos - from));
        };
        for (const auto& n : notes)
            if (which (n))
            {
                const auto on = at (n.start);
                auto off = juce::jmax (on + 1, at (n.end()));
                if (wrapAt > 0)
                    off = juce::jmin (off, wrapAt - 1);
                add (juce::MidiMessage::noteOff (1, n.pitch), off);   // offs first, so a repeated note at the same spot restarts
                add (juce::MidiMessage::noteOn (1, n.pitch, (juce::uint8) juce::jlimit (1, 127, n.velocity)), on);
            }
        if (withLane && laneIsOn())
        {
            auto message = [this] (float value)
            {
                return controller == pitchBend ? juce::MidiMessage::pitchWheel (1, juce::jlimit (0, 16383, (int) std::lround (value * 16383.0f)))
                                               : juce::MidiMessage::controllerEvent (1, controller, juce::jlimit (0, 127, (int) std::lround (value * 127.0f)));
            };
            auto valueOf = [] (const juce::MidiMessage& m) { return m.isPitchWheel() ? m.getPitchWheelValue() : m.getControllerValue(); };
            // Every 1/64 beat, sent only when it changes.
            const double step = samplesPerBeat / 64.0;
            int last = -1;
            for (double s = (double) from; s < (double) to; s += juce::jmax (1.0, step))
            {
                const auto pos = (juce::int64) s;
                const auto m = message (laneValueAt (pos / samplesPerBeat));
                if (valueOf (m) != last)
                {
                    last = valueOf (m);
                    out.addEvent (m, (int) (pos - from));
                }
            }
        }
    }

    //==============================================================================
    // A note's volume envelope at 'sample' after its start ('heldSamples' long, then released).
    static float envelopeAt (const Note& n, double sampleRate, double heldSamples, double sample)
    {
        const double a = n.attackMs * 0.001 * sampleRate, d = n.decayMs * 0.001 * sampleRate;
        auto beforeRelease = [&] (double t)
        {
            if (t < a)       return (float) (t / a);
            if (t < a + d)   return (float) (1.0 - (1.0 - n.sustain) * (t - a) / d);
            return n.sustain;
        };
        if (sample < heldSamples)
            return beforeRelease (sample);
        const float level = beforeRelease (heldSamples);
        if (n.releaseMs < 0.0f)
            return level;
        const double r = n.releaseMs * 0.001 * sampleRate;
        return r <= 0.0 ? 0.0f : (float) juce::jmax (0.0, level * (1.0 - (sample - heldSamples) / r));
    }

    //==============================================================================
    // Plays the clip through 'synth' (prepared here, offline) and returns the stereo sample.
    // Plain notes play together in one pass; each note with an envelope plays alone. A loop is
    // exactly the clip's length with the tail wrapped round to the start; a one-shot keeps its tail.
    // 'progress' (0..1) and 'cancelled' may be null. Not on the audio thread.
    struct Rendered { juce::AudioBuffer<float> audio; bool cancelled = false; };

    static constexpr double maxTailSeconds = 8.0;

    Rendered render (juce::AudioProcessor& synth, double sampleRate, double bpm, int beatsPerBar,
                     std::function<void (float)> progress = {}, std::function<bool()> cancelled = {}) const
    {
        Rendered result;
        const int block = 512;
        const double samplesPerBeat = sampleRate * 60.0 / juce::jmax (1.0, bpm);
        const auto length = (juce::int64) std::llround (lengthBeats (beatsPerBar) * samplesPerBeat);
        const auto maxTail = (juce::int64) (maxTailSeconds * sampleRate);

        synth.setNonRealtime (true);
        synth.setRateAndBufferSizeDetails (sampleRate, block);
        synth.prepareToPlay (sampleRate, block);
        const int channels = juce::jmax (2, synth.getTotalNumInputChannels(), synth.getTotalNumOutputChannels());
        juce::AudioBuffer<float> buffer (channels, block);
        juce::MidiBuffer midi;

        std::vector<const Note*> withEnvelope;
        for (const auto& n : notes)
            if (n.hasEnvelope())
                withEnvelope.push_back (&n);
        const int passes = 1 + (int) withEnvelope.size();
        int passesDone = 0;

        juce::AudioBuffer<float> mix (2, (int) (length + maxTail + block));
        mix.clear();
        juce::int64 mixEnd = length;

        // One pass: from 'from' to at least 'until', then on while the tail sounds (to 'hardEnd' at most).
        // 'shape' scales each sample (by its position from 'from'). Added into the mix at 'from'.
        auto pass = [&] (auto&& which, juce::int64 from, juce::int64 until, juce::int64 hardEnd, auto&& shape) -> bool
        {
            synth.reset();
            // Let anything left from the last pass die away first.
            midi.clear();
            for (int ch = 1; ch <= 16; ++ch)
            {
                midi.addEvent (juce::MidiMessage::allNotesOff (ch), 0);
                midi.addEvent (juce::MidiMessage::controllerEvent (ch, 64, 0), 0);
            }
            if (controller == pitchBend || laneIsOn())
                midi.addEvent (juce::MidiMessage::pitchWheel (1, 8192), 0);
            for (int i = 0; i < 4; ++i)
            {
                buffer.clear();
                synth.processBlock (buffer, midi);
                midi.clear();
            }

            int quiet = 0;
            const int quietNeeded = (int) (0.3 * sampleRate);
            for (auto pos = from; pos < hardEnd; pos += block)
            {
                if (cancelled && cancelled())
                    return false;
                const int n = (int) juce::jmin ((juce::int64) block, hardEnd - pos);
                midi.clear();
                addMidi (midi, samplesPerBeat, pos, pos + n, which, true);
                buffer.clear();
                juce::AudioBuffer<float> view (buffer.getArrayOfWritePointers(), channels, n);
                synth.processBlock (view, midi);

                float peak = 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                {
                    const int src = juce::jmin (ch, synth.getTotalNumOutputChannels() - 1);
                    if (src < 0)
                        continue;
                    const float* in = view.getReadPointer (src);
                    float* outp = mix.getWritePointer (ch, (int) pos);
                    for (int i = 0; i < n; ++i)
                    {
                        const float s = std::isfinite (in[i]) ? in[i] * shape ((double) (pos - from + i)) : 0.0f;
                        outp[i] += s;
                        peak = juce::jmax (peak, std::abs (s));
                    }
                }
                mixEnd = juce::jmax (mixEnd, pos + n);
                if (pos + n >= until)
                {
                    quiet = peak < 1.0e-4f ? quiet + n : 0;
                    if (quiet >= quietNeeded)
                        break;
                }
            }
            ++passesDone;
            if (progress)
                progress ((float) passesDone / (float) passes);
            return true;
        };

        if (! pass ([] (const Note& n) { return ! n.hasEnvelope(); }, 0, length, length + maxTail, [] (double) { return 1.0f; }))
        {
            result.cancelled = true;
            return result;
        }
        for (const auto* n : withEnvelope)
        {
            const auto from = (juce::int64) std::llround (n->start * samplesPerBeat);
            const auto held = (juce::int64) std::llround (n->length * samplesPerBeat);
            const auto limit = length + maxTail;
            const auto until = juce::jmin (limit, from + held + (n->releaseMs >= 0.0f ? (juce::int64) (n->releaseMs * 0.001 * sampleRate) : 0));
            const auto hardEnd = n->releaseMs >= 0.0f ? until : juce::jmin (limit, from + held + maxTail);
            if (! pass ([n] (const Note& x) { return &x == n; }, from, until, hardEnd,
                        [n, sampleRate, held] (double t) { return envelopeAt (*n, sampleRate, (double) held, t); }))
            {
                result.cancelled = true;
                return result;
            }
        }
        synth.releaseResources();

        if (loop)
        {
            // Exactly the clip's length; whatever rings on past the end comes round at the start.
            result.audio.setSize (2, (int) length);
            result.audio.clear();
            for (int ch = 0; ch < 2; ++ch)
                for (juce::int64 i = 0; i < mixEnd; ++i)
                    result.audio.addSample (ch, (int) (i % length), mix.getSample (ch, (int) i));
        }
        else
        {
            // The clip and its tail, without the silence after it.
            auto end = mixEnd;
            while (end > length && mix.getMagnitude ((int) end - 1, 1) < 1.0e-5f)
                --end;
            result.audio.setSize (2, (int) end);
            for (int ch = 0; ch < 2; ++ch)
                result.audio.copyFrom (ch, 0, mix, ch, 0, (int) end);
        }
        return result;
    }
};
