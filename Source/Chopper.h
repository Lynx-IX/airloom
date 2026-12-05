#pragma once

#include <JuceHeader.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <vector>

// Cuts a loop into chops for the pads: at its hits (drums), or into equal parts (anything).
// Works on audio in memory; times are in samples of that audio. Safe off the message thread.
namespace Chopper
{
    enum class Kind { kick, snare, hat, hit };

    inline const char* kindName (Kind k)
    {
        switch (k)
        {
            case Kind::kick:  return "Kick";
            case Kind::snare: return "Snare";
            case Kind::hat:   return "Hat";
            default:          return "Hit";
        }
    }

    struct Chop
    {
        int start = 0, end = 0;   // samples
        Kind kind = Kind::hit;
        float strength = 0.0f;    // how sharp its hit is (for keeping the strongest)
        std::array<float, 3> rise { 0.0f, 0.0f, 0.0f };   // what's new at its hit: share in lows, mids, highs
    };

    inline std::vector<float> mono (const juce::AudioBuffer<float>& audio, int from, int to)
    {
        std::vector<float> m ((size_t) juce::jmax (0, to - from), 0.0f);
        const int channels = juce::jmax (1, audio.getNumChannels());
        for (int c = 0; c < audio.getNumChannels(); ++c)
        {
            const float* d = audio.getReadPointer (c);
            for (int i = from; i < to; ++i)
                m[(size_t) (i - from)] += d[i] / (float) channels;
        }
        return m;
    }

