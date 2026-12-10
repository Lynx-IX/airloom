#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <cmath>
#include <limits>

// Moves for playing live: beat repeat, a filter sweep and a wash on the whole mix, and ducking
// groups on the beat (the pump a sidechained kick gives). The beat grid comes from the message
// thread (Grid), so the audio thread can line repeats and ducks up with the loops.
namespace Perform
{
    // The beat grid on the audio clock (LoopPlayer::blockClock): a beat starts at 'anchor'.
    struct Grid
    {
        std::atomic<juce::int64> anchor { 0 };
        std::atomic<double> samplesPerBeat { 24000.0 };
        std::atomic<double> sampleRate { 48000.0 };
    };
    inline Grid& grid()   { static Grid g; return g; }

    inline double posMod (double x, double m)   { const double r = std::fmod (x, m); return r < 0.0 ? r + m : r; }

    // A ducked group's gain at clock time 't': down fast on each beat (4 ms), back up over most of
    // the beat - the shape of a group sidechained to a four-on-the-floor kick.
    inline float duckGain (juce::int64 t, double samplesPerBeat, juce::int64 anchor, float depth, double sampleRate)
    {
        if (depth <= 0.0f || samplesPerBeat <= 1.0)
            return 1.0f;
        const double into = posMod ((double) (t - anchor), samplesPerBeat);
        const double attack = 0.004 * sampleRate;
        if (into < attack)
            return 1.0f - depth * (float) (into / attack);
        const double x = juce::jlimit (0.0, 1.0, (into - attack) / (samplesPerBeat * 0.6));
        const double rise = x * x * (3.0 - 2.0 * x);   // smoothstep back up
        return 1.0f - depth * (float) (1.0 - rise);
    }

    // Ducking to what's really playing: a group or channel chosen as a source writes how hard it's
    // hitting into one of these slots as it plays, and whatever ducks to it reads that back. It
    // listens to the low end (below about 150 Hz: the kick), and against the source's own recent
    // peak, so a quiet kick ducks as far as a loud one and a breakdown with no kick doesn't duck.
    // Everything runs on the audio thread, one engine after another: a source processed earlier
    // in the block is read sample by sample; one processed later is read a block behind.
    struct Sidechain
    {
        static constexpr int numSlots = 8, maxBlock = 8192;

        static Sidechain& slot (int k)   { static Sidechain s[numSlots]; return s[juce::jlimit (0, numSlots - 1, k)]; }

        // The source's output for the block at clock time 'clock' (null: silence).
        void write (const float* l, const float* r, int num, juce::int64 clock, double sampleRate)
        {
            num = juce::jmin (num, maxBlock);
            const float lpCoeff = (float) (1.0 - std::exp (-juce::MathConstants<double>::twoPi * 150.0 / sampleRate));
            const float attack = (float) (1.0 - std::exp (-1.0 / (0.003 * sampleRate)));
            const float release = (float) (1.0 - std::exp (-1.0 / (0.15 * sampleRate)));
            const float refFall = (float) std::exp (-1.0 / (3.0 * sampleRate));   // the peak it's measured against fades over seconds
            for (int i = 0; i < num; ++i)
            {
                const float in = l != nullptr ? 0.5f * (l[i] + (r != nullptr ? r[i] : l[i])) : 0.0f;
                low1 += lpCoeff * (in - low1);
                low2 += lpCoeff * (low1 - low2);
                const float level = std::abs (low2);
                env += (level > env ? attack : release) * (level - env);
                ref = juce::jmax (env, ref * refFall);
                float a = 0.0f;
                if (ref > 0.003f)   // about -50 dB: quieter than that is silence
                {
                    const float x = juce::jlimit (0.0f, 1.0f, (env / ref - 0.15f) / 0.6f);
                    a = x * x * (3.0f - 2.0f * x);
                }
                amount[(size_t) i] = a;
            }
            if (num > 0)
                last = amount[(size_t) num - 1];
            start = clock;
            length = num;
        }

        // How far to duck (0..1) at clock time 't'.
        float at (juce::int64 t) const
        {
            if (length > 0 && t >= start && t < start + length)
                return amount[(size_t) (t - start)];
            // Not written for a while (the source went away): no ducking.
            return t - (start + length) < (juce::int64) maxBlock ? last : 0.0f;
        }

    private:
        std::array<float, maxBlock> amount {};
        juce::int64 start = -1;
        int length = 0;
        float last = 0.0f, low1 = 0.0f, low2 = 0.0f, env = 0.0f, ref = 0.0f;
    };

