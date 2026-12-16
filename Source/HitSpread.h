#pragma once

#include <JuceHeader.h>
#include <array>
#include <cmath>
#include <vector>
#include "Chopper.h"
#include "LoopPlayer.h"

// Half-time for drums: the loop is cut at its hits and the hits are moved apart, instead of the
// whole sound being stretched. Every hit plays at its own speed, so it keeps its punch; only the
// time between hits grows. Safe off the message thread.
namespace HitSpread
{
    // Where the hits of a loop are, in samples. 'attack' is the moment it's heard, which is what's
    // kept in time; 'cut' is the quiet point just before it, which may be before the loop's start
    // (the loop is taken as going round).
    struct Hit { int cut = 0, attack = 0; };

    inline std::vector<Hit> findHits (const juce::AudioBuffer<float>& loop, double sampleRate)
    {
        std::vector<Hit> hits;
        const int length = loop.getNumSamples(), channels = loop.getNumChannels();
        const int pad = juce::jmin (length, (int) (0.5 * sampleRate));
        if (length < (int) (0.2 * sampleRate) || channels < 1)
            return hits;

        // With its end before it and its start after it, so a hit right on the start is heard as one,
        // and the last hit ringing on over the start isn't.
        juce::AudioBuffer<float> round (channels, length + 2 * pad);
        for (int c = 0; c < channels; ++c)
        {
            round.copyFrom (c, 0, loop, c, length - pad, pad);
            round.copyFrom (c, pad, loop, c, 0, length);
            round.copyFrom (c, pad + length, loop, c, 0, pad);
        }
        const auto m = Chopper::mono (round, 0, round.getNumSamples());

        // Its lows, mids and highs, each as a running sum of its energy.
        std::array<std::vector<double>, 3> energy;
        for (auto& e : energy)
            e.assign (m.size() + 1, 0.0);
        const float c1 = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 200.0 / sampleRate);
        const float c2 = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 3000.0 / sampleRate);
        float s1 = 0.0f, s2 = 0.0f;
        for (size_t i = 0; i < m.size(); ++i)
        {
            s1 = s1 * c1 + m[i] * (1.0f - c1);
            s2 = s2 * c2 + m[i] * (1.0f - c2);
            const std::array<float, 3> bands { s1, s2 - s1, m[i] - s2 };
            for (size_t b = 0; b < 3; ++b)
                energy[b][i + 1] = energy[b][i] + (double) bands[b] * bands[b];
        }
        auto levelOf = [&] (size_t band, double from, double to)   // dB, seconds from the start of 'round'
        {
            const auto a = (size_t) juce::jlimit (0.0, (double) m.size(), from * sampleRate);
            const auto b = (size_t) juce::jlimit (0.0, (double) m.size(), to * sampleRate);
            return b > a ? 10.0 * std::log10 ((energy[band][b] - energy[band][a]) / (double) (b - a) + 1.0e-14) : -140.0;
        };

        const int look = (int) (0.025 * sampleRate), early = (int) (0.006 * sampleRate), lead = (int) (0.002 * sampleRate), same = (int) (0.03 * sampleRate);
        struct Found { Hit hit; std::array<double, 3> before, after; };
        std::vector<Found> all;
        std::array<double, 3> loudest { -140.0, -140.0, -140.0 };
        for (const auto& chop : Chopper::byHits (round, sampleRate, 0, round.getNumSamples(), 8192, 0.05))
        {
            if (chop.strength <= 0.0f)
                continue;   // only the start of the audio, not a hit

            // The attack: the first steep step, so the groove is kept to well under a millisecond. The
            // chopper works in 5 ms frames, so it can have cut just after it: looked for from a little before.
            const int begin = juce::jmax (1, chop.start - early);
            const int end = juce::jmin ((int) m.size(), chop.start + look);
            float steepest = 0.0f;
            for (int i = begin; i < end; ++i)
                steepest = juce::jmax (steepest, std::abs (m[(size_t) i] - m[(size_t) (i - 1)]));
            int attack = chop.start;
            for (int i = begin; i < end; ++i)
                if (std::abs (m[(size_t) i] - m[(size_t) (i - 1)]) >= steepest * 0.4f)
                {
                    attack = i;
                    break;
                }

            Found f { { juce::jmin (chop.start, attack - lead) - pad, attack - pad }, {}, {} };
            const double t = attack / sampleRate;
            for (size_t b = 0; b < 3; ++b)
            {
                f.before[b] = levelOf (b, t - 0.035, t - 0.003);
                f.after[b] = levelOf (b, t, t + 0.02);
                loudest[b] = juce::jmax (loudest[b], f.after[b]);
            }
            all.push_back (f);
        }

        for (const auto& f : all)
        {
            // A ripple in a ringing tail isn't a hit: cutting there would make the tail stutter. A hit
            // rises above what came before it in its lows, mids or highs. (In real loops ripples come
            // out at 3 dB or less, hits mostly at 6 dB or more.)
            bool rises = false;
            for (size_t b = 0; b < 3; ++b)
                rises = rises || (f.after[b] > loudest[b] - 40.0 && f.after[b] - f.before[b] >= 4.5);
            if (! rises)
                continue;

            const auto& h = f.hit;
            // Once round only: the one on the start may be found at the end as well.
            const bool again = ! hits.empty() && h.attack > hits.front().attack + length - same;
            if (h.attack > -same && h.attack < length && ! again && (hits.empty() || h.cut > hits.back().cut))
                hits.push_back (h);
        }
        return hits;
    }

    // The loop made 'targetSamples' long by moving its hits apart (or together). nullptr if it has
    // no clear hits, like a pad: then it has to be stretched.
    inline std::shared_ptr<LoopClip> spread (const LoopClip& source, int targetSamples)
    {
        const int length = source.data.getNumSamples(), channels = source.data.getNumChannels();
        if (length < 64 || targetSamples < 64)
            return nullptr;
        const double sr = source.sampleRate, ratio = targetSamples / (double) length;
        const auto hits = findHits (source.data, sr);
        if (hits.size() < 2)
            return nullptr;

        auto result = std::make_shared<LoopClip>();
        result->sampleRate = sr;
        result->file = source.file;
        result->data.setSize (channels, targetSamples);
        result->data.clear();

        auto wrap = [] (int i, int n) { return ((i % n) + n) % n; };
        auto placeOf = [&] (size_t i) { return (int) std::llround (hits[i].attack * ratio) - (hits[i].attack - hits[i].cut); };
        auto sample = [&] (int i)   // the loudest channel there
        {
            float v = 0.0f;
            for (int c = 0; c < channels; ++c)
                v = juce::jmax (v, std::abs (source.data.getSample (c, wrap (i, length))));
            return v;
        };

        const int fadeIn = juce::jmax (1, (int) (0.001 * sr)), join = juce::jmax (1, (int) (0.002 * sr));   // done before the next attack
        const int window = juce::jmax (1, (int) (0.015 * sr));
        const int count = (int) hits.size();
        std::vector<float> gain, level;
        for (int h = 0; h < count; ++h)
        {
            const bool last = h + 1 == count;
            const int from = hits[(size_t) h].cut, to = last ? hits.front().cut + length : hits[(size_t) (h + 1)].cut;
            const int at = placeOf ((size_t) h), next = last ? placeOf (0) + targetSamples : placeOf ((size_t) (h + 1));
            const int natural = to - from, room = next - at;
            if (natural < 2 * window || room < 2)
                continue;

            // Cut short by the next hit, its ring would stop dead in the new gap. It goes on instead:
            // the end of it played backwards, held to the level it had got down to, and dying away.
            const int tail = juce::jlimit (0, juce::jmin (natural / 2, (int) (0.25 * sr)), room - natural);
            level.assign ((size_t) tail, 0.0f);
            float ended = 0.0f;
            if (tail > 0)
            {
                for (int i = 0; i < window; ++i)
                    ended = juce::jmax (ended, sample (to - 1 - i));
                // The level going backwards (its peak over the last 15 ms), eased so it doesn't step.
                float held = ended;
                const float ease = (float) std::exp (-1.0 / (0.004 * sr)), drop = (float) std::exp (-1.0 / (0.03 * sr));
                for (int i = 0; i < tail; ++i)
                {
                    const float ahead = sample (to - 1 - i - window);   // a little early, so a rise is met in time
                    const float target = juce::jmax (ahead, held * drop);
                    held = target > held ? target + (held - target) * ease : target;
                    level[(size_t) i] = held;
                }
            }

            const int total = juce::jmin (natural + tail, room + join);
            const int out = juce::jmax (1, juce::jmin (join, total / 4));
            gain.assign ((size_t) total, 1.0f);
            for (int i = 0; i < total; ++i)
            {
                float g = 1.0f;
                if (i >= natural)
                {
                    const int t = i - natural;
                    const float away = 1.0f - t / (float) tail;   // to silence by its end
                    g = juce::jmin (1.0f, ended / juce::jmax (1.0e-6f, level[(size_t) t])) * away * away;
                }
                if (i < fadeIn)       g *= (i + 0.5f) / (float) fadeIn;
                if (i >= total - out) g *= (total - i - 0.5f) / (float) out;
                gain[(size_t) i] = g;
            }

            for (int c = 0; c < channels; ++c)
            {
                const float* src = source.data.getReadPointer (c);
                float* dst = result->data.getWritePointer (c);
                for (int i = 0; i < total; ++i)
                {
                    const int s = i < natural ? from + i : to - 1 - (i - natural);
                    dst[wrap (at + i, targetSamples)] += src[wrap (s, length)] * gain[(size_t) i];
                }
            }
        }
        return result;
    }
}