    // A rough guess at what a hit is, from its first 60 ms: mostly lows = kick, mostly highs = hat,
    // a wide mix with a crack = snare. Good enough to name the pads and give rearrangements a beat.
    inline Kind classify (const std::vector<float>& m, double sampleRate, int from)
    {
        const int len = juce::jmin ((int) m.size() - from, (int) (0.06 * sampleRate));
        if (len < 32)
            return Kind::hit;
        const float lowCoef = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 150.0 / sampleRate);
        const float highCoef = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 4000.0 / sampleRate);
        float low = 0.0f, smooth = 0.0f;
        double eLow = 0.0, eHigh = 0.0, eAll = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const float x = m[(size_t) (from + i)];
            low = low * lowCoef + x * (1.0f - lowCoef);
            smooth = smooth * highCoef + x * (1.0f - highCoef);
            const float high = x - smooth;
            eLow += low * low;
            eHigh += high * high;
            eAll += x * x;
        }
        if (eAll <= 1.0e-9)
            return Kind::hit;
        const double lowShare = eLow / eAll, highShare = eHigh / eAll;
        if (lowShare > 0.45) return Kind::kick;
        if (highShare > 0.45) return Kind::hat;
        if (highShare > 0.08) return Kind::snare;
        return Kind::hit;
    }

    // What a hit is, from what's new at it (lows, mids and highs rising), not from everything
    // sounding - so a bass ringing under the loop doesn't make every hit a kick.
    inline Kind kindFromRise (const std::array<float, 3>& rise)
    {
        if (rise[0] >= 0.5f) return Kind::kick;
        if (rise[2] >= 0.45f && rise[0] < 0.2f) return Kind::hat;
        if (rise[1] + rise[2] >= 0.5f) return Kind::snare;
        return Kind::hit;
    }

    // Cut points at the hits: a jump in loudness in the lows, mids or highs (each band on its own,
    // so a hat over a ringing bass still counts). At most 'maxChops', keeping the sharpest; never
    // closer than 'minGapSeconds'. The first chop always starts at 'from'.
    inline std::vector<Chop> byHits (const juce::AudioBuffer<float>& audio, double sampleRate, int from, int to,
                                     int maxChops = 16, double minGapSeconds = 0.07)
    {
        std::vector<Chop> chops;
        to = juce::jmin (to, audio.getNumSamples());
        if (to - from < 64 || maxChops < 1)
            return chops;

        const auto m = mono (audio, from, to);
        const int hop = juce::jmax (64, (int) std::round (sampleRate * 0.005));   // 5 ms frames
        const int frames = (int) m.size() / hop;

        // Band energies per frame (one-pole splits: below 200 Hz, 200 Hz - 3 kHz, above 3 kHz).
        const float c1 = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 200.0 / sampleRate);
        const float c2 = (float) std::exp (-2.0 * juce::MathConstants<double>::pi * 3000.0 / sampleRate);
        std::vector<std::array<float, 3>> energy ((size_t) frames), linear ((size_t) frames);
        float s1 = 0.0f, s2 = 0.0f;
        for (int f = 0; f < frames; ++f)
        {
            std::array<double, 3> e { 0.0, 0.0, 0.0 };
            for (int i = 0; i < hop; ++i)
            {
                const float x = m[(size_t) (f * hop + i)];
                s1 = s1 * c1 + x * (1.0f - c1);
                s2 = s2 * c2 + x * (1.0f - c2);
                const float lowBand = s1, midBand = s2 - s1, highBand = x - s2;
                e[0] += lowBand * lowBand;
                e[1] += midBand * midBand;
                e[2] += highBand * highBand;
            }
            for (int b = 0; b < 3; ++b)
            {
                linear[(size_t) f][(size_t) b] = (float) (e[(size_t) b] / hop);
                energy[(size_t) f][(size_t) b] = (float) (10.0 * std::log10 (e[(size_t) b] / hop + 1.0e-10));
            }
        }

        // How much each frame jumps over the one before (rises only), summed over the bands; quiet
        // bands (far below the loudest moment) don't count, so noise can't make hits.
        std::array<float, 3> loudest { -200.0f, -200.0f, -200.0f };
        for (const auto& e : energy)
            for (int b = 0; b < 3; ++b)
                loudest[(size_t) b] = juce::jmax (loudest[(size_t) b], e[(size_t) b]);
        std::vector<float> flux ((size_t) frames, 0.0f);
        for (int f = 2; f < frames; ++f)
            for (int b = 0; b < 3; ++b)
            {
                const float now = energy[(size_t) f][(size_t) b];
                if (now < loudest[(size_t) b] - 45.0f)
                    continue;
                const float before = juce::jmin (energy[(size_t) (f - 1)][(size_t) b], energy[(size_t) (f - 2)][(size_t) b]);
                flux[(size_t) f] += juce::jmax (0.0f, now - before);
            }

        // Peaks above the local level (the median around them, plus a margin).
        const int minGap = juce::jmax (1, (int) std::round (minGapSeconds * sampleRate / hop));
        std::vector<std::pair<int, float>> peaks;   // frame, strength
        for (int f = 1; f < frames - 1; ++f)
        {
            const float v = flux[(size_t) f];
            if (v < 6.0f || v < flux[(size_t) (f - 1)] || v < flux[(size_t) (f + 1)])
                continue;
            std::vector<float> around;
            for (int g = juce::jmax (0, f - 20); g < juce::jmin (frames, f + 21); ++g)
                around.push_back (flux[(size_t) g]);
            std::nth_element (around.begin(), around.begin() + (long) around.size() / 2, around.end());
            if (v < around[around.size() / 2] + 6.0f)
                continue;
            if (! peaks.empty() && f - peaks.back().first < minGap)
            {
                if (v > peaks.back().second)
                    peaks.back() = { f, v };
                continue;
            }
            peaks.push_back ({ f, v });
        }

        // Keep the strongest (the start of the loop is always a cut), back in time order.
        if ((int) peaks.size() > maxChops)
        {
            std::sort (peaks.begin(), peaks.end(), [] (auto& a, auto& b) { return a.second > b.second; });
            peaks.resize ((size_t) maxChops);
            std::sort (peaks.begin(), peaks.end());
        }

        // What rose at each hit (its next 20 ms against the 10 ms before), as shares of the rise.
        auto riseAt = [&] (int f)
        {
            std::array<float, 3> r { 0.0f, 0.0f, 0.0f };
            float total = 0.0f;
            for (int b = 0; b < 3; ++b)
            {
                float before = 1.0e9f, after = 0.0f;
                for (int g = juce::jmax (0, f - 2); g < f; ++g)            before = juce::jmin (before, linear[(size_t) g][(size_t) b]);
                for (int g = f; g < juce::jmin (frames, f + 4); ++g)       after = juce::jmax (after, linear[(size_t) g][(size_t) b]);
                if (before > 1.0e8f) before = 0.0f;
                r[(size_t) b] = juce::jmax (0.0f, after - before);
                total += r[(size_t) b];
            }
            if (total > 0.0f)
                for (auto& v : r) v /= total;
            return r;
        };

        // Each cut a little before its hit, at the quietest point there, so the attack is kept whole.
        std::vector<std::pair<int, float>> cuts;
        std::vector<std::array<float, 3>> rises;
        for (const auto& [f, strength] : peaks)
        {
            rises.push_back (riseAt (f));
            const int hitAt = f * hop;
            int best = juce::jmax (0, hitAt - hop * 2), bestLevel = INT_MAX;
            for (int i = juce::jmax (0, hitAt - hop * 2); i <= hitAt && i < (int) m.size(); ++i)
            {
                const int level = (int) (std::abs (m[(size_t) i]) * 1.0e6f);
                if (level < bestLevel) { bestLevel = level; best = i; }
            }
            cuts.push_back ({ best, strength });
        }
        if (cuts.empty() || cuts.front().first > (int) (minGapSeconds * sampleRate))
        {
            cuts.insert (cuts.begin(), { 0, 0.0f });
            rises.insert (rises.begin(), riseAt (0));
        }
        else
            cuts.front().first = 0;
        if ((int) cuts.size() > maxChops)
        {
            cuts.resize ((size_t) maxChops);
            rises.resize ((size_t) maxChops);
        }

        for (size_t i = 0; i < cuts.size(); ++i)
        {
            Chop c;
            c.start = from + cuts[i].first;
            c.end = i + 1 < cuts.size() ? from + cuts[i + 1].first : to;
            c.strength = cuts[i].second;
            c.rise = rises[i];
            c.kind = kindFromRise (c.rise);
            chops.push_back (c);
        }
        return chops;
    }

    // Equal parts: 'count' of them from 'from' to 'to'.
    inline std::vector<Chop> byParts (const juce::AudioBuffer<float>& audio, double sampleRate, int from, int to, int count)
    {
        std::vector<Chop> chops;
        to = juce::jmin (to, audio.getNumSamples());
        if (count < 1 || to - from < count * 16)
            return chops;
        const auto m = mono (audio, from, to);
        const double length = (double) (to - from) / count;
        for (int i = 0; i < count; ++i)
        {
            Chop c;
            c.start = from + (int) std::llround (i * length);
            c.end = i + 1 < count ? from + (int) std::llround ((i + 1) * length) : to;
            c.kind = classify (m, sampleRate, c.start - from);
            chops.push_back (c);
        }
        return chops;
    }
}
