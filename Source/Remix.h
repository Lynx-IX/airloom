#pragma once

#include <JuceHeader.h>
#include <algorithm>
#include <cmath>
#include <vector>
#include "Chopper.h"

// Auto-chop: a loop cut at its hits (or on the beat grid) and played back in a new arrangement,
// rendered as a new loop the same length as the original. Each preset is a recipe: which piece
// plays when, for how long, and how (backwards, sped up or down, quieter). Drum recipes ask for
// "a kick", "a snare", "a hat" rather than a numbered chop, so they work on any drum loop.
// Safe off the message thread.
namespace Remix
{
    enum Preset
    {
        // The first set
        shuffleBar, surprise, halfTime, stutterFill, reverseTail, boomBap,
        // Grooves
        doubleTime, fourFloor, jungle, trapHats,
        // Fills
        snareRoll, dropOut, tapeStop,
        // Texture
        skipSwing, ghostNotes, pitched, reverseSprinkle,
        // Wild cards
        mirror,
        // Vocals, melodies, pads
        glitch, stutterVocal, reverseSwells,
        // Added later: sets remember a preset by its number, so new ones go last (menus list them where they belong)
        drumAndBass,
        numPresets
    };

    inline const char* name (int p)
    {
        static const char* names[numPresets] = {
            "Shuffle the bar", "Surprise me", "Half-time", "Stutter fill", "Reverse tail", "Boom-bap flip",
            "Double-time", "Four-on-the-floor", "Jungle shuffle", "Trap hats",
            "Snare roll build", "Drop-out", "Tape stop",
            "Skip and swing", "Ghost notes", "Pitched", "Reverse sprinkle",
            "Mirror",
            "Glitch", "Stutter vocal", "Reverse swells",
            "Drum and bass"
        };
        return juce::isPositiveAndBelow (p, (int) numPresets) ? names[p] : "Remix";
    }

    // Which ones differ each time (Again gives a new take); the rest come out the same.
    inline bool isRandom (int p)
    {
        return p == shuffleBar || p == surprise || p == jungle || p == trapHats || p == skipSwing || p == ghostNotes
            || p == pitched || p == reverseSprinkle || p == glitch || p == drumAndBass;
    }

    // One piece placed in the new loop.
    struct Event
    {
        double beat = 0.0;        // where it starts, in beats from the loop's start
        double length = 0.0;      // the most it plays, in beats (0 = until its audio ends)
        int start = 0, end = 0;   // its audio in the source (samples)
        float gainDb = 0.0f;
        bool reverse = false;
        double rate = 1.0, rateEnd = 1.0;   // playback speed at its start and end (a tape stop slows to 0)
        int lane = 0;             // a piece cuts off the one before it in its own lane only (kick/snare, hats, the rest)
        bool level = false;       // a chop: brought to the loop's usual hit level first, so a quiet hat still counts
    };

    struct Source
    {
        const juce::AudioBuffer<float>* audio = nullptr;
        double sampleRate = 44100.0;
        int from = 0, to = 0;     // the loop within the audio
        double beats = 4.0;       // how many beats long it is
        int beatsPerBar = 4;
        double heardBpm = 0.0;    // the tempo it'll play at, if it follows the set's (0: its own)
        std::vector<Chopper::Chop> hits;   // its hits (Chopper::byHits over the whole loop)

        double samplesPerBeat() const   { return (to - from) / juce::jmax (1.0, beats); }
        int bars() const                { return juce::jmax (1, (int) std::round (beats / juce::jmax (1, beatsPerBar))); }
        int at (double beat) const      { return juce::jlimit (from, to, from + (int) std::llround (beat * samplesPerBeat())); }
        double beatOf (int sample) const   { return (sample - from) / samplesPerBeat(); }
    };

    namespace detail
    {
        enum Lane { drums = 0, hats = 1, bed = 2 };

        struct Builder
        {
            const Source& src;
            juce::Random& rnd;
            std::vector<Event> events;

