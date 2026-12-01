#pragma once

#include "LoopPlayer.h"

// Records new loops from the armed inputs and overdubs onto playing ones.
//
// Recording: startRecording() begins capturing at the next block, or at a given
// clock time (waiting until then - the count-in);
// stopRecording() ends it, optionally rounding the length to a unit (a bar,
// or the first loop's length) - if that means going longer, it keeps
// recording until the unit is complete. The finished take is then collected
// on the message thread with collectTake().
//
// Overdubbing: adds the input into a loop's own audio at the position that's
// playing, compensating for the interface's round-trip latency so the new
// layer lines up with what the performer heard.
//
// Or startOnFirstSound(): listen to the armed sources (keeping the last few seconds) and
// start at the first sound played, placed on the beat grid - the take starts on the grid
// line nearest the sound, and a sound just before a line (a pickup) has what was played
// before the line folded onto the end of the loop, where it comes round again.
//
// Several sources can record at once, each on its own track (setTracks before starting):
// the take then holds two channels per track, all the same length and in sync.
//
// Thread model: the start/stop/collect calls are made from the message
// thread, process() from the audio thread.
class Looper
{
public:
    enum class State { idle, waiting, recording, finishing, finished, overdubbing, listening };

    void prepare (double sampleRate, double maxSeconds = 300.0);

    // How many stereo tracks the next recording has. Only while idle (not recording or
    // waiting). They share the memory one track had: the longest take is maxSeconds / tracks,
    // but at least two minutes.
    void setTracks (int tracks);
    int getTracks() const   { return take.getNumChannels() / 2; }

    // Starts at clock time 'at' (to the sample), or with -1 at the next block.
    // False if the last take hasn't been collected yet.
    bool startRecording (juce::int64 at = -1);
    void cancelStart();                          // calls off a recording that's still waiting or listening

    // Waits for the first sound on the armed sources (after a moment of quiet, so a tail still
    // ringing doesn't count), then records from the grid line nearest it. The lines are
    // gridStart + k * gridUnit on the take's clock; a sound up to earlyWindow before a line is
    // early and the take starts on that line, otherwise on the line before. gridUnit <= 0: no
    // grid, the take starts at the sound. False if the last take hasn't been collected yet.
    bool startOnFirstSound (juce::int64 gridStart, double gridUnit, double earlyWindow);
    static constexpr float onsetLevel = 0.015f, quietLevel = 0.006f;   // about -36 and -44 dB
    juce::int64 getStartTime() const    { return startAt; }
    void stopRecording (juce::int64 unitSamples);
    void startOverdub (std::shared_ptr<LoopClip> clip, juce::int64 anchor);
    void stopOverdub();

    State getState() const              { return (State) state.load(); }
    double getRecordedSeconds() const   { return juce::jmax (0, length.load() - leadIn.load()) / sampleRate; }

    // The longest take the recording space holds now, and whether the last take ran into it
    // (it then finished there by itself, keeping what was recorded).
    double getMaxSeconds() const        { return juce::jmax (0, take.getNumSamples() - seamSamples - leadIn.load()) / sampleRate; }
    bool reachedLimit() const           { return hitLimit.load(); }
    static constexpr double minSecondsPerTrack = 120.0;
    juce::int64 getTakeStart() const    { return takeStart; }

    // Copies out a finished take, ready to loop: exactly 'loopLength' samples, with
    // the audio recorded just past the end blended into the start so the seam is
    // inaudible - two channels per track. Also returns when the take started on LoopPlayer::blockClock.
    bool collectTake (juce::AudioBuffer<float>& destination, juce::int64& startClock);

    // 'bus' holds this block's armed signal from sample 0: two channels per track (overdubs use the first two).
    void process (const juce::AudioBuffer<float>& bus, int numSamples, juce::int64 clock, int latencySamples);

private:
    void finishAt (int loopLength);
    void listen (const juce::AudioBuffer<float>& bus, int numSamples, juce::int64 clock);

    double sampleRate = 48000.0, maxTakeSeconds = 300.0;
    int seamSamples = 1440;                        // recorded past the end, blended into the start
    juce::AudioBuffer<float> take;                 // preallocated, written by the audio thread
    std::atomic<int> state { (int) State::idle };
    std::atomic<int> length { 0 }, loopLength { 0 };
    std::atomic<juce::int64> takeStart { 0 }, stopUnit { 0 };
    std::atomic<bool> startRequested { false }, stopRequested { false }, cancelRequested { false };
    std::atomic<juce::int64> startAt { -1 };
    int targetLength = 0;                          // audio thread only

    // Listening for the first sound: the last few seconds of the armed sources, by clock time.
    juce::AudioBuffer<float> preRoll;
    juce::int64 preRollEnd = 0;                    // clock just after the newest sample in it
    int preRollFilled = 0, quietRun = 0;           // audio thread only
    std::atomic<bool> listenRequested { false };
    juce::int64 listenGridStart = 0;
    double listenGridUnit = 0.0, listenEarly = 0.0;
    std::atomic<int> leadIn { 0 };                 // samples at the take's start that come before the loop (a pickup)
    std::atomic<bool> hitLimit { false };

    std::shared_ptr<LoopClip> dubClip;             // keeps the overdub target alive (message thread)
    std::atomic<LoopClip*> dubTarget { nullptr };
    std::atomic<juce::int64> dubAnchor { 0 };
};
