#pragma once

#include <JuceHeader.h>

// How much loaded audio Airloom keeps in memory, and how memory use is described. Samples and
// loops stay loaded after they stop, so pressing them again is instant; past the budget, the ones
// nothing is playing are let go. Kept free of Windows headers so the self-test can use it.
namespace MemoryBudget
{
    // A quarter of the computer's memory, between 512 MB and 2 GB.
    inline size_t loopCacheBytes (juce::int64 totalMegabytes)
    {
        const juce::int64 mb = juce::jlimit ((juce::int64) 512, (juce::int64) 2048, totalMegabytes / 4);
        return (size_t) mb * 1024 * 1024;
    }

    // The most one sample may take in memory: half the loop cache (about 46 minutes of stereo
    // 48 kHz on a computer with 8 GB or more, about 23 on 4 GB).
    inline size_t maxSampleBytes (juce::int64 totalMegabytes)   { return loopCacheBytes (totalMegabytes) / 2; }

    inline size_t sampleBytes (juce::int64 lengthInSamples, int channels)
    {
        return (size_t) lengthInSamples * (size_t) juce::jlimit (1, 2, channels) * sizeof (float);
    }

    // How long a sample of this rate and channel count can be, in whole minutes.
    inline int maxSampleMinutes (size_t maxBytes, double sampleRate, int channels)
    {
        return (int) ((double) maxBytes / ((double) sampleBytes (1, channels) * sampleRate * 60.0));
    }

    // Low: under a tenth of the computer's memory free (or under 400 MB). Back to normal above
    // a seventh, so the warning doesn't flicker on and off.
    inline bool isLow (juce::uint64 freeBytes, juce::uint64 totalBytes)
    {
        return totalBytes > 0 && (freeBytes < totalBytes / 10 || freeBytes < (juce::uint64) 400 * 1024 * 1024);
    }

    inline bool isRecovered (juce::uint64 freeBytes, juce::uint64 totalBytes)
    {
        return totalBytes > 0 && freeBytes > totalBytes / 7 && freeBytes >= (juce::uint64) 400 * 1024 * 1024;
    }

    inline juce::String describe (juce::uint64 airloomBytes, juce::uint64 freeBytes, juce::uint64 totalBytes)
    {
        auto gb = [] (juce::uint64 b) { return juce::String ((double) b / (1024.0 * 1024.0 * 1024.0), 1) + " GB"; };
        return "Memory: Airloom is using " + juce::String ((juce::int64) (airloomBytes / (1024 * 1024))) + " MB  -  "
             + gb (freeBytes) + " free of " + gb (totalBytes);
    }
}
