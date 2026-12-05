// Signalsmith Stretch (MIT licence) does the stretching; this is the one file that includes it.
#include <signalsmith-stretch/signalsmith-stretch.h>

#include "TimeStretch.h"

std::shared_ptr<LoopClip> TimeStretch::stretchLoop (const LoopClip& source, int targetSamples, int semitones, bool loop)
{
    const int length = source.data.getNumSamples();
    const int channels = source.data.getNumChannels();
    if (length < 64 || targetSamples < 64 || channels < 1)
        return nullptr;

    const double ratio = targetSamples / (double) length;

    // The loop is wrapped round on both sides first, so its seam is stretched like any other
    // moment in it; the middle of the result is the loop.
    const int pad = (int) (0.5 * source.sampleRate);
    const int padded = length + 2 * pad;
    juce::AudioBuffer<float> in (channels, padded);
    for (int c = 0; c < channels; ++c)
    {
        const float* src = source.data.getReadPointer (c);
        float* dst = in.getWritePointer (c);
        for (int i = 0; i < padded; ++i)
            dst[i] = loop ? src[((i - pad) % length + length) % length]
                          : (i >= pad && i < pad + length ? src[i - pad] : 0.0f);
    }

    const int outPadded = (int) std::llround (padded * ratio);
    juce::AudioBuffer<float> out (channels, outPadded);
    out.clear();

    signalsmith::stretch::SignalsmithStretch<float> stretch;
    stretch.presetDefault (channels, (float) source.sampleRate);
    if (semitones != 0)
        stretch.setTransposeSemitones ((float) semitones);
    if (! stretch.exact (in.getArrayOfReadPointers(), padded, out.getArrayOfWritePointers(), outPadded))
        return nullptr;

    // The loop: from where its start landed, 'targetSamples' long. Its first few milliseconds
    // fade in from what followed its end, so the wrap back to the start has no step in it.
    auto result = std::make_shared<LoopClip>();
    result->sampleRate = source.sampleRate;
    result->file = source.file;
    result->data.setSize (channels, targetSamples);

    const int from = juce::jlimit (0, juce::jmax (0, outPadded - targetSamples), (int) std::llround (pad * ratio));
    const int blend = loop ? juce::jmin ((int) (0.01 * source.sampleRate), targetSamples / 4, outPadded - from - targetSamples) : 0;
    for (int c = 0; c < channels; ++c)
    {
        const float* o = out.getReadPointer (c);
        float* dst = result->data.getWritePointer (c);
        for (int i = 0; i < targetSamples; ++i)
            dst[i] = o[juce::jmin (outPadded - 1, from + i)];
        for (int i = 0; i < blend; ++i)
        {
            const float w = (i + 0.5f) / (float) blend;
            dst[i] = o[from + i] * w + o[from + targetSamples + i] * (1.0f - w);
        }
    }
    return result;
}