    // How something ducks: not at all, on every beat, or to a Sidechain slot (0..numSlots-1).
    static constexpr int duckOff = -2, duckBeat = -1;

    // Fills 'gains' with a ducked group's or channel's gain for the block starting at clock time 'clock'.
    inline void duckGains (float* gains, int num, juce::int64 clock, int mode, float depth)
    {
        if (mode >= 0)
        {
            const auto& source = Sidechain::slot (mode);
            for (int i = 0; i < num; ++i)
                gains[i] = 1.0f - depth * source.at (clock + i);
            return;
        }
        auto& g = grid();
        const double spb = g.samplesPerBeat.load(), sr = g.sampleRate.load();
        const auto anchor = g.anchor.load();
        for (int i = 0; i < num; ++i)
            gains[i] = mode == duckBeat ? duckGain (clock + i, spb, anchor, depth, sr) : 1.0f;
    }

    // Multiplies a stereo block (and optionally its send) by the duck gains.
    inline void applyDuck (float* l, float* r, float* sendL, float* sendR, int num, juce::int64 clock, int mode, float depth)
    {
        if (mode == duckOff || depth <= 0.0f)
            return;
        float block[256];
        for (int i = 0; i < num; i += 256)
        {
            const int n = juce::jmin (256, num - i);
            duckGains (block, n, clock + i, mode, depth);
            for (int k = 0; k < n; ++k)
            {
                l[i + k] *= block[k];
                r[i + k] *= block[k];
                if (sendL != nullptr) { sendL[i + k] *= block[k]; sendR[i + k] *= block[k]; }
            }
        }
    }

    // A metronome in the main mix: a click on every beat of the grid, higher and louder on beat 1.
    class Click
    {
    public:
        void setOn (bool shouldClick)        { on = shouldClick; }
        void setLevel (float newLevel)       { level = juce::jlimit (0.0f, 1.0f, newLevel); }
        void setBeatsPerBar (int beats)      { beatsPerBar = juce::jmax (1, beats); }

        // Adds the click to the first two channels; 'clock' is the audio clock at 'start'.
        void process (juce::AudioBuffer<float>& buffer, int start, int num, juce::int64 clock)
        {
            const double spb = grid().samplesPerBeat.load(), sr = grid().sampleRate.load();
            if (! on.load() || spb <= 1.0 || sr <= 0.0 || buffer.getNumChannels() < 2)
            {
                lastBeat = std::numeric_limits<juce::int64>::min();
                left = 0;
                return;
            }
            const auto anchor = grid().anchor.load();
            const int bar = beatsPerBar.load();
            const float gain = level.load();
            const int length = (int) (0.03 * sr);   // 30 ms
            float* l = buffer.getWritePointer (0, start);
            float* r = buffer.getWritePointer (1, start);
            for (int i = 0; i < num; ++i)
            {
                const double into = (double) (clock + i - anchor);
                const auto beat = (juce::int64) std::floor (into / spb);
                if (beat != lastBeat)
                {
                    // Turned on mid-beat: wait for the next one rather than clicking late.
                    const bool started = lastBeat != std::numeric_limits<juce::int64>::min();
                    lastBeat = beat;
                    if (started || into - (double) beat * spb < 1.0)
                    {
                        const bool accent = ((beat % bar) + bar) % bar == 0;
                        left = length;
                        phase = 0.0;
                        step = juce::MathConstants<double>::twoPi * (accent ? 1600.0 : 1000.0) / sr;
                        accentGain = accent ? 1.0f : 0.6f;
                    }
                }
                if (left > 0)
                {
                    const float envelope = (float) left / (float) length;
                    const float s = (float) std::sin (phase) * envelope * envelope * accentGain * gain;
                    l[i] += s;
                    r[i] += s;
                    phase += step;
                    --left;
                }
            }
        }

    private:
        std::atomic<bool> on { false };
        std::atomic<float> level { 0.5f };
        std::atomic<int> beatsPerBar { 4 };
        juce::int64 lastBeat = std::numeric_limits<juce::int64>::min();   // audio thread
        int left = 0;
        double phase = 0.0, step = 0.0;
        float accentGain = 1.0f;
    };

    // Beat repeat, filter and wash on the master, after everything else and before the master fader.
    class MasterFx
    {
    public:
        // Repeat lengths as fractions of a beat: 1/4 note, 1/8, 1/16, 1/32 (in 4/4).
        static constexpr int numRepeats = 4;
        static double repeatBeats (int which)   { return 1.0 / (double) (1 << juce::jlimit (0, numRepeats - 1, which)); }
        static const char* repeatName (int which)
        {
            static const char* names[numRepeats] = { "1/4", "1/8", "1/16", "1/32" };
            return names[juce::jlimit (0, numRepeats - 1, which)];
        }

