#pragma once

#include "Effects.h"
#include "LoopPlayer.h"
#include "PluginInsert.h"
#include "Perform.h"

// The audio for one row. Every channel in the row that's sounding gets its own
// voice with its own volume; loops repeat, one-shots stop by themselves.
// Voices are tagged with their channel's id ("owner"). A channel can also have
// its own effects: its voices are mixed into a separate buffer, run through
// that channel's chain, then join the row (which has effects of its own).
//
// Thread model: everything except prepare() and process() is called from the
// message thread.
class LoopChannel
{
public:
    static constexpr int numLoopVoices = 16, numShotVoices = 8, numChannelFx = 16;

    LoopChannel();

    void prepare (double sampleRate, int maxBlockSize);

    // Adds the row's output into the buffer.
    void process (juce::AudioBuffer<float>& out, int startSample, int numSamples);

    void setGain (float linearGain)   { targetGain = linearGain; }
    void setMuted (bool shouldMute)   { muted = shouldMute; }
    // How the row ducks (Perform::duckOff, duckBeat or a Sidechain slot) and how far.
    void setDuck (int mode, float depth)   { duckMode = mode; duckDepth = depth; }
    // As a duck source: the Sidechain slot the row writes to (-1: it isn't one).
    void setSidechain (int slot)            { sidechain = slot; }
    // The row, or a channel in it, is a duck source (they're processed first, so others hear them on time).
    bool isSidechainSource() const;
    // The row's own beat repeat, filter and wash (PERFORM on this group), made when first needed.
    void setPerform (int repeat, float filter, float wash);

    // A channel's Perform: its own beat repeat, filter and wash, its ducking, and being a duck
    // source. Any of these gives the channel an effects slot of its own, as its effects do.
    struct Extras
    {
        bool perform = false;
        int repeat = -1;
        float filter = 0.0f, wash = 0.0f;
        int duck = Perform::duckOff;
        float duckDepth = 0.5f;
        int sidechain = -1;
        bool needsSlot() const   { return perform || duck != Perform::duckOff || sidechain >= 0; }
        bool operator== (const Extras& o) const
        {
            return perform == o.perform && repeat == o.repeat && filter == o.filter && wash == o.wash
                && duck == o.duck && duckDepth == o.duckDepth && sidechain == o.sidechain;
        }
    };
    // Returns false if every per-channel effects slot in the row is taken.
    bool setOwnerExtras (int owner, const Extras& extras);
    // Every channel's at once (those left out have none). Returns the channels that found no slot.
    std::vector<int> setAllExtras (const std::map<int, Extras>& all);

    // Fades a loop in, phase-locked to 'anchor' on LoopPlayer::blockClock, from that
    // clock time 'startAt' (or straight away). Returns false if every voice is busy.
    bool startLoop (int owner, LoopClipPtr clip, double seconds, float gain, juce::int64 anchor, juce::int64 startAt = -1);
    void stopLoop (int owner, double seconds, juce::int64 startAt = -1);

    // Moves the owner's playing loop into phase with 'anchor' (see LoopPlayer::realign).
    void realignLoop (int owner, juce::int64 anchor);
    bool isFadingIn (int owner) const;

    // A loop pressed with Start on beat or bar waits for its moment: to come in, or to stop.
    enum class Cue { none, start, stop };
    Cue cueFor (int owner) const;

    void triggerShot (int owner, LoopClipPtr clip, float gain);
    void chokeShots (double seconds);   // fades out every one-shot still sounding

    // Changes the volume of everything the owner is playing. A channel with its own effects
    // gets it after them (like a mixer fader), so it turns the reverb and delay tails down too.
    void setOwnerGain (int owner, float gain);

    // Gives a channel its own effects (or removes them when nothing is on).
    // Returns false if every per-channel effects slot in the row is taken.
    bool setOwnerFx (int owner, const FxSettings& settings);

    // Highest level the owner reached since the last call: after its own effects and volume,
    // before the row's.
    float takeOwnerPeak (int owner);

    void stopAll (double seconds);

    // The row's effects, applied to everything in it before the row fader.
    FxChain& getFx()   { return fx; }

    // The chain one owner's own effects run in just now, if it has one (message thread; to compare with).
    const FxChain* fxOfOwner (int owner) const
    {
        const int slot = fxSlotFor (owner);
        return slot >= 0 ? &channelFx[(size_t) slot] : nullptr;
    }

    // An effect plug-in on the whole row, after its built-in effects.
    PluginInsert& getInsert()   { return insert; }

    // A channel's own effects (for naming one that ran away): the chain, and the channel using it.
    FxChain& channelFxAt (int k)          { return channelFx[(size_t) k]; }
    int channelFxOwner (int k) const      { return fxOwners[(size_t) k].load(); }

    // Peak levels since the last call, for the meters.
    std::pair<float, float> takePeaks()  { return { peakL.exchange (0.0f), peakR.exchange (0.0f) }; }

private:
    int fxSlotFor (int owner) const;
    bool updateOwnerSlot (int owner);
    void applySlotExtras (int k, const Extras& extras, bool fresh);
    std::map<int, FxSettings> ownerFxSettings;   // message thread only
    std::map<int, Extras> ownerExtras;           // message thread only
    std::array<std::unique_ptr<Perform::MasterFx>, numChannelFx> slotPerformOwned;   // message thread
    std::array<std::atomic<Perform::MasterFx*>, numChannelFx> slotPerform {};
    std::array<std::atomic<int>, numChannelFx> slotDuck, slotSidechain;
    std::array<std::atomic<float>, numChannelFx> slotDuckDepth {};
    std::unique_ptr<Perform::MasterFx> performOwned;   // the row's (message thread)
    std::atomic<Perform::MasterFx*> perform { nullptr };
    double rate = 48000.0;
    int blockSize = 512;
    float voiceGainFor (int owner) const;   // 1 for a channel with its own effects: its volume comes after them
    void refreshOwnerVoices (int owner);

    std::map<int, float> ownerVolume;       // message thread only: each channel's volume (linear)

    std::array<LoopPlayer, numLoopVoices> loops;
    std::array<LoopPlayer, numShotVoices> shots;
    // Written on the message thread, read by the audio thread to route each voice.
    std::array<std::atomic<int>, numLoopVoices> loopOwners;
    std::array<std::atomic<int>, numShotVoices> shotOwners;
    std::array<std::atomic<int>, numChannelFx> fxOwners;
    int nextShot = 0;                            // message thread only

    std::array<FxChain, numChannelFx> channelFx;
    std::array<juce::AudioBuffer<float>, numChannelFx> channelFxBuffers;   // audio thread only
    std::array<std::atomic<float>, numChannelFx> channelFxPeaks {};         // after each channel's own effects
    std::array<std::atomic<float>, numChannelFx> channelFxVolume {};        // its channel's volume, applied after them
    std::array<std::atomic<bool>, numChannelFx> channelFxVolumeSnap {};     // jump to it (a new owner) rather than glide
    std::array<juce::SmoothedValue<float>, numChannelFx> channelFxVolumeRamp;   // audio thread only

    FxChain fx;
    PluginInsert insert;
    juce::AudioBuffer<float> scratch, sendScratch;   // audio thread only
    juce::SmoothedValue<float> gain;
    std::atomic<float> targetGain { 1.0f };
    std::atomic<bool> muted { false };
    std::atomic<int> duckMode { Perform::duckOff }, sidechain { -1 };
    std::atomic<float> duckDepth { 0.5f };
    std::atomic<float> peakL { 0.0f }, peakR { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoopChannel)
};
