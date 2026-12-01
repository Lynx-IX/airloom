#pragma once

#include <JuceHeader.h>

// MIDI clock: 24 ticks a beat, plus Start and Stop - the tempo signal FL Studio, drum machines
// and most DAWs send and follow (Settings > Sync).
namespace MidiClock
{
    static constexpr int ticksPerBeat = 24;

    // Following another app's clock: the tempo, measured over the last few beats of ticks, and
    // its Start. tick() and started() come from the MIDI thread; the rest from the message thread.
    class Follower
    {
    public:
        // 'seconds' is the tick's time stamp.
        void tick (double seconds)
        {
            // A long gap (the other side stopped, or a new clock): start measuring again.
            if (filled > 0 && seconds - times[(size_t) ((next + window - 1) % window)] > 0.25)
                filled = 0;
            times[(size_t) next] = seconds;
            next = (next + 1) % window;
            filled = juce::jmin (filled + 1, window);
            if (filled == window)
            {
                const double span = seconds - times[(size_t) next];   // the oldest
                if (span > 0.0)
                    measured.store (60.0 * (window - 1) / (ticksPerBeat * span));
            }
        }

        void started()   { ++starts; }
        void reset()     { filled = 0; next = 0; measured = 0.0; }

        // The tempo, once four beats have been heard (0 until then).
        double bpm() const   { return measured.load(); }

        // True once for each Start received since the last call.
        bool takeStart()
        {
            const int now = starts.load();
            const bool fresh = now != startsSeen;
            startsSeen = now;
            return fresh;
        }

    private:
        static constexpr int window = 4 * ticksPerBeat + 1;
        std::array<double, (size_t) window> times {};
        int next = 0, filled = 0;
        std::atomic<double> measured { 0.0 };
        std::atomic<int> starts { 0 };
        int startsSeen = 0;
    };

    // Which tick (counted from the beat grid's anchor, 24 a beat) is due at sample clock 'clock'.
    // Negative before the anchor.
    inline juce::int64 tickAt (juce::int64 clock, juce::int64 anchor, double samplesPerBeat)
    {
        return (juce::int64) std::floor ((double) (clock - anchor) / (samplesPerBeat / ticksPerBeat));
    }

    // Sending Airloom's own clock: a thread of its own, so audio is never held up. Each tick goes
    // out when the audio it belongs with reaches the speakers; Start goes just before a bar's
    // first tick, so the other side's bar 1 is Airloom's.
    class Sender : private juce::Thread
    {
    public:
        Sender() : juce::Thread ("Airloom MIDI clock") {}
        ~Sender() override   { setOutput (nullptr); }

        // Message thread. nullptr: stop sending.
        void setOutput (std::unique_ptr<juce::MidiOutput> newOutput)
        {
            stopThread (1000);
            output = std::move (newOutput);
            if (output != nullptr)
            {
                nextTick = std::numeric_limits<juce::int64>::min();
                startThread (juce::Thread::Priority::highest);
            }
        }

        bool isSending() const   { return output != nullptr; }

        // Audio thread, every block: where audio time is.
        void audioAt (juce::int64 clock, double sampleRate)
        {
            blockClock.store (clock);
            blockMs.store (juce::Time::getMillisecondCounterHiRes());
            rate.store (sampleRate);
        }

        // Message thread: the beat grid (a quarter note's length - MIDI clock counts quarters - and a
        // bar's length in ticks), and how far behind the block clock the speakers are.
        void setGrid (juce::int64 anchor, double samplesPerQuarter, int ticksPerBar, int outputLatency)
        {
            gridAnchor.store (anchor);
            beatSamples.store (samplesPerQuarter);
            barTicks.store (juce::jmax (1, ticksPerBar));
            latency.store (outputLatency);
        }

        void startOnNextBar()   { startPending = true; }
        void stop()             { stopPending = true; }

    private:
        void run() override
        {
            while (! threadShouldExit())
            {
                const double sr = rate.load(), spb = beatSamples.load();
                if (sr <= 0.0 || spb <= 0.0)
                {
                    sleep (5);
                    continue;
                }

                // Now, on the sample clock, as heard: the last block plus the time since, less the latency.
                const double sinceMs = juce::Time::getMillisecondCounterHiRes() - blockMs.load();
                const auto heard = blockClock.load() + (juce::int64) (sinceMs * sr / 1000.0) - latency.load();
                pump (heard, [this] (const juce::MidiMessage& m) { output->sendMessageNow (m); });

                // Until the next tick, a millisecond at a time (ticks are about 20 ms apart at 120 BPM).
                sleep (1);
            }
        }

    public:
        // What's due by sample clock 'heard' (as heard), sent through 'send': the ticks since last time,
        // with Start just before a bar's first tick when one is waiting, and Stop. (The thread calls
        // it every millisecond; the self-test steps it through time.)
        void pump (juce::int64 heard, const std::function<void (const juce::MidiMessage&)>& send)
        {
            const auto due = tickAt (heard, gridAnchor.load(), beatSamples.load());

            if (nextTick == std::numeric_limits<juce::int64>::min() || std::abs (due - nextTick) > 2 * ticksPerBeat)
                nextTick = due + 1;   // first tick, or the grid jumped: carry on from here

            if (stopPending.exchange (false))
                send (juce::MidiMessage::midiStop());

            while (nextTick <= due)
            {
                const auto bar = (juce::int64) barTicks.load();
                if (startPending && ((nextTick % bar) + bar) % bar == 0)
                {
                    send (juce::MidiMessage::midiStart());
                    startPending = false;
                }
                send (juce::MidiMessage::midiClock());
                ++nextTick;
            }
        }

    private:

        std::unique_ptr<juce::MidiOutput> output;
        std::atomic<juce::int64> blockClock { 0 }, gridAnchor { 0 };
        std::atomic<double> blockMs { 0.0 }, rate { 0.0 }, beatSamples { 0.0 };
        std::atomic<int> barTicks { 4 * ticksPerBeat }, latency { 0 };
        std::atomic<bool> startPending { false }, stopPending { false };
        juce::int64 nextTick = std::numeric_limits<juce::int64>::min();   // the clock thread's (or the test's)
    };
}