            Builder (const Source& s, juce::Random& r) : src (s), rnd (r) {}

            double beats() const     { return src.beats; }
            int bpb() const          { return src.beatsPerBar; }
            int bars() const         { return src.bars(); }

            // A chop of this kind (a random one of its strongest); if the loop has none, the one most like it.
            int pick (Chopper::Kind kind)
            {
                std::vector<int> of;
                for (int i = 0; i < (int) src.hits.size(); ++i)
                    if (src.hits[(size_t) i].kind == kind)
                        of.push_back (i);
                if (! of.empty())
                {
                    // A busy loop has many faint hits (shaker ticks, ghost notes) that only guess at a
                    // kind: a "kick" picked from those is a tick. Kicks and snares come from the
                    // strongest third; hats from the strongest two thirds.
                    std::sort (of.begin(), of.end(), [this] (int a, int c) { return src.hits[(size_t) a].strength > src.hits[(size_t) c].strength; });
                    const size_t keep = (size_t) juce::jmax (1, (int) std::ceil (of.size() * (kind == Chopper::Kind::hat ? 2.0 : 1.0) / 3.0));
                    of.resize (juce::jmin (of.size(), juce::jmax (keep, (size_t) juce::jmin (2, (int) of.size()))));
                    return of[(size_t) rnd.nextInt ((int) of.size())];
                }
                if (src.hits.empty())
                    return -1;
                const int band = kind == Chopper::Kind::kick ? 0 : kind == Chopper::Kind::hat ? 2 : 1;
                int best = 0;
                for (int i = 1; i < (int) src.hits.size(); ++i)
                    if (src.hits[(size_t) i].rise[(size_t) band] > src.hits[(size_t) best].rise[(size_t) band])
                        best = i;
                return best;
            }
            int kick()    { return pick (Chopper::Kind::kick); }
            int snare()   { return pick (Chopper::Kind::snare); }
            int hat()     { return pick (Chopper::Kind::hat); }

            void chop (int index, double beat, double length = 0.0, float gainDb = 0.0f, int lane = drums,
                       bool reverse = false, double rate = 1.0, double rateEnd = -1.0)
            {
                if (! juce::isPositiveAndBelow (index, (int) src.hits.size()) || beat >= beats())
                    return;
                const auto& h = src.hits[(size_t) index];
                events.push_back ({ beat, length, h.start, h.end, gainDb, reverse, rate, rateEnd < 0.0 ? rate : rateEnd, lane, true });
            }

            // The source's own audio between two beats, placed at 'at' (default: where it was).
            void region (double fromBeat, double toBeat, double at = -1.0, float gainDb = 0.0f, bool reverse = false,
                         double rate = 1.0, double rateEnd = -1.0, int lane = bed)
            {
                if (toBeat <= fromBeat)
                    return;
                events.push_back ({ at < 0.0 ? fromBeat : at, 0.0, src.at (fromBeat), src.at (toBeat), gainDb, reverse,
                                    rate, rateEnd < 0.0 ? rate : rateEnd, lane, false });
            }

            // The hits that start within these beats (indices, in time order).
            std::vector<int> hitsIn (double fromBeat, double toBeat) const
            {
                std::vector<int> in;
                for (int i = 0; i < (int) src.hits.size(); ++i)
                {
                    const double b = src.beatOf (src.hits[(size_t) i].start);
                    if (b >= fromBeat - 0.02 && b < toBeat - 0.02)
                        in.push_back (i);
                }
                return in;
            }

            bool chance (double p)   { return rnd.nextDouble() < p; }

            // A loop of 16th steps per bar: 'step' callback per step (bar, step, beat within the loop).
            template <typename F>
            void steps (F&& each)
            {
                const int perBar = bpb() * 4;
                for (int b = 0; b < bars(); ++b)
                    for (int s = 0; s < perBar; ++s)
                        each (b, s, b * bpb() + s * 0.25);
            }