        void prepare (double newSampleRate, int maxBlock)
        {
            sampleRate = newSampleRate;
            history.setSize (2, (int) (sampleRate * 4.0) + maxBlock, false, true, false);
            history.clear();
            slice.setSize (2, (int) (sampleRate * 3.0) + 8, false, true, false);
            writeAt = 0;
            repeatMix.reset (sampleRate, 0.006);
            repeatMix.setCurrentAndTargetValue (0.0f);
            sliceLength = 0.0;
            sliceCopied = false;

            juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) juce::jmax (1, maxBlock), 2 };
            lowPass.prepare (spec);
            highPass.prepare (spec);
            lowPass.setType (juce::dsp::StateVariableTPTFilterType::lowpass);
            highPass.setType (juce::dsp::StateVariableTPTFilterType::highpass);
            lowPass.setResonance (0.9f);
            highPass.setResonance (0.9f);
            lowCut.reset (sampleRate, 0.05);
            highCut.reset (sampleRate, 0.05);
            lowCut.setCurrentAndTargetValue (20000.0f);
            highCut.setCurrentAndTargetValue (20.0f);

            reverb.setSampleRate (sampleRate);
            juce::Reverb::Parameters p;
            p.roomSize = 0.92f; p.damping = 0.35f; p.wetLevel = 0.25f; p.dryLevel = 0.0f; p.width = 1.0f;
            reverb.setParameters (p);
            delay.setSize (2, (int) (sampleRate * 3.0), false, true, false);
            delay.clear();
            delayAt = 0;
            washIn.reset (sampleRate, 0.08);
            washIn.setCurrentAndTargetValue (0.0f);
            wetBuffer.setSize (2, juce::jmax (1, maxBlock), false, true, false);
            wetEnergy = 0.0f;
        }

        // Message thread: which repeat is held (-1 none); filter -1 (low-pass closed) .. 0 (open) .. +1 (high-pass); wash 0..1.
        void setRepeat (int which)   { repeat = which; }
        // Message thread: forget what it held (a channel's slot passing to another channel).
        void requestClear()          { clearRequested = true; }

        // Audio thread: still doing something - repeating, filtering, or a wash ringing out.
        bool isBusy() const
        {
            return repeating || std::abs (filter.load()) > 0.0f || lowCut.isSmoothing() || highCut.isSmoothing()
                || washIn.getCurrentValue() > 0.0f || washIn.isSmoothing() || wetEnergy > 1.0e-7f;
        }
        void setFilter (float f)     { filter = juce::jlimit (-1.0f, 1.0f, f); }
        void setWash (float w)       { wash = juce::jlimit (0.0f, 1.0f, w); }

        // 'clock' is the audio clock at 'start'.
        void process (juce::AudioBuffer<float>& buffer, int start, int num, juce::int64 clock)
        {
            if (history.getNumSamples() == 0 || buffer.getNumChannels() < 2)
                return;
            if (clearRequested.exchange (false))
            {
                history.clear();
                delay.clear();
                reverb.reset();
                lowPass.reset();
                highPass.reset();
                repeating = sliceCopied = false;
                sliceLength = 0.0;
                repeatMix.setCurrentAndTargetValue (0.0f);
                washIn.setCurrentAndTargetValue (0.0f);
                wetEnergy = 0.0f;
            }
            const double spb = grid().samplesPerBeat.load();
            const juce::int64 anchor = grid().anchor.load();
            processRepeat (buffer, start, num, clock, spb, anchor);
            processFilter (buffer, start, num);
            processWash (buffer, start, num, spb);
        }

    private:
        void processRepeat (juce::AudioBuffer<float>& buffer, int start, int num, juce::int64 clock, double spb, juce::int64 anchor)
        {
            const int H = history.getNumSamples();
            const int want = repeat.load();

            // A new length: the slice starts at the last boundary of that length (what's playing now repeats).
            if (want >= 0 && spb > 1.0)
            {
                const double length = repeatBeats (want) * spb;
                if (length != sliceLength || ! repeating)
                {
                    const double fromAnchor = (double) (clock - anchor);
                    sliceStart = anchor + (juce::int64) std::floor (std::floor (fromAnchor / length) * length);
                    sliceLength = juce::jmin (length, (double) slice.getNumSamples() - 4.0, (double) H * 0.5);
                    sliceCopied = false;
                    repeating = true;
                }
                repeatMix.setTargetValue (1.0f);
            }
            else
            {
                repeatMix.setTargetValue (0.0f);
            }

            float* l = buffer.getWritePointer (0, start);
            float* r = buffer.getWritePointer (1, start);

            // Everything live goes into the history, repeating or not (a block copy, in up to two parts round the ring).
            const int firstWrite = writeAt;
            for (int done = 0; done < num;)
            {
                const int at = (firstWrite + done) % H;
                const int n = juce::jmin (num - done, H - at);
                history.copyFrom (0, at, l + done, n);
                history.copyFrom (1, at, r + done, n);
                done += n;
            }
            writeAt = (firstWrite + num) % H;

            if (! repeating)
            {
                repeatMix.skip (num);
                return;
            }

            for (int i = 0; i < num; ++i)
            {
                const juce::int64 t = clock + i;
                const int wroteAt = (firstWrite + i) % H;

                const float mix = repeatMix.getNextValue();
                if (! repeating)
                    continue;
                if (mix <= 0.0f && ! repeatMix.isSmoothing())
                {
                    repeating = want >= 0;
                    continue;
                }

                // Once the slice has played through, keep a copy of it (the history moves on).
                const juce::int64 sinceSlice = t - sliceStart;
                const int len = juce::jmax (1, (int) sliceLength);
                if (! sliceCopied && sinceSlice >= len)
                {
                    for (int k = 0; k < len; ++k)
                    {
                        const int at = ((wroteAt - (int) (sinceSlice) + k) % H + H) % H;
                        slice.setSample (0, k, history.getSample (0, at));
                        slice.setSample (1, k, history.getSample (1, at));
                    }
                    sliceCopied = true;
                }

                float rl = l[i], rr = r[i];
                if (sliceCopied && sinceSlice >= 0)
                {
                    const int k = (int) posMod ((double) sinceSlice, sliceLength) % len;
                    // A short fade at each end of the slice, so repeats don't click.
                    const float edge = (float) sampleRate * 0.0015f;
                    const float g = juce::jmin (1.0f, (float) k / edge, (float) (len - 1 - k) / edge);
                    rl = slice.getSample (0, k) * juce::jmax (0.0f, g);
                    rr = slice.getSample (1, k) * juce::jmax (0.0f, g);
                }
                l[i] = l[i] * (1.0f - mix) + rl * mix;
                r[i] = r[i] * (1.0f - mix) + rr * mix;
            }

            if (want < 0 && ! repeatMix.isSmoothing() && repeatMix.getCurrentValue() <= 0.0f)
            {
                repeating = false;
                sliceLength = 0.0;
            }
        }

        void processFilter (juce::AudioBuffer<float>& buffer, int start, int num)
        {
            const float f = filter.load();
            lowCut.setTargetValue (f < 0.0f ? 20000.0f * std::pow (120.0f / 20000.0f, -f) : 20000.0f);
            highCut.setTargetValue (f > 0.0f ? 20.0f * std::pow (6000.0f / 20.0f, f) : 20.0f);
            if (! lowCut.isSmoothing() && ! highCut.isSmoothing() && std::abs (f) < 0.001f)
                return;   // open: leave the sound untouched

            const float nyquistSafe = (float) sampleRate * 0.45f;
            for (int done = 0; done < num;)
            {
                const int n = juce::jmin (32, num - done);
                lowPass.setCutoffFrequency (juce::jmin (nyquistSafe, lowCut.skip (n)));
                highPass.setCutoffFrequency (juce::jmin (nyquistSafe, highCut.skip (n)));
                for (int ch = 0; ch < 2; ++ch)
                {
                    float* d = buffer.getWritePointer (ch, start + done);
                    for (int i = 0; i < n; ++i)
                        d[i] = highPass.processSample (ch, lowPass.processSample (ch, d[i]));
                }
                done += n;
            }
            lowPass.snapToZero();
            highPass.snapToZero();
        }

        void processWash (juce::AudioBuffer<float>& buffer, int start, int num, double spb)
        {
            washIn.setTargetValue (wash.load());
            if (! washIn.isSmoothing() && washIn.getCurrentValue() <= 0.0f && wetEnergy < 1.0e-7f)
                return;

            const int n = juce::jmin (num, wetBuffer.getNumSamples());
            const int D = delay.getNumSamples();
            const int delaySamples = juce::jlimit (1, D - 1, (int) (spb * 0.75));   // a dotted eighth
            float energy = 0.0f;
            for (int i = 0; i < n; ++i)
            {
                const float w = washIn.getNextValue();
                const float inL = buffer.getSample (0, start + i) * w;
                const float inR = buffer.getSample (1, start + i) * w;
                const int from = (delayAt - delaySamples + D) % D;
                const float dl = delay.getSample (0, from), dr = delay.getSample (1, from);
                // Ping-pong: each side feeds the other.
                delay.setSample (0, delayAt, inL + dr * 0.55f);
                delay.setSample (1, delayAt, inR + dl * 0.55f);
                delayAt = (delayAt + 1) % D;
                wetBuffer.setSample (0, i, inL + dl * 0.6f);
                wetBuffer.setSample (1, i, inR + dr * 0.6f);

                // The dry sound steps back a little as the wash comes up.
                buffer.setSample (0, start + i, buffer.getSample (0, start + i) * (1.0f - 0.45f * w));
                buffer.setSample (1, start + i, buffer.getSample (1, start + i) * (1.0f - 0.45f * w));
            }
            reverb.processStereo (wetBuffer.getWritePointer (0), wetBuffer.getWritePointer (1), n);
            for (int ch = 0; ch < 2; ++ch)
            {
                buffer.addFrom (ch, start, wetBuffer, ch, 0, n, 0.7f);
                energy = juce::jmax (energy, wetBuffer.getMagnitude (ch, 0, n));
            }
            wetEnergy = energy;
        }

        double sampleRate = 48000.0;
        std::atomic<int> repeat { -1 };
        std::atomic<float> filter { 0.0f }, wash { 0.0f };
        std::atomic<bool> clearRequested { false };

        // Audio thread only:
        juce::AudioBuffer<float> history, slice;
        int writeAt = 0;
        bool repeating = false, sliceCopied = false;
        juce::int64 sliceStart = 0;
        double sliceLength = 0.0;
        juce::SmoothedValue<float> repeatMix;

        juce::dsp::StateVariableTPTFilter<float> lowPass, highPass;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> lowCut, highCut;

        juce::Reverb reverb;
        juce::AudioBuffer<float> delay, wetBuffer;
        int delayAt = 0;
        juce::SmoothedValue<float> washIn;
        float wetEnergy = 0.0f;
    };

    // An input's or instrument's own PERFORM (beat repeat, filter, wash) and ducking, as a
    // group has (see LiveGroupBus). Setters from the message thread; the rest audio thread.
    struct Strip
    {
        void prepare (double sampleRate, int maxBlock)
        {
            rate = sampleRate;
            block = maxBlock;
            if (owned != nullptr)
                owned->prepare (rate, block);
        }

        // Made the first time anything is on.
        void setPerform (int repeat, float filter, float wash)
        {
            if (owned == nullptr)
            {
                if (repeat < 0 && filter == 0.0f && wash <= 0.0f)
                    return;
                owned = std::make_unique<MasterFx>();
                owned->prepare (rate, block);
                perform = owned.get();
            }
            owned->setRepeat (repeat);
            owned->setFilter (filter);
            owned->setWash (wash);
        }
        void setDuck (int mode, float depth)   { duckMode = mode; duckDepth = depth; }
        void setSidechain (int k)              { sidechain = k; }
        bool isSidechainSource() const         { return sidechain.load() >= 0; }

        // After the strip's own effects.
        void process (juce::AudioBuffer<float>& buffer, int num, juce::int64 clock)
        {
            if (auto* p = perform.load())
                p->process (buffer, 0, num, clock);
        }

        // After its fader: heard here as a duck source, then ducked itself (sends are taken after).
        void duck (juce::AudioBuffer<float>& buffer, int num, juce::int64 clock)
        {
            float* l = buffer.getWritePointer (0);
            float* r = buffer.getWritePointer (1);
            if (const int k = sidechain.load(); k >= 0)
                Sidechain::slot (k).write (l, r, num, clock, rate);
            applyDuck (l, r, nullptr, nullptr, num, clock, duckMode.load(), duckDepth.load());
        }

        // Nothing heard from it this block.
        void silent (int num, juce::int64 clock)
        {
            if (const int k = sidechain.load(); k >= 0)
                Sidechain::slot (k).write (nullptr, nullptr, num, clock, rate);
        }

    private:
        std::unique_ptr<MasterFx> owned;               // message thread
        std::atomic<MasterFx*> perform { nullptr };
        std::atomic<int> duckMode { duckOff }, sidechain { -1 };
        std::atomic<float> duckDepth { 0.5f };
        double rate = 48000.0;
        int block = 8192;
    };
}
