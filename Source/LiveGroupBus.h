#pragma once

#include <JuceHeader.h>
#include "Effects.h"
#include "LoopPlayer.h"
#include "Perform.h"

// A live group's mix: its inputs and instruments add into 'main' (and their Space sends
// into 'send'), then the group's effects, fader and mute go over both, like a loop group.
class LiveGroupBus
{
public:
    static constexpr int capacity = 8192;   // samples a block may hold

    juce::AudioBuffer<float> main { 2, capacity }, send { 2, capacity };   // audio thread only

    void prepare (double sampleRate, int maxBlockSize)
    {
        main.setSize (2, juce::jmax (capacity, maxBlockSize));
        send.setSize (2, juce::jmax (capacity, maxBlockSize));
        fx.prepare (sampleRate, juce::jmax (capacity, maxBlockSize));
        gain.reset (sampleRate, 0.05);
        gain.setCurrentAndTargetValue (muted ? 0.0f : targetGain.load());
        rate = sampleRate;
        block = juce::jmax (capacity, maxBlockSize);
        if (performOwned != nullptr)
            performOwned->prepare (rate, block);
    }

    void setGain (float linear)       { targetGain = linear; }
    void setMuted (bool shouldMute)   { muted = shouldMute; }
    // How it ducks (Perform::duckOff, duckBeat or a Sidechain slot) and how far.
    void setDuck (int mode, float depth)   { duckMode = mode; duckDepth = depth; }
    // As a duck source: the Sidechain slot it writes to (-1: it isn't one).
    void setSidechain (int slot)            { sidechain = slot; }
    bool isSidechainSource() const          { return sidechain.load() >= 0; }

    // Its own beat repeat, filter and wash (PERFORM on this group), made the first time it's
    // needed (message thread).
    void setPerform (int repeat, float filter, float wash)
    {
        if (performOwned == nullptr)
        {
            if (repeat < 0 && filter == 0.0f && wash <= 0.0f)
                return;
            performOwned = std::make_unique<Perform::MasterFx>();
            performOwned->prepare (rate, block);
            perform = performOwned.get();
        }
        performOwned->setRepeat (repeat);
        performOwned->setFilter (filter);
        performOwned->setWash (wash);
    }
    FxChain& getFx()                  { return fx; }

    // Start of a block: empty, ready for the members to add into.
    void begin (int numSamples)
    {
        const int n = juce::jmin (numSamples, main.getNumSamples());
        main.clear (0, n);
        send.clear (0, n);
    }

    // End of a block: the group's effects, fader and mute, then out to the master and Space.
    void finish (juce::AudioBuffer<float>& out, int startSample, int numSamples)
    {
        const int n = juce::jmin (numSamples, main.getNumSamples());
        const auto clock = LoopPlayer::blockClock.load();
        gain.setTargetValue (muted ? 0.0f : targetGain.load());
        auto* performFx = perform.load();

        // Nothing played into the group (most groups, most of the time) and no effect still
        // ringing: there's nothing to process or add.
        if (! fx.needsTail() && (performFx == nullptr || ! performFx->isBusy())
            && juce::jmax (main.getMagnitude (0, 0, n), main.getMagnitude (1, 0, n),
                           send.getMagnitude (0, 0, n), send.getMagnitude (1, 0, n)) == 0.0f)
        {
            gain.skip (n);
            if (const int k = sidechain.load(); k >= 0)
                Perform::Sidechain::slot (k).write (nullptr, nullptr, n, clock, rate);
            return;
        }

        if (fx.isActive() || fx.needsTail())
            fx.process (main, 0, n);
        if (performFx != nullptr)
            performFx->process (main, 0, n, clock);
        for (int ch = 0; ch < 2; ++ch)
            send.addFrom (ch, 0, main, ch, 0, n, fx.getSpaceSend());

        float* mainL = main.getWritePointer (0);
        float* mainR = main.getWritePointer (1);
        float* sendL = send.getWritePointer (0);
        float* sendR = send.getWritePointer (1);
        for (int i = 0; i < n; ++i)
        {
            const float g = gain.getNextValue();
            mainL[i] *= g;
            mainR[i] *= g;
            sendL[i] *= g;
            sendR[i] *= g;
        }

        // A duck source is heard after its fader, before it's ducked itself.
        if (const int k = sidechain.load(); k >= 0)
            Perform::Sidechain::slot (k).write (mainL, mainR, n, clock, rate);
        Perform::applyDuck (mainL, mainR, sendL, sendR, n, clock, duckMode.load(), duckDepth.load());

        peakL = juce::jmax (peakL.load(), main.getMagnitude (0, 0, n));
        peakR = juce::jmax (peakR.load(), main.getMagnitude (1, 0, n));

        for (int ch = 0; ch < juce::jmin (2, out.getNumChannels()); ++ch)
            out.addFrom (ch, startSample, main, ch, 0, n);
        for (int ch = 0; ch < 2; ++ch)
            SpaceReverb::addToBus (ch, 0, send.getReadPointer (ch), n, 1.0f);
    }

    std::pair<float, float> takePeaks()   { return { peakL.exchange (0.0f), peakR.exchange (0.0f) }; }

    // Muted and faded right out: nothing in the group can be heard (audio thread).
    bool isSilenced() const   { return muted.load() && ! gain.isSmoothing() && gain.getCurrentValue() <= 0.0f; }

private:
    FxChain fx;
    juce::SmoothedValue<float> gain;
    std::atomic<float> targetGain { 1.0f }, peakL { 0.0f }, peakR { 0.0f };
    std::atomic<bool> muted { false };
    std::atomic<int> duckMode { Perform::duckOff }, sidechain { -1 };
    std::atomic<float> duckDepth { 0.5f };
    std::unique_ptr<Perform::MasterFx> performOwned;    // message thread
    std::atomic<Perform::MasterFx*> perform { nullptr };
    double rate = 48000.0;
    int block = capacity;
};