            bool isBackbeat (double beatInBar) const
            {
                const int b = (int) std::round (beatInBar);
                return std::abs (beatInBar - b) < 0.01 && (bpb() == 3 ? b == 1 : (b % 2 == 1));
            }

            // A stutter: 'count' repeats of a chop, 'every' beats apart, getting louder into the end.
            void roll (int index, double from, int count, double every, float startDb = -9.0f)
            {
                for (int k = 0; k < count; ++k)
                    chop (index, from + k * every, every, startDb * (1.0f - (float) k / (float) juce::jmax (1, count - 1)));
            }
        };
    }

    // The recipe for a preset on this source. Uses 'rnd' for the presets that vary.
    inline std::vector<Event> recipe (int preset, const Source& src, juce::Random& rnd)
    {
        using namespace detail;
        Builder b (src, rnd);
        const double B = b.beats();
        const int bpb = b.bpb();
        const double lastBeat = B - 1.0;
        const bool hasHits = src.hits.size() >= 3;

        // The grid: 16th (or 8th) slices of the loop, for anything without clear hits.
        auto gridSlice = [&] (double beat, double length) { return std::make_pair (beat, beat + length); };

        switch (preset)
        {
            case shuffleBar:
            {
                for (int bar = 0; bar < b.bars(); ++bar)
                {
                    const double base = bar * bpb;
                    auto in = b.hitsIn (base, base + bpb);
                    if (in.size() >= 3)
                    {
                        // Same rhythm (the cuts stay where they were), the sounds swapped round.
                        auto order = in;
                        for (int tries = 0; tries < 8 && order == in; ++tries)
                            for (size_t i = order.size() - 1; i > 0; --i)
                                std::swap (order[i], order[(size_t) rnd.nextInt ((int) i + 1)]);
                        for (size_t i = 0; i < in.size(); ++i)
                            b.chop (order[i], src.beatOf (src.hits[(size_t) in[i]].start));
                    }
                    else
                    {
                        std::vector<int> slots;
                        for (int k = 0; k < bpb * 2; ++k) slots.push_back (k);
                        auto order = slots;
                        for (size_t i = order.size() - 1; i > 0; --i)
                            std::swap (order[i], order[(size_t) rnd.nextInt ((int) i + 1)]);
                        for (size_t i = 0; i < slots.size(); ++i)
                        {
                            const auto [f, t] = gridSlice (base + order[i] * 0.5, 0.5);
                            b.region (f, t, base + slots[i] * 0.5, 0.0f, false, 1.0, -1.0, drums);
                        }
                    }
                }
                break;
            }

            case surprise:
            {
                b.steps ([&] (int bar, int s, double beat)
                {
                    const double inBar = s * 0.25;
                    const bool onBeat = s % 4 == 0, on8th = s % 2 == 0;
                    if (s == 0)                                   b.chop (b.kick(), beat);
                    else if (b.isBackbeat (inBar))                { if (b.chance (0.9)) b.chop (b.snare(), beat); }
                    else if (on8th)
                    {
                        if (b.chance (onBeat ? 0.35 : 0.25))      b.chop (b.kick(), beat, 0.0, 0.0f, drums, b.chance (0.08));
                        else if (b.chance (0.7))                  b.chop (b.hat(), beat, 0.5, -3.0f, hats);
                    }
                    else
                    {
                        if (b.chance (0.12))                      b.chop (b.snare(), beat, 0.25, -11.0f, drums);
                        else if (b.chance (0.25))                 b.chop (b.hat(), beat, 0.25, -7.0f, hats);
                    }
                    juce::ignoreUnused (bar);
                });
                if (b.chance (0.5))
                    b.roll (b.snare(), lastBeat, 4, 0.25);
                break;
            }

            case halfTime:
            {
                for (int bar = 0; bar < b.bars(); ++bar)
                {
                    const double base = bar * bpb;
                    b.chop (b.kick(), base);
                    b.chop (b.snare(), base + bpb / 2.0);
                    for (int k = 0; k < bpb; ++k)
                        b.chop (b.hat(), base + k + 0.5 * (k % 2), 0.5, -5.0f, hats);
                    if (bar % 2 == 1)
                        b.chop (b.kick(), base + bpb - 0.5, 0.0, -2.0f);
                }
                break;
            }

            case stutterFill:
            {
                b.region (0.0, lastBeat);
                const int snare = b.snare();
                b.chop (snare, lastBeat, 0.25, -8.0f);
                b.chop (snare, lastBeat + 0.25, 0.25, -6.0f);
                for (int k = 0; k < 4; ++k)
                    b.chop (snare, lastBeat + 0.5 + k * 0.125, 0.125, -4.0f + k);
                break;
            }

            case reverseTail:
                b.region (0.0, lastBeat);
                b.region (lastBeat, B, lastBeat, 0.0f, true);
                break;

            case boomBap:
            {
                b.steps ([&] (int bar, int s, double beat)
                {
                    const bool lastBar = bar == b.bars() - 1;
                    const int k = s % 16;
                    if (k == 0 || k == 7 || k == 10 || (lastBar && k == 14))   b.chop (b.kick(), beat);
                    if (k == 4 || k == 12)                                      b.chop (b.snare(), beat);
                    if (s % 2 == 0)                                             b.chop (b.hat(), beat, 0.5, s % 4 == 0 ? -3.0f : -7.0f, hats);
                });
                break;
            }

            case doubleTime:
            {
                b.steps ([&] (int bar, int s, double beat)
                {
                    juce::ignoreUnused (bar);
                    if (s % 4 == 0)   b.chop ((s / 4) % 2 == 0 ? b.kick() : b.snare(), beat);
                    if (s % 4 == 2)   b.chop (b.kick(), beat, 0.0, -4.0f);
                    b.chop (b.hat(), beat, 0.25, s % 2 == 0 ? -6.0f : -14.0f, hats);
                });
                break;
            }

            case fourFloor:
            {
                for (double beat = 0.0; beat < B; beat += 1.0)
                {
                    b.chop (b.kick(), beat, 0.0, 0.0f, drums);
                    b.chop (b.hat(), beat + 0.5, 0.5, -3.0f, hats);
                    if (b.isBackbeat (std::fmod (beat, (double) bpb)))
                        b.chop (b.snare(), beat, 0.0, -2.0f, bed);
                }
                break;
            }

            case jungle:
            {
                static const int kicks[] = { 0, 2, 10 }, snares[] = { 4, 12 }, ghosts[] = { 7, 9, 14, 15 };
                b.steps ([&] (int bar, int s, double beat)
                {
                    const int k = s % 16;
                    if (std::find (std::begin (kicks), std::end (kicks), k) != std::end (kicks))   b.chop (b.kick(), beat);
                    if (std::find (std::begin (snares), std::end (snares), k) != std::end (snares)) b.chop (b.snare(), beat);
                    if (std::find (std::begin (ghosts), std::end (ghosts), k) != std::end (ghosts) && b.chance (0.7))
                        b.chop (b.snare(), beat, 0.25, -9.0f);
                    if (s % 2 == 0)
                        b.chop (b.hat(), beat, 0.5, -6.0f, hats);
                    juce::ignoreUnused (bar);
                });
                if (b.chance (0.6))
                    b.roll (b.snare(), lastBeat, 4, 0.25, -6.0f);
                break;
            }

            case drumAndBass:
            {
                // The two-step: kick on 1, snares on 2 and 4, a late kick before the last one, with ghost
                // snares and running hats. It's a fast groove, so a loop under 120 BPM plays it double-time.
                const double bpm = src.heardBpm > 0.0 ? src.heardBpm : 60.0 * src.sampleRate / src.samplesPerBeat();
                const double step = bpm >= 120.0 ? 0.25 : 0.125;   // its 16ths, in the loop's beats
                const int perBar = bpb * 4, total = (int) std::round (B / step);

                // One kick and one snare all through, as a drummer has; the hats vary.
                const int kick = b.kick(), snare = b.snare();
                for (int i = 0; i < total; ++i)
                {
                    const int bar = i / perBar, s = i % perBar, beat = s / 4;
                    const double at = i * step;
                    const bool lastBar = i >= total - perBar, answer = bar % 2 == 1;   // every other bar varies
                    if (lastBar && s >= perBar - 2)                         b.chop (snare, at, step, s % 2 == 0 ? -7.0f : -3.0f);   // into the loop's start
                    else if (s % 4 == 0 && beat % 2 == 1)                   b.chop (snare, at);
                    else if (s == 0 || s == perBar - 6)                     b.chop (kick, at);
                    else if (answer && s == 2 && b.chance (0.5))            b.chop (kick, at, 0.0, -2.0f);
                    else if ((s == 7 || s == 9 || s == 15) && b.chance (s == 7 ? 0.75 : 0.45))
                        b.chop (snare, at, step, -13.0f);
                    if (s % 2 == 0)                                         b.chop (b.hat(), at, step * 2.0, s % 4 == 2 ? -1.0f : -4.0f, hats);
                    else if (b.chance (0.25))                               b.chop (b.hat(), at, step, -11.0f, hats);
                }
                break;
            }

            case trapHats:
            {
                for (int bar = 0; bar < b.bars(); ++bar)
                {
                    const double base = bar * bpb;
                    b.chop (b.kick(), base);
                    b.chop (b.kick(), base + 1.75, 0.0, -2.0f);
                    b.chop (b.snare(), base + bpb / 2.0);
                    for (int beat = 0; beat < bpb; ++beat)
                    {
                        // Each beat: 8ths, 16ths, or a quick roll (32nds or triplets).
                        const double r = rnd.nextDouble();
                        const double every = r < 0.45 ? 0.5 : r < 0.8 ? 0.25 : r < 0.92 ? 0.125 : 1.0 / 6.0;
                        for (double t = 0.0; t < 0.999; t += every)
                            b.chop (b.hat(), base + beat + t, every, every < 0.2 ? -8.0f : -5.0f, hats);
                    }
                }
                break;
            }

            case snareRoll:
            {
                const double rollFrom = b.bars() > 1 ? B - bpb : 0.0;
                b.region (0.0, rollFrom);
                const int snare = b.snare();
                b.chop (b.kick(), rollFrom);
                const double speeds[] = { 1.0, 0.5, 0.25, 0.125 };
                int k = 0;
                for (int beat = 0; beat < bpb; ++beat)
                {
                    const double every = speeds[juce::jmin (3, beat * 4 / juce::jmax (1, bpb))];
                    for (double t = 0.0; t < 0.999; t += every, ++k)
                        b.chop (snare, rollFrom + beat + t, every, -14.0f + 14.0f * (float) (beat + t) / (float) bpb);
                }
                break;
            }

            case dropOut:
                b.region (0.0, lastBeat);
                b.chop (b.kick(), lastBeat, 0.5);
                break;

            case tapeStop:
                b.region (0.0, lastBeat);
                b.region (lastBeat, B, lastBeat, 0.0f, false, 1.0, 0.0);
                break;

            case skipSwing:
            {
                for (int i = 0; i < (int) src.hits.size(); ++i)
                {
                    const double beat = src.beatOf (src.hits[(size_t) i].start);
                    if (i > 0 && b.chance (0.2))
                        continue;   // skipped
                    const double frac = beat - std::floor (beat);
                    const double late = std::abs (frac - 0.5) < 0.08 ? 0.09 : (std::abs (frac - 0.25) < 0.06 || std::abs (frac - 0.75) < 0.06) ? 0.05 : 0.0;
                    b.chop (i, beat + late, 0.0, -2.0f * (float) rnd.nextDouble());
                }
                break;
            }

            case ghostNotes:
            {
                b.region (0.0, B);
                b.steps ([&] (int, int s, double beat)
                {
                    if (s % 2 == 1 && b.chance (0.35))
                        b.chop (b.snare(), beat, 0.2, -15.0f, hats);
                });
                break;
            }

            case pitched:
            {
                static const int shifts[] = { -12, -7, -5, 5, 7 };
                for (int i = 0; i < (int) src.hits.size(); ++i)
                {
                    const bool shift = i > 0 && b.chance (0.4);
                    const double rate = shift ? std::pow (2.0, shifts[rnd.nextInt (5)] / 12.0) : 1.0;
                    b.chop (i, src.beatOf (src.hits[(size_t) i].start), 0.0, 0.0f, drums, false, rate);
                }
                break;
            }

            case reverseSprinkle:
                for (int i = 0; i < (int) src.hits.size(); ++i)
                    b.chop (i, src.beatOf (src.hits[(size_t) i].start), 0.0, 0.0f, drums, i > 0 && b.chance (0.25));
                break;

            case mirror:
            {
                // The bar, then (every other bar, or the second half of a single bar) its pieces backwards in order.
                const int bars = b.bars();
                for (int bar = 0; bar < bars; ++bar)
                {
                    const double base = bar * bpb;
                    const bool mirrored = bars == 1 ? false : bar % 2 == 1;
                    const double span = bars == 1 ? bpb / 2.0 : (double) bpb;
                    for (int half = 0; half < (bars == 1 ? 2 : 1); ++half)
                    {
                        const double from = base + half * span;
                        const bool flip = mirrored || half == 1;
                        const double source = bars == 1 ? base : (flip ? base - bpb : base);
                        const int pieces = (int) std::round (span * 2.0);
                        for (int k = 0; k < pieces; ++k)
                        {
                            const int piece = flip ? pieces - 1 - k : k;
                            b.region (source + piece * 0.5, source + piece * 0.5 + 0.5, from + k * 0.5, 0.0f, false, 1.0, -1.0, drums);
                        }
                    }
                }
                break;
            }

            case glitch:
            {
                double previous = 0.0;
                for (double beat = 0.0; beat < B - 0.001; beat += 0.25)
                {
                    const double r = beat == 0.0 ? 0.0 : rnd.nextDouble();
                    if (r < 0.6)        { b.region (beat, beat + 0.25, beat, 0.0f, false, 1.0, -1.0, drums); previous = beat; }
                    else if (r < 0.8)   b.region (previous, previous + 0.25, beat, 0.0f, false, 1.0, -1.0, drums);
                    else if (r < 0.92)
                    {
                        b.region (beat, beat + 0.125, beat, 0.0f, false, 1.0, -1.0, drums);
                        b.region (beat, beat + 0.125, beat + 0.125, -2.0f, false, 1.0, -1.0, drums);
                    }
                    // else: a gap
                }
                break;
            }

            case stutterVocal:
            {
                for (int bar = 0; bar < b.bars(); ++bar)
                {
                    const double base = bar * bpb;
                    for (int k = 0; k < 3; ++k)
                        b.region (base, base + 0.25, base + k * 0.25, -6.0f + 2.0f * k, false, 1.0, -1.0, drums);
                    b.region (base, base + bpb - 0.75, base + 0.75, 0.0f, false, 1.0, -1.0, drums);
                }
                break;
            }

            case reverseSwells:
            {
                for (int bar = 0; bar < b.bars(); ++bar)
                {
                    const double base = bar * bpb;
                    const double next = std::fmod (base + bpb, B);
                    b.region (base, base + bpb - 1.0);
                    b.region (next, next + 1.0, base + bpb - 1.0, -2.0f, true);   // the next bar's start, backwards, rising into it
                }
                break;
            }

            default:
                break;
        }

        juce::ignoreUnused (hasHits);
        std::stable_sort (b.events.begin(), b.events.end(), [] (const Event& x, const Event& y) { return x.beat < y.beat; });
        return b.events;
    }

    // Plays the recipe into a new loop, the same length and channels as the source's.
    inline juce::AudioBuffer<float> render (const Source& src, const std::vector<Event>& events)
    {
        const auto& in = *src.audio;
        const int length = src.to - src.from, channels = juce::jmax (1, in.getNumChannels());
        juce::AudioBuffer<float> out (channels, juce::jmax (1, length));
        out.clear();
        const double spb = src.samplesPerBeat();
        const int fadeIn = juce::jmax (1, (int) (0.0015 * src.sampleRate)), fadeOut = juce::jmax (1, (int) (0.006 * src.sampleRate));

        // How loud a hit is (its first 80 ms), and how loud the loop's hits usually are (the louder ones).
        auto hitPeak = [&] (int start, int end)
        {
            float peak = 0.0f;
            const int stop = juce::jmin (end, start + (int) (0.08 * src.sampleRate), in.getNumSamples());
            for (int c = 0; c < in.getNumChannels(); ++c)
                if (stop > start)
                    peak = juce::jmax (peak, in.getMagnitude (c, start, stop - start));
            return peak;
        };
        std::vector<float> peaks;
        for (const auto& h : src.hits)
            peaks.push_back (hitPeak (h.start, h.end));
        std::sort (peaks.begin(), peaks.end());
        const float usual = peaks.empty() ? 0.0f : peaks[(size_t) ((peaks.size() - 1) * 8 / 10)];

        for (size_t i = 0; i < events.size(); ++i)
        {
            const auto& e = events[i];
            const int at = (int) std::llround (e.beat * spb);
            if (at >= length || e.end <= e.start)
                continue;

            // How long it may play: its own length, its audio, the next piece in its lane, the loop's end.
            double room = length - at;
            if (e.length > 0.0)
                room = juce::jmin (room, e.length * spb);
            for (size_t j = i + 1; j < events.size(); ++j)
                if (events[j].lane == e.lane)
                {
                    room = juce::jmin (room, events[j].beat * spb - at);
                    break;
                }
            const int span = e.end - e.start;
            const double meanRate = juce::jmax (0.05, (e.rate + e.rateEnd) * 0.5);
            const int playLength = (int) juce::jmin (room, span / meanRate);
            if (playLength < 2)
                continue;

            float gain = juce::Decibels::decibelsToGain (e.gainDb);
            // Hats are only ever brought down: raised to the kick and snare's level, a quiet hat or
            // shaker played every 16th drowned out the kicks and snares.
            if (e.level && usual > 0.0f)
                if (const float own = hitPeak (e.start, e.end); own > 1.0e-4f)
                    gain *= juce::jlimit (0.5f, e.lane == detail::hats ? 1.0f : 4.0f, usual / own);   // up to 12 dB up, 6 down
            double phase = 0.0;
            for (int k = 0; k < playLength; ++k)
            {
                const double rate = e.rate + (e.rateEnd - e.rate) * k / playLength;
                if (phase >= span - 1)
                    break;
                const int i0 = (int) phase;
                const float frac = (float) (phase - i0);
                float env = gain;
                if (k < fadeIn)                     env *= (float) k / fadeIn;
                if (playLength - k < fadeOut)       env *= (float) (playLength - k) / fadeOut;
                for (int c = 0; c < channels; ++c)
                {
                    const float* d = in.getReadPointer (juce::jmin (c, in.getNumChannels() - 1));
                    const int a = e.reverse ? e.end - 1 - i0 : e.start + i0;
                    const int bIdx = e.reverse ? juce::jmax (e.start, a - 1) : juce::jmin (e.end - 1, a + 1);
                    out.addSample (c, at + k, (d[a] + (d[bIdx] - d[a]) * frac) * env);
                }
                phase += juce::jmax (0.0, rate);
            }
        }

        // Pieces overlapping across lanes can add up: kept just under full scale.
        const float peak = out.getMagnitude (0, out.getNumSamples());
        if (peak > 0.98f)
            out.applyGain (0.98f / peak);
        return out;
    }
}
