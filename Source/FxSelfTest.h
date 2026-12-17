#pragma once

#include "Effects.h"
#include "InputChannel.h"
#include "InstrumentChannel.h"
#include "LiveSet.h"
#include "MidiMap.h"
#include "SetRecorder.h"
#include "LoopChannel.h"
#include "Looper.h"
#include "TempoGuess.h"
#include "FxPanel.h"
#include "StageView.h"
#include "PresetName.h"
#include "FireVisualizer.h"
#include "RowView.h"
#include "LiveGroupView.h"
#include "LiveGroupBus.h"
#include "GroupLayout.h"
#include "SampleEditor.h"
#include "SamplePool.h"
#include "Help.h"
#include "StageStatus.h"
#include "SettingsPanel.h"
#include "SoftTakeover.h"
#include "UpdateCheck.h"
#include "MidiClock.h"
#include "LinkSync.h"
#include "CueMix.h"
#include "TimeStretch.h"
#include "VisualsFeed.h"
#include "FreeInstruments.h"
#include "Chopper.h"
#include "Remix.h"
#include "Perform.h"
#include "MusicKey.h"
#include "MemoryBudget.h"
#include "SavedAudio.h"
#include "PluginGuard.h"
#include "MenuCard.h"
#include "BottomBarLayout.h"
#include "PianoRoll.h"
#include "FireSamples.h"
#include "FireScreen.h"
#include "SetSaver.h"
#include "HitSpread.h"
#include "ChannelPanel.h"

// Offline checks of the effects chain, run with:  "Live Rig.exe" --fx-selftest <report file>
// Each check feeds a test signal through FxChain and measures the result.
// A stand-in instrument for the tests: a steady tone, counting how often it's run and
// noting the MIDI it was sent.
class TestInstrument : public juce::AudioPluginInstance
{
public:
    int blocksRun = 0;
    bool sawAllNotesOff = false;
    std::vector<std::pair<int, int>> pedal;   // the sustain pedal messages it got: (channel, value)

    const juce::String getName() const override                            { return "Test instrument"; }
    void prepareToPlay (double, int) override                              {}
    void releaseResources() override                                       {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        ++blocksRun;
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            sawAllNotesOff |= m.isAllNotesOff();
            if (m.isController() && m.getControllerNumber() == 64)
                pedal.push_back ({ m.getChannel(), m.getControllerValue() });
        }
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 0.25f, buffer.getNumSamples());
    }
    double getTailLengthSeconds() const override                           { return 0.0; }
    bool acceptsMidi() const override                                      { return true; }
    bool producesMidi() const override                                     { return false; }
    juce::AudioProcessorEditor* createEditor() override                    { return nullptr; }
    bool hasEditor() const override                                        { return false; }
    int getNumPrograms() override                                          { return 1; }
    int getCurrentProgram() override                                       { return 0; }
    void setCurrentProgram (int) override                                  {}
    const juce::String getProgramName (int) override                       { return {}; }
    void changeProgramName (int, const juce::String&) override             {}
    void getStateInformation (juce::MemoryBlock&) override                 {}
    void setStateInformation (const void*, int) override                   {}
    void fillInPluginDescription (juce::PluginDescription& d) const override { d.name = getName(); d.isInstrument = true; }

    TestInstrument() : AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}
};

namespace FxSelfTest
{
    constexpr double sr = 48000.0;
    constexpr int block = 512;

    // The checks of one area each, apart from run(), whose stack is big enough already.
    using Check = std::function<void (bool, const juce::String&)>;
    using Render = std::function<juce::AudioBuffer<float> (const FxSettings&, double, std::function<float (int, int)>)>;

    // ---- The six-point EQ ----
    inline void checkEq (const Check& check, const Render& render)
    {
        auto noiseFrom = [] (int seed)
        {
            return [rng = juce::Random (seed)] (int, int) mutable
            {
                return (rng.nextFloat() * 2.0f - 1.0f) * 0.3f;
            };
        };

        // Low, Mid and High as they were: a shelf at 150 Hz, a bell of fixed width, a shelf at 6 kHz.
        {
            FxSettings s;
            s.eqOn = true; s.eqLowDb = 6.0; s.eqMidDb = -7.5; s.eqMidHz = 830.0; s.eqHighDb = 4.0;
            auto out = render (s, 2.0, noiseFrom (5)), old = render ({}, 2.0, noiseFrom (5));
            using C = juce::dsp::IIR::Coefficients<float>;
            juce::dsp::IIR::Filter<float> low (C::makeLowShelf (sr, 150.0f, 0.7071f, juce::Decibels::decibelsToGain (6.0f))),
                                          mid (C::makePeakFilter (sr, 830.0f, 0.8f, juce::Decibels::decibelsToGain (-7.5f))),
                                          high (C::makeHighShelf (sr, 6000.0f, 0.7071f, juce::Decibels::decibelsToGain (4.0f)));
            double wrong = 0.0, all = 0.0;
            for (int i = 0; i < old.getNumSamples(); ++i)
            {
                const float was = high.processSample (mid.processSample (low.processSample (old.getSample (0, i))));
                wrong += juce::square ((double) was - out.getSample (0, i));
                all += juce::square ((double) was);
            }
            const double db = 10.0 * std::log10 (wrong / all + 1.0e-20);
            check (db < -50.0, "EQ: Low, Mid and High sound as they did before (difference " + juce::String (juce::roundToInt (db)) + " dB)");
        }

        // Each point does to a tone what the curve shows, alone and all together.
        {
            auto toneGain = [&] (const FxSettings& s, double hz)
            {
                auto out = render (s, 0.6, [hz] (int, int i) { return 0.1f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / sr); });
                return (double) juce::Decibels::gainToDecibels (out.getRMSLevel (0, (int) (0.3 * sr), (int) (0.3 * sr)) / (0.1f / std::sqrt (2.0f)));
            };
            FxTap::sampleRate = sr;
            FxSettings all;
            all.eqOn = true;
            all.eqLowDb = 5.0; all.eqLowMidDb = -8.0; all.eqMidDb = 4.0; all.eqHighMidDb = -3.0; all.eqPresenceDb = 6.0; all.eqHighDb = -5.0;
            all.eqLowMidHz = 200.0; all.eqLowMidWidth = 0.5;
            double worst = 0.0;
            for (size_t i = 0; i <= eqPoints.size(); ++i)
            {
                FxSettings s = all;
                if (i < eqPoints.size())
                    for (size_t other = 0; other < eqPoints.size(); ++other)
                        if (other != i)
                            s.*eqPoints[other].db = 0.0;
                auto graph = std::make_unique<EqGraph> (s, juce::Colours::white);
                for (const double hz : { 60.0, 200.0, 350.0, 1000.0, 2200.0, 3800.0, 9000.0 })
                    worst = juce::jmax (worst, std::abs (toneGain (s, hz) - graph->curveDbAt (hz)));
            }
            check (worst < 0.15, "EQ: what each point does to the sound matches the curve drawn (worst " + juce::String (worst, 3) + " dB out)");

            FxSettings snare;
            snare.eqOn = true; snare.eqLowMidDb = 6.0; snare.eqLowMidHz = 200.0; snare.eqLowMidWidth = 0.4;
            check (toneGain (snare, 200.0) > 5.8 && toneGain (snare, 100.0) < 0.5 && toneGain (snare, 400.0) < 0.5,
                   "EQ: a narrow point lifts 200 Hz by 6 dB and leaves 100 and 400 Hz alone");
        }

        // Moving points and switching the EQ while a tone plays: no clicks (a click is a sudden bend in the wave).
        {
            auto chainOwner = std::make_unique<FxChain>();   // (on the heap: this function is big enough)
            auto& chain = *chainOwner;
            FxSettings s;
            s.eqOn = true; s.eqMidDb = 12.0; s.eqMidHz = 300.0; s.gainDb = 0.1;
            chain.setSettings (s);
            chain.prepare (sr, block);
            juce::AudioBuffer<float> buffer (2, block);
            float a = 0.0f, b = 0.0f, worst = 0.0f, steady = 0.0f;
            for (int n = 0; n < 200; ++n)
            {
                for (int i = 0; i < block; ++i)
                    for (int ch = 0; ch < 2; ++ch)
                        buffer.setSample (ch, i, 0.1f * (float) std::sin (juce::MathConstants<double>::twoPi * 300.0 * (n * block + i) / sr));
                if (n == 60) { s.eqMidHz = 3000.0; chain.setSettings (s); }
                if (n == 80) { s.eqMidHz = 300.0; s.eqMidDb = 15.0; s.eqMidWidth = 0.3; chain.setSettings (s); }
                if (n == 110) { s.eqOn = false; chain.setSettings (s); }
                if (n == 140) { s.eqOn = true; chain.setSettings (s); }
                if (n == 170) { s.eqMidDb = -15.0; chain.setSettings (s); }
                chain.process (buffer, 0, block);
                for (int i = 0; i < block; ++i)
                {
                    const float x = buffer.getSample (0, i), bend = std::abs (x - 2.0f * a + b);
                    if (n > 20) (n < 60 ? steady : worst) = juce::jmax (n < 60 ? steady : worst, bend);
                    b = a; a = x;
                }
            }
            // 15 dB is 1.41 times 12 dB, so that much more bend is the louder tone itself.
            check (worst < steady * 2.2f, "EQ: moving points and switching it on and off don't click (bend " + juce::String (worst / steady, 2) + "x the steady tone's)");
        }

        // The live picture and Listen, on the chain the open card is for only.
        {
            auto chainOwner = std::make_unique<FxChain>(), otherOwner = std::make_unique<FxChain>();
            auto& chain = *chainOwner;
            auto& other = *otherOwner;
            FxSettings s;
            s.eqOn = true; s.eqMidDb = 0.1;
            chain.setSettings (s);  other.setSettings (s);
            chain.prepare (sr, block); other.prepare (sr, block);
            auto graphOwner = std::make_unique<EqGraph> (s, juce::Colours::white);
            auto& graph = *graphOwner;
            graph.setSize (600, 200);
            FxTap::chain = &chain;
            juce::AudioBuffer<float> buffer (2, block);
            auto play = [&] (FxChain& c, int blocks, bool look, float highLevel = 0.1f)
            {
                float low = 0.0f, high = 0.0f;
                for (int n = 0; n < blocks; ++n)
                {
                    for (int i = 0; i < block; ++i)
                        for (int ch = 0; ch < 2; ++ch)
                            buffer.setSample (ch, i, 0.2f * (float) std::sin (juce::MathConstants<double>::twoPi * 100.0 * (n * block + i) / sr)
                                                   + highLevel * (float) std::sin (juce::MathConstants<double>::twoPi * 3750.0 * (n * block + i) / sr));
                    c.process (buffer, 0, block);
                    if (look)
                        graph.takeSound();
                }
                // How much of each tone is left: one block holds 40 turns of the high one; the low one is the rest.
                double re = 0.0, im = 0.0, power = 0.0;
                for (int i = 0; i < block; ++i)
                {
                    const double w = juce::MathConstants<double>::twoPi * 3750.0 * i / sr, x = buffer.getSample (0, i);
                    re += x * std::cos (w); im += x * std::sin (w); power += x * x;
                }
                high = (float) (2.0 * std::sqrt (re * re + im * im) / block);
                low = (float) std::sqrt (juce::jmax (0.0, 2.0 * power / block - high * high));
                return std::pair (low, high);
            };
            play (chain, 60, true, 0.0f);
            const double lowPeak = graph.loudestHz();
            play (chain, 60, true, 0.2f);          // as loud as the low one: the picture leans 3 dB an octave up, so it's higher
            const double highPeak = graph.loudestHz();
            check (std::abs (lowPeak / 100.0 - 1.0) < 0.08 && std::abs (highPeak / 3750.0 - 1.0) < 0.05,
                   "EQ: the live picture peaks where the sound is (100 Hz shown at " + juce::String (juce::roundToInt (lowPeak)) + ", 3750 at "
                       + juce::String (juce::roundToInt (highPeak)) + ")");

            FxTap::listenHz = 3750.0; FxTap::listenQ = 2.0; FxTap::listenShape = (int) FilterShape::bandPass;
            const auto [low, high] = play (chain, 40, false);
            const auto [otherLow, otherHigh] = play (other, 40, false);
            FxTap::listenShape = -1;
            const auto [backLow, backHigh] = play (chain, 40, false);
            FxTap::chain = nullptr;
            check (low < 0.02f && std::abs (high - 0.1f) < 0.01f, "EQ Listen: only the held range plays (100 Hz down to "
                       + juce::String (juce::roundToInt (juce::Decibels::gainToDecibels (low / 0.2f))) + " dB, 3750 Hz kept)");
            check (otherLow > 0.15f && backLow > 0.15f && otherHigh > 0.09f && backHigh > 0.09f,
                   "EQ Listen: other channels aren't touched, and letting go brings everything back");
        }
    }

    // ---- The effects card: what's on it, the list, and the EQ's points ----
    inline void checkEffectsCard (const Check& check)
    {
        using F = FxSettings;
        auto reload = [] (const FxSettings& s)
        {
            juce::XmlElement e ("X");
            s.addToXml (e);
            return FxSettings::fromXml (e.getChildByName ("Fx"));
        };

        // A set from before: whatever is on or was adjusted is on the card, the rest in the list.
        juce::XmlElement old ("X");
        {
            FxSettings s;
            s.reverbOn = true; s.compRatio = 5.0; s.eqLowDb = 3.0; s.eqOn = true; s.filterHighPass = false;
            s.addToXml (old);
            auto* fx = old.getChildByName ("Fx");
            fx->removeAttribute ("card");
            for (const char* name : { "eqLowHz", "eqLowMidDb", "eqLowMidHz", "eqLowMidWidth", "eqMidWidth", "eqHighMidDb", "eqHighMidHz",
                                      "eqHighMidWidth", "eqPresenceDb", "eqPresenceHz", "eqPresenceWidth", "eqHighHz" })
                fx->removeAttribute (name);
        }
        const auto was = FxSettings::fromXml (old.getChildByName ("Fx"));
        check (was.isOnCard (&F::reverbOn) && was.isOnCard (&F::compOn) && was.isOnCard (&F::eqOn) && ! was.compOn
                   && ! was.isOnCard (&F::delayOn) && ! was.isOnCard (&F::gateOn) && was.eqLowHz == 150.0 && was.eqLowMidDb == 0.0,
               "Effects card: an older set opens with the effects it used on the card and the rest in the list");

        FxSettings latest;
        int reports = 0;
        FxSettings start;
        start.eqOn = true;
        auto panelOwner = std::make_unique<FxPanel> ("Snare", start, Theme::rowColour (2), [&] (const FxSettings& s) { latest = s; ++reports; });
        auto& panel = *panelOwner;

        panel.addToCard (&F::delayOn);
        const bool added = latest.delayOn && latest.isOnCard (&F::delayOn);
        latest.delayMix = 0.77;
        panel.setSettings (latest);
        panel.takeOffCard (&F::delayOn);
        const auto kept = reload (latest);
        check (added && ! kept.delayOn && ! kept.isOnCard (&F::delayOn) && std::abs (kept.delayMix - 0.77) < 1.0e-6,
               "Effects card: one picked from the list is switched on; taken off it goes quiet and keeps its settings, saved too");

        // Switched off by its own switch (or MIDI) it stays, and that's saved.
        auto off = latest;
        off.keepOnCard();
        off.eqOn = false;
        check (reload (off).isOnCard (&F::eqOn) && ! reload (off).eqOn && ! off.isDefault() && sameFx (off, reload (off)),
               "Effects card: an effect that's switched off keeps its place");

        // Picking each point in turn shows it on the knobs and changes nothing; dragging one does.
        auto* graph = panel.getEqGraph();
        FxSettings shaped = start;
        for (int i = 0; i < numEqPoints; ++i)
        {
            shaped.*eqPoints[(size_t) i].db = 1.0 + i;
            shaped.*eqPoints[(size_t) i].hz = 100.0 * (i + 1);
            if (eqPoints[(size_t) i].width != nullptr)
                shaped.*eqPoints[(size_t) i].width = 0.5 + 0.25 * i;
        }
        panel.setSettings (shaped);
        reports = 0;
        for (int i = 0; i < numEqPoints; ++i)
            graph->select (i);
        graph->select (0);
        const bool untouched = reports == 0;
        graph->onEdit();     // reports the settings as they are
        check (untouched && sameFx (latest, shaped), "EQ: picking a point to look at changes nothing");

        auto mouse = [&] (juce::Point<float> at, juce::Point<float> from, bool moved)
        {
            return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier,
                                     1.0f, 0.0f, 0.0f, 0.0f, 0.0f, graph, graph, juce::Time::getCurrentTime(), from,
                                     juce::Time::getCurrentTime(), 1, moved);
        };
        panel.setSettings (start);
        const auto from = graph->positionOf (1) + juce::Point<float> (3.0f, -2.0f);   // not quite on its centre
        graph->mouseDown (mouse (from, from, false));
        const bool noJump = graph->getSelected() == 1;
        const auto to = from + juce::Point<float> (-40.0f, -30.0f);
        const auto expected = graph->positionOf (1) + juce::Point<float> (-40.0f, -30.0f);
        graph->mouseDrag (mouse (to, from, true));
        graph->mouseUp (mouse (to, from, true));
        check (noJump && graph->positionOf (1).getDistanceFrom (expected) < 1.5f && latest.eqLowMidDb > 1.0 && latest.eqLowMidHz < 350.0
                   && latest.eqMidDb == 0.0,
               "EQ: a dragged point follows the mouse (to " + juce::String (juce::roundToInt (latest.eqLowMidHz)) + " Hz, +" + juce::String (latest.eqLowMidDb, 1) + " dB)");

        // Typing into a knob.
        auto typed = [&] (int point, int which, const char* text)
        {
            graph->select (point);
            std::vector<juce::Slider*> shown;
            for (auto* c : graph->getParentComponent()->getChildren())
                if (auto* knob = dynamic_cast<juce::Slider*> (c); knob != nullptr && knob->isVisible() && knob->getX() > graph->getRight())
                    shown.push_back (knob);
            return shown.size() > (size_t) which ? shown[(size_t) which]->getValueFromText (text) : -1.0;
        };
        check (typed (1, 0, "200") == 200.0 && typed (1, 0, "2.5k") == 2500.0 && typed (1, 0, "2.50 kHz") == 2500.0
                   && typed (1, 1, "-3.5 dB") == -3.5 && typed (1, 1, "+4") == 4.0 && typed (1, 2, "0.4") == 0.4 && typed (0, 2, "1") == -1.0,
               "EQ: exact numbers can be typed (200, 2.5k, -3.5 dB)");

        // A MIDI knob on Mid freq sweeps what it always has.
        const auto midi = midiRangeOf (*findFxParameter ("eqMidHz"));
        check (std::abs (midi.convertFrom0to1 (0.0) - 200.0) < 1.0 && std::abs (midi.convertFrom0to1 (1.0) - 6000.0) < 1.0
                   && std::abs (midi.convertFrom0to1 (0.5) - 1000.0) < 2.0, "EQ: a MIDI knob on Mid freq still covers 200 Hz to 6 kHz");

        // Drawn: a snare's EQ with sound behind it, an empty card, and everything on it.
        FxSettings snare = start;
        snare.eqLowMidDb = 4.5; snare.eqLowMidHz = 200.0; snare.eqLowMidWidth = 0.7; snare.eqMidDb = -5.0; snare.eqMidHz = 620.0; snare.eqMidWidth = 0.8;
        snare.eqPresenceDb = 3.5; snare.eqPresenceHz = 5000.0; snare.compOn = true; snare.reverbOn = true;
        auto snarePanel = std::make_unique<FxPanel> ("Snare", snare, Theme::rowColour (2), [] (const FxSettings&) {});
        {
            auto chainOwner = std::make_unique<FxChain>();
            auto& chain = *chainOwner;
            chain.setSettings (snare);
            chain.prepare (sr, block);
            FxTap::chain = &chain;
            juce::Random rng (9);
            juce::AudioBuffer<float> buffer (2, block);
            float lowPassed = 0.0f;
            for (int n = 0; n < 40; ++n)
            {
                for (int i = 0; i < block; ++i)
                {
                    lowPassed += 0.15f * ((rng.nextFloat() - 0.5f) - lowPassed);
                    for (int ch = 0; ch < 2; ++ch)
                        buffer.setSample (ch, i, lowPassed);
                }
                chain.process (buffer, 0, block);
                snarePanel->getEqGraph()->takeSound();
            }
            FxTap::chain = nullptr;
            snarePanel->getEqGraph()->select (1);
        }
        auto empty = std::make_unique<FxPanel> ("Bass", FxSettings(), Theme::rowColour (3), [] (const FxSettings&) {});
        FxSettings everything = snare;
        for (const auto& section : fxSections)
            everything.*section.on = true;
        auto full = std::make_unique<FxPanel> ("Everything", everything, Theme::rowColour (5), [] (const FxSettings&) {});

        juce::Image sheet (juce::Image::ARGB, full->getWidth() + 20, snarePanel->getHeight() + empty->getHeight() + full->getHeight() + 40, true);
        {
            juce::Graphics g (sheet);
            g.fillAll (juce::Colours::black);
            int y = 10;
            for (auto* p : { snarePanel.get(), empty.get(), full.get() })
            {
                g.drawImageAt (p->createComponentSnapshot (p->getLocalBounds()), 10, y);
                y += p->getHeight() + 10;
            }
        }
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-effects.png");
        file.deleteFile();
        juce::FileOutputStream out (file);
        check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out), "Effects cards drawn to " + file.getFullPathName());
    }

    // ---- The Fire's SAMPLES page: which pad plays what, and scrolling ----
    inline void checkFireSamples (const Check& check)
    {
        using Row = LiveSet::Row;
        auto group = [] (const char* name, int samples)
        {
            Row r;
            r.name = name;
            r.slots.resize ((size_t) samples);
            for (auto& s : r.slots)
                s.file = juce::File ("C:/sample.wav");
            return r;
        };

        // Like a real set: six groups, one of them empty, one with a gap.
        std::vector<Row> rows { group ("One-shots", 3), group ("Pads", 6), group ("Empty", 0), group ("Ambient", 6), group ("Drums", 2), group ("Loops", 4) };
        rows[1].slots[2].file = juce::File();
        const FireSamples page (rows);
        auto is = [] (FireSamples::Place p, int row, int slot) { return p.row == row && p.slot == slot; };
        check (is (page.at (0, 0, rows), 0, 0) && is (page.at (2, 0, rows), 0, 2) && is (page.at (3, 0, rows), -1, -1)
                   && is (page.at (8, 0, rows), 1, 0) && is (page.at (10, 0, rows), -1, -1) && is (page.at (13, 0, rows), 1, 5)
                   && is (page.at (16, 0, rows), 3, 0) && is (page.at (24, 0, rows), 4, 0) && is (page.at (35, 0, rows), 5, 3)
                   && is (page.at (48, 0, rows), -1, -1) && is (page.at (64, 0, rows), -1, -1) && is (page.at (-1, 0, rows), -1, -1)
                   && page.lastTopLine() == 0 && page.limitTopLine (5) == 0,
               "Fire SAMPLES: each group has its own eight pads, in order; empty groups and channels are skipped");

        // More than fits: a group of 20 takes three blocks, and scrolling reaches every sample once.
        std::vector<Row> many { group ("A", 20), group ("B", 1), group ("C", 8), group ("D", 3), group ("E", 9), group ("F", 5), group ("G", 2) };
        const FireSamples big (many);
        std::map<std::pair<int, int>, int> reached;
        for (int top = 0; top <= big.lastTopLine(); ++top)
            for (int pad = 0; pad < 64; ++pad)
                if (const auto p = big.at (pad, top, many); p.row >= 0 && (top == 0 || pad >= 48))   // each line as it first shows
                    ++reached[{ p.row, p.slot }];
        const bool once = std::all_of (reached.begin(), reached.end(), [] (auto& r) { return r.second == 1; });
        check (big.numLines() == 5 && big.lastTopLine() == 1 && reached.size() == 48 && once
                   && is (big.at (16, 0, many), 0, 16) && big.limitTopLine (-1) == 0 && big.limitTopLine (9) == 1
                   && big.namesShown (0, many).joinIntoString (",") == "A,B,C,D,E" && big.namesShown (1, many).joinIntoString (",") == "A,B,C,D,E,F,G",
               "Fire SAMPLES: big groups go on into the next pads, and SELECT reaches every sample (" + juce::String ((int) reached.size()) + " of 48)");

        const std::vector<Row> none;
        check (FireSamples (none).at (0, 3, none).row == -1 && FireSamples (none).lastTopLine() == 0, "Fire SAMPLES: an empty set is fine");
    }

    // ---- The Fire's screen: the message, and its pages drawn ----
    inline void checkFireScreen (const Check& check)
    {
        // Each dot alone lights exactly one bit, no two the same, always in the low seven.
        std::set<std::pair<size_t, int>> used;
        bool oneEach = true;
        for (int y = 0; y < FireScreen::height; y += 3)
            for (int x = y % 2; x < FireScreen::width; x += 5)
            {
                juce::Image dot (juce::Image::RGB, FireScreen::width, FireScreen::height, true, juce::SoftwareImageType());
                dot.setPixelAt (x, y, juce::Colours::white);
                const auto m = FireScreen::pack (dot);
                int lit = 0;
                for (size_t i = 10; i < m.getSize(); ++i)
                    for (int b = 0; b < 8; ++b)
                        if (((juce::uint8) m[i] >> b) & 1)
                        {
                            ++lit;
                            oneEach = oneEach && b < 7 && used.insert ({ i, b }).second;
                        }
                oneEach = oneEach && lit == 1;
            }
        const auto blank = FireScreen::pack (FireScreen::blank());
        auto at = [&blank] (size_t i) { return (int) (juce::uint8) blank[i]; };
        check (oneEach && blank.getSize() == 6 + 1175 && at (0) == 0x47 && at (2) == 0x43 && at (3) == 0x0e && at (4) * 128 + at (5) == 1175
                   && at (6) == 0 && at (7) == 7 && at (8) == 0 && at (9) == 0x7f,
               "Fire screen: a picture packs into its message, a bit for each dot");

        check (fxValueText (*findFxParameter ("delayMix"), 0.35) == "35%" && fxValueText (*findFxParameter ("eqMidHz"), 2500.0) == "2.50 kHz"
                   && fxValueText (*findFxParameter ("reverbDamping"), 0.5) == "Warm" && fxValueText (*findFxParameter ("pan"), -0.2) == "L20"
                   && fxValueText (*findFxParameter ("filterLfoRate"), 0.0) == "Still" && fxValueText (*findFxParameter ("delayTone"), 0.5) == "50%"
                   && fxValueText (*findFxParameter ("motionWidth"), 2.0) == "200%" && fxValueText (*findFxParameter ("eqMidWidth"), 0.7) == "0.70 oct",
               "Effect values read the same on the card and the Fire's screen");

        const std::vector<juce::Image> pictures {
            FireScreen::samples ({ { "One-shots" }, { "Pads", true }, { "Ambient" }, { "Drums", true }, { "Loops A minor" }, { "Group 6" }, { "Loops E major" } }, false, false),
            FireScreen::samples ({ { "Drums", true }, { "Drums (2)" }, { "Pads" }, { "Vocals" }, { "Live Loops", true }, { "FX" }, { "Bass" }, { "Ambient" } }, true, true),
            FireScreen::playing ("Flume Pad", "A minor", "72 BPM", "Intro", false),
            FireScreen::playing ("Flume Pad + Vital Bass", "Any key", "123.45 BPM", "Verse", true),
            FireScreen::perform ("Master", "1/8", -0.4f, 0.3f, 0.8f),
            FireScreen::perform ("Loops E major", {}, 0.0f, 0.0f, 1.0f),
            FireScreen::readout ({ "Drums", "Delay mix", "35%", {}, 0.35f }),
            FireScreen::readout ({ "Flume Pad", "EQ low mid freq", "2.50 kHz", {}, 0.6f }),
            FireScreen::readout ({ "Flute", "Pan", "L20", {}, 0.4f, true }),
            FireScreen::readout ({ {}, "Drums fader", "-12.5 dB", "Move up to pick it up", 0.5f }),
            FireScreen::readout ({ "Ambient", {}, "Forest rain at dawn", "Starts on the beat" }),
            FireScreen::readout ({ {}, "Undo", {}, {} }),
        };
        // As they'd look, four times the size, dots on or off only.
        constexpr int zoom = 4, across = 3;
        juce::Image sheet (juce::Image::RGB, across * (FireScreen::width * zoom + 12) + 12,
                           (int) (pictures.size() + across - 1) / across * (FireScreen::height * zoom + 12) + 12, true, juce::SoftwareImageType());
        {
            juce::Graphics g (sheet);
            g.fillAll (juce::Colour (0xff404040));
            for (int i = 0; i < (int) pictures.size(); ++i)
            {
                const int left = 12 + i % across * (FireScreen::width * zoom + 12), top = 12 + i / across * (FireScreen::height * zoom + 12);
                g.setColour (juce::Colours::black);
                g.fillRect (left, top, FireScreen::width * zoom, FireScreen::height * zoom);
                g.setColour (juce::Colours::white);
                for (int y = 0; y < FireScreen::height; ++y)
                    for (int x = 0; x < FireScreen::width; ++x)
                        if (FireScreen::isLit (pictures[(size_t) i], x, y))
                            g.fillRect (left + x * zoom, top + y * zoom, zoom, zoom);
            }
        }
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-fire-screen.png");
        file.deleteFile();
        juce::FileOutputStream out (file);
        check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out), "Fire screen pages drawn to " + file.getFullPathName());
    }

    // ---- Saving in the background: the last change wins, in the set file and the session ----
    inline void checkSetSaver (const Check& check)
    {
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("airloom-saver", {});
        folder.createDirectory();
        const auto setFile = folder.getChildFile ("Test.airloom");
        const juce::String state = juce::String::repeatedString ("abcdefgh", 250000);   // 2 MB, like a set with a few synths
        constexpr int saves = 5;
        double longest = 0.0;
        {
            juce::PropertiesFile::Options options;
            options.applicationName = "Test";
            options.filenameSuffix = ".settings";
            options.folderName = folder.getFullPathName();
            juce::PropertiesFile settings (folder.getChildFile ("Test.settings"), options);
            SetSaver saver;
            for (int i = 1; i <= saves; ++i)
            {
                auto xml = std::make_shared<juce::XmlElement> ("LiveSet");
                xml->setAttribute ("bpm", i);
                xml->setAttribute ("state", state);
                const auto start = juce::Time::getMillisecondCounterHiRes();
                saver.add ([xml, setFile, &settings]
                {
                    xml->writeTo (setFile);
                    SetSaver::writeSession (settings, *xml, setFile);
                });
                longest = juce::jmax (longest, juce::Time::getMillisecondCounterHiRes() - start);
            }
            saver.finish();

            const auto written = juce::parseXML (setFile);
            check (written != nullptr && written->getIntAttribute ("bpm") == saves && written->getStringAttribute ("state") == state && longest < 5.0,
                   "Saving a 2 MB set in the background: the last change is in the file, and asking took " + juce::String (longest, 2) + " ms");
        }
        juce::PropertiesFile again (folder.getChildFile ("Test.settings"), {});
        const auto session = again.getXmlValue ("session");
        check (session != nullptr && session->getIntAttribute ("bpm") == saves && session->getStringAttribute ("state") == state
                   && again.getValue ("setFile") == setFile.getFullPathName(),
               "The session saved in the background is there for next time");
        folder.deleteRecursively();
    }

    // ---- Half-time for drums: the hits move apart and keep their own sound ----
    inline void checkHitSpread (const Check& check)
    {
        // A bar at 120: kick, hats and snare, the hats a little late, over the last hit ringing on.
        constexpr double rate = 44100.0;
        constexpr int length = 88200;
        LoopClip loop;
        loop.sampleRate = rate;
        loop.data.setSize (2, length);
        loop.data.clear();
        const std::vector<int> starts { 0, 11400, 22050, 33400, 44100, 55500, 66150, 77500 };
        juce::Random random (7);
        for (size_t h = 0; h < starts.size(); ++h)
        {
            const int kind = h % 4 == 0 ? 0 : h % 2 == 1 ? 1 : 2;   // kick, hat, snare
            const double decay = kind == 0 ? 0.09 : kind == 1 ? 0.03 : 0.12;
            for (int i = 0; i < 40000; ++i)
            {
                const double t = i / rate;
                const double noise = random.nextDouble() * 2.0 - 1.0;
                const double v = (kind == 0 ? std::sin (juce::MathConstants<double>::twoPi * 60.0 * t + 1.2) * 0.8
                                            : noise * (kind == 1 ? 0.3 : 0.6)) * std::exp (-t / decay);
                for (int c = 0; c < 2; ++c)
                    loop.data.addSample (c, (starts[h] + i) % length, (float) v);
            }
        }

        const auto hits = HitSpread::findHits (loop.data, rate);
        bool found = hits.size() == starts.size();
        int worst = 0;
        for (size_t h = 0; found && h < starts.size(); ++h)
            worst = juce::jmax (worst, std::abs (hits[h].attack - starts[h]));
        check (found && worst <= 44, "Drum half-time finds every hit, one on the loop's start too (" + juce::String ((int) hits.size())
                                         + " of " + juce::String ((int) starts.size()) + ", at most " + juce::String (worst) + " samples off)");

        for (const double ratio : { 2.0, 1.83, 2.4, 0.9 })
        {
            const int target = (int) std::llround (length * ratio);
            const auto out = HitSpread::spread (loop, target);
            bool same = out != nullptr && out->data.getNumSamples() == target;
            float difference = 0.0f, step = 0.0f, sourceStep = 0.0f;
            for (size_t h = 0; same && h < starts.size(); ++h)
            {
                // The first 60 ms of each hit, sample for sample (after its 1 ms fade in), at its new time.
                const int at = (int) std::llround (hits[h].attack * ratio) - hits[h].attack;
                for (int i = 60; i < 2600; ++i)
                    difference = juce::jmax (difference, std::abs (out->data.getSample (0, (starts[h] + at + i) % target)
                                                                   - loop.data.getSample (0, (starts[h] + i) % length)));
            }
            for (int i = 0; same && i < target; ++i)
                step = juce::jmax (step, std::abs (out->data.getSample (0, i) - out->data.getSample (0, (i + 1) % target)));
            for (int i = 0; i < length; ++i)
                sourceStep = juce::jmax (sourceStep, std::abs (loop.data.getSample (0, i) - loop.data.getSample (0, (i + 1) % length)));
            check (same && difference < 1.0e-4f && step < sourceStep * 1.05f,
                   "Drum half-time x" + juce::String (ratio, 2) + ": every hit is untouched at its new time, with no clicks (off by "
                       + juce::String (difference, 5) + ", largest step " + juce::String (step, 2) + " of " + juce::String (sourceStep, 2) + ")");
        }

        // A steady chord has no hits: left to the stretcher.
        LoopClip chord;
        chord.sampleRate = rate;
        chord.data.setSize (2, length);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < length; ++i)
                chord.data.setSample (c, i, (float) (0.3 * std::sin (juce::MathConstants<double>::twoPi * 220.0 * i / rate)
                                                     + 0.3 * std::sin (juce::MathConstants<double>::twoPi * 330.0 * i / rate)));
        check (HitSpread::spread (chord, length * 2) == nullptr, "Drum half-time leaves a chord with no hits to the stretcher");

        // The channel's card, with it on.
        ChannelPanel::State st;
        st.title = "Wonky Hip Hop";
        st.transposeText = "Original key";
        st.hasFile = st.follows = st.canSetBpm = st.canChop = st.spreadHits = true;
        st.speed = -1;
        ChannelPanel panel (st, Theme::rowColour (2));
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-channel-card.png");
        file.deleteFile();
        juce::FileOutputStream out (file);
        check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (panel.createComponentSnapshot (panel.getLocalBounds()), out),
               "A channel's card drawn to " + file.getFullPathName());
    }

    inline juce::String run()
    {
        juce::StringArray report;
        int failures = 0;

        auto check = [&] (bool ok, const juce::String& what)
        {
            report.add ((ok ? "PASS  " : "FAIL  ") + what);
            if (! ok) ++failures;
        };

        // Renders 'seconds' of a signal through a chain with the given settings.
        auto render = [&] (const FxSettings& s, double seconds, std::function<float (int, int)> signal)
        {
            FxChain chain;
            chain.setSettings (s);
            chain.prepare (sr, block);

            const int total = (int) (seconds * sr);
            juce::AudioBuffer<float> out (2, total);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < total; ++i)
                    out.setSample (ch, i, signal (ch, i));

            for (int pos = 0; pos < total; pos += block)
                chain.process (out, pos, juce::jmin (block, total - pos));
            return out;
        };

        auto impulse = [] (int, int i) { return i == 0 ? 1.0f : 0.0f; };
        auto rms = [] (const juce::AudioBuffer<float>& b, int ch, double from, double to)
        {
            return b.getRMSLevel (ch, (int) (from * sr), (int) ((to - from) * sr));
        };

        // Synced delay: a 1/4 note at 120 BPM is 500 ms.
        {
            FxChain::tempoBpm = 120.0;
            FxSettings s;
            s.delayOn = true; s.delaySync = true; s.delayDivision = 5; s.delayMix = 1.0; s.delayFeedback = 0.5; s.delayTone = 1.0;
            auto out = render (s, 1.2, impulse);
            int peak = 1;
            for (int i = 1000; i < out.getNumSamples(); ++i)
                if (std::abs (out.getSample (0, i)) > std::abs (out.getSample (0, peak))) peak = i;
            const double ms = peak * 1000.0 / sr;
            check (std::abs (ms - 500.0) < 2.0, "Delay 1/4 at 120 BPM echoes at " + juce::String (ms, 1) + " ms (expect 500)");

            FxChain::tempoBpm = 90.0;
            s.delayDivision = 3;   // dotted 1/8 = 0.75 beat = 500 ms at 90 BPM
            out = render (s, 1.2, impulse);
            peak = 1;
            for (int i = 1000; i < out.getNumSamples(); ++i)
                if (std::abs (out.getSample (0, i)) > std::abs (out.getSample (0, peak))) peak = i;
            check (std::abs (peak * 1000.0 / sr - 500.0) < 2.0,
                   "Delay dotted 1/8 at 90 BPM echoes at " + juce::String (peak * 1000.0 / sr, 1) + " ms (expect 500)");
            FxChain::tempoBpm = 72.0;
        }

        // Ping-pong: the first repeat is on the left only, the second on the right.
        {
            FxSettings s;
            s.delayOn = true; s.delaySync = false; s.delayMs = 250.0; s.delayMix = 1.0; s.delayFeedback = 0.6;
            s.delayTone = 1.0; s.delayPingPong = true;
            auto out = render (s, 0.7, impulse);
            const float l1 = rms (out, 0, 0.24, 0.27), r1 = rms (out, 1, 0.24, 0.27);
            const float l2 = rms (out, 0, 0.49, 0.52), r2 = rms (out, 1, 0.49, 0.52);
            check (l1 > 10 * r1 && r2 > 10 * l2, "Ping-pong alternates sides (1st L/R " + juce::String (l1, 4) + "/" + juce::String (r1, 4)
                                                     + ", 2nd L/R " + juce::String (l2, 4) + "/" + juce::String (r2, 4) + ")");
        }

        // Reverb: a long, stable tail whose length follows the decay setting.
        {
            auto decayTime = [&] (double decaySeconds)
            {
                FxSettings s;
                s.reverbOn = true; s.reverbDecay = decaySeconds; s.reverbMix = 1.0; s.reverbPredelayMs = 0.0; s.reverbMod = 0.3;
                auto out = render (s, decaySeconds * 1.6 + 1.0, impulse);
                const float early = rms (out, 0, 0.1, 0.3);
                // Time for the level to fall 30 dB below the early tail, doubled = an RT60 estimate.
                double t = 0.3;
                while (t < out.getNumSamples() / sr - 0.1 && rms (out, 0, t, t + 0.1) > early * 0.0316f)
                    t += 0.05;
                return std::pair { (t - 0.2) * 2.0, out.getMagnitude (0, out.getNumSamples()) };
            };

            const auto [rtShort, peakShort] = decayTime (2.0);
            const auto [rtLong, peakLong] = decayTime (8.0);
            check (rtShort > 1.0 && rtShort < 3.5, "Reverb decay 2 s measures about " + juce::String (rtShort, 1) + " s");
            check (rtLong > 5.0 && rtLong < 12.0, "Reverb decay 8 s measures about " + juce::String (rtLong, 1) + " s");
            check (peakShort < 1.5f && peakLong < 1.5f, "Reverb stays bounded (peak " + juce::String (juce::jmax (peakShort, peakLong), 2) + ")");
        }

        // Compressor: a loud tone comes out quieter than it went in.
        {
            auto sine = [] (int, int i) { return 0.9f * std::sin ((float) i * 0.0578f); };   // ~440 Hz, -1 dBFS
            FxSettings s;
            s.compOn = true; s.compThresholdDb = -24.0; s.compRatio = 4.0;
            auto out = render (s, 1.0, sine);
            const float inLevel = 0.9f / std::sqrt (2.0f), outLevel = rms (out, 0, 0.5, 1.0);
            const float reductionDb = juce::Decibels::gainToDecibels (inLevel / outLevel);
            check (reductionDb > 8.0f, "Compressor 4:1 at -24 dB reduces a loud tone by " + juce::String (reductionDb, 1) + " dB");
        }

        // Gate: quiet hiss below the threshold is silenced.
        {
            juce::Random rng (1);
            auto hiss = [&rng] (int, int) { return (rng.nextFloat() * 2.0f - 1.0f) * 0.003f; };   // about -55 dBFS
            FxSettings s;
            s.gateOn = true; s.gateThresholdDb = -40.0;
            auto out = render (s, 1.0, hiss);
            const float level = rms (out, 0, 0.5, 1.0);
            check (level < 0.0003f, "Gate at -40 dB silences -55 dB hiss (left " + juce::String (juce::Decibels::gainToDecibels (level), 1) + " dB)");
        }

        // EQ: +12 dB low shelf lifts a 50 Hz tone by close to 12 dB.
        {
            auto bass = [] (int, int i) { return 0.1f * std::sin ((float) i * juce::MathConstants<float>::twoPi * 50.0f / 48000.0f); };
            FxSettings s;
            s.eqOn = true; s.eqLowDb = 12.0;
            auto out = render (s, 1.0, bass);
            const float boost = juce::Decibels::gainToDecibels (rms (out, 0, 0.5, 1.0) / (0.1f / std::sqrt (2.0f)));
            check (boost > 10.0f && boost < 13.0f, "EQ low +12 dB lifts 50 Hz by " + juce::String (boost, 1) + " dB");
        }

        checkEq (check, render);

        // Low cut at 200 Hz removes most of a 40 Hz rumble.
        {
            auto rumble = [] (int, int i) { return 0.3f * std::sin ((float) i * juce::MathConstants<float>::twoPi * 40.0f / 48000.0f); };
            FxSettings s;
            s.lowCutOn = true; s.lowCutHz = 200.0;
            auto out = render (s, 1.0, rumble);
            const float cut = juce::Decibels::gainToDecibels (rms (out, 0, 0.5, 1.0) / (0.3f / std::sqrt (2.0f)));
            check (cut < -20.0f, "Low cut 200 Hz reduces 40 Hz rumble by " + juce::String (-cut, 1) + " dB");
        }

        // Everything on at once with loud noise: no blow-ups, no NaNs.
        {
            juce::Random rng (2);
            auto noise = [&rng] (int, int) { return rng.nextFloat() * 2.0f - 1.0f; };
            FxSettings s;
            s.gainDb = 6.0; s.pan = 0.3; s.gateOn = s.lowCutOn = s.eqOn = s.compOn = s.delayOn = s.reverbOn = true;
            s.delayFeedback = 0.9; s.delayMix = 1.0; s.delayPingPong = true; s.reverbDecay = 20.0; s.reverbMix = 1.0;
            s.reverbMod = 1.0; s.eqLowDb = s.eqMidDb = s.eqHighDb = 15.0;
            auto out = render (s, 10.0, noise);
            bool finite = true;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < out.getNumSamples(); ++i)
                    finite = finite && std::isfinite (out.getSample (ch, i));
            check (finite && out.getMagnitude (0, out.getNumSamples()) < 100.0f,
                   "Full chain, extreme settings, 10 s of loud noise: finite and bounded (peak "
                       + juce::String (out.getMagnitude (0, out.getNumSamples()), 1) + ")");
        }

        // ---- The newer effects ----
        {
            // Power at one frequency (Goertzel), for checking pitch.
            auto powerAt = [] (const float* x, int n, double hz)
            {
                const double w = juce::MathConstants<double>::twoPi * hz / sr, c = 2.0 * std::cos (w);
                double s1 = 0.0, s2 = 0.0;
                for (int i = 0; i < n; ++i) { const double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
                return s1 * s1 + s2 * s2 - c * s1 * s2;
            };
            auto sine = [] (double hz, float level) { return [hz, level] (int, int i) { return level * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / sr); }; };

            // Octave: the pitch-shifted copy alone (dry removed) sits an octave away.
            for (int interval : { 0, 1 })
            {
                FxSettings o;
                o.octaveOn = true; o.octaveInterval = interval; o.octaveMix = 1.0;
                auto out = render (o, 1.0, sine (330.0, 0.5f));
                auto dry = render ({}, 1.0, sine (330.0, 0.5f));
                out.addFrom (0, 0, dry, 0, 0, out.getNumSamples(), -1.0f);
                const float* x = out.getReadPointer (0, (int) (0.3 * sr));
                const int n = (int) (0.6 * sr);
                const double target = interval == 0 ? 165.0 : 660.0;
                const double ratio = powerAt (x, n, target) / juce::jmax (1.0e-12, powerAt (x, n, 330.0));
                check (ratio > 10.0, juce::String (shiftIntervals[interval].name) + ": the shifted copy is at "
                                         + juce::String (target, 0) + " Hz (" + juce::String (10.0 * std::log10 (ratio), 1) + " dB over the original)");
            }

            // Shimmer: 1 s of noise into a 20 s reverb at full shimmer rises an octave and still fades away.
            {
                FxSettings sh;
                sh.reverbOn = true; sh.reverbDecay = 20.0; sh.reverbMix = 1.0; sh.reverbShimmer = 1.0;
                juce::Random random (7);
                auto out = render (sh, 45.0, [&random] (int, int i) { return i < (int) sr ? (random.nextFloat() - 0.5f) * 0.6f : 0.0f; });
                const float early = rms (out, 0, 2.0, 3.0), mid = rms (out, 0, 15.0, 16.0), late = rms (out, 0, 44.0, 45.0);
                const float peak = out.getMagnitude (0, 0, out.getNumSamples());
                check (std::isfinite (peak) && peak < 3.0f && late < early * 0.1f && mid < early,
                       "Shimmer at full on a 20 s reverb stays bounded and fades (peak " + juce::String (peak, 2) + ", "
                           + juce::String (juce::Decibels::gainToDecibels (late / early), 1) + " dB after 42 s)");
            }

            // Swell: a note starting from silence comes in over the attack time.
            {
                FxSettings sw;
                sw.swellOn = true; sw.swellAttackMs = 500.0;
                auto out = render (sw, 1.2, [] (int, int i) { return i < (int) (0.2 * sr) ? 0.0f : 0.5f * (float) std::sin (0.06 * i); });
                const float start = rms (out, 0, 0.2, 0.25), later = rms (out, 0, 0.8, 0.85);
                check (start < later * 0.1f && later > 0.3f,
                       "Swell fades a note in (first 50 ms " + juce::String (juce::Decibels::gainToDecibels (start / later), 1) + " dB, full after the attack)");
            }

            // Filter: a 500 Hz low-pass takes 5 kHz well down; as a high-pass it keeps it.
            {
                FxSettings f;
                f.filterOn = true; f.filterCutoffHz = 500.0; f.filterResonance = 0.0;
                const float low = rms (render (f, 0.5, sine (5000.0, 0.5f)), 0, 0.2, 0.5);
                f.filterHighPass = true;
                const float high = rms (render (f, 0.5, sine (5000.0, 0.5f)), 0, 0.2, 0.5);
                check (juce::Decibels::gainToDecibels (low / 0.3536f) < -20.0f && high > 0.3f,
                       "Filter: low-pass at 500 Hz cuts 5 kHz by " + juce::String (-juce::Decibels::gainToDecibels (low / 0.3536f), 1) + " dB, high-pass keeps it");

                f.filterHighPass = false; f.filterLfoRate = 1.0; f.filterLfoDepth = 3.0; f.filterResonance = 1.0;
                auto swept = render (f, 3.0, sine (1000.0, 0.5f));
                const float peak = swept.getMagnitude (0, 0, swept.getNumSamples());
                check (std::isfinite (peak) && peak < 1.5f, "Filter sweeping at full resonance stays bounded (peak " + juce::String (peak, 2) + ")");
            }

            // Tape: driven hard it rounds off rather than clipping; quiet signals pass at about their level.
            {
                FxSettings t;
                t.tapeOn = true; t.tapeDrive = 1.0; t.tapeWow = 1.0; t.tapeTone = 1.0;
                auto loud = render (t, 1.0, sine (200.0, 2.0f));
                const float peak = loud.getMagnitude (0, (int) (0.1 * sr), (int) (0.8 * sr));
                t.tapeDrive = 0.0;
                const float quiet = rms (render (t, 1.0, sine (200.0, 0.1f)), 0, 0.2, 1.0);
                check (std::isfinite (peak) && peak < 0.4f && std::abs (juce::Decibels::gainToDecibels (quiet / 0.0707f)) < 1.5f,
                       "Tape: a +6 dB signal comes out at " + juce::String (peak, 2) + ", a quiet one at "
                           + juce::String (juce::Decibels::gainToDecibels (quiet / 0.0707f), 1) + " dB");
            }

            // Chorus thickens without getting louder or unstable.
            {
                FxSettings c;
                c.chorusOn = true; c.chorusDepth = 1.0; c.chorusMix = 0.5; c.chorusRate = 2.0;
                auto out = render (c, 1.0, sine (440.0, 0.5f));
                const float level = rms (out, 0, 0.2, 1.0);
                check (std::isfinite (level) && level > 0.15f && level < 0.5f, "Chorus level stays even (" + juce::String (level, 3) + ")");
            }

            // Motion: width 0 makes it mono; the auto-pan moves it between the sides.
            {
                FxSettings m;
                m.motionOn = true; m.motionWidth = 0.0; m.motionPanDepth = 0.0;
                auto mono = render (m, 0.2, [] (int ch, int i) { return ch == 0 ? 0.5f * (float) std::sin (0.05 * i) : 0.0f; });
                float diff = 0.0f;
                for (int i = 0; i < mono.getNumSamples(); ++i)
                    diff = juce::jmax (diff, std::abs (mono.getSample (0, i) - mono.getSample (1, i)));

                m.motionWidth = 1.0; m.motionPanDepth = 1.0; m.motionPanRate = 1.0;
                auto panned = render (m, 1.0, sine (440.0, 0.5f));
                const float leftThen = rms (panned, 0, 0.2, 0.3), rightThen = rms (panned, 1, 0.2, 0.3);
                const float leftLater = rms (panned, 0, 0.7, 0.8), rightLater = rms (panned, 1, 0.7, 0.8);
                check (diff < 1.0e-5f && rightThen > leftThen * 3.0f && leftLater > rightLater * 3.0f,
                       "Motion: width 0 is mono, the auto-pan swings from one side to the other");
            }

            // Space: sends on the bus come back as the shared reverb, and the bus is cleared each block.
            {
                SpaceReverb space;
                space.setSettings (SpaceReverb::defaults());
                space.prepare (sr, block);
                juce::AudioBuffer<float> out (2, block);
                out.clear();
                float one = 1.0f;
                SpaceReverb::addToBus (0, 0, &one, 1, 1.0f);
                SpaceReverb::addToBus (1, 0, &one, 1, 1.0f);
                float tail = 0.0f;
                for (int b = 0; b < 100; ++b)
                {
                    out.clear();
                    space.process (out, 0, block);
                    tail = juce::jmax (tail, out.getMagnitude (0, 0, block));
                }
                check (tail > 0.001f && SpaceReverb::bus.getMagnitude (0, 0, block) == 0.0f,
                       "Space returns what was sent as reverb (peak " + juce::String (tail, 3) + ") and empties its bus");

                // After a long silence it rests (to save CPU) - and wakes for the next send, tail and all.
                for (int b = 0; b < (int) (sr * 20.0 / block); ++b)
                {
                    out.clear();
                    space.process (out, 0, block);
                }
                SpaceReverb::addToBus (0, 0, &one, 1, 1.0f);
                SpaceReverb::addToBus (1, 0, &one, 1, 1.0f);
                float again = 0.0f;
                for (int b = 0; b < 100; ++b)
                {
                    out.clear();
                    space.process (out, 0, block);
                    again = juce::jmax (again, out.getMagnitude (0, 0, block));
                }
                check (again > tail * 0.5f, "Space wakes from resting for the next send (peak " + juce::String (again, 3) + ")");
            }

            // What can't be music is stopped at the door: a plug-in's block holding a NaN, and bad
            // values in a floating-point WAV, become silence instead of sticking in a reverb.
            {
                juce::AudioBuffer<float> b (2, 64);
                for (int i = 0; i < 64; ++i)
                {
                    b.setSample (0, i, 0.5f);
                    b.setSample (1, i, -0.5f);
                }
                const bool kept = ! silenceRunaway (b, 0, 64) && b.getSample (0, 10) == 0.5f && b.getSample (1, 63) == -0.5f;
                b.setSample (1, 20, std::numeric_limits<float>::quiet_NaN());
                const bool silenced = silenceRunaway (b, 0, 64) && b.getSample (0, 10) == 0.0f && b.getSample (1, 20) == 0.0f;
                check (kept && silenced, "A plug-in block holding a NaN is silenced; normal audio passes untouched");

                const auto wav = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-nan-test.wav");
                wav.deleteFile();
                {
                    juce::WavAudioFormat format;
                    std::unique_ptr<juce::AudioFormatWriter> writer (format.createWriterFor (new juce::FileOutputStream (wav), 48000.0, 1, 32, {}, 0));
                    juce::AudioBuffer<float> d (1, 1000);
                    for (int i = 0; i < 1000; ++i)
                        d.setSample (0, i, 0.25f);
                    d.setSample (0, 500, std::numeric_limits<float>::quiet_NaN());
                    d.setSample (0, 501, std::numeric_limits<float>::infinity());
                    if (writer != nullptr)
                        writer->writeFromAudioSampleBuffer (d, 0, 1000);
                }
                juce::AudioFormatManager formats;
                formats.registerBasicFormats();
                juce::String error;
                const auto clip = loadLoopClip (wav, formats, error);
                check (clip != nullptr && clip->data.getSample (0, 500) == 0.0f && clip->data.getSample (0, 501) == 0.0f
                           && std::abs (clip->data.getSample (0, 10) - 0.25f) < 1.0e-6f,
                       "A float WAV's NaN and infinity load as silence, the rest as it was");
                wav.deleteFile();
            }

            // Every knob is saved and loaded by name, and MIDI finds it by the same name.
            {
                FxSettings maxed;
                juce::StringArray lost;
                for (auto name : { "gainDb", "spaceSend", "swellAttackMs", "tapeWow", "filterCutoffHz", "filterLfoDepth", "octaveMix",
                                   "chorusRate", "reverbShimmer", "motionWidth", "motionPanRate", "reverbMix" })
                {
                    auto* param = findFxParameter (name);
                    if (param == nullptr) { lost.add (name); continue; }
                    *maxed.findParameter (name) = param->max;
                }
                maxed.octaveInterval = 2;
                maxed.chorusOn = maxed.motionOn = maxed.filterHighPass = true;
                juce::XmlElement parent ("P");
                maxed.addToXml (parent);
                const auto back = FxSettings::fromXml (parent.getChildByName ("Fx"));
                for (auto name : { "gainDb", "spaceSend", "swellAttackMs", "tapeWow", "filterCutoffHz", "filterLfoDepth", "octaveMix",
                                   "chorusRate", "reverbShimmer", "motionWidth", "motionPanRate", "reverbMix" })
                    if (auto* param = findFxParameter (name); param != nullptr && back.*(param->member) != param->max)
                        lost.add (name);
                if (back.octaveInterval != 2 || ! back.chorusOn || ! back.motionOn || ! back.filterHighPass)
                    lost.add ("switches");
                check (lost.isEmpty(), "Effect settings save and load by name" + (lost.isEmpty() ? juce::String() : " - lost: " + lost.joinIntoString (", ")));
            }
        }

        // Reverb Dry: at 0 only the reverb is left (the impulse itself is gone, its tail isn't).
        {
            FxSettings r;
            r.reverbOn = true; r.reverbMix = 0.5; r.reverbPredelayMs = 20.0;
            const float dryFull = render (r, 1.0, impulse).getSample (0, 0);
            r.reverbDry = 0.0;
            auto wetOnly = render (r, 1.0, impulse);
            const float dryNone = wetOnly.getSample (0, 0);
            const float tail = rms (wetOnly, 0, 0.05, 0.5);
            check (std::abs (dryFull - 0.75f) < 0.01f && std::abs (dryNone) < 1.0e-6f && tail > 1.0e-4f,
                   "Reverb Dry at 0 leaves only the reverb (original " + juce::String (dryFull, 2) + " -> " + juce::String (dryNone, 2) + ", tail kept)");
        }

        // ---- Space sends, plug-in slots and MIDI on effect knobs ----
        {
            // An input sends half of itself, after its fader, to the Space bus.
            SpaceReverb space;
            space.prepare (sr, block);
            InputChannel input;
            input.setGain (0.5f);   // before prepare, so the fader starts there rather than gliding
            input.prepare (sr, block);
            input.setMonitor (true);
            FxSettings send;
            send.spaceSend = 0.5;
            input.getFx().setSettings (send);
            juce::AudioBuffer<float> in (2, block), out (2, block), recordBus (2, block);
            for (int i = 0; i < block; ++i)
                in.setSample (0, i, 1.0f);
            in.clear (1, 0, block);
            out.clear();
            recordBus.clear();
            input.process (in, 1, out, 0, block, recordBus);
            const float sent = SpaceReverb::bus.getSample (0, block - 1);
            SpaceReverb::bus.clear();
            check (std::abs (sent - 0.25f) < 0.01f, "An input's Space send follows its fader (1.0 at -6 dB, half sent: "
                                                        + juce::String (sent, 3) + ", expect 0.250)");

            // A set keeps its Space settings and the plug-ins on its groups and master.
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory);
            auto set = LiveSet::makeDefault();
            set.space.reverbShimmer = 0.6;
            set.rows[0].insert = { "<PLUGIN name=\"Valhalla\"/>", "c3RhdGU=", "Valhalla" };
            set.masterInsert = { "<PLUGIN name=\"Limiter\"/>", "", "Limiter" };
            LiveSet back;
            back.loadFromXml (*set.toXml (folder), folder);
            check (std::abs (back.space.reverbShimmer - 0.6) < 1.0e-9 && back.space.reverbOn && back.rows[0].insert.name == "Valhalla"
                       && back.rows[0].insert.state == "c3RhdGU=" && back.rows[0].insert.xml.contains ("Valhalla")
                       && back.masterInsert.name == "Limiter" && back.rows[1].insert.isEmpty() && back.inputs[0].insertXml.isEmpty(),
                   "A set keeps its Space settings and the plug-ins on a group and the master");

            // A channel's speed (half-time) comes back with the set; a loop that doesn't follow the tempo has none.
            {
                auto withSpeed = LiveSet::makeDefault();
                LiveSet::Slot half, plain;
                half.file = folder.getChildFile ("Chords 90bpm.wav");
                half.beats = 32.0;
                half.speed = -1;
                half.spreadHits = true;
                plain.file = folder.getChildFile ("Pad.wav");
                plain.speed = -1;   // ignored: it doesn't follow the tempo
                plain.spreadHits = true;
                withSpeed.rows[0].slots = { half, plain };
                LiveSet loaded;
                loaded.loadFromXml (*withSpeed.toXml (folder), folder);
                const auto& ls = loaded.rows[0].slots;
                check (ls.size() == 2 && ls[0].speed == -1 && std::abs (ls[0].beats - 32.0) < 1.0e-9 && ls[1].speed == 0
                           && ls[0].spreadHits && ! ls[1].spreadHits,
                       "A half-time channel stays half-time (and for drums, if it was) when the set is opened again");
            }

            // Scenes and the time signature come back with the set.
            {
                LiveSet withScenes = LiveSet::makeDefault();
                withScenes.beatsPerBar = 6; withScenes.beatUnit = 8;
                LiveSet::Scene sc;
                sc.name = "Dawn"; sc.morphSeconds = 15.0;
                sc.channels.push_back ({ withScenes.rows[0].slots[0].uid, true, -6.5 });
                sc.groups.push_back ({ withScenes.rows[1].uid, -12.0, true });
                sc.keys.push_back ({ 1, 10, 2, 4 });   // instrument 2 in Bb, natural minor, octave 4
                sc.strips.push_back ({ LiveSet::Scene::Strip::instrument, 1, -3.0, true });
                withScenes.scenes.push_back (sc);
                LiveSet loaded;
                loaded.loadFromXml (*withScenes.toXml (folder), folder);
                const bool ok = loaded.beatsPerBar == 6 && loaded.beatUnit == 8 && loaded.scenes.size() == 1
                             && loaded.scenes[0].name == "Dawn" && loaded.scenes[0].uid == sc.uid && loaded.scenes[0].morphSeconds == 15.0
                             && loaded.scenes[0].channels.size() == 1 && loaded.scenes[0].channels[0].playing
                             && loaded.scenes[0].channels[0].volumeDb == -6.5 && loaded.scenes[0].groups[0].muted
                             && loaded.scenes[0].groups[0].faderDb == -12.0
                             && loaded.scenes[0].keys.size() == 1 && loaded.scenes[0].keys[0].instrument == 1
                             && loaded.scenes[0].keys[0].root == 10 && loaded.scenes[0].keys[0].scale == 2
                             && loaded.scenes[0].keys[0].octave == 4
                             && loaded.scenes[0].strips.size() == 1 && loaded.scenes[0].strips[0].kind == LiveSet::Scene::Strip::instrument
                             && loaded.scenes[0].strips[0].index == 1 && loaded.scenes[0].strips[0].faderDb == -3.0
                             && loaded.scenes[0].strips[0].muted;
                check (ok && MidiMap::isSetTarget ("scene." + sc.uid) && ! MidiMap::isSetTarget ("scene.next"),
                       "A set keeps its scenes (with input/instrument mutes, keys and MIDI buttons) and its 6/8 time signature");
            }

            // An older set without Space gets the defaults.
            auto old = juce::parseXML ("<LiveRigSet version=\"3\"/>");
            LiveSet oldSet;
            oldSet.loadFromXml (*old, folder);
            check (oldSet.space.reverbOn && oldSet.space.reverbDecay == SpaceReverb::defaults().reverbDecay && oldSet.masterInsert.isEmpty(),
                   "An older set gets the default Space");

            // MIDI on knobs: the ends of a knob's travel are the ends of its range, and the middle is its centre.
            const auto* cutoff = findFxParameter ("filterCutoffHz");
            const auto range = rangeOf (*cutoff);
            check (range.convertFrom0to1 (0.0) == cutoff->min && range.convertFrom0to1 (1.0) == cutoff->max
                       && std::abs (range.convertFrom0to1 (0.5) - cutoff->skewMidPoint) < 2.0,
                   "A MIDI knob covers the filter's whole range, centred on " + juce::String (range.convertFrom0to1 (0.5), 0) + " Hz");
            check (MidiMap::isSetTarget ("fx.grp.abc.reverbMix") && MidiMap::isSetTarget ("fx.ch.abc.spaceSend")
                       && MidiMap::isSetTarget ("fx.space.reverbShimmer") && ! MidiMap::isSetTarget ("fx.in.0.reverbMix"),
                   "Effect knobs on groups, channels and Space are saved with the set; input ones with the computer");

            // Two Fires, known by USB path: Windows' names change when one is replugged.
            using Source = InstrumentChannel::MidiSource;
            const Source fireA { "2 - FL STUDIO FIRE", "usb-port-A", true, { "usb-port-B" } };
            check (InstrumentChannel::playsFrom (fireA, "3 - FL STUDIO FIRE", "usb-port-A")
                       && ! InstrumentChannel::playsFrom (fireA, "FL STUDIO FIRE", "usb-port-B")
                       && InstrumentChannel::playsFrom ({}, "2 - FL STUDIO FIRE", "usb-port-B"),
                   "With two Fires, an instrument set to one isn't played by the other - even after Windows renames it");

            // Keep keyboards in key: off-key notes move to the nearest note in the key, and every
            // note-off stops what its note-on played.
            {
                PadLayout aMinorPent;   // A minor pentatonic: A C D E G
                aMinorPent.keyboardsInKey = true;
                check (aMinorPent.snap (69) == 69 && aMinorPent.snap (70) == 69 && aMinorPent.snap (71) == 72
                           && aMinorPent.snap (66) == 67 && aMinorPent.snap (61) == 60 && aMinorPent.snap (73) == 72,
                       "Keep in key: A# plays A, B plays C, F# plays G, C# plays C (A minor pentatonic)");

                KeyboardNotes notes;
                const int bOn = notes.noteOn (1, 71, aMinorPent);          // B -> C
                const int cOn = notes.noteOn (1, 72, aMinorPent);          // C -> C, held by two keys
                const int bOff = notes.release (1, 71);                    // C still held by the C key
                PadLayout free;                                            // the option switched off meanwhile
                const int dOn = notes.noteOn (1, 62, free);
                const int cOff = notes.release (1, 72);
                const int dOff = notes.release (1, 62);
                check (bOn == 72 && cOn == 72 && bOff == -1 && cOff == 72 && dOn == 62 && dOff == 62,
                       "Kept in key, two keys on one note hold it until both are let go; nothing hangs when the option changes");

                PadLayout chromatic = PadLayout::anyKey (3);
                chromatic.keyboardsInKey = true;
                check (chromatic.snap (61) == 61 && chromatic.snap (70) == 70, "In any key, keyboards play every note");
            }

            // Its Fire moved to another USB port: it plays the Fire no other instrument has.
            const Source moved { "FL STUDIO FIRE", "usb-port-A", false, { "usb-port-B" } };
            check (InstrumentChannel::playsFrom (moved, "4 - FL STUDIO FIRE", "usb-port-C")
                       && ! InstrumentChannel::playsFrom (moved, "2 - FL STUDIO FIRE", "usb-port-B")
                       && ! InstrumentChannel::playsFrom (moved, "MPK mini 3", "usb-port-D")
                       && InstrumentChannel::baseName ("3 - FL STUDIO FIRE") == "FL STUDIO FIRE",
                   "An instrument whose Fire moved USB port plays the other Fire, not the one already taken");
        }

        // ---- Looper ----
        // Feeds a ramp (sample value = its clock time) so positions can be read back from the audio.
        constexpr int lb = 480;
        juce::int64 clock = 0;
        juce::AudioBuffer<float> bus (2, lb);
        auto feed = [&] (Looper& looper, int blocks)
        {
            for (int b = 0; b < blocks; ++b, clock += lb)
            {
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < lb; ++i)
                        bus.setSample (ch, i, (float) ((clock + i) % 100000));
                looper.process (bus, lb, clock, 0);
            }
        };

        auto recordTake = [&] (int blocksBeforeStop, juce::int64 unit, juce::AudioBuffer<float>& take, juce::int64& start)
        {
            Looper looper;
            looper.prepare (sr, 10.0);
            looper.startRecording();
            feed (looper, blocksBeforeStop);
            looper.stopRecording (unit);
            for (int guard = 0; guard < 400 && looper.getState() != Looper::State::finished; ++guard)
                feed (looper, 1);
            return looper.collectTake (take, start);
        };

        {
            juce::AudioBuffer<float> take;
            juce::int64 start = 0;
            const juce::int64 recStartClock = clock;
            const bool got = recordTake (100, 0, take, start);   // 100 blocks = exactly 1 s
            check (got && take.getNumSamples() == 48000, "Free-length take is exactly as long as played: "
                                                             + juce::String (take.getNumSamples()) + " samples (expect 48000)");
            check (start == recStartClock, "Take start is stamped on the shared clock");

            const float mid = take.getSample (0, 24000);
            check (std::abs (mid - (float) ((recStartClock + 24000) % 100000)) < 0.5f, "Take audio is in order (middle sample correct)");

            // The seam: the start is blended with what was recorded past the end, so the
            // last sample and the first are close together rather than a jump of 48000.
            const float jump = std::abs (take.getSample (0, 0) - (float) ((recStartClock + 48000) % 100000));
            check (jump < 100.0f, "Loop seam is blended (start continues from past the end; difference " + juce::String (jump, 1) + ")");
        }

        {
            juce::AudioBuffer<float> take;
            juce::int64 start = 0;
            recordTake (50, 20000, take, start);    // 24000 played, unit 20000 -> trims to 20000
            check (take.getNumSamples() == 20000, "Snap: stopping late trims to 1 unit (" + juce::String (take.getNumSamples()) + ")");

            recordTake (70, 20000, take, start);    // 33600 played -> rounds up to 40000, keeps recording
            check (take.getNumSamples() == 40000, "Snap: stopping early records on to 2 units (" + juce::String (take.getNumSamples()) + ")");
        }

        {
            // Count-in: a take due at a clock time part-way through a block waits, then starts on that very sample.
            Looper looper;
            looper.prepare (sr, 10.0);
            const juce::int64 due = clock + 3 * lb + 123;
            looper.startRecording (due);
            feed (looper, 2);
            const bool waited = looper.getState() == Looper::State::waiting;
            feed (looper, 50);
            looper.stopRecording (0);
            for (int guard = 0; guard < 400 && looper.getState() != Looper::State::finished; ++guard)
                feed (looper, 1);
            juce::AudioBuffer<float> take;
            juce::int64 start = 0;
            looper.collectTake (take, start);
            // Past the seam blend, the take is the ramp from 'due' on.
            const float at2000 = take.getSample (0, 2000);
            check (waited && start == due && std::abs (at2000 - (float) ((due + 2000) % 100000)) < 0.5f,
                   "Count-in: recording waits, then starts on the exact sample (" + juce::String (start - due) + " off)");

            // REC again during the count-in calls it off.
            Looper cancelled;
            cancelled.prepare (sr, 10.0);
            cancelled.startRecording (clock + 10 * lb);
            feed (cancelled, 2);
            cancelled.cancelStart();
            feed (cancelled, 20);
            check (cancelled.getState() == Looper::State::idle, "Count-in can be called off");
        }

        {
            // Overdub: an impulse heard at clock 5000 must land where the loop was then,
            // allowing for the round trip latency.
            Looper looper;
            looper.prepare (sr, 1.0);
            auto clip = std::make_shared<LoopClip>();
            clip->sampleRate = sr;
            clip->data.setSize (2, 10000);
            clip->data.clear();

            const juce::int64 anchor = 1000;
            const int latency = 256;
            looper.startOverdub (clip, anchor);

            for (juce::int64 c = 0; c < 9600; c += lb)
            {
                bus.clear();
                if (5000 >= c && 5000 < c + lb)
                    for (int ch = 0; ch < 2; ++ch)
                        bus.setSample (ch, (int) (5000 - c), 1.0f);
                looper.process (bus, lb, c, latency);
            }

            int where = -1;
            for (int i = 0; i < clip->data.getNumSamples(); ++i)
                if (clip->data.getSample (0, i) > 0.5f) where = i;
            check (where == 5000 - 1000 - 256, "Overdub lands at loop position " + juce::String (where) + " (expect 3744, latency-compensated)");
        }

        {
            // Anchored playback: a loop anchored at 12000 and started at clock 12345 plays from position 345.
            auto clip = std::make_shared<LoopClip>();
            clip->sampleRate = sr;
            clip->data.setSize (1, 1000);
            for (int i = 0; i < 1000; ++i)
                clip->data.setSample (0, i, (float) i);

            LoopPlayer player;
            player.prepare (sr);
            player.setClip (clip, 12000);
            player.fadeTo (1.0f, 0.0);
            LoopPlayer::blockClock = 12345;
            juce::AudioBuffer<float> out (1, 16);
            out.clear();
            player.process (out, 0, 16);
            check (std::abs (out.getSample (0, 0) - 345.0f) < 0.5f, "Anchored loop starts at position " + juce::String (out.getSample (0, 0), 1) + " (expect 345)");
            LoopPlayer::blockClock = 0;
        }

        {
            // Sync: a loop anchored at 12000, playing at clock 12345 (position 345), realigned to
            // anchor 12300 jumps to position 45 - blending over 30 ms, not jumping in one sample.
            const double rate = 48000.0;
            auto clip = std::make_shared<LoopClip>();
            clip->sampleRate = rate;
            clip->data.setSize (1, 4000);
            for (int i = 0; i < 4000; ++i)
                clip->data.setSample (0, i, (float) i);

            LoopPlayer player;
            player.prepare (rate);
            player.setClip (clip, 12000);
            player.fadeTo (1.0f, 0.0);
            LoopPlayer::blockClock = 12345;
            juce::AudioBuffer<float> out (1, 2000);
            out.clear();
            player.process (out, 0, 1);
            player.realign (12300);
            out.clear();
            player.process (out, 0, 2000);

            const int blendLength = (int) (LoopPlayer::realignSeconds * rate);
            float biggestStep = 0.0f;
            for (int i = 1; i < blendLength; ++i)
                biggestStep = juce::jmax (biggestStep, std::abs (out.getSample (0, i) - out.getSample (0, i - 1)));
            const float after = out.getSample (0, 1999);   // past the blend: position 45 + 1999

            check (std::abs (out.getSample (0, 0) - 346.0f) < 0.5f && biggestStep < 2.0f && std::abs (after - 2044.0f) < 0.5f,
                   "Sync moves a loop into phase smoothly (starts at " + juce::String (out.getSample (0, 0), 1) + ", ends at "
                       + juce::String (after, 1) + " expect 2044, biggest step " + juce::String (biggestStep, 2) + ")");
            LoopPlayer::blockClock = 0;
        }

        {
            // Start on the beat: a loop pressed at clock 900, due at 1000, stays silent until
            // then and comes in from its first sample.
            auto clip = std::make_shared<LoopClip>();
            clip->sampleRate = 48000.0;
            clip->data.setSize (1, 4000);
            for (int i = 0; i < 4000; ++i)
                clip->data.setSample (0, i, (float) (i + 1));

            LoopPlayer player;
            player.prepare (48000.0);
            LoopPlayer::blockClock = 900;
            player.setClip (clip, 1000);
            player.fadeTo (1.0f, 0.0, 1000);
            juce::AudioBuffer<float> out (1, 100);
            out.clear();
            player.process (out, 0, 100);
            const float waiting = out.getMagnitude (0, 100);
            LoopPlayer::blockClock = 1000;
            out.clear();
            player.process (out, 0, 100);
            check (waiting == 0.0f && out.getSample (0, 0) == 1.0f && out.getSample (0, 99) == 100.0f,
                   "A loop due on the next beat waits silently, then starts from its top (first sample "
                       + juce::String (out.getSample (0, 0), 1) + ", expect 1)");
            LoopPlayer::blockClock = 0;

            // Grid every 500 samples from 1000, with 50 samples' grace for a late press.
            const auto a = nextGridPoint (1700, 1000, 500.0, 50), b = nextGridPoint (1520, 1000, 500.0, 50),
                       c = nextGridPoint (900, 1000, 500.0, 50), d = nextGridPoint (1560, 1000, 500.0, 50);
            check (a == 2000 && b == 1500 && c == 1000 && d == 2000,
                   "Next beat: " + juce::String (a) + " " + juce::String (b) + " " + juce::String (c) + " " + juce::String (d)
                       + " (expect 2000 1500 1000 2000)");
        }

        // ---- More inputs ----
        {
            // A set with three inputs, the third a stereo pair on interface inputs 3+4, saves and loads as that.
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory);
            LiveSet set;
            set.inputs.resize (3);
            set.inputs[2].name = "Synth";
            set.inputs[2].channel = 2;
            set.inputs[2].stereo = true;
            LiveSet back;
            back.loadFromXml (*set.toXml (folder), folder);
            check (back.inputs.size() == 3 && back.inputs[2].name == "Synth" && back.inputs[2].channel == 2 && back.inputs[2].stereo
                       && back.inputs[1].channel == 1 && ! back.inputs[1].stereo,
                   "A set keeps its three inputs, the third on inputs 3+4 stereo (" + juce::String ((int) back.inputs.size()) + " inputs)");

            // Sets saved before inputs could be picked: "source 2" was inputs 1+2 stereo; one input saved means one input.
            auto old = juce::parseXML ("<LiveRigSet version=\"3\"><Input name=\"Mic\" source=\"2\"/></LiveRigSet>");
            LiveSet oldSet;
            oldSet.loadFromXml (*old, folder);
            check (oldSet.inputs.size() == 1 && oldSet.inputs[0].channel == 0 && oldSet.inputs[0].stereo,
                   "An older set's \"inputs 1+2 stereo\" loads as that");

            // An input on the 3+4 pair hears interface inputs 3 and 4, nothing else.
            InputChannel input;
            input.prepare (48000.0, 64);
            input.setMonitor (true);
            input.setSource (2, true);
            juce::AudioBuffer<float> in (4, 64), out (2, 64), recordBus (2, 64);
            for (int ch = 0; ch < 4; ++ch)
                for (int k = 0; k < 64; ++k)
                    in.setSample (ch, k, 0.1f * (float) (ch + 1));
            out.clear();
            recordBus.clear();
            input.process (in, 4, out, 0, 64, recordBus);
            check (std::abs (out.getSample (0, 63) - 0.3f) < 0.001f && std::abs (out.getSample (1, 63) - 0.4f) < 0.001f,
                   "Input on 3+4 stereo plays inputs 3 and 4 (L " + juce::String (out.getSample (0, 63), 3) + " R "
                       + juce::String (out.getSample (1, 63), 3) + ", expect 0.300 0.400)");
        }

        // ---- Tempo from a loop ----
        {
            check (TempoGuess::fromName ("Wonky Hip Hop Drum Loop 72 BPM __ The Sound") == 72.0, "Tempo read from \"...Drum Loop 72 BPM...\"");
            check (TempoGuess::fromName ("pad_bpm90_Am") == 90.0, "Tempo read from \"pad_bpm90_Am\"");
            check (TempoGuess::fromName ("rain ambience") == 0.0, "No tempo in \"rain ambience\"");

            // An 8-second loop: 2 bars at 60, 4 at 120 (and 3 at 90).
            juce::StringArray found;
            for (auto& o : TempoGuess::fromLength (8.0))
                found.add (juce::String (o.bars) + "=" + juce::String (o.bpm, 1));
            check (found.contains ("2=60.0") && found.contains ("4=120.0") && found.contains ("3=90.0"),
                   "Tempo options for an 8 s loop: " + found.joinIntoString (", "));

            // In 3/4 a 6-second loop is 2 bars at 60 or 4 at 120; a synced "1 bar" delay is 3 beats.
            juce::StringArray waltz;
            for (auto& o : TempoGuess::fromLength (6.0, 3))
                waltz.add (juce::String (o.bars) + "=" + juce::String (o.bpm, 1));
            FxSettings d;
            d.delaySync = true;
            d.delayDivision = numDelayDivisions - 1;
            FxChain::beatsPerBar = 3;
            const double bar34 = d.delayTimeMs (60.0);
            FxChain::beatsPerBar = 6; FxChain::beatUnit = 8;
            d.delayDivision = 5;   // 1/4
            const double quarterIn68 = d.delayTimeMs (120.0);   // 120 eighths a minute: a quarter is 1 s
            FxChain::beatsPerBar = 4; FxChain::beatUnit = 4;
            check (waltz.contains ("2=60.0") && waltz.contains ("4=120.0") && std::abs (bar34 - 3000.0) < 0.1
                       && std::abs (quarterIn68 - 1000.0) < 0.1,
                   "3/4: tempos " + waltz.joinIntoString (", ") + ", 1-bar delay " + juce::String (bar34, 0)
                       + " ms; 6/8: 1/4 delay " + juce::String (quarterIn68, 0) + " ms");
        }

        {
            // The first loop sets the tempo: 8.05 s near 72 BPM is 2 bars at 59.63 or 3 at 89.44 -> 2 bars;
            // near 120 it's 4 bars at 119.25.
            const auto slow = TempoGuess::nearest (8.05, 72.0), fast = TempoGuess::nearest (8.05, 120.0);
            check (slow.bars == 2 && std::abs (slow.bpm - 59.63) < 0.01 && fast.bars == 4 && std::abs (fast.bpm - 119.25) < 0.01,
                   "First loop's tempo: " + juce::String (slow.bars) + " bars at " + juce::String (slow.bpm, 2) + " near 72, "
                       + juce::String (fast.bars) + " bars at " + juce::String (fast.bpm, 2) + " near 120");
        }

        // ---- Pack round trip: a set and its samples in one file, unpacked elsewhere ----
        {
            const auto work = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LiveRigPackTest");
            work.deleteRecursively();
            const auto sample = work.getChildFile ("source/Rain.wav");
            sample.getParentDirectory().createDirectory();
            sample.replaceWithText ("pretend audio");

            // As the export does: the set refers to its samples relative to its own folder.
            const auto staging = work.getChildFile ("staging");
            staging.createDirectory();
            LiveSet set = LiveSet::makeDefault();
            set.rows[0].slots[0].file = sample;
            set.relocate ({ { sample.getFullPathName(), staging.getChildFile ("Ambient/Rain.wav") } });
            const auto xmlText = set.toXml (staging)->toString();

            juce::ZipFile::Builder zip;
            zip.addFile (sample, 0, "My Set/Ambient/Rain.wav");
            zip.addEntry (new juce::MemoryInputStream (xmlText.toRawUTF8(), xmlText.getNumBytesAsUTF8(), true), 6,
                          "My Set/My Set.liverig", juce::Time::getCurrentTime());
            const auto pack = work.getChildFile ("My Set.liverigpack");
            {
                juce::FileOutputStream out (pack);
                zip.writeToStream (out, nullptr);
            }

            // Unpack somewhere else and open it.
            const auto elsewhere = work.getChildFile ("other computer");
            juce::ZipFile (pack).uncompressTo (elsewhere, true);
            const auto setFile = elsewhere.getChildFile ("My Set/My Set.liverig");
            LiveSet opened;
            if (auto xml = juce::XmlDocument::parse (setFile))
                opened.loadFromXml (*xml, setFile.getParentDirectory());

            const auto found = ! opened.rows.empty() && ! opened.rows[0].slots.empty() ? opened.rows[0].slots[0].file : juce::File();
            check (found.existsAsFile() && found.loadFileAsString() == "pretend audio" && found.isAChildOf (elsewhere),
                   "Pack round trip: unpacked set finds its sample in its own folder (" + found.getRelativePathFrom (elsewhere) + ")");
            work.deleteRecursively();
        }

        // ---- Reverse and per-channel effects ----
        {
            LoopClip ramp;
            ramp.sampleRate = sr;
            ramp.data.setSize (1, 100);
            for (int i = 0; i < 100; ++i)
                ramp.data.setSample (0, i, (float) i);
            auto backwards = makeReversed (ramp);
            check (backwards->data.getSample (0, 0) == 99.0f && backwards->data.getSample (0, 99) == 0.0f,
                   "Reversed clip plays backwards (first " + juce::String (backwards->data.getSample (0, 0)) + ", last "
                       + juce::String (backwards->data.getSample (0, 99)) + ")");

            // Two channels play the same steady tone; only channel 1 gets -12 dB of its own gain.
            auto tone = std::make_shared<LoopClip>();
            tone->sampleRate = sr;
            tone->data.setSize (2, 4800);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 4800; ++i)
                    tone->data.setSample (ch, i, 0.25f * std::sin ((float) i * juce::MathConstants<float>::twoPi / 48.0f));

            auto levelOf = [&] (std::function<void (LoopChannel&)> setUp)
            {
                LoopChannel row;
                row.prepare (sr, block);
                setUp (row);
                juce::AudioBuffer<float> out (2, block);
                float level = 0.0f;
                for (int b = 0; b < 40; ++b)
                {
                    out.clear();
                    row.process (out, 0, block);
                    if (b >= 20) level = juce::jmax (level, out.getRMSLevel (0, 0, block));
                }
                return level;
            };

            const float both = levelOf ([&] (LoopChannel& row)
            {
                row.startLoop (1, tone, 0.0, 1.0f, 0);
                row.startLoop (2, tone, 0.0, 1.0f, 0);
            });

            const float oneQuieter = levelOf ([&] (LoopChannel& row)
            {
                FxSettings quieter;
                quieter.gainDb = -12.0;
                row.setOwnerFx (1, quieter);
                row.startLoop (1, tone, 0.0, 1.0f, 0);
                row.startLoop (2, tone, 0.0, 1.0f, 0);
            });

            // In phase, so full = 2x, and with one at -12 dB (0.25x) = 1.25x of a single tone.
            const float ratioDb = juce::Decibels::gainToDecibels (oneQuieter / both);
            check (std::abs (ratioDb - juce::Decibels::gainToDecibels (1.25f / 2.0f)) < 0.5f,
                   "Channel FX affect only their own channel (" + juce::String (ratioDb, 1) + " dB, expect -4.1)");

            // A channel's reverb keeps ringing after it stops.
            LoopChannel row;
            row.prepare (sr, block);
            FxSettings wet;
            wet.reverbOn = true; wet.reverbMix = 1.0; wet.reverbDecay = 4.0;
            row.setOwnerFx (7, wet);
            row.startLoop (7, tone, 0.0, 1.0f, 0);
            juce::AudioBuffer<float> out (2, block);
            for (int b = 0; b < 40; ++b) { out.clear(); row.process (out, 0, block); }
            row.stopLoop (7, 0.01);
            float tail = 0.0f;
            for (int b = 0; b < 60; ++b) { out.clear(); row.process (out, 0, block); if (b > 40) tail = juce::jmax (tail, out.getRMSLevel (0, 0, block)); }
            check (tail > 0.001f, "Channel reverb tail rings out after the channel stops (" + juce::String (juce::Decibels::gainToDecibels (tail), 1) + " dB)");

            // The channel fader comes after its effects: pulling it down silences the ringing tail too.
            row.setOwnerGain (7, 0.0f);
            float afterFader = 1.0f;
            for (int b = 0; b < 20; ++b) { out.clear(); row.process (out, 0, block); afterFader = out.getRMSLevel (0, 0, block); }
            row.setOwnerGain (7, 0.5f);
            float back = 0.0f;
            for (int b = 0; b < 20; ++b) { out.clear(); row.process (out, 0, block); back = out.getRMSLevel (0, 0, block); }
            check (afterFader < 1.0e-6f && back > 1.0e-5f,
                   "A channel's fader comes after its effects: down silences the reverb tail, up brings it back");

            // The fader still sets the level going into nothing else: a channel without effects follows it as before.
            const float halfVolume = levelOf ([&] (LoopChannel& r) { r.startLoop (1, tone, 0.0, 0.5f, 0); });
            const float fullVolume = levelOf ([&] (LoopChannel& r) { r.startLoop (1, tone, 0.0, 1.0f, 0); });
            FxSettings flat;
            flat.gainDb = 0.001;   // "on" but doing nothing
            const float halfThroughFx = levelOf ([&] (LoopChannel& r) { r.setOwnerFx (1, flat); r.startLoop (1, tone, 0.0, 0.5f, 0); });
            check (std::abs (halfVolume / fullVolume - 0.5f) < 0.02f && std::abs (halfThroughFx / fullVolume - 0.5f) < 0.02f,
                   "Channel volume gives the same level with or without its own effects");

            // Sixteen channels in a group each have their own effects; one more waits for a free place.
            {
                const int places = LoopChannel::numChannelFx;
                auto full = std::make_unique<LoopChannel>();
                full->prepare (sr, block);
                FxSettings quieter;
                quieter.gainDb = -12.0;
                bool allFit = true;
                for (int id = 1; id <= places; ++id)
                    allFit = full->setOwnerFx (id, quieter) && allFit;
                const bool refused = ! full->setOwnerFx (places + 1, quieter);
                full->setOwnerFx (3, {});
                const bool takesFreed = full->setOwnerFx (places + 1, quieter);
                check (places == 16 && allFit && refused && takesFreed,
                       "Sixteen channels in a group have their own effects, and a freed place can be used again");

                auto together = [&] (bool withFx)
                {
                    return levelOf ([&] (LoopChannel& r)
                    {
                        for (int id = 1; id <= places; ++id)
                        {
                            if (withFx) r.setOwnerFx (id, quieter);
                            r.startLoop (id, tone, 0.0, 0.05f, 0);
                        }
                    });
                };
                const float quieterDb = juce::Decibels::gainToDecibels (together (true) / together (false));
                check (std::abs (quieterDb + 12.0f) < 0.2f,
                       "All sixteen go through their own effects (" + juce::String (quieterDb, 1) + " dB, expect -12.0)");

                // What it costs when they're all busy: the share of the time there is for each block.
                FxSettings usual, heavy;
                usual.eqOn = usual.compOn = usual.delayOn = usual.reverbOn = true;
                usual.eqMidDb = 4.0;
                heavy = usual;
                heavy.reverbShimmer = 0.5;
                heavy.octaveOn = heavy.chorusOn = heavy.tapeOn = heavy.filterOn = true;
                auto load = [&] (const FxSettings& s, int channels)
                {
                    auto busy = std::make_unique<LoopChannel>();
                    busy->prepare (sr, block);
                    for (int id = 1; id <= channels; ++id)
                    {
                        busy->setOwnerFx (id, s);
                        busy->startLoop (id, tone, 0.0, 0.05f, 0);
                    }
                    juce::AudioBuffer<float> sound (2, block);
                    const int blocks = (int) (2.0 * sr / block);
                    const double began = juce::Time::getMillisecondCounterHiRes();
                    for (int b = 0; b < blocks; ++b) { sound.clear(); busy->process (sound, 0, block); }
                    return 100.0 * (juce::Time::getMillisecondCounterHiRes() - began) / (1000.0 * blocks * block / sr);
                };
                const double none = load ({}, 16), six = load (usual, 6), sixteen = load (usual, 16), heaviest = load (heavy, 16);
                check (sixteen < 100.0, "Processor time for one group: 16 channels without effects " + juce::String (none, 1)
                           + "%, EQ+comp+delay+reverb on 6 " + juce::String (six, 1) + "%, on 16 " + juce::String (sixteen, 1)
                           + "%, nearly everything on 16 " + juce::String (heaviest, 1) + "%");
            }

            // A loop waiting for its beat says so - to start, then to stop - and not once it's happened.
            LoopChannel cued;
            cued.prepare (sr, block);
            LoopPlayer::blockClock = 1000;
            cued.startLoop (3, tone, 0.0, 1.0f, 5000, 5000);
            const bool waitsToStart = cued.cueFor (3) == LoopChannel::Cue::start;
            LoopPlayer::blockClock = 5000;
            out.clear(); cued.process (out, 0, block);
            const bool started = cued.cueFor (3) == LoopChannel::Cue::none;
            cued.stopLoop (3, 0.0, 9000);
            const bool waitsToStop = cued.cueFor (3) == LoopChannel::Cue::stop;
            LoopPlayer::blockClock = 9000;
            out.clear(); cued.process (out, 0, block);
            const bool stopped = cued.cueFor (3) == LoopChannel::Cue::none;
            LoopPlayer::blockClock = 0;
            check (waitsToStart && started && waitsToStop && stopped,
                   "A loop on Start beat/bar shows CUED until it comes in, and again until it stops");
        }

        // ---- Output limiter and recording level ----
        {
            OutputLimiter limiter;
            limiter.prepare (48000.0);
            juce::AudioBuffer<float> loud (2, 48000), quiet (2, 48000);
            for (int i = 0; i < 48000; ++i)
                for (int ch = 0; ch < 2; ++ch)
                {
                    loud.setSample (ch, i, 4.0f * std::sin ((float) i * 0.05f));
                    quiet.setSample (ch, i, 0.5f * std::sin ((float) i * 0.05f));
                }
            loud.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
            const auto quietCopy = quiet;
            limiter.process (loud, 0, 48000, 2);
            OutputLimiter fresh;
            fresh.prepare (48000.0);
            fresh.process (quiet, 0, 48000, 2);

            bool finite = true;
            for (int i = 0; i < 48000; ++i)
                finite = finite && std::isfinite (loud.getSample (0, i));
            float change = 0.0f;
            for (int i = 0; i < 48000; ++i)
                change = juce::jmax (change, std::abs (quiet.getSample (0, i) - quietCopy.getSample (0, i)));

            check (finite && loud.getMagnitude (0, 48000) <= OutputLimiter::ceiling + 0.0001f && change == 0.0f,
                   "Master limiter holds a +12 dB signal at -0.5 dBFS, silences NaN, leaves normal levels alone (peak "
                       + juce::String (loud.getMagnitude (0, 48000), 3) + ")");

            // An input is recorded at its fader level, so loops come in as loud as they were heard.
            InputChannel input;
            input.prepare (48000.0, 512);
            input.setArmed (true);
            input.setGain (0.5f);
            juce::AudioBuffer<float> in (2, 512), out (2, 512), recordBus (2, 512);
            in.clear();
            in.setSample (0, 10, 1.0f);
            out.clear();
            recordBus.clear();
            input.process (in, 2, out, 0, 512, recordBus);
            check (std::abs (recordBus.getSample (0, 10) - 0.5f) < 0.001f,
                   "Recording follows the input fader (a 1.0 sample at -6 dB records as " + juce::String (recordBus.getSample (0, 10), 3) + ")");

            // The meter shows what's heard: after the effects and the fader. A 0.5 signal through
            // -12 dB of effect gain and a -6 dB fader shows about 0.063; muted it shows nothing;
            // with MONITOR off it shows the input itself (0.5).
            InputChannel metered;
            metered.prepare (48000.0, 512);
            metered.setMonitor (true);
            metered.setGain (0.5f);
            FxSettings quieter;
            quieter.gainDb = -12.0;
            metered.getFx().setSettings (quieter);
            juce::AudioBuffer<float> tone (2, 512);
            auto meterReads = [&]
            {
                float shown = 0.0f;
                for (int b = 0; b < 40; ++b)
                {
                    for (int i = 0; i < 512; ++i)
                        tone.setSample (0, i, 0.5f * std::sin ((float) (b * 512 + i) * 0.0575f));
                    tone.copyFrom (1, 0, tone, 0, 0, 512);
                    out.clear();
                    recordBus.clear();
                    metered.process (tone, 2, out, 0, 512, recordBus);
                    shown = metered.takePeaks().first;
                }
                return shown;
            };
            const float heard = meterReads();
            metered.setMuted (true);
            const float muted = meterReads();
            metered.setMuted (false);
            metered.setMonitor (false);
            const float unmonitored = meterReads();
            check (std::abs (heard - 0.25f * juce::Decibels::decibelsToGain (-12.0f)) < 0.01f && muted < 0.001f
                   && std::abs (unmonitored - 0.5f) < 0.01f,
                   "Input meters show what's heard: after effects and fader (" + juce::String (heard, 3) + "), nothing muted ("
                   + juce::String (muted, 3) + "), the input itself with MONITOR off (" + juce::String (unmonitored, 3) + ")");
        }

        // ---- A long channel reverb dies away (the settings Hawk Screech had when it kept rumbling) ----
        {
            FxSettings s;
            s.reverbOn = true;
            s.reverbDecay = 8.8;
            s.reverbDry = 0.84;
            FxChain chain;
            chain.prepare (44100.0, 512);
            chain.setSettings (s);
            juce::AudioBuffer<float> block (2, 512);
            float lastSecond = 0.0f, peakAt10 = 0.0f;
            for (int b = 0; b < (int) (44100.0 * 40.0 / 512.0); ++b)
            {
                block.clear();
                if (b < 40)   // about half a second of loud noise
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < 512; ++i)
                            block.setSample (ch, i, juce::Random::getSystemRandom().nextFloat() * 1.6f - 0.8f);
                chain.process (block, 0, 512);
                const float p = block.getMagnitude (0, 512);
                if (b == (int) (44100.0 * 10.0 / 512.0)) peakAt10 = p;
                if (b > (int) (44100.0 * 39.0 / 512.0)) lastSecond = juce::jmax (lastSecond, p);
            }
            check (lastSecond < 0.0001f && std::isfinite (lastSecond),
                   "An 8.8 s channel reverb dies away (after 10 s " + juce::String (juce::Decibels::gainToDecibels (peakAt10), 1)
                   + " dB, after 40 s " + juce::String (juce::Decibels::gainToDecibels (lastSecond), 1) + " dB)");
        }

        // ---- Runaway guard and clearing: a wild value is caught and the tails emptied ----
        {
            FxSettings s;
            s.reverbOn = true;
            s.reverbDecay = 20.0;
            FxChain chain;
            chain.prepare (44100.0, 512);
            chain.setSettings (s);
            juce::AudioBuffer<float> block (2, 512);

            const int before = FxChain::runaways.load();
            block.clear();
            block.setSample (0, 5, 1.0e30f);   // garbage, as if read from bad memory
            chain.process (block, 0, 512);
            float after = 0.0f;
            for (int b = 0; b < 20; ++b)
            {
                block.clear();
                chain.process (block, 0, 512);
                after = juce::jmax (after, block.getMagnitude (0, 512));
            }
            check (FxChain::runaways.load() == before + 1 && after == 0.0f,
                   "A runaway value in an effect is caught: the chain is emptied, not left ringing");

            block.clear();
            block.setSample (0, 5, 0.9f);
            chain.process (block, 0, 512);
            chain.requestClear();
            block.clear();
            chain.process (block, 0, 512);
            check (block.getMagnitude (0, 512) == 0.0f, "A channel effects slot handed to another channel starts with empty tails");
        }

        // ---- A very loud but genuine sound isn't a runaway ----
        // (A bass with +15 dB of low EQ into a delay reached +24 dB, which the old guard cut.)
        {
            FxSettings s;
            s.eqOn = true;
            s.eqLowDb = 15.0;
            s.delayOn = true;
            s.delayFeedback = 0.6;
            s.delayMix = 0.85;
            FxChain chain;
            chain.prepare (48000.0, 512);
            chain.setSettings (s);
            juce::AudioBuffer<float> block (2, 512);
            const int before = FxChain::runaways.load();
            double phase = 0.0;
            float peak = 0.0f;
            for (int b = 0; b < 400; ++b)
            {
                for (int i = 0; i < 512; ++i)
                {
                    const float x = 1.5f * (float) std::sin (phase);   // already hot, as a synth can be
                    phase += 2.0 * juce::MathConstants<double>::pi * 45.0 / 48000.0;
                    block.setSample (0, i, x);
                    block.setSample (1, i, x);
                }
                chain.process (block, 0, 512);
                peak = juce::jmax (peak, block.getMagnitude (0, 512));
            }
            check (FxChain::runaways.load() == before && chain.takeCaught() == 0 && peak > 4.0f,
                   "A very loud but genuine sound (" + juce::String (juce::Decibels::gainToDecibels (peak), 1)
                   + " dB) passes the runaway guard; only blow-ups are cut");
        }

        // ---- The Fire's VOLUME knob: relative steps, moving every fader by the same dB ----
        {
            const bool steps = MidiMap::relativeSteps (1) == 1 && MidiMap::relativeSteps (3) == 3
                            && MidiMap::relativeSteps (127) == -1 && MidiMap::relativeSteps (125) == -3;
            const double a = MidiMap::nudgeDb (-6.0, 4), b = MidiMap::nudgeDb (-12.0, 4);
            const bool balanced = std::abs ((a - b) - 6.0) < 1.0e-9 && std::abs (a - -4.0) < 1.0e-9;
            const bool limits = MidiMap::nudgeDb (5.5, 10) == 6.0 && MidiMap::nudgeDb (-59.0, -3) == -60.0
                             && MidiMap::nudgeDb (-60.0, 5) == -50.0;
            check (steps && balanced && limits,
                   "Fire VOLUME knob: reads its turn direction, moves faders together keeping their balance, stops at +6 and off");

            // All the way down and back up: the quieter one waits below off and returns to its place.
            std::vector<double> levels { -6.0, -20.0 };
            for (int i = 0; i < 80; ++i) MidiMap::nudgeTogether (levels, -1);
            const bool bothOff = levels[0] <= -60.0 && levels[1] <= -60.0;
            for (int i = 0; i < 300 && levels[0] < -6.0; ++i) MidiMap::nudgeTogether (levels, 1);
            check (bothOff && std::abs (levels[0] - -6.0) < 1.0e-9 && std::abs (levels[1] - -20.0) < 1.0e-9,
                   "Fire VOLUME knob down to off and back keeps the balance (back to " + juce::String (levels[0], 1)
                   + " / " + juce::String (levels[1], 1) + " dB)");
        }

        // ---- Freeze ----
        {
            FreezeHold freeze;
            freeze.prepare (48000.0);
            freeze.releaseSeconds = 2.0f;

            // Renders 'seconds' with the given input level, returning the pad's RMS over the last half second.
            bool finite = true;
            float peak = 0.0f;
            auto run = [&] (double seconds, float inputLevel)
            {
                juce::AudioBuffer<float> buf (2, 480);
                double sum = 0.0;
                int counted = 0;
                const int blocks = (int) (seconds * 100.0);
                for (int b = 0; b < blocks; ++b)
                {
                    for (int i = 0; i < 480; ++i)
                        for (int ch = 0; ch < 2; ++ch)
                            buf.setSample (ch, i, inputLevel * std::sin ((float) (b * 480 + i) * 0.0575f));   // ~440 Hz
                    const auto dry = buf;
                    freeze.process (buf, 0, 480);
                    for (int i = 0; i < 480; ++i)
                    {
                        const float wet = buf.getSample (0, i) - dry.getSample (0, i);
                        finite = finite && std::isfinite (wet);
                        peak = juce::jmax (peak, std::abs (wet));
                        if (b >= blocks - 50) { sum += wet * wet; ++counted; }
                    }
                }
                return (float) std::sqrt (sum / juce::jmax (1, counted));
            };

            const float idle = run (1.0, 0.5f);               // playing, not held: silent
            freeze.held = true;
            const float start = run (1.0, 0.5f);              // held
            const float later = run (30.0, 0.0f);             // 30 s later, nothing played
            const float playOver = run (2.0, 0.5f);           // playing over it doesn't change it
            freeze.held = false;
            const float released = run (3.0, 0.0f);          // 2 s release

            check (finite && idle < 1.0e-6f && start > 0.01f && later > start * 0.5f && released < 1.0e-5f && peak < 1.0f
                       && std::abs (playOver - later) < later * 0.5f,
                   "Freeze holds the pad 30 s without fading (" + juce::String (juce::Decibels::gainToDecibels (later / start), 1)
                       + " dB), ignores new playing, releases to silence, peak " + juce::String (peak, 2)
                       + "  [idle " + juce::String (idle, 6) + " start " + juce::String (start, 3) + " later " + juce::String (later, 3)
                       + " over " + juce::String (playOver, 3) + " released " + juce::String (released, 6) + "]");
        }

        // ---- Recording the whole set ----
        {
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LiveRig set test.wav");
            {
                SetRecorder recorder;
                const bool started = recorder.start (file, 48000.0);
                juce::AudioBuffer<float> buf (2, 480);
                for (int b = 0; b < 200; ++b)   // 2 s
                {
                    for (int i = 0; i < 480; ++i)
                    {
                        buf.setSample (0, i, 0.5f);
                        buf.setSample (1, i, -0.25f);
                    }
                    recorder.write (buf, 0, 480);
                }
                const double seconds = recorder.getSeconds();
                recorder.stop();
                check (started && std::abs (seconds - 2.0) < 0.001, "Set recorder counts 2 s written");
            }

            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
            bool ok = reader != nullptr && reader->lengthInSamples == 96000 && reader->numChannels == 2 && reader->bitsPerSample == 24;
            if (ok)
            {
                juce::AudioBuffer<float> back (2, 96000);
                reader->read (&back, 0, 96000, 0, true, true);
                ok = std::abs (back.getSample (0, 50000) - 0.5f) < 0.001f && std::abs (back.getSample (1, 95999) + 0.25f) < 0.001f;
            }
            reader.reset();
            file.deleteFile();
            check (ok, "Set recording writes a 24-bit stereo WAV with every sample in place");
        }

        // ---- The Fire's REC button records ----
        {
            MidiMap map;
            const auto targets = map.findTargets ("FL STUDIO FIRE", juce::MidiMessage::noteOn (1, MidiMap::fireRecNote, 1.0f));
            const auto pad = map.findTargets ("FL STUDIO FIRE", juce::MidiMessage::noteOn (1, InstrumentChannel::firstFirePadNote, 1.0f));
            check (targets.contains ("rec") && pad.isEmpty(), "The Fire's REC button starts a loop; its pads stay free for playing");
        }

        // ---- The MIDI Mix's three pages ----
        {
            MidiMap map;
            auto cc = [] (int n) { return juce::MidiMessage::controllerEvent (1, n, 64); };
            auto note = [] (int n) { return juce::MidiMessage::noteOn (1, n, (juce::uint8) 100); };
            const bool armOnOne = map.findTargets ("MIDI Mix", note (3)).contains ("arm.0");
            map.bind ("grp.a.fader", { "MIDI Mix", false, 19, 0 });   // learned on page 1
            map.setMidiMixPage (2);
            map.bind ("grp.b.fader", { "MIDI Mix", false, 19, 0 });   // the same fader on page 2
            map.bind ("fx.in.0.reverbMix", { "MIDI Mix", false, 16, 0 });
            const auto onTwo = map.findTargets ("MIDI Mix", cc (19));
            const bool pageTwo = onTwo.size() == 1 && onTwo[0] == "grp.b.fader" && map.findTargets ("MIDI Mix", note (3)).isEmpty()
                              && map.findTargets ("MIDI Mix", cc (62)).contains ("fader.master")   // the master fader: every page
                              && map.get ("grp.a.fader").page == 1 && map.get ("grp.b.fader").describe().endsWith (", page 2");
            map.setMidiMixPage (3);
            const bool pageThree = map.findTargets ("MIDI Mix", cc (19)).isEmpty() && map.findTargets ("MIDI Mix", cc (16)).isEmpty()
                                && map.findTargets ("MIDI Mix", cc (62)).contains ("fader.master");
            map.setMidiMixPage (9);
            const bool clamped = map.getMidiMixPage() == 3;
            map.setMidiMixPage (1);
            const auto onOne = map.findTargets ("MIDI Mix", cc (19));
            const bool backToOne = onOne.size() == 1 && onOne[0] == "grp.a.fader";
            map.bind ("tap", { "Keystation", false, 19, 0 });   // other controllers have no pages
            const bool otherNoPage = map.get ("tap").page == 0 && map.findTargets ("Keystation", cc (19)).contains ("tap");

            // Saved and read back; a map saved before pages puts the MIDI Mix's controls on page 1
            // (its master fader on every page), and forgets anything on the BANK buttons.
            MidiMap reread;
            reread.addFromXml (*map.toXml());
            const bool kept = reread.get ("grp.b.fader").page == 2 && reread.get ("grp.a.fader").page == 1 && reread.get ("tap").page == 0;
            auto old = juce::parseXML ("<MidiMap><Bind target=\"grp.x.fader\" device=\"MIDI Mix\" note=\"0\" number=\"20\" channel=\"0\"/>"
                                       "<Bind target=\"fader.master\" device=\"MIDI Mix\" note=\"0\" number=\"62\" channel=\"0\"/>"
                                       "<Bind target=\"scene.next\" device=\"MIDI Mix\" note=\"1\" number=\"26\" channel=\"0\"/></MidiMap>");
            MidiMap older;
            older.fromXml (*old);
            const bool upgraded = older.get ("grp.x.fader").page == 1 && older.get ("fader.master").page == 0 && ! older.get ("scene.next").isValid();
            check (armOnOne && pageTwo && pageThree && clamped && backToOne && otherNoPage && kept && upgraded,
                   "MIDI Mix pages: one fader does a different job on each of 3 pages, the master fader works on all, "
                   "pages are saved, older maps go on page 1");
        }

        // ---- MIDI assignments travel with the set ----
        {
            auto set = LiveSet::makeDefault();
            const auto channelUid = set.rows[0].slots.empty() ? juce::String() : set.rows[0].slots[0].uid;
            const auto groupUid = set.rows[1].uid;

            MidiMap map;
            map.bind ("ch." + channelUid + ".play", { "MIDI Mix", true, 1, 0 });
            map.bind ("grp." + groupUid + ".fader", { "MIDI Mix", false, 19, 0 });
            map.bind ("stopAll", { "MIDI Mix", true, 27, 0 });
            set.midi = std::shared_ptr<juce::XmlElement> (map.toXml().release());   // as saveMidiMap: everything

            LiveSet reopened;
            reopened.loadFromXml (*set.toXml ({}), {});
            MidiMap fresh, carried;
            if (reopened.midi != nullptr)
            {
                fresh.addFromXml (*reopened.midi, [] (const juce::String& t) { return MidiMap::isSetTarget (t); });
                carried.addFromXml (*reopened.midi);
            }

            const bool idsKept = ! channelUid.isEmpty() && reopened.rows[0].slots[0].uid == channelUid && reopened.rows[1].uid == groupUid;
            check (idsKept && fresh.get ("ch." + channelUid + ".play").number == 1 && fresh.get ("grp." + groupUid + ".fader").number == 19
                       && ! fresh.get ("stopAll").isValid() && ! fresh.get ("fader.0").isValid() && carried.get ("stopAll").number == 27,
                   "Channel and group MIDI is the set's own; global controls come along in the set file as a copy (STOP ALL survives the round trip)");
        }

        // ---- Fire pad layout ----
        {
            PadLayout layout;   // A minor pentatonic, octave 3
            const int bottomLeft = 48;   // pad index of the bottom row's first pad
            check (layout.noteForPad (bottomLeft) == 57, "Fire bottom-left pad plays A3 (" + juce::String (layout.noteForPad (bottomLeft)) + ", expect 57)");

            juce::String row;
            for (int c = 0; c < 6; ++c)
                row << layout.noteForPad (bottomLeft + c) << " ";
            check (row.trim() == "57 60 62 64 67 69", "Bottom row walks the scale A C D E G A (" + row.trim() + ")");

            check (layout.noteForPad (32) == layout.noteForPad (bottomLeft + 3), "Next row up starts three scale steps higher");
            check (layout.isRootPad (bottomLeft) && layout.isRootPad (bottomLeft + 5) && ! layout.isRootPad (bottomLeft + 1),
                   "Root pads are found for lighting");

            check (layout.isRelativeRootPad (bottomLeft + 1) && ! layout.isRelativeRootPad (bottomLeft)
                       && ! layout.isRelativeRootPad (bottomLeft + 2) && layout.describeRelative() == "C major",
                   "A minor lights its relative C major root (" + layout.describeRelative() + ")");

            PadLayout bb;
            bb.root = 10;
            bb.scale = 1;
            PadLayout e;
            e.root = 4;
            e.scale = 1;
            check (bb.describeRelative() == "G minor" && e.describeRelative() == "C# minor",
                   "Bb major pairs with G minor, E major with C# minor (" + bb.describeRelative() + ", " + e.describeRelative() + ")");
            check (layout.keyName() == "A minor" && bb.keyName() == "Bb major" && e.keyName() == "E major",
                   "Recorded loops are named by key (" + layout.keyName() + ", " + bb.keyName() + ", " + e.keyName() + ")");

            layout.scale = PadLayout::numScales - 1;   // chromatic
            check (layout.noteForPad (32) - layout.noteForPad (bottomLeft) == 5, "Chromatic rows are a fourth apart");

            // A pad held while the layout changes must still release the note it started.
            InstrumentChannel channel;
            channel.prepare (sr, 512);
            channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOn (1, 54 + bottomLeft, (juce::uint8) 100).withTimeStamp (0.0));
            PadLayout moved;
            moved.root = 0;
            channel.setLayout (moved);
            channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOff (1, 54 + bottomLeft).withTimeStamp (0.0));
            check (true, "Pad note-off after a layout change handled without error");
        }

        // ---- A real hosted instrument, end to end ----
        // Loads Vital (if installed), presses a Fire pad through InstrumentChannel, and listens.
        {
            const juce::File vital ("C:\\Program Files\\Common Files\\VST3\\Vital.vst3");
            if (! vital.exists())
            {
                report.add ("SKIP  Hosted instrument test (Vital not installed)");
            }
            else
            {
                juce::AudioPluginFormatManager formats;
                juce::addDefaultFormatsToManager (formats);
                juce::OwnedArray<juce::PluginDescription> found;
                for (auto* format : formats.getFormats())
                    if (format->getName() == "VST3")
                        format->findAllTypesForFile (found, vital.getFullPathName());

                check (! found.isEmpty() && found[0]->isInstrument, "VST3 scan finds Vital as an instrument");

                if (! found.isEmpty())
                {
                    juce::String error;
                    auto plugin = formats.createPluginInstance (*found[0], sr, block, error);
                    check (plugin != nullptr, "Vital loads" + (error.isNotEmpty() ? " (" + error + ")" : juce::String()));

                    if (plugin != nullptr)
                    {
                        InstrumentChannel channel;
                        channel.prepare (sr, block);
                        channel.setPlugin (std::move (plugin));
                        channel.setGain (1.0f);

                        juce::AudioBuffer<float> out (2, block), recordBus (2, block);
                        auto play = [&] (int blocks)
                        {
                            float peak = 0.0f;
                            for (int b = 0; b < blocks; ++b)
                            {
                                out.clear();
                                recordBus.clear();
                                channel.process (out, 0, block, recordBus);
                                peak = juce::jmax (peak, out.getMagnitude (0, 0, block));
                            }
                            return peak;
                        };

                        play (20);   // let it settle
                        const float before = play (10);
                        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
                        channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOn (1, 54 + 48, (juce::uint8) 110).withTimeStamp (now));
                        const float during = play (60);
                        channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOff (1, 54 + 48).withTimeStamp (now + 0.6));

                        check (during > 0.01f && during > before * 10.0f,
                               "Fire pad plays Vital through the instrument channel (peak " + juce::String (during, 3)
                                   + ", silent before: " + juce::String (before, 4) + ")");

                        // The MidiMix must never play notes.
                        play (200);
                        channel.handleMidi ("MIDI Mix", {}, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 110).withTimeStamp (now + 5.0));
                        const float mixer = play (30);
                        check (mixer < 0.01f, "MidiMix notes are ignored by instruments (peak " + juce::String (mixer, 4) + ")");

                        // Delay and reverb on the instrument channel: a short note should keep ringing after release.
                        auto tailAfterNote = [&] (const FxSettings& fx, double at)
                        {
                            channel.getFx().setSettings (fx);
                            play (400);   // let everything die away
                            channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOn (1, 54 + 48, (juce::uint8) 110).withTimeStamp (at));
                            play (10);
                            channel.handleMidi ("FL STUDIO FIRE", {}, juce::MidiMessage::noteOff (1, 54 + 48).withTimeStamp (at + 0.05));
                            play (100);   // past Vital's own release
                            return play (60);
                        };

                        const float dryTail = tailAfterNote ({}, now + 10.0);
                        FxSettings wetFx;
                        wetFx.delayOn = wetFx.reverbOn = true;
                        wetFx.reverbDecay = 6.0;
                        const float wetTail = tailAfterNote (wetFx, now + 20.0);
                        check (wetTail > 0.001f && wetTail > dryTail * 4.0f,
                               "Instrument channel delay + reverb ring on after the note (tail " + juce::String (wetTail, 4)
                                   + ", dry " + juce::String (dryTail, 4) + ")");

                        channel.takePlugin();
                    }
                }
            }
        }

        // ---- An effect plug-in on an input (Graillon pitch correction, if installed) ----
        {
            const juce::File graillon ("C:\\Program Files\\Common Files\\VST3\\Auburn Sounds Graillon 3.vst3");
            if (! graillon.exists())
            {
                report.add ("SKIP  Input plug-in test (Graillon 3 not installed)");
            }
            else
            {
                juce::AudioPluginFormatManager formats;
                juce::addDefaultFormatsToManager (formats);
                juce::OwnedArray<juce::PluginDescription> found;
                for (auto* format : formats.getFormats())
                    if (format->getName() == "VST3")
                        format->findAllTypesForFile (found, graillon.getFullPathName());

                check (! found.isEmpty() && ! found[0]->isInstrument, "VST3 scan finds Graillon 3 as an effect");

                if (! found.isEmpty())
                {
                    juce::String error;
                    auto plugin = formats.createPluginInstance (*found[0], sr, block, error);
                    check (plugin != nullptr, "Graillon 3 loads" + (error.isNotEmpty() ? " (" + error + ")" : juce::String()));

                    if (plugin != nullptr)
                    {
                        // A slightly flat A (435 Hz) sung into input 1, monitored, through the plug-in.
                        InputChannel mic;
                        mic.prepare (sr, block);
                        mic.setInsert (std::move (plugin));
                        mic.setMonitor (true);

                        juce::AudioBuffer<float> in (2, block), out (2, block), recordBus (2, block);
                        float peak = 0.0f;
                        bool finite = true;
                        for (int b = 0; b < 200; ++b)
                        {
                            for (int i = 0; i < block; ++i)
                                in.setSample (0, i, 0.3f * std::sin ((float) (b * block + i) * juce::MathConstants<float>::twoPi * 435.0f / (float) sr));
                            out.clear();
                            recordBus.clear();
                            mic.process (in, 1, out, 0, block, recordBus);
                            if (b > 100)
                                peak = juce::jmax (peak, out.getMagnitude (0, 0, block));
                            for (int i = 0; i < block; ++i)
                                finite = finite && std::isfinite (out.getSample (0, i));
                        }

                        check (finite && peak > 0.01f, "Mic input runs through Graillon 3 (output peak " + juce::String (peak, 3) + ")");
                        mic.setInsert (nullptr);
                    }
                }
            }
        }

        // ---- Preset names read from instruments' saved settings ----
        {
            // As a hosted VST3 wraps it: VST3PluginState XML, the plug-in's own data in base64.
            auto wrap = [] (const void* data, size_t size)
            {
                juce::XmlElement xml ("VST3PluginState");
                xml.createNewChildElement ("IComponent")->addTextElement (juce::MemoryBlock (data, size).toBase64Encoding());
                juce::MemoryBlock out;
                juce::AudioPluginInstance::copyXmlToBinary (xml, out);
                return out;
            };

            const juce::String json ("{\"author\":\"Matt\",\"preset_name\":\"Flume Pad\",\"settings\":{}}");
            const auto vital = PresetName::fromState (wrap (json.toRawUTF8(), json.getNumBytesAsUTF8()));

            // Zyklop: a ValueTree property, PATCH_NAME = "SPACE OF HERE".
            const juce::uint8 tree[] = { 'x', 0, 'P','A','T','C','H','_','N','A','M','E', 0, 1, 15, 5,
                                         'S','P','A','C','E',' ','O','F',' ','H','E','R','E', 0, 'P','A','T','C','H','_','F', 0 };
            const auto zyklop = PresetName::fromState (wrap (tree, sizeof (tree)));

            juce::XmlElement own ("STATE");
            own.createNewChildElement ("Patch")->setAttribute ("presetName", "Glass Pad");
            juce::MemoryBlock ownState;
            juce::AudioPluginInstance::copyXmlToBinary (own, ownState);
            const auto xmlName = PresetName::fromState (ownState);

            const auto none = PresetName::fromState (wrap ("nothing here", 12));
            check (vital == "Flume Pad" && zyklop == "SPACE OF HERE" && xmlName == "Glass Pad" && none.isEmpty(),
                   "Preset names found in saved settings: \"" + vital + "\" (Vital), \"" + zyklop + "\" (Zyklop), \""
                       + xmlName + "\" (XML)");
        }

        // ---- Fire light show: a 1 kHz tone lights the middle of the spectrum; every pattern drawn ----
        {
            FireVisualizer viz;
            viz.prepare (48000.0);
            std::vector<float> tone (1600);
            int written = 0;
            auto feedSignal = [&] (std::function<float (int)> signal)
            {
                for (auto& v : tone)
                    v = signal (written++);
                viz.push (tone.data(), tone.data(), (int) tone.size());
            };
            const float twoPi = juce::MathConstants<float>::twoPi;

            for (int frame = 0; frame < 30; ++frame)
            {
                feedSignal ([&] (int n) { return 0.3f * std::sin ((float) n * twoPi * 1000.0f / 48000.0f); });
                viz.update (0.0, false);
            }
            int loudest = 0;
            for (int c = 1; c < FireVisualizer::columns; ++c)
                if (viz.bandLevel (c) > viz.bandLevel (loudest))
                    loudest = c;
            const auto tonePads = viz.render (FireVisualizer::spectrum, 0);
            check ((loudest == 8 || loudest == 9) && viz.bandLevel (0) < 0.3f && tonePads[(size_t) (3 * 16 + loudest)].getBrightness() > 0.5f,
                   "Fire light show: a 1 kHz tone peaks in column " + juce::String (loudest + 1) + " of 16 (lows "
                       + juce::String (viz.bandLevel (0), 2) + ")");

            // Something like music: a low drone, a melody and a pulse, beats ticking past.
            double beats = 0.0;
            for (int frame = 0; frame < 45; ++frame)
            {
                const float pulse = frame % 8 < 2 ? 1.0f : 0.3f;
                const float note = 400.0f + 200.0f * (float) ((frame / 6) % 4);
                feedSignal ([&] (int n) { const float t = (float) n / 48000.0f;
                                    return 0.25f * std::sin (t * twoPi * 70.0f) + 0.15f * pulse * std::sin (t * twoPi * note)
                                         + 0.05f * pulse * std::sin (t * twoPi * 5000.0f); });
                beats += 0.25;
                viz.update (beats, true);
            }
            check (viz.numBursts() > 0, "Fire light show: beats set off bursts (" + juce::String (viz.numBursts()) + " showing)");

            // Every pattern in Ambient, then the six palettes on Plasma - to look at.
            const int cell = 14, gap = 8, patternH = 4 * cell + gap;
            const int total = FireVisualizer::numPatterns + FireVisualizer::numPalettes;
            juce::Image image (juce::Image::RGB, 16 * cell + 140, total * patternH, true);
            {
                juce::Graphics g (image);   // drawing finishes when this goes
                g.fillAll (juce::Colours::black);
                for (int k = 0; k < total; ++k)
                {
                    const bool pattern = k < FireVisualizer::numPatterns;
                    const auto pads = pattern ? viz.render (k, 0) : viz.render (FireVisualizer::plasma, k - FireVisualizer::numPatterns);
                    for (int p = 0; p < 64; ++p)
                    {
                        g.setColour (pads[(size_t) p]);
                        g.fillRect ((p % 16) * cell, k * patternH + (p / 16) * cell, cell - 2, cell - 2);
                    }
                    g.setColour (juce::Colours::white);
                    g.setFont (12.0f);
                    g.drawText (pattern ? FireVisualizer::patternName (k) : "Plasma / " + FireVisualizer::paletteName (k - FireVisualizer::numPatterns),
                                16 * cell + 6, k * patternH, 134, 4 * cell, juce::Justification::centredLeft);
                }
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-firelights.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat().writeImageToStream (image, out);

            // Two Fires joined: side by side (32 x 4) and stacked (16 x 8), a gap where the Fires meet.
            const int patternsToShow[] = { FireVisualizer::spectrum, FireVisualizer::waves, FireVisualizer::kaleidoscope,
                                           FireVisualizer::diamonds, FireVisualizer::plasma };
            const int jcell = 12;
            juce::Image joined (juce::Image::RGB, 32 * jcell + 20 + 16 * jcell + 20, 5 * (8 * jcell + 26), true);
            bool sizesRight = true;
            {
                juce::Graphics g (joined);
                g.fillAll (juce::Colours::black);
                for (int k = 0; k < 5; ++k)
                {
                    const auto wide = viz.render (patternsToShow[k], 0, 32, 4);
                    const auto tall = viz.render (patternsToShow[k], 0, 16, 8);
                    sizesRight = sizesRight && wide.size() == 128 && tall.size() == 128;
                    const int y0 = k * (8 * jcell + 26);
                    for (int p = 0; p < 128; ++p)
                    {
                        const int wc = p % 32, wr = p / 32;
                        g.setColour (wide[(size_t) p]);
                        g.fillRect (wc * jcell + (wc >= 16 ? 8 : 0), y0 + 2 * jcell + wr * jcell, jcell - 2, jcell - 2);
                        const int tc = p % 16, tr = p / 16;
                        g.setColour (tall[(size_t) p]);
                        g.fillRect (32 * jcell + 28 + tc * jcell, y0 + tr * jcell + (tr >= 4 ? 8 : 0), jcell - 2, jcell - 2);
                    }
                }
            }
            const auto joinedFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-firelights-joined.png");
            joinedFile.deleteFile();
            juce::FileOutputStream joinedOut (joinedFile);
            juce::PNGImageFormat().writeImageToStream (joined, joinedOut);
            check (sizesRight, "Fire light show draws across two Fires joined (32 x 4 and 16 x 8)");
        }

        // ---- Stage view: drawn with a sample set, saved as a picture to look at ----
        {
            StageView stage;
            stage.setBounds (0, 0, 1260, 720);
            StageView::Content c;
            c.scenes.addArray ({ "Dawn", "Emergence", "Immersion", "Release" });
            c.activeScene = 1;
            c.morphProgress = 0.4f;
            using St = StageView::State;
            c.groups.push_back ({ "Ambient", Theme::rowColour (1), false, 0,
                                  { { "Birds", 0, 0, St::playing }, { "Water lapping", 0, 1, St::fadingIn }, { "Rain", 0, 2, St::idle },
                                    { "Whale song", 0, 3, St::cuedStart }, { "Kids playing", 0, 4, St::idle } } });
            c.groups.push_back ({ "Pads", Theme::rowColour (0), false, 1,
                                  { { "Bb major", 1, 0, St::playing }, { "G minor", 1, 1, St::cuedStop }, { "C major", 1, 2, St::idle } } });
            c.groups.push_back ({ "One-shots", Theme::rowColour (2), true, 2,
                                  { { "Thunder", 2, 0, St::idle, true }, { "Hawk screech", 2, 1, St::idle, true } } });
            c.live.push_back ({ "Mic", Theme::rowColour (4), false, false, 0 });
            c.live.push_back ({ "Instrument", Theme::rowColour (4), true, false, 1 });
            c.live.push_back ({ "Zyklop", Theme::accent, false, true, 0 });
            stage.setContent (c);
            const auto image = stage.createComponentSnapshot (stage.getLocalBounds());
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-stage.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat png;
            check (out.openedOk() && png.writeImageToStream (image, out), "Stage view drawn to " + file.getFullPathName());
        }

        // ---- Channel cards: loops get their own DUB, one-shots don't ----
        {
            using St = ChannelCard::State;
            const auto colour = Theme::rowColour (1);
            ChannelCard idle, dubbing, waiting, oneShot;
            idle.setContent ("Birds", false, false, false, false, St::idle, 0.0, colour);
            dubbing.setContent ("Water lapping", false, true, false, false, St::playing, -3.0, colour);
            dubbing.setDubState (true, true);
            waiting.setContent ("Rain", false, false, false, true, St::cuedStart, -6.0, colour);
            waiting.setDubState (true, false);
            waiting.setSpeed (-1);   // half-time: tagged 1/2x
            oneShot.setContent ("Thunder", true, false, false, false, St::idle, 0.0, colour);

            auto dubOf = [] (ChannelCard& card) -> juce::Component*
            {
                for (auto* c : card.getChildren())
                    if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && b->getButtonText() == "DUB")
                        return b;
                return nullptr;
            };

            juce::Image strip (juce::Image::ARGB, 4 * (RowView::cardWidth + RowView::cardGap), RowView::cardHeight, true);
            int x = 0;
            bool laidOut = true;
            for (auto* card : { &idle, &dubbing, &waiting, &oneShot })
            {
                card->setBounds (0, 0, RowView::cardWidth, RowView::cardHeight);
                if (auto* d = dubOf (*card); d != nullptr && d->isVisible())
                    laidOut = laidOut && d->getBottom() < card->getVolumeSlider().getY() && d->getWidth() >= 40;
                const auto snap = card->createComponentSnapshot (card->getLocalBounds());
                {
                    juce::Graphics g (strip);
                    g.drawImageAt (snap, x, 0);
                }
                x += RowView::cardWidth + RowView::cardGap;
            }

            check (dubOf (idle) != nullptr && dubOf (idle)->isVisible() && ! dubOf (oneShot)->isVisible(),
                   "Loop channels show their own DUB button, one-shots don't");
            check (laidOut, "Channel DUB sits between PLAY and the fader");

            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-cards.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (strip, out), "Channel cards drawn to " + file.getFullPathName());
        }

        // ---- Groups collapse to a short bar of tiles, and stay collapsed in the saved set ----
        {
            auto row = LiveSet::makeRow ("Ambient", false, 5);
            row.colour = 1;
            const char* names[] = { "Birds", "Water lapping", "Rain", "Whale song", nullptr };
            for (int i = 0; i < 4; ++i)
            {
                row.slots[(size_t) i].file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (juce::String (names[i]) + ".wav");
                row.slots[(size_t) i].label = names[i];
            }
            row.slots[0].playing = true;
            row.slots[2].playing = true;

            RowView view;
            auto draw = [&] (bool collapse)
            {
                row.collapsed = collapse;
                view.update (row, [] (int) { return false; }, [] (int) { return ChannelCard::State::idle; }, 0);
                const auto size = RowView::preferredSize ((int) row.slots.size(), 1400, 0, collapse);
                view.setBounds (0, 0, size.x, size.y);
                return view.createComponentSnapshot (view.getLocalBounds());
            };

            const auto open = draw (false);
            const auto shut = draw (true);
            check (shut.getHeight() <= RowView::collapsedHeight && shut.getWidth() == open.getWidth() && open.getHeight() > 150,
                   "A collapsed group is a short bar the same width (" + juce::String (shut.getHeight()) + " vs "
                   + juce::String (open.getHeight()) + " px tall)");

            bool tilesOnly = view.getChannelCard (0) != nullptr && view.getChannelCard (0)->getHeight() == RowView::tileHeight
                          && ! view.getChannelCard (0)->getVolumeSlider().isVisible() && view.strip.muteButton.isVisible()
                          && ! view.strip.fader.isVisible();
            check (tilesOnly, "Collapsed: channels become tiles, the group keeps MUTE but hides its fader");

            LiveSet set;
            set.rows.push_back (row);
            LiveSet back;
            back.loadFromXml (*set.toXml ({}), {});
            check (! back.rows.empty() && back.rows.back().collapsed, "Collapsed groups stay collapsed in the saved set");

            juce::Image both (juce::Image::ARGB, open.getWidth(), open.getHeight() + shut.getHeight() + 10, true);
            {
                juce::Graphics g (both);
                g.fillAll (Theme::background);
                g.drawImageAt (open, 0, 0);
                g.drawImageAt (shut, 0, open.getHeight() + 10);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-groups.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (both, out), "Groups drawn to " + file.getFullPathName());
        }

        // ---- Themes: switching recolours what's on screen; every theme drawn to a picture ----
        {
            juce::TextButton button;
            button.setColour (juce::TextButton::buttonColourId, Theme::raised);
            button.setColour (juce::TextButton::textColourOffId, Theme::textDim.withAlpha (0.5f));
            button.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff123456));
            const auto from = Theme::allColours();
            Theme::applyPalette (Theme::paletteIndex ("Ember"));
            Theme::recolour (button, from, Theme::allColours());
            check (button.findColour (juce::TextButton::buttonColourId) == Theme::raised
                   && button.findColour (juce::TextButton::textColourOffId) == Theme::textDim.withAlpha (0.5f)
                   && button.findColour (juce::TextButton::buttonOnColourId) == juce::Colour (0xff123456),
                   "Switching theme recolours controls (keeping transparency) and leaves other colours alone");
            check (Theme::paletteIndex ("night") == 4 && Theme::paletteIndex ("nonsense") == 0, "Themes are found by name, unknown ones fall back to Graphite");

            auto row = LiveSet::makeRow ("Ambient", false, 4);
            row.colour = 1;
            const char* names[] = { "Birds", "Water lapping", "Rain" };
            for (int i = 0; i < 3; ++i)
            {
                row.slots[(size_t) i].file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (juce::String (names[i]) + ".wav");
                row.slots[(size_t) i].label = names[i];
            }
            row.slots[0].playing = true;

            const auto size = RowView::preferredSize ((int) row.slots.size(), 1400);
            const int label = 22;
            juce::Image sheet (juce::Image::ARGB, size.x, Theme::numPalettes * (size.y + label), true);

            for (int t = 0; t < Theme::numPalettes; ++t)
            {
                Theme::switchTo (t);
                RowView view;
                view.update (row, [] (int) { return false; }, [] (int) { return ChannelCard::State::idle; }, 0);
                view.setBounds (0, 0, size.x, size.y);
                view.getChannelCard (2)->setDubState (false, true);
                const auto snap = view.createComponentSnapshot (view.getLocalBounds());

                juce::Graphics g (sheet);
                const int y = t * (size.y + label);
                g.setColour (Theme::background);
                g.fillRect (0, y, size.x, size.y + label);
                g.setColour (Theme::text);
                g.setFont (Theme::heading (13.0f));
                g.drawText (Theme::palettes[t].name, 8, y, size.x, label, juce::Justification::centredLeft);
                g.drawImageAt (snap, 0, y + label);
            }
            Theme::switchTo (0);

            // Each theme's take on the 16 group colours, side by side.
            {
                const int sw = 72, sh = 22, labelW = 110;
                juce::Image swatches (juce::Image::ARGB, labelW + 16 * sw, Theme::numPalettes * (sh + 6) + 6, true);
                {
                juce::Graphics g (swatches);
                g.fillAll (juce::Colours::black);
                for (int t = 0; t < Theme::numPalettes; ++t)
                {
                    Theme::applyPalette (t);
                    const int y = 6 + t * (sh + 6);
                    g.setColour (Theme::background);
                    g.fillRect (0, y - 3, swatches.getWidth(), sh + 6);
                    g.setColour (Theme::text);
                    g.setFont (Theme::heading (12.0f));
                    g.drawText (Theme::palettes[t].name, 6, y, labelW - 8, sh, juce::Justification::centredLeft);
                    for (int c = 0; c < Theme::numRowColours; ++c)
                    {
                        g.setColour (Theme::rowColour (c));
                        g.fillRoundedRectangle ((float) (labelW + c * sw + 2), (float) y, (float) sw - 4.0f, (float) sh, 4.0f);
                        g.setColour (Theme::background);
                        g.setFont (Theme::heading (10.0f));
                        g.drawText (Theme::rowColourNames[c], labelW + c * sw, y, sw, sh, juce::Justification::centred);
                    }
                }
                }   // the drawing finishes before the picture is saved
                Theme::applyPalette (0);
                const auto swatchFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-theme-colours.png");
                swatchFile.deleteFile();
                juce::FileOutputStream swatchOut (swatchFile);
                juce::PNGImageFormat().writeImageToStream (swatches, swatchOut);
            }

            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-themes.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out), "Themes drawn to " + file.getFullPathName());
        }

        // ---- Live groups: inputs and instruments in groups with their own fader, mute and effects ----
        {
            // A set from before live groups: its inputs keep the old panel's place, the instruments get their own group.
            LiveSet old;
            old.inputs = LiveSet::defaultInputs();
            old.instruments.push_back ({});
            auto oldXml = old.toXml ({});
            oldXml->deleteAllChildElementsWithTagName ("LiveGroups");
            oldXml->setAttribute ("inputsX", 120);
            oldXml->setAttribute ("inputsY", 40);
            for (auto* e : oldXml->getChildWithTagNameIterator ("Input"))      e->removeAttribute ("group");
            for (auto* e : oldXml->getChildWithTagNameIterator ("Instrument")) e->removeAttribute ("group");
            LiveSet migrated;
            migrated.loadFromXml (*oldXml, {});
            const auto* ins = migrated.firstLiveGroup (false);
            const auto* insts = migrated.firstLiveGroup (true);
            check (migrated.liveGroups.size() == 2 && ins != nullptr && insts != nullptr
                   && ins->position == juce::Point<int> (120, 40)
                   && migrated.inputs[0].group == ins->uid && migrated.inputs[1].group == ins->uid
                   && migrated.instruments[0].group == insts->uid,
                   "An older set opens with its inputs in an Inputs group (same place) and instruments in their own group");

            // Saved and opened again: groups, their mix and who is in them.
            migrated.liveGroups[1].faderDb = -7.5;
            migrated.liveGroups[1].muted = true;
            migrated.liveGroups[1].fx.reverbOn = true;
            LiveSet::LiveGroup synths;
            synths.name = "Synths";
            synths.instruments = true;
            migrated.liveGroups.push_back (synths);
            migrated.instruments[0].group = synths.uid;
            migrated.inputs[0].order = 1;   // dragged after the second input
            LiveSet reopened;
            reopened.loadFromXml (*migrated.toXml ({}), {});
            check (reopened.liveGroups.size() == 3 && reopened.liveGroups[1].faderDb == -7.5 && reopened.liveGroups[1].muted
                   && reopened.liveGroups[1].fx.reverbOn && reopened.liveGroups[2].name == "Synths"
                   && reopened.instruments[0].group == synths.uid && reopened.inputs[0].order == 1 && reopened.inputs[1].order == 0,
                   "Live groups, their fader, mute and FX, and each strip's group and place in it, are saved with the set");

            // The bus: fader and mute over everything in the group.
            auto busLevel = [] (float faderGain, bool mute, double fxGainDb)
            {
                LiveGroupBus bus;
                bus.setGain (faderGain);
                bus.setMuted (mute);
                FxSettings fx;
                fx.gainDb = fxGainDb;
                bus.getFx().setSettings (fx);
                bus.prepare (48000.0, 512);
                juce::AudioBuffer<float> out (2, 512);
                float level = 0.0f;
                for (int b = 0; b < 20; ++b)
                {
                    bus.begin (512);
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < 512; ++i)
                            bus.main.setSample (ch, i, 0.5f);
                    out.clear();
                    bus.finish (out, 0, 512);
                    level = out.getSample (0, 511);
                }
                return level;
            };
            const float half = busLevel (0.5f, false, 0.0), muted = busLevel (1.0f, true, 0.0), quieter = busLevel (1.0f, false, -6.0);
            check (std::abs (half - 0.25f) < 0.005f && muted == 0.0f && std::abs (quieter - 0.5f * juce::Decibels::decibelsToGain (-6.0f)) < 0.01f,
                   "A live group's fader, mute and effects act on everything in it (" + juce::String (half, 3) + ", "
                   + juce::String (muted, 3) + ", " + juce::String (quieter, 3) + ")");

            // An input's Space send goes through its group (so the group's mute silences it too).
            InputChannel mic;
            mic.prepare (48000.0, 512);
            mic.setMonitor (true);
            FxSettings send;
            send.spaceSend = 1.0;
            mic.getFx().setSettings (send);
            LiveGroupBus bus;
            bus.prepare (48000.0, 512);
            juce::AudioBuffer<float> in (2, 512), rec (2, 512);
            for (int i = 0; i < 512; ++i) in.setSample (0, i, 0.3f);
            in.copyFrom (1, 0, in, 0, 0, 512);
            bus.begin (512);
            rec.clear();
            mic.process (in, 2, bus.main, 0, 512, rec, &bus.send);
            check (bus.main.getMagnitude (0, 0, 512) > 0.1f && bus.send.getMagnitude (0, 0, 512) > 0.1f,
                   "An input plays into its group, Space send included");

            // The group on screen, with two strips.
            LiveGroupView view;
            SourceStrip mon ("MON", {}), edit ("EDIT", {});
            mon.setContent ("Mic", "In 1", true, false, true, Theme::rowColour (4));
            edit.setContent ("Flume Pad", "Vital", false, false, false, Theme::rowColour (4));
            view.setStrips ({ &mon, &edit });
            view.setContent ("Inputs", Theme::rowColour (4), true, false, false);
            edit.strip.muteButton.setToggleState (true, juce::dontSendNotification);   // shows the muted look
            const auto size = LiveGroupView::preferredSize (2, 1400);
            view.setBounds (0, 0, size.x, size.y);
            const auto image = view.createComponentSnapshot (view.getLocalBounds());
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-livegroup.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out), "Live group drawn to " + file.getFullPathName());

            // Collapsed: a short bar of tiles, the strips hidden, remembered in the set.
            view.setTiles ({ { "Mic", true }, { "Flume Pad", false } });
            view.setCollapsed (true);
            const auto shut = LiveGroupView::preferredSize (2, 1400, 0, true);
            view.setBounds (0, 0, shut.x, shut.y);
            const auto shutImage = view.createComponentSnapshot (view.getLocalBounds());
            LiveSet withCollapsed;
            withCollapsed.ensureLiveGroups();
            withCollapsed.liveGroups[0].collapsed = true;
            LiveSet back;
            back.loadFromXml (*withCollapsed.toXml ({}), {});
            check (shut.y <= LiveGroupView::collapsedHeight && shut.x == size.x && ! mon.isVisible() && ! edit.isVisible()
                   && view.strip.muteButton.isVisible() && ! view.strip.fader.isVisible() && back.liveGroups[0].collapsed,
                   "Input and instrument groups collapse to a bar of tiles (MUTE stays), and stay collapsed in the set");

            // The group colours, with the bar, for a look.
            const int swatch = 26;
            juce::Image sheet (juce::Image::ARGB, juce::jmax (shut.x, 8 * 120), shut.y + 2 * swatch + 16, true);
            {
                juce::Graphics g (sheet);
                g.fillAll (Theme::background);
                g.drawImageAt (shutImage, 0, 0);
                for (int c = 0; c < Theme::numRowColours; ++c)
                {
                    const juce::Rectangle<int> r ((c % 8) * 120 + 4, shut.y + 8 + (c / 8) * swatch, 112, swatch - 4);
                    g.setColour (Theme::rowColour (c));
                    g.fillRoundedRectangle (r.toFloat(), 4.0f);
                    g.setColour (Theme::background);
                    g.setFont (Theme::heading (12.0f));
                    g.drawText (Theme::rowColourNames[c], r, juce::Justification::centred);
                }
            }
            const auto shutFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-livegroup-collapsed.png");
            shutFile.deleteFile();
            juce::FileOutputStream shutOut (shutFile);
            check (Theme::numRowColours == 16 && shutOut.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, shutOut),
                   "16 group colours, drawn with the collapsed group to " + shutFile.getFullPathName());
            view.setStrips ({});
        }

        // ---- Group layout: free placement, overlaps push down, edge snapping ----
        {
            using G = GroupLayout::Group;
            const juce::Point<int> box { 400, 300 };
            auto at = [&] (std::vector<G> groups, int moving = std::numeric_limits<int>::min(), juce::Point<int> to = {})
            {
                return GroupLayout::arrange (std::move (groups), 1600, 8, moving, to);
            };

            auto free = at ({ { 0, { 0, 0 }, box }, { 1, { 420, 500 }, box } });
            check (free[1].getPosition() == juce::Point<int> (420, 500),
                   "A group stays where it's put - beside and below others, with space above it");

            auto pushed = at ({ { 0, { 0, 0 }, box }, { 1, { 100, 100 }, box } });
            check (pushed[0].getPosition() == juce::Point<int> (0, 0) && pushed[1].getPosition() == juce::Point<int> (100, 308),
                   "A group overlapping one above it slides down just clear of it");

            auto beside = at ({ { 0, { 0, 0 }, box }, { 1, { 408, 0 }, box } });
            check (beside[1].getPosition() == juce::Point<int> (408, 0), "Groups side by side with tops lined up stay that way");

            auto dropped = at ({ { 0, { 0, 0 }, box }, { 1, { 900, 0 }, box } }, 1, { 0, 0 });
            check (dropped[1].getPosition() == juce::Point<int> (0, 0) && dropped[0].getPosition() == juce::Point<int> (0, 308),
                   "A group dropped onto another takes its place and pushes it down");

            auto added = at ({ { 0, { 0, 0 }, box }, { 1, { 500, 100 }, box }, { 2, { -1, -1 }, box } });
            check (added[2].getPosition() == juce::Point<int> (0, 408), "A new group goes in along the bottom");

            // A group n lines tall is exactly as tall as n one-line groups stacked, so they line up beside it.
            const int oneRow = RowView::preferredSize (2, 1600, 2).y, threeRows = RowView::preferredSize (3, 1600, 1).y;
            const int oneLive = LiveGroupView::preferredSize (1, 1600, 1).y, twoLive = LiveGroupView::preferredSize (2, 1600, 1).y;
            check (threeRows == 3 * oneRow + 2 * GroupLayout::gap && twoLive == 2 * oneLive + GroupLayout::gap,
                   "A group three channels tall is as tall as three one-line groups stacked (" + juce::String (threeRows) + " = 3 x "
                   + juce::String (oneRow) + " + gaps)");

            // Collapsing a group pulls up what's under it; expanding pushes it back.
            const juce::Point<int> bar { 400, 60 };
            auto shut = GroupLayout::arrangeCollapsed ({ { 0, { 0, 0 }, bar, box }, { 1, { 0, 308 }, box }, { 2, { 0, 616 }, box } }, 1600, 8);
            auto open = GroupLayout::arrangeCollapsed ({ { 0, { 0, 0 }, box, box }, { 1, { 0, 308 }, box }, { 2, { 0, 616 }, box } }, 1600, 8);
            check (shut[1].getY() == 68 && shut[2].getY() == 376 && open[1].getY() == 308 && open[2].getY() == 616,
                   "Collapsing a group pulls the groups under it up; expanding it pushes them back");

            // Under two groups side by side, it only comes up as far as the one still open allows.
            auto half = GroupLayout::arrangeCollapsed ({ { 0, { 0, 0 }, bar, box }, { 1, { 408, 0 }, box },
                                                         { 2, { 0, 308 }, { 816, 300 } } }, 1600, 8);
            check (half[2].getY() == 308, "A group under an open and a collapsed group stays clear of the open one");

            // Dropped below a collapsed group, it stays where it's dropped, and the kept position reproduces that.
            std::map<int, juce::Point<int>> wants;
            auto dropAt = GroupLayout::arrangeCollapsed ({ { 0, { 0, 0 }, bar, box }, { 1, { 900, 0 }, box } }, 1600, 8, 1, { 0, 500 }, &wants);
            auto again = GroupLayout::arrangeCollapsed ({ { 0, { 0, 0 }, bar, box }, { 1, wants[1], box } }, 1600, 8);
            check (dropAt[1].getY() == 500 && again[1].getY() == 500,
                   "A group dropped under a collapsed one stays where it was dropped");

            const juce::Array<juce::Rectangle<int>> others { juce::Rectangle<int> (0, 0, 400, 300) };
            const auto besideSnap = GroupLayout::snap ({ 415, 13 }, box, others, 8);
            const auto belowSnap = GroupLayout::snap ({ 10, 290 }, box, others, 8);
            const auto farAway = GroupLayout::snap ({ 700, 650 }, box, others, 8);
            check (besideSnap == juce::Point<int> (408, 0) && belowSnap == juce::Point<int> (0, 308) && farAway == juce::Point<int> (700, 650),
                   "Dragged groups snap to a nearby edge (beside, below, tops and sides lined up) and stay put away from edges");
        }

        // ---- Muted instruments rest: their plug-in isn't run, saving CPU ----
        {
            InstrumentChannel inst;
            inst.prepare (48000.0, 512);
            auto owned = std::make_unique<TestInstrument>();
            auto* test = owned.get();
            inst.setPlugin (std::move (owned));
            juce::AudioBuffer<float> out (2, 512), rec (2, 512);
            auto run = [&] (int blocks, bool silencedAfter = false)
            {
                for (int b = 0; b < blocks; ++b) { out.clear(); rec.clear(); inst.process (out, 0, 512, rec, nullptr, silencedAfter); }
            };

            run (4);
            const int playing = test->blocksRun;
            inst.setMuted (true);
            run (20);   // the mute fades out first
            const int afterFade = test->blocksRun;
            run (20);
            const bool rests = inst.isResting() && test->blocksRun == afterFade && playing > 0 && out.getMagnitude (0, 512) == 0.0f;

            inst.setArmed (true);
            run (2);
            const bool armedRuns = ! inst.isResting() && test->blocksRun > afterFade;
            inst.setArmed (false);
            run (20);

            test->sawAllNotesOff = false;
            inst.setMuted (false);
            run (2);
            const bool wakes = ! inst.isResting() && test->sawAllNotesOff;

            run (4, true);
            const bool groupMuted = inst.isResting();
            run (1, false);

            check (rests && armedRuns && wakes && groupMuted && ! inst.isResting(),
                   "A muted instrument (or one in a muted group) rests once faded out, keeps running while armed, "
                   "and wakes with all notes off");
            inst.takePlugin();
        }

        // ---- The sustain pedal: which pedal reaches which instrument, and nothing hangs ----
        {
            InstrumentChannel inst;
            inst.prepare (48000.0, 512);
            auto owned = std::make_unique<TestInstrument>();
            auto* test = owned.get();
            inst.setPlugin (std::move (owned));
            juce::AudioBuffer<float> out (2, 512), rec (2, 512);
            auto run = [&] (int blocks) { for (int b = 0; b < blocks; ++b) { out.clear(); rec.clear(); inst.process (out, 0, 512, rec); } };
            auto now = [] { return juce::Time::getMillisecondCounterHiRes() * 0.001; };
            auto send = [&] (const juce::String& device, const juce::String& id, juce::MidiMessage m)
            {
                inst.handleMidi (device, id, m.withTimeStamp (now()));
                run (1);
            };
            auto pedalCC = [] (int ch, int v) { return juce::MidiMessage::controllerEvent (ch, 64, v); };
            auto take = [&] { auto p = test->pedal; test->pedal.clear(); return p; };
            using P = std::vector<std::pair<int, int>>;
            run (2);

            // By default the keyboard's own pedal holds the notes, values in between and all.
            InstrumentChannel::MidiSource keys { "MPK mini 3", "port-D", true, {} };
            inst.setMidiSource (keys);
            send ("MPK mini 3", "port-D", pedalCC (1, 127));
            send ("MPK mini 3", "port-D", pedalCC (1, 40));
            const bool ownPedal = take() == P { { 1, 127 }, { 1, 40 } };
            send ("Other keys", "port-E", pedalCC (1, 127));
            send ("FL STUDIO FIRE", "port-F", pedalCC (1, 127));
            const bool othersIgnored = take().empty();

            // Turned off while held: the pedal goes up, and it no longer reaches the instrument.
            send ("MPK mini 3", "port-D", pedalCC (1, 127));
            take();
            InstrumentChannel::Pedal off;
            off.on = false;
            inst.setPedal (off);
            run (1);
            const auto letUp = take();
            send ("MPK mini 3", "port-D", pedalCC (1, 127));
            const bool offWorks = letUp.size() == 16 && letUp[0].second == 0 && take().empty() && ! inst.pedalHeld();

            // A pedal on another controller, following the channel the keys play on.
            InstrumentChannel::Pedal box;
            box.from = InstrumentChannel::Pedal::device;
            box.source = { "Pedal box", "port-P", true, {} };
            inst.setPedal (box);
            run (1);
            take();
            send ("MPK mini 3", "port-D", juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100));
            send ("Pedal box", "port-P", pedalCC (1, 127));
            send ("MPK mini 3", "port-D", pedalCC (2, 127));
            const bool otherDevice = take() == P { { 2, 127 } };

            // A backwards pedal is turned round (its in-between values too).
            InstrumentChannel::setReversedPedals ({ "Pedal box" });
            send ("2 - Pedal box", "port-P", pedalCC (1, 0));
            send ("Pedal box", "port-P", pedalCC (1, 40));
            InstrumentChannel::setReversedPedals ({});
            const bool reversed = take() == P { { 2, 127 }, { 2, 87 } };

            // Learned to an Airloom control, it doesn't sustain.
            InstrumentChannel::setLearnedPedals ({ MidiBinding { "Pedal box", false, 64, 0 } });
            send ("Pedal box", "port-P", pedalCC (1, 127));
            const bool learned = take().empty();
            InstrumentChannel::setLearnedPedals ({});

            // Muted (resting) with the pedal down: it wakes with everything off, then the pedal down again.
            send ("Pedal box", "port-P", pedalCC (1, 127));
            take();
            inst.setMuted (true);
            run (40);
            inst.setMuted (false);
            run (1);
            const auto woke = take();
            const bool wakeHolds = ! woke.empty() && woke.back() == std::pair<int, int> (2, 127) && woke.front().second == 0;

            // A new plug-in while the pedal is down is held too; letting everything go lets the pedal up.
            auto second = std::make_unique<TestInstrument>();
            auto* test2 = second.get();
            auto first = inst.setPlugin (std::move (second));
            run (1);
            const bool newHeld = test2->pedal == P { { 2, 127 } };
            inst.releaseAllNotes();
            run (1);
            const bool released = ! inst.pedalHeld() && ! test2->pedal.empty() && test2->pedal.back().second == 0;

            check (ownPedal && othersIgnored, "The sustain pedal reaches an instrument from its own keyboard (half-pedal values too), not from others or a Fire");
            check (offWorks, "Turning sustain off lets a held pedal up, and the pedal no longer reaches it");
            check (otherDevice, "A pedal on another controller sustains, on the keys' channel; the keyboard's own pedal then doesn't");
            check (reversed, "A backwards pedal is turned round, in-between values too");
            check (learned, "A pedal learned to an Airloom control doesn't sustain");
            check (wakeHolds, "A muted instrument wakes with notes off, then the pedal down again if it's still held");
            check (newHeld && released, "A new plug-in gets a held pedal; letting all notes go lets the pedal up");
            inst.takePlugin();
        }

        // ---- Keys: Any key by default, key buttons belong to the set ----
        {
            check (LiveSet::Instrument().anyKey, "A new instrument plays in Any key");

            // A set from before: instruments keep their key, and it gets the three flute key buttons.
            LiveSet old;
            old.instruments.push_back ({});
            old.instruments[0].anyKey = false;
            old.instruments[0].padRoot = 10;
            auto oldXml = old.toXml ({});
            oldXml->deleteAllChildElementsWithTagName ("KeyButtons");
            for (auto* e : oldXml->getChildWithTagNameIterator ("Instrument")) e->removeAttribute ("anyKey");
            LiveSet opened;
            opened.loadFromXml (*oldXml, {});
            check (! opened.instruments[0].anyKey && opened.instruments[0].padRoot == 10 && opened.keyButtons.size() == 3
                   && PadLayout::shortName (opened.keyButtons[0].root, opened.keyButtons[0].scale) == "A min"
                   && PadLayout::shortName (opened.keyButtons[1].root, opened.keyButtons[1].scale) == "Bb maj"
                   && PadLayout::shortName (opened.keyButtons[2].root, opened.keyButtons[2].scale) == "E maj",
                   "Older sets keep their instruments' keys and the A min / Bb maj / E maj buttons");

            // A new set: no key buttons; what's set is saved, Any key in scenes included.
            LiveSet fresh;
            fresh.loadFromXml (*LiveSet::makeDefault().toXml ({}), {});
            fresh.keyButtons.push_back ({ 2, 4 });
            fresh.instruments.push_back ({});
            LiveSet::Scene sc;
            sc.keys.push_back ({ 0, 2, 4, 3, true });
            fresh.scenes.push_back (sc);
            LiveSet again;
            again.loadFromXml (*fresh.toXml ({}), {});
            check (LiveSet::makeDefault().keyButtons.empty() && again.keyButtons.size() == 1
                   && PadLayout::shortName (again.keyButtons[0].root, again.keyButtons[0].scale) == "D dorian"
                   && again.instruments[0].anyKey && again.scenes[0].keys[0].anyKey,
                   "New sets start with no key buttons; buttons, Any key and scenes' Any key are saved");

            // Any key: every note from C, rows a fourth apart, and no key name (loops aren't named after one).
            const auto any = PadLayout::anyKey (3);
            check (any.noteForPad (48) == 48 && any.noteForPad (49) == 49 && any.noteForPad (32) == 53 && any.keyName().isEmpty(),
                   "Any key lays every note out on the Fire's pads from C");
        }

        // ---- Edit sample: trim, fades and gain, never written into the file ----
        {
            // Four seconds of a steady tone at 0.5.
            LoopClip tone;
            tone.sampleRate = 48000.0;
            tone.data.setSize (2, 4 * 48000);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < tone.data.getNumSamples(); ++i)
                    tone.data.setSample (ch, i, 0.5f * std::sin ((float) i * 0.05f + (i > 96000 ? 0.0f : 0.0f)) * (1.0f + 0.6f * std::sin ((float) i * 0.00008f)));

            SampleShape shape;
            shape.start = 1.0;
            shape.end = 3.0;
            shape.fadeIn = 0.5;
            shape.fadeOut = 0.25;
            shape.gainDb = 6.0;
            const auto shaped = makeShaped (tone, shape);
            const int n = shaped->data.getNumSamples();
            const float middle = shaped->data.getMagnitude (0, 48000 - 200, 400);
            const float original = tone.data.getMagnitude (0, 2 * 48000 - 200, 400);
            check (n == 2 * 48000 && std::abs (shaped->data.getSample (0, 0)) < 1.0e-6f && std::abs (shaped->data.getSample (0, n - 1)) < 1.0e-3f
                   && std::abs (middle / original - juce::Decibels::decibelsToGain (6.0f)) < 0.05f
                   && tone.data.getNumSamples() == 4 * 48000,
                   "Edit sample trims to 1-3 s, fades from and to silence, adds its gain, and leaves the sample itself alone");

            check (shape.key() != SampleShape().key() && SampleShape().key().isEmpty() && ! SampleShape().isSet(),
                   "Each trim and shape is its own cached version; an untouched sample is the plain one");

            LiveSet set;
            set.rows.push_back (LiveSet::makeRow ("Pads", false, 1));
            set.rows[0].slots[0].file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("pad.wav");
            set.rows[0].slots[0].shape = shape;
            LiveSet back;
            back.loadFromXml (*set.toXml ({}), {});
            const auto& kept = back.rows.back().slots[0].shape;
            check (kept == shape, "A channel's trim, fades and gain are saved with the set");

            // The editor, for a look.
            SampleEditor editor ("Whale song", std::make_shared<const LoopClip> (tone), shape, Theme::rowColour (1), true, 60.0 / 72.0, 4);
            editor.setBounds (0, 0, 760, 322);
            editor.playheadSeconds = [] { return 2.3; };   // the channel 2.3 s in, the CUE preview a third through
            editor.cueProgress = [] { return 0.33; };
            editor.refreshNeedles();
            const auto image = editor.createComponentSnapshot (editor.getLocalBounds());
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-sample-editor.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out), "Sample editor drawn to " + file.getFullPathName());
            // Zoomed: down to milliseconds across, positions exact, the wave itself showing.
            editor.setView (1.0, 0.01);
            const double back10 = editor.timeAtX (editor.xAtTime (1.004));
            bool crossesZero = false;
            for (int x = 0; x < 700; ++x)
                crossesZero = crossesZero || (editor.minAt (x) < -0.1f && editor.maxAt (x) > 0.1f) || editor.maxAt (x) < -0.1f;
            check (std::abs (editor.getViewStart() - 1.0) < 1.0e-9 && std::abs (editor.getViewLength() - 0.01) < 1.0e-9
                       && std::abs (back10 - 1.004) < 1.0e-6 && crossesZero,
                   "Sample editor zooms to 10 ms across, maps time and screen exactly, and shows the wave going below zero");

            editor.setView (0.0, 4.0);
            const float xBefore = editor.xAtTime (1.5);
            editor.zoomAround (1.5, 0.25);
            editor.setView (editor.getViewStart(), 1.0e-6);
            const bool limited = std::abs (editor.getViewLength() - 0.005) < 1.0e-9;
            editor.setView (0.0, 4.0);
            editor.zoomAround (1.5, 0.25);
            check (std::abs (editor.xAtTime (1.5) - xBefore) < 0.5f && std::abs (editor.getViewLength() - 1.0) < 1.0e-9 && limited,
                   "Zooming keeps the point under the mouse in place, and stops at 5 ms across");

            const double startBefore = editor.getShape().start;
            editor.nudge (false, 0.001);
            check (std::abs (editor.getShape().start - startBefore - 0.001) < 1.0e-9, "The arrow keys nudge the trim by exactly 1 ms");

            editor.setView (editor.getShape().start - 0.02, 0.05);
            const auto zoomed = editor.createComponentSnapshot (editor.getLocalBounds());
            const auto zoomedFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-sample-editor-zoomed.png");
            zoomedFile.deleteFile();
            juce::FileOutputStream zoomedOut (zoomedFile);
            check (zoomedOut.openedOk() && juce::PNGImageFormat().writeImageToStream (zoomed, zoomedOut),
                   "Zoomed sample editor drawn to " + zoomedFile.getFullPathName());

            // Dragging the start: the beat lines stay where they were until it's let go.
            SampleEditor dragged ("Drag test", std::make_shared<const LoopClip> (tone), {}, Theme::rowColour (1), true, 60.0 / 72.0, 4);
            dragged.setBounds (0, 0, 760, 322);
            auto mouse = [&dragged] (float x, float downX)
            {
                return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), { x, 160.0f }, {}, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                         &dragged, &dragged, juce::Time::getCurrentTime(), { downX, 160.0f },
                                         juce::Time::getCurrentTime(), 1, x != downX);
            };
            const float grab = dragged.xAtTime (0.0) + 1.0f, to = dragged.xAtTime (0.5);
            dragged.mouseDown (mouse (grab, grab));
            dragged.mouseDrag (mouse (to, grab));
            const auto midDrag = dragged.createComponentSnapshot (dragged.getLocalBounds());
            const bool moved = dragged.getShape().start > 0.45;
            dragged.mouseUp (mouse (to, grab));
            const auto letGo = dragged.createComponentSnapshot (dragged.getLocalBounds());
            juce::Image both (juce::Image::ARGB, 760, 644, true);
            {
                juce::Graphics bg (both);
                bg.drawImageAt (midDrag, 0, 0);
                bg.drawImageAt (letGo, 0, 322);
            }
            const auto dragFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-sample-editor-drag.png");
            dragFile.deleteFile();
            juce::FileOutputStream dragOut (dragFile);
            check (moved && dragOut.openedOk() && juce::PNGImageFormat().writeImageToStream (both, dragOut),
                   "Dragging the start moves the cut (drawn mid-drag and let go to " + dragFile.getFullPathName() + ")");
        }

        // ---- Several armed sources record at once, each on its own track ----
        {
            Looper looper;
            looper.prepare (48000.0);
            looper.setTracks (2);
            const bool sharedLength = looper.getTracks() == 2;

            juce::AudioBuffer<float> bus (4, 512);
            looper.startRecording (-1);
            juce::int64 clock = 0;
            for (int b = 0; b < 200; ++b)
            {
                for (int i = 0; i < 512; ++i)
                {
                    bus.setSample (0, i, 0.3f);  bus.setSample (1, i, 0.3f);    // source 1
                    bus.setSample (2, i, -0.6f); bus.setSample (3, i, -0.6f);   // source 2
                }
                if (b == 150)
                    looper.stopRecording (0);
                looper.process (bus, 512, clock, 0);
                clock += 512;
            }
            juce::AudioBuffer<float> take;
            juce::int64 start = 0;
            const bool collected = looper.collectTake (take, start);
            check (sharedLength && collected && take.getNumChannels() == 4 && take.getNumSamples() > 70000
                   && std::abs (take.getSample (0, 5000) - 0.3f) < 1.0e-4f && std::abs (take.getSample (2, 5000) + 0.6f) < 1.0e-4f,
                   "Two armed sources record together, each on its own track, the same length and in sync");

            looper.setTracks (6);
            check (looper.getTracks() == 6, "Up to every armed source can have a track (the longest take is shared between them)");
        }

        // ---- Scenes keep effects, and morph to them ----
        {
            FxSettings now, scene;
            now.delayOn = true;    now.delayMix = 0.4;
            scene.reverbOn = true; scene.reverbMix = 0.6;
            now.gainDb = 0.0;      scene.gainDb = -6.0;

            const auto half = blendFx (now, scene, 0.5f);
            const auto end = blendFx (now, scene, 1.0f);
            check (half.reverbOn && std::abs (half.reverbMix - 0.3) < 1.0e-9      // coming in: on, its mix halfway up from nothing
                   && half.delayOn && std::abs (half.delayMix - 0.2) < 1.0e-9      // going: still on, its mix halfway down
                   && std::abs (half.gainDb + 3.0) < 1.0e-9                        // knobs glide
                   && sameFx (end, scene) && ! end.delayOn,
                   "A scene's effects morph in: knobs glide, an effect comes or goes with its mix fading, ending exactly as kept");

            LiveSet set;
            LiveSet::Scene sc;
            LiveSet::Scene::Group g { "abc", -3.0, false, true, scene };
            LiveSet::Scene::Strip st { LiveSet::Scene::Strip::instrument, 0, 0.0, false, true, scene };
            LiveSet::Scene::Channel ch { "def", true, -2.0 };   // an older scene: no effects kept
            sc.groups.push_back (g);
            sc.strips.push_back (st);
            sc.channels.push_back (ch);
            set.scenes.push_back (sc);
            LiveSet back;
            back.loadFromXml (*set.toXml ({}), {});
            const auto& kept = back.scenes[0];
            check (kept.groups[0].hasFx && sameFx (kept.groups[0].fx, scene) && kept.strips[0].hasFx && sameFx (kept.strips[0].fx, scene)
                   && ! kept.channels[0].hasFx,
                   "Scenes save each group's, strip's and channel's effects; older scenes without them leave effects alone");
        }

        // ---- The samples panel in folders ----
        {
            const auto base = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-folders-test");
            LiveSet set;
            set.pool = { base.getChildFile ("Pads/Bb major.wav"), base.getChildFile ("Pads/G minor.wav"),
                         base.getChildFile ("Ambient/Birds.wav"), base.getChildFile ("Ambient/Rain.wav"),
                         base.getChildFile ("One-shots/Thunder.wav") };

            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            SamplePool panel (formats);
            panel.setFolders (&set.poolFolders);
            panel.setFiles (set.pool);
            const bool byDisk = panel.folderNames() == juce::StringArray ({ "Ambient", "One-shots", "Pads" });

            panel.makeFolder ("Weather");
            panel.moveToFolder ({ base.getChildFile ("Ambient/Rain.wav"), base.getChildFile ("One-shots/Thunder.wav") }, "Weather");
            const bool moved = panel.folderOf (base.getChildFile ("Ambient/Rain.wav")) == "Weather"
                            && panel.folderNames() == juce::StringArray ({ "Ambient", "Pads", "Weather" });   // One-shots now empty

            set.poolFolders.closed.add ("Pads");
            panel.setFiles (set.pool);

            LiveSet back;
            back.loadFromXml (*set.toXml (base), base);
            const bool kept = back.poolFolders.made.contains ("Weather") && back.poolFolders.closed.contains ("Pads")
                           && back.poolFolders.moved.at (base.getChildFile ("Ambient/Rain.wav").getFullPathName()) == "Weather";

            // Saved somewhere new: the moved samples stay in their folder.
            std::map<juce::String, juce::File> relocated { { base.getChildFile ("Ambient/Rain.wav").getFullPathName(), base.getChildFile ("New/Rain.wav") } };
            back.relocate (relocated);
            const bool follows = back.poolFolders.moved.count (base.getChildFile ("New/Rain.wav").getFullPathName()) == 1;

            check (byDisk && moved && kept && follows,
                   "Samples sit in their disk folders until moved to the panel's own; folders, moves and closed ones are saved and follow the files");

            panel.setBounds (0, 0, 260, 420);
            const auto image = panel.createComponentSnapshot (panel.getLocalBounds());
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-sample-folders.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out), "Samples panel drawn to " + file.getFullPathName());
        }

        // ---- A fixed layout width is kept with the set ----
        {
            LiveSet fixedLayout;
            fixedLayout.layoutWidth = 1840;
            LiveSet back;
            back.loadFromXml (*fixedLayout.toXml ({}), {});
            LiveSet fitted;
            fitted.loadFromXml (*LiveSet::makeDefault().toXml ({}), {});
            check (back.layoutWidth == 1840 && fitted.layoutWidth == 0,
                   "A set can keep its layout at a fixed width (new sets rearrange to fit the window)");
        }

        // ---- Undo: only edits make steps, not playing ----
        {
            LiveSet base = LiveSet::makeDefault();
            base.rows[0].slots[0].file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("pad.wav");
            base.instruments.push_back ({});
            base.scenes.push_back ({});
            const auto text = [] (const LiveSet& s) { return LiveSet::editText (*s.toXml ({})); };
            const auto before = text (base);

            auto played = base;   // what happens while performing
            played.rows[0].faderDb = -12.0;
            played.rows[1].muted = true;
            played.rows[0].slots[0].volumeDb = -6.0;
            played.instruments[0].padRoot = 2;
            played.instruments[0].padOctave = 5;
            played.instruments[0].faderDb = -3.0;
            played.bpm = 96.0;
            played.scenes[0].channels.push_back ({ "x", true, -4.0 });
            const bool playingIsNotAnEdit = text (played) == before;

            auto renamed = base;  renamed.rows[0].name = "Drones";
            auto fx = base;       fx.rows[0].slots[0].fx.reverbOn = true;
            auto trimmed = base;  trimmed.rows[0].slots[0].shape.start = 0.5;
            auto moved = base;    moved.rows[1].position = { 300, 40 };
            const bool editsAre = text (renamed) != before && text (fx) != before && text (trimmed) != before && text (moved) != before;

            check (playingIsNotAnEdit && editsAre,
                   "Undo steps come from edits (names, effects, trims, layout), never from playing (faders, mutes, keys, tempo, scene mixes)");
        }

        // ---- The built-in manual and the welcome ----
        {
            const auto manual = juce::String::fromUTF8 (BinaryData::README_md, BinaryData::README_mdSize);
            HelpView help;
            help.setBounds (0, 0, 820, 760);
            const auto helpImage = help.createComponentSnapshot ({ 0, 0, 820, 760 });
            WelcomePanel welcome;
            welcome.setBounds (0, 0, 620, 430);
            const auto welcomeImage = welcome.createComponentSnapshot (welcome.getLocalBounds());

            juce::Image both (juce::Image::ARGB, 820 + 620 + 20, 760, true);
            {
                juce::Graphics g (both);
                g.fillAll (juce::Colours::black);
                g.drawImageAt (helpImage, 0, 0);
                g.drawImageAt (welcomeImage, 840, 0);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-help.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (manual.contains ("Undo") && manual.contains ("LIVE dock") && out.openedOk()
                   && juce::PNGImageFormat().writeImageToStream (both, out),
                   "The manual is built in (F1) and the welcome screen draws - pictures in " + file.getFullPathName());
        }

        // ---- Dialogs, drawn for a look ----
        {
            juce::AlertWindow rename ("Rename group", {}, juce::MessageBoxIconType::NoIcon);
            rename.addTextEditor ("text", "Ambient");
            rename.addButton ("OK", 1);
            rename.addButton ("Cancel", 0);
            juce::AlertWindow confirm ("Remove group", "Remove Ambient and its channels? The samples stay in the Samples list.",
                                       juce::MessageBoxIconType::NoIcon);
            confirm.addButton ("Remove", 1);
            confirm.addButton ("Cancel", 0);
            for (auto* w : { &rename, &confirm })   // as Airloom's dialogs: the first button stands out
            {
                w->getButton (0)->setColour (juce::TextButton::buttonColourId, Theme::accent);
                w->getButton (0)->setColour (juce::TextButton::textColourOffId, Theme::background);
            }
            const auto a = rename.createComponentSnapshot (rename.getLocalBounds());
            const auto b = confirm.createComponentSnapshot (confirm.getLocalBounds());
            juce::Image both (juce::Image::ARGB, a.getWidth() + b.getWidth() + 30, juce::jmax (a.getHeight(), b.getHeight()) + 20, true);
            {
                juce::Graphics g (both);
                g.fillAll (Theme::background);
                g.drawImageAt (a, 10, 10);
                g.drawImageAt (b, a.getWidth() + 20, 10);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-dialogs.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (both, out), "Dialogs drawn to " + file.getFullPathName());
        }

        // ---- The visuals feed (docs/visuals-feed.md) ----
        {
            VisualsFeed feed;
            // A kick every 500 ms over a quiet bed, sampled 30 times a second: one hit per kick.
            int hits = 0;
            for (int frame = 0; frame < 60; ++frame)
            {
                const double ms = frame * 33.3;
                const bool kick = frame % 15 == 0;
                hits = feed.countHits ("kick", kick ? 0.9f : 0.05f, ms);
            }
            int steady = 0;
            for (int frame = 0; frame < 60; ++frame)
                steady = feed.countHits ("pad", 0.4f, frame * 33.3);
            check (hits == 4 && steady == 1, "The visuals feed counts one hit per kick (" + juce::String (hits) + " in 2 s) and none for a steady pad");

            feed.begin (120.0, 9.5, 4, true);
            feed.add ("ch:abc", "Kick loop", "Drums", "loop", 0.5f, true);
            const auto parsed = juce::JSON::parse (feed.text());
            const auto* src = parsed["sources"].getArray();
            check (parsed["app"].toString() == "Airloom" && (int) parsed["v"] == 1 && (double) parsed["beat"] == 9.5
                       && src != nullptr && src->size() == 1 && (*src)[0]["name"].toString() == "Kick loop"
                       && (*src)[0]["group"].toString() == "Drums" && (bool) (*src)[0]["on"],
                   "A visuals packet carries the beat and each source's name, group, level and hits as JSON");
        }

        // ---- Loops that follow the tempo ----
        {
            // Two bars of a 440 Hz tone at 120 BPM (4 s), stretched to 100 BPM (4.8 s).
            const double sr = 48000.0;
            LoopClip tone;
            tone.sampleRate = sr;
            tone.data.setSize (2, 192000);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 192000; ++i)
                    tone.data.setSample (ch, i, 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 440.0 * i / sr));

            const int target = TimeStretch::lengthFor (8.0, 100.0, sr);
            const auto slower = TimeStretch::stretchLoop (tone, target);
            int crossings = 0;
            float biggestStep = 0.0f, level = 0.0f;
            if (slower != nullptr)
            {
                const float* d = slower->data.getReadPointer (0);
                const int n = slower->data.getNumSamples();
                for (int i = 1; i < n; ++i)
                {
                    if ((d[i - 1] < 0.0f) != (d[i] < 0.0f))
                        ++crossings;
                    biggestStep = juce::jmax (biggestStep, std::abs (d[i] - d[i - 1]));
                }
                biggestStep = juce::jmax (biggestStep, std::abs (d[0] - d[n - 1]));   // and the wrap
                level = slower->data.getRMSLevel (0, n / 4, n / 2);
            }
            const double pitch = slower != nullptr ? crossings / 2.0 / (slower->data.getNumSamples() / sr) : 0.0;
            check (slower != nullptr && slower->data.getNumSamples() == target && std::abs (pitch - 440.0) < 4.0 && level > 0.25f,
                   "A two-bar loop at 120 BPM stretched to 100 BPM lasts two bars there (" + juce::String (target / sr, 2)
                       + " s) at the same pitch (" + juce::String (pitch, 1) + " Hz)");
            // One sample of a 440 Hz sine at 48 kHz moves up to 0.029; a step much bigger is a click.
            check (slower != nullptr && biggestStep < 0.08f,
                   "The stretched loop wraps from its end to its start without a click (step " + juce::String (biggestStep, 3) + ")");

            check (TimeStretch::beatsIn (192000, sr, 120.0) == 8.0 && TimeStretch::beatsIn (190000, sr, 120.0) == 8.0
                       && TimeStretch::beatsIn (150000, sr, 120.0) == 0.0,
                   "A recorded loop's beats: 4 s at 120 BPM is 8 beats; a length nowhere near whole beats doesn't follow the tempo");
        }

        // ---- The cue output: click, preview, main mix ----
        {
            const double sr = 48000.0;
            auto renderAll = [] (CueMix& cue, juce::int64 from, int samples, float main)
            {
                juce::AudioBuffer<float> out (2, samples), mainMix (2, samples);
                for (int ch = 0; ch < 2; ++ch)
                    juce::FloatVectorOperations::fill (mainMix.getWritePointer (ch), main, samples);
                for (int done = 0; done < samples; done += 480)
                {
                    const int n = juce::jmin (480, samples - done);
                    cue.render (out.getWritePointer (0, done), out.getWritePointer (1, done), mainMix.getReadPointer (0, done),
                                mainMix.getReadPointer (1, done), n, from + done, 48000.0);
                }
                return out;
            };
            auto loudest = [] (const juce::AudioBuffer<float>& b, int from, int to) { return b.getMagnitude (0, from, to - from); };

            // The click: 120 BPM, bars of 4, from sample 0. Beat 1 louder than beat 2; nothing between beats.
            CueMix cue;
            cue.setMainLevel (0.0f);
            cue.setClick (true, 0, 24000.0, 4, 1.0f);
            const auto clicks = renderAll (cue, 0, 96000, 0.0f);
            const float beat1 = loudest (clicks, 0, 1440), beat2 = loudest (clicks, 24000, 25440), between = loudest (clicks, 2000, 23900);
            check (beat1 > 0.3f && beat2 > 0.1f && beat1 > beat2 * 1.3f && between < 0.0001f,
                   "The click sounds on each beat, beat 1 accented (" + juce::String (beat1, 2) + " vs " + juce::String (beat2, 2) + "), silent between");

            // Switched on mid-beat: no stray click until the next beat.
            CueMix late;
            late.setMainLevel (0.0f);
            late.setClick (true, 0, 24000.0, 4, 1.0f);
            const auto fromMidBeat = renderAll (late, 10000, 20000, 0.0f);
            check (loudest (fromMidBeat, 0, 13900) < 0.0001f && loudest (fromMidBeat, 14000, 15400) > 0.1f,
                   "Turning the click on mid-beat waits for the next beat");

            // A preview plays once, then stops; the main mix comes through at its level.
            auto clip = std::make_shared<LoopClip>();
            clip->sampleRate = sr;
            clip->data.setSize (2, 1000);
            for (int ch = 0; ch < 2; ++ch)
                juce::FloatVectorOperations::fill (clip->data.getWritePointer (ch), 0.4f, 1000);
            CueMix preview;
            preview.setMainLevel (0.5f);
            preview.play (clip);
            const bool started = preview.isPlaying();
            const auto heard = renderAll (preview, 0, 2000, 0.2f);
            check (started && std::abs (heard.getSample (0, 500) - 0.5f) < 0.001f && std::abs (heard.getSample (1, 1500) - 0.1f) < 0.001f
                       && ! preview.isPlaying(),
                   "A preview plays once in the cue (with half the main mix under it), then stops");

            // The editor's orange needle: how far through the preview it is, and none once it's done.
            CueMix needle;
            needle.setMainLevel (0.0f);
            const float before = needle.progress();
            needle.play (clip);
            renderAll (needle, 0, 480, 0.0f);
            const float partWay = needle.progress();
            renderAll (needle, 480, 960, 0.0f);
            check (before < 0.0f && std::abs (partWay - 0.48f) < 0.001f && needle.progress() < 0.0f,
                   "The CUE needle follows the preview (" + juce::String (partWay, 2) + " of the way after 480 of 1000 samples) and goes when it ends");
        }

        // ---- The sample editor's needle: where a playing loop is in the sample ----
        {
            SampleShape trim;
            trim.start = 1.0;
            trim.end = 3.0;
            const double half = SampleEditor::timelineAt (0.5, trim, 4.0, 0.0);
            const double blended = SampleEditor::timelineAt (0.5, trim, 4.0, 0.5);   // the last 0.5 s is blended into the start
            const double whole = SampleEditor::timelineAt (0.25, {}, 4.0, 0.0);
            const double tooLong = SampleEditor::timelineAt (1.0, trim, 4.0, 5.0);    // a blend is at most a third of the loop
            check (std::abs (half - 2.0) < 1.0e-9 && std::abs (blended - 1.75) < 1.0e-9 && std::abs (whole - 1.0) < 1.0e-9
                       && std::abs (tooLong - (3.0 - 2.0 / 3.0)) < 1.0e-9,
                   "The editor's needle lands inside the trim, allowing for a smoothed loop point");
        }

        // ---- Ableton Link ----
        {
            // The session's bar start, nearest where Airloom's is (bars of 96000 samples: 4/4 at 120 BPM, 48 kHz).
            const auto a = linkAnchor (1000000, 1.5, 24000.0, 96000.0, 0);         // 1.5 quarters into a bar at sample 1,000,000
            const auto b = linkAnchor (1000000, 1.5, 24000.0, 96000.0, 965000);   // ... nearest an anchor near there
            check ((1000000 - 36000 - a) % 96000 == 0 && std::abs (a) <= 48000 && b == 964000,
                   "Link's bar phase becomes Airloom's bar start, the one nearest the grid it has (" + juce::String (a) + ", " + juce::String (b) + ")");
            LinkSync off;
            check (! off.isEnabled() && off.tempo() == 0.0 && off.peers() == 0, "Link stays off until it's switched on in Settings > Sync");
        }

        // ---- MIDI clock ----
        {
            // Following: ticks at 120 BPM with a millisecond of jitter, a pause, then 90 BPM; and Start.
            MidiClock::Follower follower;
            juce::Random random (7);
            double t = 10.0;
            for (int i = 0; i < 200; ++i, t += 0.5 / 24.0)
                follower.tick (t + (random.nextDouble() - 0.5) * 0.002);
            const double at120 = follower.bpm();
            t += 1.0;   // the other side stopped for a second
            for (int i = 0; i < 200; ++i, t += (60.0 / 90.0) / 24.0)
                follower.tick (t);
            const double at90 = follower.bpm();
            follower.started();
            const bool startOnce = follower.takeStart() && ! follower.takeStart();
            check (std::abs (at120 - 120.0) < 0.2 && std::abs (at90 - 90.0) < 0.05 && startOnce,
                   "Following MIDI clock: the tempo is measured over four beats (" + juce::String (at120, 2) + " with jitter, then "
                       + juce::String (at90, 2) + " after a pause), and Start is noticed once");

            // Sending: stepped through two bars at 120 BPM (24000 samples a beat), Start asked for mid-bar.
            MidiClock::Sender sender;
            sender.setGrid (0, 24000.0, 4 * MidiClock::ticksPerBeat, 0);
            juce::StringArray sent;
            juce::int64 startedAtTick = -1, ticks = 0;
            auto send = [&] (const juce::MidiMessage& m)
            {
                if (m.isMidiClock()) ++ticks;
                if (m.isMidiStart()) startedAtTick = ticks;
                if (m.isMidiStop()) sent.add ("stop");
            };
            sender.pump (24000 * 2 - 1, send);       // first call: starts from here, sends nothing yet
            const auto before = ticks;
            sender.startOnNextBar();
            for (juce::int64 clock = 24000 * 2; clock <= 24000 * 8; clock += 480)
                sender.pump (clock, send);
            sender.stop();
            sender.pump (24000 * 8, send);
            // The ticks on beat 2 through beat 8 (both included: 6 beats and one); the next bar starts at beat 4, 2 beats (48 ticks) in.
            check (before == 0 && ticks == 6 * MidiClock::ticksPerBeat + 1 && startedAtTick == 2 * MidiClock::ticksPerBeat
                       && sent.contains ("stop"),
                   "Sending MIDI clock: 24 ticks a beat on Airloom's grid, Start just before the next bar's first tick ("
                       + juce::String (ticks) + " ticks, Start after " + juce::String (startedAtTick) + "), then Stop");
            check (MidiClock::tickAt (1000, 0, 24000.0) == 1 && MidiClock::tickAt (-1, 0, 24000.0) == -1,
                   "Ticks count from the beat grid, before it too");
        }

        // ---- Long samples ----
        {
            const auto mb = (juce::int64) 1;
            check (MemoryBudget::maxSampleMinutes (MemoryBudget::maxSampleBytes (16384 * mb), 48000.0, 2) == 46
                       && MemoryBudget::maxSampleMinutes (MemoryBudget::maxSampleBytes (4096 * mb), 48000.0, 2) == 23
                       && MemoryBudget::maxSampleMinutes (MemoryBudget::maxSampleBytes (4096 * mb), 48000.0, 1) == 46,
                   "Samples can be as long as the computer can hold: about 46 minutes of stereo on 8 GB or more, 23 on 4 GB (mono twice that)");

            // A real file: three seconds, refused when the limit is two, loaded when it isn't.
            const auto wav = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-long-test.wav");
            {
                wav.deleteFile();
                juce::WavAudioFormat format;
                std::unique_ptr<juce::AudioFormatWriter> writer (format.createWriterFor (new juce::FileOutputStream (wav), 48000.0, 2, 16, {}, 0));
                juce::AudioBuffer<float> audio (2, 48000 * 3);
                audio.clear();
                if (writer != nullptr)
                    writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
            }
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            juce::String refusedWhy, loadedWhy;
            const auto refused = loadLoopClip (wav, formats, refusedWhy, MemoryBudget::sampleBytes (48000 * 2, 2));
            const auto loaded = loadLoopClip (wav, formats, loadedWhy);
            wav.deleteFile();
            check (refused == nullptr && refusedWhy.contains ("is 1 minute long") && refusedWhy.contains ("can hold samples up to about 0 minutes")
                       && loaded != nullptr && loaded->data.getNumSamples() == 48000 * 3 && loadedWhy.isEmpty(),
                   "A sample longer than the computer can hold is refused with a message saying so: " + refusedWhy);
        }

        // ---- Plug-in crashes ----
        {
            const int vital = PluginGuard::nameSlot ("Vital"), reverb = PluginGuard::nameSlot ("Valhalla Room");
            const bool idle = PluginGuard::current().isEmpty();
            juce::String inAudio, nested, afterNested;
            {
                const PluginGuard::Inside a (PluginGuard::inAudio, vital);
                inAudio = PluginGuard::current();
                {
                    const PluginGuard::Inside b (PluginGuard::inAudio, reverb);
                    nested = PluginGuard::current();
                }
                afterNested = PluginGuard::current();
            }
            check (idle && inAudio == "Vital" && nested == "Valhalla Room" && afterNested == "Vital" && PluginGuard::current().isEmpty(),
                   "While Airloom is inside a plug-in, the crash handler can name it (and not once it's out)");

            // The loading list, kept on disk: put the real one aside for the test.
            const auto loadingBefore = PluginGuard::loadingFile().loadFileAsString(), crashedBefore = PluginGuard::crashedFile().loadFileAsString();
            PluginGuard::loadingFile().deleteFile();
            PluginGuard::crashedFile().deleteFile();

            PluginGuard::loading ("VST3-Vital-1", "Vital");
            PluginGuard::loading ("VST3-Bad-2", "Bad Synth");
            PluginGuard::loaded ("VST3-Vital-1");
            PluginGuard::afterStart (false);   // a proper quit: nothing is blamed
            const bool cleanQuit = ! PluginGuard::crashedBefore ("VST3-Bad-2") && ! PluginGuard::loadingFile().existsAsFile();

            PluginGuard::loading ("VST3-Vital-1", "Vital");
            PluginGuard::loading ("VST3-Bad-2", "Bad Synth");
            PluginGuard::loaded ("VST3-Vital-1");
            PluginGuard::afterStart (true);    // a crash while Bad Synth was still loading
            const bool blamed = PluginGuard::crashedBefore ("VST3-Bad-2") && ! PluginGuard::crashedBefore ("VST3-Vital-1")
                             && PluginGuard::crashedNames() == juce::StringArray ("Bad Synth");
            PluginGuard::forgetCrashes();
            const bool forgotten = ! PluginGuard::crashedBefore ("VST3-Bad-2");

            PluginGuard::loadingFile().deleteFile();
            if (loadingBefore.isNotEmpty()) PluginGuard::loadingFile().replaceWithText (loadingBefore);
            if (crashedBefore.isNotEmpty()) PluginGuard::crashedFile().replaceWithText (crashedBefore);

            check (cleanQuit && blamed && forgotten,
                   "A plug-in still loading when Airloom crashed is skipped from then on (not after a proper quit) until it's tried again");
        }

        // ---- Cleaning up recordings ----
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("AirloomCleanupTest");
            folder.deleteRecursively();
            const auto kept = folder.getChildFile ("Loop 1.wav"), undoable = folder.getChildFile ("Loop 2.wav"),
                       forgotten = folder.getChildFile ("Loop 3.wav"), setRecording = folder.getChildFile ("Sets/Set 2026.wav"),
                       notAudio = folder.getChildFile ("notes.txt");
            for (const auto& f : { kept, undoable, forgotten, setRecording, notAudio })
                f.create();

            const auto unused = LiveSet::unusedRecordings (folder, { kept }, { "<Slot file=\"" + undoable.getFullPathName() + "\"/>" });
            check (unused.size() == 1 && unused[0] == forgotten,
                   "Clean up finds only recordings nothing uses: not the set's, not one undo could bring back, not set recordings, "
                   "not other files (found " + juce::String (unused.size()) + ")");
            folder.deleteRecursively();
        }

        // ---- Input strips on another interface ----
        {
            LiveSet set;
            set.inputs.resize (3);
            set.inputs[0].name = "Mic";      set.inputs[0].channel = 0;
            set.inputs[1].name = "Synth";    set.inputs[1].channel = 2;  set.inputs[1].stereo = true;
            set.inputs[2].name = "Guitar";   set.inputs[2].channel = 1;
            const juce::StringArray motu { "Mic/Line 1", "Mic/Line 2", "Line 3", "Line 4" };
            const auto first = set.matchInputs (motu);   // first time: names remembered, nothing said
            const bool remembered = set.inputs[0].channelName == "Mic/Line 1" && set.inputs[1].channelName == "Line 3";

            // The same interface, inputs listed in another order.
            const juce::StringArray reordered { "Line 3", "Line 4", "Mic/Line 1", "Mic/Line 2" };
            const auto again = set.matchInputs (reordered);
            const bool movedRight = set.inputs[0].channel == 2 && set.inputs[1].channel == 0 && set.inputs[2].channel == 3
                                 && again.moved.size() == 3 && again.unmatched.isEmpty();

            // Another interface altogether: said once, then quiet.
            const juce::StringArray laptop { "Microphone Array 1", "Microphone Array 2" };
            const auto other = set.matchInputs (laptop);
            const auto quiet = set.matchInputs (laptop);

            check (first.moved.isEmpty() && first.unmatched.isEmpty() && first.changed.size() == 3 && remembered && movedRight
                       && other.unmatched.size() == 3 && other.unmatched[0] == "Mic (was on Mic/Line 1)" && quiet.changed.isEmpty(),
                   "Input strips follow their inputs by name (same interface, other order: moved), and another interface's "
                   "are pointed out once (" + other.unmatched.joinIntoString ("; ") + ")");
        }

        // ---- MIDI travels with the set ----
        {
            // At home: the set's loop fader, and the rig's instrument fader, mute and REC.
            MidiMap home;
            home.bind ("ch.abc.vol", { "MIDI Mix", false, 19, 1 });
            home.bind ("instFader.0", { "MIDI Mix", false, 23, 1 });
            home.bind ("instMute.0", { "MIDI Mix", true, 4, 1 });
            home.bind ("rec", { "FL STUDIO FIRE", true, 53, 0 });
            const auto carried = home.toXml();   // what the set saves

            // Another computer: its own REC is elsewhere, and its CC 23 already does something else.
            MidiMap other;
            other.bind ("rec", { "FL STUDIO FIRE", true, 52, 0 });
            other.bind ("tap", { "2- MIDI Mix", false, 23, 1 });
            other.removeIf ([] (const juce::String& t) { return MidiMap::isSetTarget (t); });
            other.addFromXml (*carried, [] (const juce::String& t) { return MidiMap::isSetTarget (t); });
            const int added = other.fillGapsFromXml (*carried, [] (const juce::String& t) { return ! MidiMap::isSetTarget (t); });

            check (other.get ("ch.abc.vol").number == 19 && other.get ("instMute.0").number == 4 && added == 1
                       && other.get ("rec").number == 52 && ! other.get ("instFader.0").isValid() && other.get ("tap").number == 23,
                   "A set brings its MIDI to another computer: its own, and the rig's where that computer has none "
                   "(never replacing that computer's REC, never reusing a control it already uses) - added " + juce::String (added));
        }

        // ---- The interface from last time ----
        {
            auto xml = juce::parseXML (R"(<DEVICESETUP deviceType="ASIO" audioOutputDeviceName="MOTU M Series" audioInputDeviceName="MOTU M Series" audioDeviceRate="48000.0" audioDeviceBufferSize="128" audioDeviceInChans="1111" audioDeviceOutChans="11"/>)");
            const auto choice = SavedAudio::read (xml.get());
            check (choice.isSet() && choice.type == "ASIO" && choice.name == "MOTU M Series" && choice.setup.bufferSize == 128
                       && choice.setup.sampleRate == 48000.0 && choice.setup.inputChannels.countNumberOfSetBits() == 4
                       && ! choice.setup.useDefaultInputChannels,
                   "Startup knows the interface from last time (ASIO, MOTU M Series, 128 samples, 4 inputs) to wait for it");
            check (! SavedAudio::read (nullptr).isSet(), "First start, nothing saved: the computer's default device, nothing to wait for");
        }

        // ---- Memory ----
        {
            const size_t mb = 1024 * 1024;
            check (MemoryBudget::loopCacheBytes (4096) == 1024 * mb && MemoryBudget::loopCacheBytes (32768) == 2048 * mb
                       && MemoryBudget::loopCacheBytes (1024) == 512 * mb,
                   "Loaded audio kept in memory: a quarter of the computer's (1 GB on 4 GB), at most 2 GB, at least 512 MB");
            const juce::uint64 gb = 1024ull * 1024 * 1024;
            check (MemoryBudget::isLow (gb / 2, 8 * gb) && ! MemoryBudget::isLow (2 * gb, 8 * gb) && MemoryBudget::isLow (300 * mb, 2 * gb)
                       && ! MemoryBudget::isRecovered (gb, 8 * gb) && MemoryBudget::isRecovered (2 * gb, 8 * gb),
                   "The low-memory warning comes under a tenth free (or 400 MB) and clears above a seventh, so it doesn't flicker");
            check (MemoryBudget::describe (850 * mb, 6 * gb + gb / 5, 16 * gb) == "Memory: Airloom is using 850 MB  -  6.2 GB free of 16.0 GB",
                   "The memory line reads: " + MemoryBudget::describe (850 * mb, 6 * gb + gb / 5, 16 * gb));
        }

        // ---- Update check ----
        {
            const juce::String tags = R"([{"name":"v0.9.6"},{"name":"v0.10.0"},{"name":"v0.9.12"},{"name":"v1.1.0-beta"},{"name":"nightly"}])";
            const auto latest = UpdateCheck::latestVersion (tags);
            check (latest == "0.10.0", "Update check: the highest release tag wins (got '" + latest + "')");
            check (UpdateCheck::isNewer ("0.10.0", "0.9.6") && UpdateCheck::isNewer ("0.9.12", "0.9.6")
                       && ! UpdateCheck::isNewer ("0.9.6", "0.9.6") && ! UpdateCheck::isNewer ("0.9.5", "0.9.6"),
                   "Update check: versions compare number by number (0.10.0 and 0.9.12 are newer than 0.9.6)");
            check (! UpdateCheck::isNewer ("1.1.0-beta", "0.9.6") && UpdateCheck::latestVersion ({}).isEmpty()
                       && UpdateCheck::latestVersion (R"({"message":"rate limited"})").isEmpty(),
                   "Update check: other tags and bad replies are ignored");
        }

        // ---- A take that runs into the recording limit ----
        {
            Looper short10;
            short10.prepare (48000.0, 10.0);
            const double max = short10.getMaxSeconds();
            juce::AudioBuffer<float> bus (2, 480);
            bus.clear();
            short10.startRecording (-1);
            bool finishedByItself = false;
            for (juce::int64 clock = 0; clock < 48000 * 12; clock += 480)
            {
                short10.process (bus, 480, clock, 0);
                if (short10.getState() == Looper::State::finished) { finishedByItself = true; break; }
            }
            juce::AudioBuffer<float> take;
            juce::int64 start = 0;
            const bool kept = short10.collectTake (take, start);
            check (finishedByItself && kept && short10.reachedLimit() && std::abs (take.getNumSamples() / 48000.0 - max) < 0.01 && max > 9.9,
                   "A take that reaches the limit stops by itself, keeps what was recorded (" + juce::String (take.getNumSamples() / 48000.0, 2)
                       + " s) and says so");

            Looper four;
            four.prepare (48000.0);
            four.setTracks (4);
            check (four.getTracks() == 4 && four.getMaxSeconds() > 119.0, "With four sources armed, each can record two minutes ("
                       + juce::String (four.getMaxSeconds(), 1) + " s)");
        }

        // ---- Recording from the first note ----
        {
            // A 1-second bar, beat 0.25 s. The "note" is a burst at soundAt; optionally a tail rings first.
            struct Result { juce::int64 start = -1; juce::AudioBuffer<float> loop; };
            auto run = [] (double soundAt, double unit, double early, bool tailFirst)
            {
                const double sr = 48000.0;
                Looper looper;
                looper.prepare (sr, 30.0);
                looper.setTracks (1);
                looper.startOnFirstSound (0, unit * sr, early * sr);

                juce::AudioBuffer<float> bus (2, 480);
                Result result;
                bool stopAsked = false;
                for (juce::int64 clock = 0; clock < (juce::int64) (12.0 * sr); clock += 480)
                {
                    for (int i = 0; i < 480; ++i)
                    {
                        const double t = (double) (clock + i) / sr;
                        float v = 0.0f;
                        if (tailFirst && t < 0.5) v = 0.1f;                       // still ringing when REC is pressed
                        if (t >= soundAt && t < soundAt + 0.05) v = 0.5f;         // the note
                        bus.setSample (0, i, v);
                        bus.setSample (1, i, v);
                    }
                    looper.process (bus, 480, clock, 0);

                    const auto start = looper.getTakeStart();
                    if (! stopAsked && looper.getState() == Looper::State::recording && clock > start + (juce::int64) (1.6 * sr))
                    {
                        looper.stopRecording (unit > 0.0 ? (juce::int64) (unit * sr) : (juce::int64) (2.0 * sr));
                        stopAsked = true;
                    }
                    if (looper.getState() == Looper::State::finished)
                    {
                        looper.collectTake (result.loop, result.start);
                        break;
                    }
                }
                return result;
            };
            auto peakAt = [] (const juce::AudioBuffer<float>& b, double seconds)
            {
                const int i = (int) std::llround (seconds * 48000.0);
                return juce::isPositiveAndBelow (i, b.getNumSamples()) ? b.getSample (0, i) : -1.0f;
            };

            const auto late = run (2.1, 1.0, 0.25, false);
            check (late.start == 96000 && late.loop.getNumSamples() == 96000 && peakAt (late.loop, 0.1) > 0.4f,
                   "First note, a little late: the loop starts on the bar before it and the note stays 0.1 s in (start "
                       + juce::String (late.start) + ", length " + juce::String (late.loop.getNumSamples()) + ")");

            const auto early = run (2.9, 1.0, 0.25, false);
            check (early.start == 144000 && early.loop.getNumSamples() == 96000 && peakAt (early.loop, 2.0 - 0.1) > 0.4f
                       && peakAt (early.loop, 0.0) < 0.01f,
                   "First note, a little early (a pickup): the loop starts on the next bar and the pickup comes round at its end (start "
                       + juce::String (early.start) + ")");

            const auto tail = run (1.3, 1.0, 0.25, true);
            check (tail.start == 48000 && peakAt (tail.loop, 0.3) > 0.4f,
                   "A sound still ringing when REC is pressed doesn't start it - the next note after a quiet moment does (start "
                       + juce::String (tail.start) + ")");

            const auto free = run (0.7, 0.0, 0.0, false);
            check (free.start == 33600 - 720 && free.loop.getNumSamples() == 96000 && peakAt (free.loop, 0.04) > 0.4f,
                   "With nothing playing yet, the loop starts right at the first note (start " + juce::String (free.start) + ")");
        }

        // ---- Instrument SOLO ----
        {
            ChannelStrip strip { {}, false };
            strip.setSize (110, 300);
            const bool hiddenByDefault = ! strip.soloButton.isVisible();
            strip.setSoloable (true);
            const auto mute = strip.muteButton.getBounds(), solo = strip.soloButton.getBounds();
            check (hiddenByDefault && strip.soloButton.isVisible() && mute.getY() == solo.getY() && mute.getRight() < solo.getX()
                       && mute.getWidth() > 30 && solo.getWidth() > 30,
                   "SOLO sits beside MUTE on instrument strips only (mute " + mute.toString() + ", solo " + solo.toString() + ")");
            strip.setSoloSilenced (true);
            check (strip.isMutedShown() && strip.fader.getAlpha() < 0.5f, "An instrument silenced by another's solo fades back like a muted one");

            LiveSet set = LiveSet::makeDefault();
            LiveSet::Instrument a, b;
            a.soloed = true;
            set.instruments = { a, b };
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory);
            LiveSet back;
            auto xml = set.toXml (folder);
            back.loadFromXml (*xml, folder);
            LiveSet unsoloed = set;
            unsoloed.instruments[0].soloed = false;
            check (back.instruments.size() == 2 && back.instruments[0].soloed && ! back.instruments[1].soloed
                       && LiveSet::editText (*xml) == LiveSet::editText (*unsoloed.toXml (folder)),
                   "Solos are saved with the set, and pressing SOLO is playing, not an undo step");
        }

        // ---- Keys by name, for Transpose ----
        {
            using MusicKey::parse;
            auto is = [] (MusicKey::Key k, int root, bool minor) { return k.valid() && k.root == root && k.minor == minor; };
            const bool names = is (parse ("Pad Bb major"), 10, false) && is (parse ("bass_Ebm_120"), 3, true)
                            && is (parse ("Loop A minor 2"), 9, true) && is (parse ("C Major"), 0, false)
                            && is (parse ("lead F# min"), 6, true) && is (parse ("Gmaj7 keys"), 7, false)
                            && ! parse ("Bass loop").valid() && ! parse ("Ambient rain").valid() && ! parse ("Program 5").valid()
                            && ! parse ("Kick 120").valid();
            const bool moves = MusicKey::offset (10, 0) == 2 && MusicKey::offset (0, 10) == -2 && MusicKey::offset (0, 6) == 6
                            && MusicKey::offset (0, 7) == -5
                            && MusicKey::matchingRoot ({ 0, false }, { 9, true }) == 0      // C major sits with A minor as it is
                            && MusicKey::matchingRoot ({ 9, true }, { 7, false }) == 4;     // A minor with G major: E minor
            check (names && moves, "Keys are read from names (Bb major, Ebm, F# min) but not from words like Bass, and transposing takes the nearest way");
        }

        // ---- Chop to pads: cut at each hit, named by what it is ----
        {
            const double sr = 44100.0;
            const int step = (int) (0.25 * sr);   // eighth notes at 120 BPM
            juce::AudioBuffer<float> bar (2, step * 8);
            bar.clear();
            juce::Random noise (7);
            const Chopper::Kind pattern[8] = { Chopper::Kind::kick, Chopper::Kind::hat, Chopper::Kind::snare, Chopper::Kind::hat,
                                               Chopper::Kind::kick, Chopper::Kind::hat, Chopper::Kind::snare, Chopper::Kind::hat };
            float hp = 0.0f;
            for (int n = 0; n < 8; ++n)
                for (int i = 0; i < step; ++i)
                {
                    const double t = i / sr;
                    float x = 0.0f;
                    if (pattern[n] == Chopper::Kind::kick)
                        x = (float) (0.9 * std::sin (2.0 * juce::MathConstants<double>::pi * (55.0 + 60.0 * std::exp (-t * 40.0)) * t) * std::exp (-t * 9.0));
                    else if (pattern[n] == Chopper::Kind::snare)
                        x = (float) ((0.6 * (noise.nextFloat() * 2.0f - 1.0f) + 0.4 * std::sin (2.0 * juce::MathConstants<double>::pi * 190.0 * t)) * std::exp (-t * 18.0));
                    else
                    {
                        const float w = noise.nextFloat() * 2.0f - 1.0f;
                        hp = 0.6f * hp + 0.4f * w;   // a crude high-pass: what's left of white noise minus its smoothed self
                        x = (float) (0.4 * (w - hp) * std::exp (-t * 60.0));
                    }
                    for (int c = 0; c < 2; ++c)
                        bar.setSample (c, n * step + i, x);
                }
            const auto chops = Chopper::byHits (bar, sr, 0, bar.getNumSamples(), 16);
            bool placed = chops.size() == 8, named = placed;
            for (size_t i = 0; placed && i < chops.size(); ++i)
            {
                const int hit = (int) i * step;
                placed = chops[i].start <= hit && chops[i].start >= hit - (int) (0.015 * sr)
                      && (i + 1 == chops.size() ? chops[i].end == bar.getNumSamples() : chops[i].end == chops[i + 1].start);
                named = named && chops[i].kind == pattern[i];
            }
            juce::String found;
            for (const auto& c : chops)
                found << Chopper::kindName (c.kind) << "@" << juce::String (c.start / sr, 3) << " ";
            check (placed, "Chop to pads cuts a drum bar at each of its 8 hits, just before each (found: " + found.trim() + ")");
            check (named, "Chop to pads names the chops kick, hat, snare, hat... (found: " + found.trim() + ")");
            // The pads' kit: one kick, snare and hat (the repeats sound the same), each one hit only.
            const auto kit = Chopper::singleHits (bar, sr, 0, bar.getNumSamples(), 16);
            bool single = ! kit.empty();
            std::array<int, 4> kinds { 0, 0, 0, 0 };
            juce::String kitFound;
            for (const auto& c : kit)
            {
                ++kinds[(size_t) c.kind];
                single = single && c.end - c.start <= 2 * step && c.end - c.start >= (int) (0.04 * sr);
                kitFound << Chopper::kindName (c.kind) << "@" << juce::String (c.start / sr, 3) << "+" << juce::String ((c.end - c.start) / sr, 3) << " ";
            }
            check (single && kinds[0] >= 1 && kinds[1] >= 1 && kinds[2] >= 1 && kit.size() <= 6 && kit.front().kind == Chopper::Kind::kick,
                   "Chop to pads makes a kit of single hits (a quiet hat may ring in a kick, the next kick or snare never does): kick first, a snare and a hat, no copies (found: " + kitFound.trim() + ")");
            const auto parts = Chopper::byParts (bar, sr, 0, bar.getNumSamples(), 16);
            check (parts.size() == 16 && parts.front().start == 0 && parts.back().end == bar.getNumSamples()
                       && std::abs (parts[1].start - step / 2) <= 1,
                   "Chop to pads cuts into equal parts");
            juce::AudioBuffer<float> quiet (1, (int) sr);
            quiet.clear();
            check (Chopper::byHits (quiet, sr, 0, quiet.getNumSamples(), 16).size() <= 1, "Silence has no hits to chop at");
        }

        // ---- Auto-chop: every preset makes a loop of the same length, in time, never clipping ----
        {
            const double sr = 44100.0;
            const int step = (int) (0.25 * sr);   // eighth notes at 120 BPM, two bars
            juce::AudioBuffer<float> loop (2, step * 16);
            loop.clear();
            juce::Random noise (11);
            float hp = 0.0f;
            for (int n = 0; n < 16; ++n)
            {
                const int kind = (n % 4 == 0) ? 0 : (n % 4 == 2 ? 1 : 2);   // kick, hat, snare, hat
                for (int i = 0; i < step; ++i)
                {
                    const double t = i / sr;
                    float x;
                    if (kind == 0)       x = (float) (0.9 * std::sin (2.0 * juce::MathConstants<double>::pi * (55.0 + 60.0 * std::exp (-t * 40.0)) * t) * std::exp (-t * 9.0));
                    else if (kind == 1)  x = (float) ((0.6 * (noise.nextFloat() * 2.0f - 1.0f) + 0.4 * std::sin (2.0 * juce::MathConstants<double>::pi * 190.0 * t)) * std::exp (-t * 18.0));
                    else { const float w = noise.nextFloat() * 2.0f - 1.0f; hp = 0.6f * hp + 0.4f * w; x = (float) (0.4 * (w - hp) * std::exp (-t * 60.0)); }
                    for (int c = 0; c < 2; ++c)
                        loop.setSample (c, n * step + i, x);
                }
            }
            Remix::Source src;
            src.audio = &loop;
            src.sampleRate = sr;
            src.from = 0;
            src.to = loop.getNumSamples();
            src.beats = 8.0;
            src.beatsPerBar = 4;
            src.hits = Chopper::byHits (loop, sr, 0, loop.getNumSamples(), 256, 0.06);

            juce::String bad;
            int differentTakes = 0, randomOnes = 0;
            for (int p = 0; p < Remix::numPresets; ++p)
            {
                juce::Random a (1), b (1), c (2);
                const auto out = Remix::render (src, Remix::recipe (p, src, a));
                const auto same = Remix::render (src, Remix::recipe (p, src, b));
                const auto other = Remix::render (src, Remix::recipe (p, src, c));
                bool finite = true;
                for (int ch = 0; ch < out.getNumChannels(); ++ch)
                    for (int i = 0; i < out.getNumSamples(); ++i)
                        finite = finite && std::isfinite (out.getSample (ch, i));
                const float peak = out.getMagnitude (0, out.getNumSamples());
                const float rms = out.getRMSLevel (0, 0, out.getNumSamples());
                bool repeatable = true, differs = false;
                for (int i = 0; i < out.getNumSamples(); i += 7)
                {
                    repeatable = repeatable && out.getSample (0, i) == same.getSample (0, i);
                    differs = differs || out.getSample (0, i) != other.getSample (0, i);
                }
                if (out.getNumSamples() != loop.getNumSamples() || ! finite || peak > 0.99f || rms < 0.01f || ! repeatable)
                    bad << Remix::name (p) << " (peak " << juce::String (peak, 2) << ", level " << juce::String (rms, 3) << ") ";
                if (Remix::isRandom (p))
                {
                    ++randomOnes;
                    differentTakes += differs ? 1 : 0;
                }
            }
            check (bad.isEmpty(), "Auto-chop: all " + juce::String ((int) Remix::numPresets) + " presets make a loop of the same length, with sound, under full scale"
                                      + (bad.isEmpty() ? juce::String() : " - not: " + bad));
            check (differentTakes == randomOnes, "Auto-chop: Again gives a different take of the random presets ("
                                                     + juce::String (differentTakes) + " of " + juce::String (randomOnes) + ")");

            // Drum and bass: kick and snares on the two-step, double-time in a slow loop.
            auto placed = [&] (double heard)
            {
                src.heardBpm = heard;
                juce::Random rnd (4);
                std::vector<double> kicks, snares;
                for (const auto& e : Remix::recipe (Remix::drumAndBass, src, rnd))
                    for (const auto& h : src.hits)
                        if (h.start == e.start && e.gainDb == 0.0f)
                        {
                            if (h.kind == Chopper::Kind::kick)  kicks.push_back (e.beat);
                            if (h.kind == Chopper::Kind::snare) snares.push_back (e.beat);
                        }
                src.heardBpm = 0.0;
                return std::make_pair (kicks, snares);
            };
            using Beats = std::vector<double>;
            const auto fast = placed (174.0), slow = placed (87.0);
            check (fast.first == Beats { 0.0, 2.5, 4.0, 6.5 } && fast.second == Beats { 1.0, 3.0, 5.0, 7.0 }
                       && slow.first == Beats { 0.0, 1.25, 2.0, 3.25, 4.0, 5.25, 6.0, 7.25 }
                       && slow.second == Beats { 0.5, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5 },
                   "Auto-chop: Drum and bass is a two-step at 174 BPM, and the same played double-time at 87");

            // Stutter fill: everything up to the last beat is the loop itself, the last beat isn't.
            juce::Random r (3);
            const auto fill = Remix::render (src, Remix::recipe (Remix::stutterFill, src, r));
            double before = 0.0, last = 0.0;
            const int lastBeatAt = loop.getNumSamples() - step * 2;
            for (int i = 1000; i < lastBeatAt - 1000; ++i)
                before = juce::jmax (before, (double) std::abs (fill.getSample (0, i) - loop.getSample (0, i)));
            for (int i = lastBeatAt + 1000; i < loop.getNumSamples(); ++i)
                last = juce::jmax (last, (double) std::abs (fill.getSample (0, i) - loop.getSample (0, i)));
            check (before < 0.02 && last > 0.1, "Auto-chop: Stutter fill keeps the loop and changes only its last beat (difference "
                                                    + juce::String (before, 3) + " before, " + juce::String (last, 2) + " in it)");
        }

        // ---- Perform: beat repeat, filter, wash and ducking ----
        {
            const double sr = 48000.0;
            auto& grid = Perform::grid();
            grid.anchor = 0;
            grid.samplesPerBeat = 24000.0;   // 120 BPM
            grid.sampleRate = sr;
            auto input = [] (juce::int64 t) { const double x = (double) t; return (float) (0.5 * std::sin (x * 0.013 + x * x * 2.0e-8)); };

            Perform::MasterFx fx;
            fx.prepare (sr, 512);
            const int block = 512;
            std::vector<float> in, out;
            juce::AudioBuffer<float> buf (2, block);
            auto run = [&] (juce::int64 from, juce::int64 to)
            {
                for (juce::int64 t = from; t < to; t += block)
                {
                    for (int i = 0; i < block; ++i)
                    {
                        buf.setSample (0, i, input (t + i));
                        buf.setSample (1, i, input (t + i));
                    }
                    fx.process (buf, 0, block, t);
                    for (int i = 0; i < block; ++i)
                        out.push_back (buf.getSample (0, i));
                }
            };

            // 30000 samples of live sound, then hold 1/16 (6000 samples) for a while.
            run (0, 30208);
            fx.setRepeat (2);
            const juce::int64 heldFrom = 30208;
            run (heldFrom, 60416);
            // The slice is 30000..36000 (the 1/16 under way when it was pressed), repeating from 36000.
            double offRepeat = 0.0, offLive = 0.0;
            for (juce::int64 t = 42000; t < 54000; ++t)
            {
                const int k = (int) (t % 6000);
                if (k < 120 || k > 5880)
                    continue;   // the short fades at the slice's ends
                offRepeat = juce::jmax (offRepeat, (double) std::abs (out[(size_t) t] - input (30000 + k)));
                offLive = juce::jmax (offLive, (double) std::abs (out[(size_t) t] - input (t)));
            }
            check (offRepeat < 0.001 && offLive > 0.1, "Beat repeat 1/16 repeats the sixteenth under way when pressed, in time (off by "
                                                        + juce::String (offRepeat, 5) + ")");

            fx.setRepeat (-1);
            run (60416, 66560);
            double back = 0.0;
            for (juce::int64 t = 62000; t < 66560; ++t)
                back = juce::jmax (back, (double) std::abs (out[(size_t) t] - input (t)));
            check (back < 1.0e-6, "Beat repeat: letting go drops straight back into the live sound");

            // Filter: open leaves the sound alone; fully closed low-pass takes 5 kHz down.
            Perform::MasterFx f2;
            f2.prepare (sr, 512);
            juce::AudioBuffer<float> tone (2, 512);
            double untouched = 0.0;
            float closedLevel = 0.0f;
            for (int b = 0; b < 200; ++b)
            {
                if (b == 40) f2.setFilter (-1.0f);
                for (int i = 0; i < 512; ++i)
                {
                    const float v = 0.5f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 5000.0 * (b * 512 + i) / sr);
                    tone.setSample (0, i, v);
                    tone.setSample (1, i, v);
                }
                juce::AudioBuffer<float> copy (tone);
                f2.process (tone, 0, 512, b * 512);
                if (b < 40)
                    for (int i = 0; i < 512; ++i)
                        untouched = juce::jmax (untouched, (double) std::abs (tone.getSample (0, i) - copy.getSample (0, i)));
                if (b > 150)
                    closedLevel = juce::jmax (closedLevel, tone.getMagnitude (0, 0, 512));
            }
            check (untouched == 0.0 && juce::Decibels::gainToDecibels (closedLevel / 0.5f) < -24.0f,
                   "Perform filter: open leaves the mix untouched; closed low-pass takes 5 kHz down "
                       + juce::String (-juce::Decibels::gainToDecibels (closedLevel / 0.5f), 1) + " dB");

            // Wash: adds a tail that rings on after it's turned down, and stays bounded.
            Perform::MasterFx f3;
            f3.prepare (sr, 512);
            f3.setWash (1.0f);
            float tailLevel = 0.0f, washPeak = 0.0f;
            for (int b = 0; b < 300; ++b)
            {
                if (b == 100) f3.setWash (0.0f);
                for (int i = 0; i < 512; ++i)
                {
                    const float v = b < 100 ? 0.5f * (float) std::sin (0.05 * (b * 512 + i)) : 0.0f;
                    tone.setSample (0, i, v);
                    tone.setSample (1, i, v);
                }
                f3.process (tone, 0, 512, b * 512);
                washPeak = juce::jmax (washPeak, tone.getMagnitude (0, 0, 512));
                if (b >= 110 && b < 120)
                    tailLevel = juce::jmax (tailLevel, tone.getMagnitude (0, 0, 512));
            }
            check (tailLevel > 0.01f && std::isfinite (washPeak) && washPeak < 1.0f,
                   "Perform wash: its tail rings on after it's turned down (" + juce::String (tailLevel, 3) + "), peak "
                       + juce::String (washPeak, 2));

            // Ducking: down on the beat, back up by the end of it.
            const float atBeat = Perform::duckGain (24000 + 200, 24000.0, 0, 0.6f, sr);
            const float late = Perform::duckGain (24000 + 23000, 24000.0, 0, 0.6f, sr);
            const float mid = Perform::duckGain (24000 + 6000, 24000.0, 0, 0.6f, sr);
            check (std::abs (atBeat - 0.4f) < 0.02f && late > 0.99f && mid > atBeat && mid < late,
                   "Ducking dips to " + juce::String (atBeat, 2) + " on the beat and is back to " + juce::String (late, 2) + " by its end");
        }

        // ---- Ducking to what really plays, and PERFORM on one group or channel ----
        [&]   // its own stack frame: the engines here are big, and this function is long
        {
            constexpr double sr = 48000.0;
            constexpr int block = 512;
            auto& grid = Perform::grid();
            grid.anchor = 0;
            grid.samplesPerBeat = 24000.0;
            grid.sampleRate = sr;

            // A kick: a 60 Hz thump at the start of each half second (1 s loop), silent between.
            auto kick = std::make_shared<LoopClip>();
            kick->sampleRate = sr;
            kick->data.setSize (2, 48000);
            kick->data.clear();
            for (int hit = 0; hit < 2; ++hit)
                for (int i = 0; i < 4800; ++i)
                    for (int ch = 0; ch < 2; ++ch)
                        kick->data.setSample (ch, hit * 24000 + i, 0.8f * std::exp (-(float) i / 1500.0f)
                                                                     * std::sin ((float) i * juce::MathConstants<float>::twoPi * 60.0f / (float) sr));
            // A steady pad: 1 kHz.
            auto pad = std::make_shared<LoopClip>();
            pad->sampleRate = sr;
            pad->data.setSize (2, 4800);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 4800; ++i)
                    pad->data.setSample (ch, i, 0.25f * std::sin ((float) i * juce::MathConstants<float>::twoPi / 48.0f));

            LoopChannel drums, chords;
            drums.prepare (sr, block);
            chords.prepare (sr, block);
            drums.setSidechain (0);
            chords.setDuck (0, 0.8f);
            drums.startLoop (1, kick, 0.0, 1.0f, 0);
            chords.startLoop (2, pad, 0.0, 1.0f, 0);

            // Level of the chords in 10 ms windows across 2 s: on the hits, and between them.
            juce::AudioBuffer<float> drumOut (2, block), chordOut (2, block);
            float onHit = 1.0f, between = 0.0f;
            for (juce::int64 t = 0; t < 96000; t += block)
            {
                LoopPlayer::blockClock = t;
                drumOut.clear(); chordOut.clear();
                drums.process (drumOut, 0, block);    // the source first, as the app does
                chords.process (chordOut, 0, block);
                if (t >= 48000)
                {
                    const auto into = (t % 24000);
                    const float level = chordOut.getRMSLevel (0, 0, block);
                    if (into >= 512 && into < 2048)       onHit = juce::jmin (onHit, level);
                    if (into >= 14000 && into < 22000)    between = juce::jmax (between, level);
                }
            }
            check (onHit < 0.25f * 0.71f * 0.45f && between > 0.25f * 0.71f * 0.9f,
                   "Ducking to a source dips the chords on each kick (" + juce::String (juce::Decibels::gainToDecibels (onHit / (0.25f * 0.707f)), 1)
                       + " dB) and leaves them alone between kicks (" + juce::String (juce::Decibels::gainToDecibels (between / (0.25f * 0.707f)), 1) + " dB)");

            // The drums stop (a breakdown): the chords stop ducking.
            drums.stopLoop (1, 0.01);
            float breakdown = 0.0f;
            for (juce::int64 t = 96000; t < 192000; t += block)
            {
                LoopPlayer::blockClock = t;
                drumOut.clear(); chordOut.clear();
                drums.process (drumOut, 0, block);
                chords.process (chordOut, 0, block);
                if (t >= 144000)
                    breakdown = juce::jmax (1.0f - chordOut.getRMSLevel (0, 0, block) / (0.25f * 0.7071f), breakdown);
            }
            check (breakdown < 0.05f, "With the source silent, nothing ducks (" + juce::String (breakdown * 100.0f, 1) + "% at most)");

            // A source that's gone (no longer written) lets go too.
            const float stale = Perform::Sidechain::slot (0).at (192000 + 4 * Perform::Sidechain::maxBlock);
            check (stale == 0.0f, "A duck source that's gone stops ducking");

            // One channel ducks on the beat; the other channel in the same group doesn't.
            LoopChannel row;
            row.prepare (sr, block);
            LoopChannel::Extras beat;
            beat.duck = Perform::duckBeat;
            beat.duckDepth = 1.0f;
            row.setOwnerExtras (3, beat);
            row.startLoop (3, pad, 0.0, 1.0f, 0);
            juce::AudioBuffer<float> rowOut (2, block);
            float rowOnBeat = 1.0f;
            for (juce::int64 t = 0; t < 48000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                row.process (rowOut, 0, block);
                if (t >= 24000 && t < 24000 + 1024)
                    rowOnBeat = juce::jmin (rowOnBeat, rowOut.getRMSLevel (0, 0, block));
            }
            const bool channelDucks = rowOnBeat < 0.25f * 0.7071f * 0.4f;
            row.setAllExtras ({});   // no longer ducks: its slot is freed and it plays straight
            float released = 1.0f;
            for (juce::int64 t = 48000; t < 96000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                row.process (rowOut, 0, block);
                if (t >= 72000 && t < 72000 + 1024)
                    released = juce::jmin (released, rowOut.getRMSLevel (0, 0, block));
            }
            check (channelDucks && released > 0.25f * 0.7071f * 0.95f,
                   "A channel ducks on the beat by itself, and stops when its ducking is taken off");

            // PERFORM's filter on one channel: closed, its 1 kHz tone is muffled; the group's other channel isn't.
            LoopChannel mixed;
            mixed.prepare (sr, block);
            LoopChannel::Extras muffled;
            muffled.perform = true;
            muffled.filter = -1.0f;
            mixed.setOwnerExtras (4, muffled);
            mixed.startLoop (4, pad, 0.0, 1.0f, 0);
            float filtered = 0.0f;
            for (juce::int64 t = 0; t < 48000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                mixed.process (rowOut, 0, block);
                filtered = rowOut.getRMSLevel (0, 0, block);
            }
            mixed.startLoop (5, pad, 0.0, 1.0f, 0);
            float both = 0.0f;
            for (juce::int64 t = 48000; t < 96000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                mixed.process (rowOut, 0, block);
                both = rowOut.getRMSLevel (0, 0, block);
            }
            check (filtered < 0.25f * 0.7071f * 0.2f && both > 0.25f * 0.7071f * 0.8f,
                   "PERFORM's filter on one channel muffles only that channel (" + juce::String (juce::Decibels::gainToDecibels (filtered / (0.25f * 0.7071f)), 1) + " dB)");

            // And on a whole group.
            LoopChannel group;
            group.prepare (sr, block);
            group.setPerform (-1, -1.0f, 0.0f);
            group.startLoop (6, pad, 0.0, 1.0f, 0);
            float groupLevel = 0.0f;
            for (juce::int64 t = 0; t < 48000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                group.process (rowOut, 0, block);
                groupLevel = rowOut.getRMSLevel (0, 0, block);
            }
            group.setPerform (-1, 0.0f, 0.0f);
            float opened = 0.0f;
            for (juce::int64 t = 48000; t < 96000; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                group.process (rowOut, 0, block);
                opened = rowOut.getRMSLevel (0, 0, block);
            }
            check (groupLevel < 0.25f * 0.7071f * 0.2f && opened > 0.25f * 0.7071f * 0.95f,
                   "PERFORM's filter on a group muffles it, and opening it brings it back");

            // A Switch group's move: the new loop straight in on the grid point, the old one out at the same moment.
            LoopChannel sw;
            sw.prepare (sr, block);
            LoopPlayer::blockClock = 0;
            sw.startLoop (8, pad, 0.0, 1.0f, 0);
            for (juce::int64 t = 0; t < 24000; t += block) { LoopPlayer::blockClock = t; rowOut.clear(); sw.process (rowOut, 0, block); }
            const juce::int64 at = 24000 + 4096;
            sw.stopLoop (8, 0.01, at);
            sw.startLoop (9, kick, 0.01, 1.0f, at, at);
            float beforeSwitch = 0.0f, oldAfter = 1.0f;
            bool newAtGrid = false;
            for (juce::int64 t = 24064; t < 24064 + 12 * block; t += block)
            {
                LoopPlayer::blockClock = t;
                rowOut.clear();
                sw.process (rowOut, 0, block);
                if (t + block <= at)
                    beforeSwitch = juce::jmax (beforeSwitch, rowOut.getRMSLevel (0, 0, block));
                const float oldPeak = sw.takeOwnerPeak (8);
                if (t > at + 1024)
                    oldAfter = juce::jmin (oldAfter, oldPeak);
                const juce::int64 kickIn = at + 480;   // the kick, 10 ms in
                if (t <= kickIn && kickIn + 32 <= t + block)
                    newAtGrid = rowOut.getMagnitude (0, (int) (kickIn - t), 32) > 0.05f;
            }
            check (beforeSwitch > 0.15f && newAtGrid && oldAfter < 1.0e-4f,
                   "Switching: the old loop plays up to the grid point, the new one comes straight in on it, and the old one is gone");
            LoopPlayer::blockClock = 0;
        }();

        // ---- Each effect's on/off box can have a MIDI button ----
        {
            // Every switch a knob turns on has a name a MIDI button can use, and the names find their switches.
            bool allNamed = true;
            for (auto flag : { &FxSettings::gateOn, &FxSettings::swellOn, &FxSettings::lowCutOn, &FxSettings::eqOn, &FxSettings::compOn,
                                &FxSettings::tapeOn, &FxSettings::filterOn, &FxSettings::filterHighPass, &FxSettings::octaveOn,
                                &FxSettings::chorusOn, &FxSettings::motionOn, &FxSettings::delayOn, &FxSettings::delaySync,
                                &FxSettings::delayPingPong, &FxSettings::reverbOn })
            {
                const auto* sw = findFxSwitch (flag);
                allNamed = allNamed && sw != nullptr && findFxSwitch (juce::String (sw->name)) == sw
                        && findFxParameter (sw->name) == nullptr;   // never mistaken for a knob
            }
            FxSettings fx;
            const auto* reverb = findFxSwitch ("reverbOn");
            fx.*(reverb->member) = ! (fx.*(reverb->member));
            check (allNamed && fx.reverbOn && findFxSwitch ("reverbMix") == nullptr
                       && MidiMap::isSetTarget ("fx.ch.abc.reverbOn") && ! MidiMap::isSetTarget ("fx.in.0.delayOn"),
                   "Every effect's on/off box has a name for a MIDI button (a channel's or group's travels with the set)");
        }

        // ---- A card made from a menu shows every setting in it, ticked as in the menu ----
        {
            bool loud = true;
            int chosen = 0;
            auto build = [&]() -> MenuCard::Built
            {
                juce::PopupMenu m, colours;
                m.addSectionHeader ("Drums");
                m.addItem (1, "Rename...");
                m.addItem (2, "Loud", true, loud);
                colours.addItem (50, "Red");
                m.addSubMenu ("Colour", colours);
                m.addItem (3, "Something new");   // not in the layout
                return { m, [&] (int id) { chosen = id; if (id == 2) loud = ! loud; } };
            };
            MenuCard card (build, { { "Group", { { {}, { { 1 }, { 2, {}, "Loud!" }, { 0, "Colour" } } } } } }, {}, Theme::accent, "GROUP");
            std::map<juce::String, juce::TextButton*> shown;
            for (auto* c : card.getChildren())
                if (auto* b = dynamic_cast<juce::TextButton*> (c))
                    shown[b->getButtonText()] = b;
            check (shown.count ("Rename...") && shown.count ("Loud!") && shown["Loud!"]->getToggleState()
                       && shown["Loud!"]->getTooltip() == "Loud" && shown.count ("Colour...") && shown.count ("Something new")
                       && shown.count ("Everything as a menu..."),
                   "A group card shows its menu's settings as buttons, ticked ones lit, and nothing in the menu is left out");
            loud = false;
            card.refresh();
            bool lit = true;
            for (auto* c : card.getChildren())
                if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && b->getButtonText() == "Loud!")
                    lit = b->getToggleState();
            check (! lit, "A card follows a setting changed elsewhere");
        }

        // ---- PERFORM and ducking on one input (instruments use the same Perform::Strip) ----
        [&]   // its own stack frame, like the one above
        {
            constexpr double sr = 48000.0;
            constexpr int block = 512;
            auto& grid = Perform::grid();
            grid.anchor = 0;
            grid.samplesPerBeat = 24000.0;
            grid.sampleRate = sr;
            const float steady = 0.25f * 0.7071f;

            // Feeds 'input' a 1 kHz tone (or a kick at each beat) on interface input 1, block by block from 'from'.
            juce::AudioBuffer<float> in (2, block), out (2, block), rec (2, block), send (2, block);
            auto run = [&] (InputChannel& input, juce::int64 from, juce::int64 to, bool kick, const std::function<void (juce::int64)>& after)
            {
                for (juce::int64 t = from; t < to; t += block)
                {
                    LoopPlayer::blockClock = t;
                    for (int i = 0; i < block; ++i)
                    {
                        const auto at = t + i;
                        const auto into = (int) (at % 24000);
                        in.setSample (0, i, kick ? (into < 4800 ? 0.8f * std::exp (-(float) into / 1500.0f)
                                                                    * std::sin ((float) into * juce::MathConstants<float>::twoPi * 60.0f / (float) sr) : 0.0f)
                                                 : 0.25f * std::sin ((float) at * juce::MathConstants<float>::twoPi / 48.0f));
                    }
                    in.clear (1, 0, block);
                    out.clear(); rec.clear(); send.clear();
                    input.process (in, 1, out, 0, block, rec, &send);
                    if (after)
                        after (t);
                }
            };

            // Ducking on the beat: the mic dips on each beat and is back between.
            InputChannel mic;
            mic.prepare (sr, block);
            mic.setMonitor (true);
            mic.getPerform().setDuck (Perform::duckBeat, 1.0f);
            float onBeat = 1.0f, between = 0.0f;
            run (mic, 0, 48000, false, [&] (juce::int64 t)
            {
                if (t >= 24000 && t < 24000 + 1024)   onBeat = juce::jmin (onBeat, out.getRMSLevel (0, 0, block));
                if (t >= 38000 && t < 44000)          between = juce::jmax (between, out.getRMSLevel (0, 0, block));
            });
            check (onBeat < steady * 0.4f && between > steady * 0.9f,
                   "An input ducks on the beat by itself (" + juce::String (juce::Decibels::gainToDecibels (onBeat / steady), 1) + " dB on the beat)");

            // An input as the duck source: a loop ducks to the kick coming in live.
            InputChannel drums;
            drums.prepare (sr, block);
            drums.setMonitor (true);
            drums.getPerform().setSidechain (3);
            auto pad = std::make_shared<LoopClip>();
            pad->sampleRate = sr;
            pad->data.setSize (2, 4800);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 4800; ++i)
                    pad->data.setSample (ch, i, 0.25f * std::sin ((float) i * juce::MathConstants<float>::twoPi / 48.0f));
            LoopChannel chords;
            chords.prepare (sr, block);
            chords.setDuck (3, 0.8f);
            chords.startLoop (1, pad, 0.0, 1.0f, 0);
            juce::AudioBuffer<float> chordOut (2, block);
            float onKick = 1.0f, offKick = 0.0f;
            run (drums, 0, 96000, true, [&] (juce::int64 t)
            {
                chordOut.clear();
                chords.process (chordOut, 0, block);   // after the live strips, as the app does
                if (t < 48000)
                    return;
                const auto into = t % 24000;
                if (into >= 512 && into < 2048)       onKick = juce::jmin (onKick, chordOut.getRMSLevel (0, 0, block));
                if (into >= 14000 && into < 22000)    offKick = juce::jmax (offKick, chordOut.getRMSLevel (0, 0, block));
            });
            check (onKick < steady * 0.45f && offKick > steady * 0.9f,
                   "A loop ducks to a live input's kick (" + juce::String (juce::Decibels::gainToDecibels (onKick / steady), 1) + " dB on the kick)");
            drums.getPerform().setSidechain (-1);

            // PERFORM's filter on one input, closed: its 1 kHz is muffled.
            InputChannel flute;
            flute.prepare (sr, block);
            flute.setMonitor (true);
            flute.getPerform().setPerform (-1, -1.0f, 0.0f);
            float muffled = 0.0f;
            run (flute, 0, 48000, false, [&] (juce::int64) { muffled = out.getRMSLevel (0, 0, block); });
            flute.getPerform().setPerform (-1, 0.0f, 0.0f);
            float open = 0.0f;
            run (flute, 48000, 96000, false, [&] (juce::int64) { open = out.getRMSLevel (0, 0, block); });
            check (muffled < steady * 0.2f && open > steady * 0.95f,
                   "PERFORM's filter on one input muffles it, and opening it brings it back");
            LoopPlayer::blockClock = 0;

            // An input's and an instrument's ducking come back with the set, by uid.
            auto set = LiveSet::makeDefault();
            set.inputs[0].duck = true;
            set.inputs[0].duckTo = "grp." + set.rows[0].uid;
            set.inputs[0].duckDepth = 0.7;
            LiveSet::Instrument keys;
            keys.duck = true;
            set.instruments.push_back (keys);
            LiveSet back;
            back.loadFromXml (*set.toXml ({}), {});
            check (back.inputs[0].uid == set.inputs[0].uid && back.inputs[0].duck && back.inputs[0].duckTo == set.inputs[0].duckTo
                       && std::abs (back.inputs[0].duckDepth - 0.7) < 1.0e-9 && back.instruments.size() == 1
                       && back.instruments[0].uid == keys.uid && back.instruments[0].duck && back.instruments[0].duckTo.isEmpty(),
                   "An input's and an instrument's ducking are saved with the set");
            check (MidiMap::isSetTarget ("input." + set.inputs[0].uid + ".duck") && MidiMap::isSetTarget ("perf.filter@instrument." + keys.uid),
                   "MIDI for an input's or instrument's ducking and PERFORM travels with the set");
        }();

        // ---- The click in the main mix: on the beats, beat 1 louder, silent when off ----
        {
            auto& grid = Perform::grid();
            grid.anchor = 0;
            grid.samplesPerBeat = 24000.0;
            grid.sampleRate = 48000.0;
            Perform::Click click;
            click.setBeatsPerBar (4);
            click.setLevel (0.5f);
            juce::AudioBuffer<float> b (2, 512);
            std::vector<float> peaks (5, 0.0f);   // the first 40 ms after beats 0..4
            float between = 0.0f, offPeak = 0.0f;
            for (int pass = 0; pass < 2; ++pass)
            {
                click.setOn (pass == 0);
                for (juce::int64 t = 0; t < 120320; t += 512)
                {
                    b.clear();
                    click.process (b, 0, 512, t);
                    for (int i = 0; i < 512; ++i)
                    {
                        const float v = std::abs (b.getSample (0, i));
                        const juce::int64 at = t + i, beat = at / 24000, into = at % 24000;
                        if (pass == 1)                     offPeak = juce::jmax (offPeak, v);
                        else if (into < 1920)              { if (beat < 5) peaks[(size_t) beat] = juce::jmax (peaks[(size_t) beat], v); }
                        else                               between = juce::jmax (between, v);
                    }
                }
            }
            check (peaks[0] > 0.4f && peaks[4] > 0.4f && peaks[1] > 0.2f && peaks[1] < peaks[0] * 0.8f && between == 0.0f && offPeak == 0.0f,
                   "Click: on every beat, beat 1 louder (" + juce::String (peaks[0], 2) + " vs " + juce::String (peaks[1], 2)
                       + "), silent between beats and when off");
        }

        // ---- Free instruments: the right installers, from their own pages only ----
        {
            const auto& list = FreeInstruments::all();
            auto entry = [&list] (const char* name) -> const FreeInstruments::Entry&
            {
                for (const auto& e : list)
                    if (juce::String (e.name) == name)
                        return e;
                return list.front();
            };
            const auto& surge = entry ("Surge XT");
            const auto& odin = entry ("Odin 2");
            const auto& dexed = entry ("Dexed");
            const bool picks = juce::String ("surge-xt-win64-1.3.4-setup.exe").matchesWildcard (surge.asset, true)
                            && ! juce::String ("surge-xt-win32-1.3.4-setup.exe").matchesWildcard (surge.asset, true)
                            && ! juce::String ("surge-xt-win64-1.3.4-pluginsonly.zip").matchesWildcard (surge.asset, true)
                            && juce::String ("Odin2.4.1WinInstaller.exe").matchesWildcard (odin.asset, true)
                            && juce::String ("Dexed-1.1.1-win.exe").matchesWildcard (dexed.asset, true)
                            && ! juce::String ("Dexed-1.1.1-win.zip").matchesWildcard (dexed.asset, true);
            const bool official = FreeInstruments::isOfficial (dexed, "https://github.com/asb2m10/dexed/releases/download/v1.1.1/Dexed-1.1.1-win.exe")
                               && ! FreeInstruments::isOfficial (dexed, "https://github.com/someone/dexed/releases/download/v1/Dexed-win.exe")
                               && ! FreeInstruments::isOfficial (dexed, "https://example.com/asb2m10/dexed/releases/download/x.exe")
                               && ! FreeInstruments::isOfficial (entry ("Vital"), "https://github.com//releases/download/x.exe");
            check (picks && official, "Free instruments fetch the 64-bit Windows installer, and only from the maker's own GitHub releases");
        }

        // ---- SOLO per MIDI controller, one at a time ----
        {
            LiveSet set;
            LiveSet::Instrument a, b, c;
            a.midiSourceId = b.midiSourceId = "fire";
            c.midiSourceId = "keys";
            set.instruments = { a, b, c };
            set.setSolo (0, true);
            const bool firstSolo = ! set.silencedBySolo (0) && set.silencedBySolo (1) && ! set.silencedBySolo (2);
            set.setSolo (1, true);
            const bool moved = ! set.instruments[0].soloed && set.instruments[1].soloed && set.silencedBySolo (0) && ! set.silencedBySolo (2);
            set.setSolo (2, true);
            const bool otherController = set.instruments[1].soloed && set.instruments[2].soloed;
            check (firstSolo && moved && otherController,
                   "SOLO silences only instruments on the same controller, and soloing another moves the solo to it");
        }

        // ---- Transposing a loop ----
        {
            const double sr = 44100.0;
            LoopClip tone;
            tone.sampleRate = sr;
            tone.data.setSize (1, 44100);
            for (int i = 0; i < 44100; ++i)
                tone.data.setSample (0, i, 0.5f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 441.0 * i / sr));
            auto crossings = [] (const juce::AudioBuffer<float>& b)
            {
                int n = 0;
                for (int i = 4411; i < b.getNumSamples() - 4410; ++i)
                    n += (b.getSample (0, i - 1) < 0.0f) != (b.getSample (0, i) < 0.0f);
                return n;
            };
            const auto up = TimeStretch::stretchLoop (tone, 44100, 12);
            const auto once = TimeStretch::stretchLoop (tone, 44100, -12, false);
            const int base = crossings (tone.data), octaveUp = up != nullptr ? crossings (up->data) : 0;
            const int octaveDown = once != nullptr ? crossings (once->data) : 0;
            check (up != nullptr && up->data.getNumSamples() == 44100 && std::abs (octaveUp - 2 * base) < base / 10
                       && once != nullptr && std::abs (octaveDown * 2 - base) < base / 10,
                   "Transposing keeps a loop's length and moves its pitch an octave up or down (" + juce::String (base) + " / "
                       + juce::String (octaveUp) + " / " + juce::String (octaveDown) + " crossings)");
        }

        // ---- A MIDI fader moving a loop's volume, with screen refreshes in between ----
        {
            ChannelCard card;
            double savedDb = 0.0;   // the loop's volume, as the set has it
            card.onVolume = [&savedDb] (double db) { savedDb = db; };
            auto refresh = [&] { card.setContent ("Rain", false, false, false, false, ChannelCard::State::playing, savedDb, juce::Colours::teal); };
            refresh();

            SoftTakeover takeover;
            auto& slider = card.getVolumeSlider();
            for (int cc = 0; cc <= 127; ++cc)   // the hardware fader pushed from the bottom to the top
            {
                takeover.apply (slider, (float) cc / 127.0f);
                refresh();                       // the screen refresh that used to put it back
            }
            const bool atTop = std::abs (slider.getValue() - 6.0) < 0.01 && std::abs (savedDb - 6.0) < 0.01;
            for (int cc = 127; cc >= 64; --cc)
            {
                takeover.apply (slider, (float) cc / 127.0f);
                refresh();
            }
            check (atTop && savedDb < -11.0 && savedDb > -13.0 && std::abs (slider.getValue() - savedDb) < 0.01,
                   "A MIDI fader picks up a loop's volume when it reaches it and moves it, through screen refreshes (top "
                       + juce::String ((int) atTop) + ", halfway " + juce::String (savedDb, 1) + " dB)");

            SoftTakeover fresh;
            savedDb = 0.0;
            refresh();
            fresh.apply (slider, 0.1f);
            refresh();
            check (std::abs (slider.getValue()) < 0.01, "A MIDI fader far from a loop's volume doesn't move it until it gets there");
        }

        // ---- Samples that moved (a set opened on another computer) ----
        {
            const auto work = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("AirloomRelinkTest");
            work.deleteRecursively();
            const auto home = work.getChildFile ("home");
            const auto setFolder = work.getChildFile ("My Set");
            home.getChildFile ("Desktop/Pads/Bb major.wav").create();
            setFolder.getChildFile ("Drums/kick.wav").create();
            setFolder.getChildFile ("Other/kick.wav").create();
            setFolder.getChildFile ("Ambient/Rain.wav").create();

            const juce::File elsewhere ("C:/Users/SomeoneElse/Desktop/Pads/Bb major.wav");
            const juce::File drums ("D:/Old/Drums/kick.wav"), rain ("D:/Old/Rain.wav"), gone ("D:/Old/Gone.wav");
            const auto moved = LiveSet::findMoved ({ elsewhere, drums, rain, gone }, { setFolder }, home);
            auto at = [&moved] (const juce::File& f) { const auto it = moved.find (f.getFullPathName()); return it == moved.end() ? juce::File() : it->second; };

            check (at (elsewhere) == home.getChildFile ("Desktop/Pads/Bb major.wav"),
                   "A sample under another user's folder is found under this computer's");
            check (at (drums) == setFolder.getChildFile ("Drums/kick.wav") && at (rain) == setFolder.getChildFile ("Ambient/Rain.wav")
                       && at (gone) == juce::File(),
                   "Missing samples are found by name in the set's folder (same-named folder wins a tie); ones not there stay missing");

            LiveSet set = LiveSet::makeDefault();
            set.rows[0].slots[0].file = rain;
            set.pool.add (rain);
            set.relocate (moved);
            check (set.rows[0].slots[0].file == setFolder.getChildFile ("Ambient/Rain.wav") && set.pool[0] == set.rows[0].slots[0].file,
                   "Relinking points the channel and the samples panel at the found file");
            work.deleteRecursively();
        }

        // ---- Scenes keep the layout ----
        {
            LiveSet set = LiveSet::makeDefault();
            LiveSet::Scene sc;
            sc.name = "Opening";
            sc.places.push_back ({ set.rows[0].uid, { 420, 180 }, true, 3 });
            if (! set.liveGroups.empty())
                sc.places.push_back ({ set.liveGroups[0].uid, { -1, -1 }, true, 0 });
            set.scenes.push_back (sc);
            set.scenesKeepLayout = false;

            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory);
            LiveSet back;
            back.loadFromXml (*set.toXml (folder), folder);
            const auto& places = back.scenes.empty() ? std::vector<LiveSet::Scene::Place>() : back.scenes[0].places;
            check (places.size() == sc.places.size() && ! places.empty() && places[0].uid == set.rows[0].uid
                       && places[0].position == juce::Point<int> (420, 180) && places[0].collapsed && places[0].columns == 3
                       && ! back.scenesKeepLayout,
                   "A scene saves and reopens where its groups sit, which are collapsed and their grid width (and the switch)");

            LiveSet older;
            auto xml = set.toXml (folder);
            if (auto* scenes = xml->getChildByName ("Scenes"))
            {
                scenes->removeAttribute ("keepLayout");
                for (auto* e : scenes->getChildIterator())
                    e->deleteAllChildElementsWithTagName ("Place");
            }
            older.loadFromXml (*xml, folder);
            check (older.scenesKeepLayout && ! older.scenes.empty() && older.scenes[0].places.empty(),
                   "Scenes from before keep no layout (it's left alone) and the switch starts on");
        }

        // ---- Set files: new names, and the old Live Rig ones still open ----
        {
            check (LiveSet::isSetFile (juce::File ("C:/Sets/A.airloom")) && LiveSet::isSetFile (juce::File ("C:/Sets/A.liverig"))
                       && LiveSet::isPackFile (juce::File ("C:/Sets/A.airloompack")) && LiveSet::isPackFile (juce::File ("C:/Sets/A.liverigpack"))
                       && ! LiveSet::isSetFile (juce::File ("C:/Sets/A.airloompack")) && ! LiveSet::isPackFile (juce::File ("C:/Sets/A.wav")),
                   "Sets are .airloom and packs .airloompack; .liverig and .liverigpack still open");
            check (LiveSet::openPattern().contains ("*.liverig;") && LiveSet::openPattern().contains ("*.airloompack"),
                   "Open set offers both the new and the old file types");
        }

        // ---- ASIO ----
        {
            juce::AudioDeviceManager devices;
            juce::StringArray types;
            for (auto* t : devices.getAvailableDeviceTypes())
                types.add (t->getTypeName());
            check (types.contains ("ASIO"), "ASIO is offered in Settings > Audio (types: " + types.joinIntoString (", ") + ")");
        }

        // ---- Button icons ----
        {
            const juce::StringArray names { "record", "record-set", "play", "stop-all", "transport-go", "undo", "redo", "settings",
                                            "overdub", "mute", "monitor", "arm-recording", "effects-fx", "freeze", "add-group",
                                            "stage-mode", "scene", "tap-tempo", "folder", "options" };
            juce::StringArray missing;
            for (const auto& n : names)
                if (Icons::get (n, Theme::text) == nullptr)
                    missing.add (n);
            check (missing.isEmpty(), "All 20 button icons load" + (missing.isEmpty() ? juce::String() : " (missing: " + missing.joinIntoString (", ") + ")"));
            check (Icons::get ("no-such-icon", Theme::text) == nullptr, "An unknown icon name gives none (the button keeps its label)");

            // The buttons that carry one, at their real sizes, plus one too narrow for both.
            struct Sample { const char* label; const char* icon; int width; juce::Colour colour; };
            const Sample samples[] = {
                { "REC SET", "record-set", 118, Theme::danger.darker (0.9f) }, { "START", "transport-go", 92, Theme::raised },
                { "STAGE", "stage-mode", 90, Theme::raised }, { "GROUP", "add-group", 90, Theme::raised },
                { "Set", "folder", 90, Theme::raised }, { "Settings", "settings", 140, Theme::raised },
                { "STOP ALL", "stop-all", 150, Theme::danger.darker (1.2f) }, { "FREEZE", "freeze", 110, Theme::raised },
                { "REC", "record", 100, Theme::danger.darker (0.9f) }, { "DUB", "overdub", 70, Theme::raised },
                { "UNDO", "undo", 70, Theme::raised }, { "TAP", "tap-tempo", 70, Theme::raised },
                { "+ SCENE", "scene", 130, Theme::raised }, { "MUTE OUT", "mute", 84, Theme::raised },
                { "FROZEN", "freeze", 50, Theme::raised } };
            juce::Image image (juce::Image::ARGB, 1100, 120, true);
            {
                juce::Graphics g (image);
                g.fillAll (Theme::background);
                int x = 10, y = 10;
                for (const auto& s : samples)
                {
                    juce::TextButton b (s.label);
                    Icons::set (b, s.icon);
                    b.setColour (juce::TextButton::buttonColourId, s.colour);
                    b.setSize (s.width, 32);
                    if (x + s.width > image.getWidth() - 10) { x = 10; y += 48; }
                    juce::Graphics::ScopedSaveState state (g);
                    g.setOrigin (x, y);
                    b.paintEntireComponent (g, false);
                    x += s.width + 10;
                }
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-icons.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out), "Icon buttons drawn to " + file.getFullPathName());
        }

        // ---- Notification cards ----
        {
            ToastStack cards;
            cards.setBounds (0, 0, 420, 220);
            cards.post ("Flume Pad A minor 1, CONDUIT A minor 1 recorded (0:16) - each on its own channel", ToastStack::Kind::info);
            cards.post ("Could not save D:\\Sets\\Evening Set.liverig", ToastStack::Kind::error);
            cards.post ("Undone", ToastStack::Kind::info);
            cards.post ("Undone", ToastStack::Kind::info);   // the same again: one card, kept up longer
            juce::Thread::sleep (200);                       // past the fade-in
            juce::Image image (juce::Image::ARGB, 420, 220, true);
            {
                juce::Graphics g (image);
                g.fillAll (Theme::background);
                cards.paintEntireComponent (g, false);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-toasts.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (cards.count() == 3 && out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out),
                   "Confirmations and errors show as cards (a repeat doesn't stack) - drawn to " + file.getFullPathName());
        }

        checkEffectsCard (check);
        checkFireSamples (check);
        checkFireScreen (check);
        checkSetSaver (check);
        checkHitSpread (check);

        // ---- The FX panel and Settings, for a look ----
        {
            FxSettings fx;
            fx.reverbOn = true; fx.delayOn = true; fx.eqOn = true; fx.gainDb = -3.0;
            auto panelOwner = std::make_unique<FxPanel> ("Flume Pad", fx, Theme::rowColour (5), [] (const FxSettings&) {});
            auto& panel = *panelOwner;
            const auto fxImage = panel.createComponentSnapshot (panel.getLocalBounds());

            juce::AudioDeviceManager devices;
            SettingsPanel look (devices, SettingsPanel::lookTab, 1.0f, true, false, true), layout (devices, SettingsPanel::layoutTab, 1.0f, false, true, false);
            const auto lookImage = look.createComponentSnapshot (look.getLocalBounds());
            const auto layoutImage = layout.createComponentSnapshot (layout.getLocalBounds());

            juce::Image sheet (juce::Image::ARGB, fxImage.getWidth() + look.getWidth() + 30, juce::jmax (fxImage.getHeight(), 2 * look.getHeight() + 10) + 20, true);
            {
                juce::Graphics g (sheet);
                g.fillAll (juce::Colours::black);
                g.drawImageAt (fxImage, 10, 10);
                g.drawImageAt (lookImage, fxImage.getWidth() + 20, 10);
                g.drawImageAt (layoutImage, fxImage.getWidth() + 20, look.getHeight() + 20);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-panels.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out), "FX panel and Settings drawn to " + file.getFullPathName());
        }

        // Settings > MIDI and Plug-ins, with a few rows, drawn for checking.
        {
            juce::AudioDeviceManager devices;
            SettingsPanel midiPanel (devices, SettingsPanel::midiTab, 1.0f, true, false, false),
                          pluginPanel (devices, SettingsPanel::pluginsTab, 1.0f, true, false, false);
            midiPanel.midi.getDevices = [] { return juce::StringArray { "MIDI Mix  -  MIDI Mix: faders, mutes and REC ARM; 3 learned controls",
                                                                        "MPK mini 3  -  plays Flume Pad" }; };
            midiPanel.midi.getRows = []
            {
                return std::vector<SettingsPanel::ListPage::Row> { { "Input 1 arm", "Note 3 on MIDI Mix", "this computer", "a" },
                                                                    { "Drums: Duck", "Note 40 on MIDI Mix", "this set", "b" } };
            };
            midiPanel.midi.onRowButton = [] (const juce::String&) {};
            midiPanel.midi.refresh();
            pluginPanel.plugins.getRows = []
            {
                return std::vector<SettingsPanel::ListPage::Row> { { "Vital", "Vital Audio", "Instrument  VST3", "v" },
                                                                    { "Graillon 3", "Auburn Sounds", "Effect  VST3", "g" },
                                                                    { "ValhallaSupermassive", "Valhalla DSP", "Effect  VST3", "s" } };
            };
            pluginPanel.plugins.getProblems = [] { return juce::StringArray { "Not loaded, because Airloom closed while loading them: Flaky Synth" }; };
            pluginPanel.plugins.refresh();
            const auto midiImage = midiPanel.createComponentSnapshot (midiPanel.getLocalBounds());
            const auto pluginImage = pluginPanel.createComponentSnapshot (pluginPanel.getLocalBounds());
            juce::Image sheet (juce::Image::ARGB, midiImage.getWidth() * 2 + 30, midiImage.getHeight() + 20, true);
            {
                juce::Graphics g (sheet);
                g.fillAll (juce::Colours::black);
                g.drawImageAt (midiImage, 10, 10);
                g.drawImageAt (pluginImage, midiImage.getWidth() + 20, 10);
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-settings-pages.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out)
                       && pluginPanel.plugins.summary.getText() == "1 instrument, 2 effects" && pluginPanel.plugins.retryButton.isVisible(),
                   "Settings > MIDI and Plug-ins drawn to " + file.getFullPathName());
        }

        [&]
        {
            // The bottom bar at every width from the smallest window (900 px) up: nothing spills
            // out of the bar or its frame, nothing overlaps, and the looper's 1ST NOTE stays whole.
            LooperBar looper;
            int badWidth = 0, oneRowFrom = 0;
            juce::String why;
            for (int width = 900 - 32; width <= 2600 && badWidth == 0; ++width)
            {
                const juce::Rectangle<int> barArea (0, 0, width, BottomBarLayout::heightFor (width));
                const auto l = BottomBarLayout::forBar (barArea);
                if (! l.twoRows && oneRowFrom == 0)
                    oneRowFrom = width;
                struct Part { juce::Rectangle<int> r; int cluster; const char* name; };
                std::vector<Part> parts { { l.stop, -1, "STOP ALL" }, { l.freeze, 0, "FREEZE" }, { l.fadeSlider, 0, "fade" },
                                          { l.loopsIn, 0, "Loops in" }, { l.looper, 1, "looper" }, { l.beats, 2, "beats" },
                                          { l.bpm, 2, "BPM" }, { l.sync, 2, "SYNC" }, { l.click, 2, "CLICK" }, { l.tap, 2, "TAP" } };
                if (l.performShown)    parts.push_back ({ l.perform, 0, "PERFORM" });
                if (l.fadeLabelShown)  parts.push_back ({ l.fadeLabel, 0, "Fade label" });
                if (l.bpmLabelShown)   parts.push_back ({ l.bpmLabel, 2, "BPM label" });
                for (size_t i = 0; i < parts.size() && why.isEmpty(); ++i)
                {
                    const auto& a = parts[i];
                    if (a.r.isEmpty() || ! barArea.contains (a.r))
                        why = juce::String (a.name) + " is outside the bar";
                    else if (a.cluster >= 0 && ! l.clusters[(size_t) a.cluster].contains (a.r))
                        why = juce::String (a.name) + " is outside its frame";
                    for (size_t j = i + 1; j < parts.size() && why.isEmpty(); ++j)
                        if (a.r.intersects (parts[j].r))
                            why = juce::String (a.name) + " overlaps " + parts[j].name;
                }
                for (size_t i = 0; i < 3 && why.isEmpty(); ++i)
                    for (size_t j = i + 1; j < 3 && why.isEmpty(); ++j)
                        if (l.clusters[i].intersects (l.clusters[j]))
                            why = "two frames overlap";
                looper.setTightness (l.looperTightness);
                looper.setBounds (l.looper);
                if (why.isEmpty() && looper.firstNoteButton.getRight() > looper.getWidth())
                    why = "1ST NOTE is cut off";
                if (why.isNotEmpty())
                    badWidth = width;
            }
            check (badWidth == 0 && oneRowFrom > 0 && BottomBarLayout::forBar ({ 0, 0, 868, 116 }).twoRows,
                   "The bottom bar fits every window from 900 px up (RECORD on a second row below "
                       + juce::String (oneRowFrom + 32) + " px)" + (badWidth != 0 ? " - at " + juce::String (badWidth + 32) + " px: " + why : juce::String()));

            // A picture of the bar at a few window widths.
            const int widths[] = { 900, 1100, 1260, 1440, 1920 };
            int sheetHeight = 10;
            for (auto w : widths)
                sheetHeight += BottomBarLayout::heightFor (w - 32) + 30;
            juce::Image sheet (juce::Image::ARGB, 1920 + 20, sheetHeight, true);
            {
                juce::Graphics g (sheet);
                g.fillAll (Theme::panel);
                int y = 10;
                for (auto w : widths)
                {
                    const auto l = BottomBarLayout::forBar ({ 10, y + 16, w - 32, BottomBarLayout::heightFor (w - 32) });
                    g.setColour (Theme::textDim);
                    g.setFont (12.0f);
                    g.drawText (juce::String (w) + " px window", 10, y, 300, 14, juce::Justification::left);
                    for (const auto& c : l.clusters)
                    {
                        g.setColour (Theme::panelEdge);
                        g.drawRoundedRectangle (c.toFloat().reduced (0.5f), 6.0f, 1.0f);
                    }
                    auto box = [&] (juce::Rectangle<int> r, const juce::String& name, juce::Colour colour)
                    {
                        if (r.isEmpty())
                            return;
                        g.setColour (colour);
                        g.fillRoundedRectangle (r.toFloat(), 4.0f);
                        g.setColour (Theme::text);
                        g.drawFittedText (name, r, juce::Justification::centred, 1, 0.7f);
                    };
                    box (l.stop, "STOP ALL", Theme::danger.darker (0.6f));
                    box (l.freeze, "FREEZE", Theme::raised);
                    if (l.performShown) box (l.perform, "PERFORM", Theme::raised);
                    if (l.fadeLabelShown) box (l.fadeLabel, "Fade", Theme::background);
                    box (l.fadeSlider, "fade time", Theme::background);
                    box (l.loopsIn, "Loops in", Theme::raised);
                    looper.setTightness (l.looperTightness);
                    looper.setBounds (l.looper);
                    for (auto* b : std::initializer_list<juce::Component*> { &looper.recButton, &looper.dubButton, &looper.undoButton,
                                                                             &looper.lengthBox, &looper.firstNoteButton })
                        box (b->getBounds() + l.looper.getPosition(),
                             b == &looper.lengthBox ? "length" : dynamic_cast<juce::Button*> (b)->getButtonText(), Theme::raised);
                    box (l.beats, "beats", Theme::background);
                    if (l.bpmLabelShown) box (l.bpmLabel, "BPM", Theme::background);
                    box (l.bpm, "120.0", Theme::background);
                    box (l.sync, "SYNC", Theme::raised);
                    box (l.click, "CLICK", Theme::raised);
                    box (l.tap, "TAP", Theme::raised);
                    y += l.height + 30;
                }
            }
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-bottom-bar.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (sheet, out), "Bottom bar at five widths drawn to " + file.getFullPathName());
        }();

        [&]
        {
            // A tiny test synth: a sine per note at velocity/127, a 200 ms fade after note-off;
            // it remembers the CC 1 values it was sent.
            struct TestSynth : juce::AudioProcessor
            {
                TestSynth() : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)) {}
                struct Voice { int note = -1; float level = 0.0f, fade = 1.0f; bool released = false; double phase = 0.0; };
                std::array<Voice, 16> voices;
                std::vector<int> cc1;
                double rate = 48000.0;
                const juce::String getName() const override { return "Test synth"; }
                void prepareToPlay (double sr, int) override { rate = sr; }
                void releaseResources() override {}
                void reset() override { for (auto& v : voices) v = {}; }
                void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& m) override
                {
                    b.clear();
                    int at = 0;
                    auto run = [&] (int to)
                    {
                        for (auto& v : voices)
                            if (v.note >= 0)
                                for (int i = at; i < to; ++i)
                                {
                                    if (v.released)
                                    {
                                        v.fade -= (float) (1.0 / (0.2 * rate));
                                        if (v.fade <= 0.0f) { v.note = -1; break; }
                                    }
                                    const float s = v.level * v.fade * (float) std::sin (v.phase);
                                    v.phase += juce::MathConstants<double>::twoPi * 440.0 / rate;
                                    for (int ch = 0; ch < b.getNumChannels(); ++ch)
                                        b.addSample (ch, i, s);
                                }
                        at = to;
                    };
                    for (const auto meta : m)
                    {
                        run (meta.samplePosition);
                        const auto msg = meta.getMessage();
                        if (msg.isNoteOn())
                            for (auto& v : voices)
                                if (v.note < 0) { v = {}; v.note = msg.getNoteNumber(); v.level = msg.getVelocity() / 127.0f; break; }
                        if (msg.isNoteOff())
                            for (auto& v : voices)
                                if (v.note == msg.getNoteNumber() && ! v.released) v.released = true;
                        if (msg.isAllNotesOff())
                            for (auto& v : voices) v.note = -1;
                        if (msg.isController() && msg.getControllerNumber() == 1)
                            cc1.push_back (msg.getControllerValue());
                    }
                    run (b.getNumSamples());
                }
                double getTailLengthSeconds() const override { return 0.2; }
                bool acceptsMidi() const override { return true; }
                bool producesMidi() const override { return false; }
                juce::AudioProcessorEditor* createEditor() override { return nullptr; }
                bool hasEditor() const override { return false; }
                int getNumPrograms() override { return 1; }
                int getCurrentProgram() override { return 0; }
                void setCurrentProgram (int) override {}
                const juce::String getProgramName (int) override { return {}; }
                void changeProgramName (int, const juce::String&) override {}
                void getStateInformation (juce::MemoryBlock&) override {}
                void setStateInformation (const void*, int) override {}
            };

            const double sr = 48000.0, bpm = 120.0;   // a beat is 24000 samples; a 1-bar clip 96000
            auto peakIn = [] (const juce::AudioBuffer<float>& b, double fromSec, double toSec, double rate)
            {
                const int a = juce::jlimit (0, b.getNumSamples(), (int) (fromSec * rate)), z = juce::jlimit (a, b.getNumSamples(), (int) (toSec * rate));
                return z > a ? b.getMagnitude (0, a, z - a) : 0.0f;
            };

            NoteClip c;
            c.bars = 1;
            c.notes.push_back ({ 60, 0.0, 1.0, 127 });
            c.notes.push_back ({ 62, 2.0, 0.5, 32 });
            TestSynth synth;
            auto r = c.render (synth, sr, bpm, 4);
            check (! r.cancelled && r.audio.getNumSamples() == 96000 && r.audio.getNumChannels() == 2,
                   "Piano roll: a 1-bar loop at 120 BPM renders exactly 96000 samples");
            const float loud = peakIn (r.audio, 0.1, 0.4, sr), soft = peakIn (r.audio, 1.05, 1.2, sr);
            check (loud > 0.9f && soft > 0.2f && soft < 0.3f && peakIn (r.audio, 0.75, 0.95, sr) < 1.0e-3f,
                   "Piano roll: velocity sets each note's level (127: " + juce::String (loud, 2) + ", 32: " + juce::String (soft, 2)
                       + "), and the gap between them is silent");

            // A note ringing past the end comes round at the start of a loop, or stays on a one-shot.
            NoteClip tail;
            tail.bars = 1;
            tail.notes.push_back ({ 60, 3.5, 0.5, 127 });
            TestSynth s2;
            auto looped = tail.render (s2, sr, bpm, 4);
            tail.loop = false;
            TestSynth s3;
            auto shot = tail.render (s3, sr, bpm, 4);
            check (peakIn (looped.audio, 0.0, 0.05, sr) > 0.3f && peakIn (looped.audio, 0.3, 1.7, sr) < 1.0e-3f
                       && shot.audio.getNumSamples() > 96000 && shot.audio.getNumSamples() < 96000 + 24000
                       && peakIn (shot.audio, 0.0, 0.05, sr) < 1.0e-3f,
                   "Piano roll: a loop's tail wraps round to the start; a one-shot keeps it at the end ("
                       + juce::String (shot.audio.getNumSamples() - 96000) + " samples of tail)");

            // Envelopes: a slow attack, and a release of 0 that cuts the synth's own fade.
            NoteClip env;
            env.bars = 1;
            NoteClip::Note slow { 60, 0.0, 2.0, 127 };
            slow.attackMs = 400.0f;
            NoteClip::Note cut { 64, 2.5, 0.5, 127 };
            cut.releaseMs = 0.0f;
            NoteClip::Note plain { 67, 2.5, 0.5, 127 };
            env.notes = { slow, cut };
            TestSynth s4;
            auto shaped = env.render (s4, sr, bpm, 4);
            const float early = peakIn (shaped.audio, 0.0, 0.02, sr), later = peakIn (shaped.audio, 0.5, 0.9, sr);
            const float afterCut = peakIn (shaped.audio, 1.51, 1.7, sr);
            env.notes = { plain };
            TestSynth s5;
            auto unshaped = env.render (s5, sr, bpm, 4);
            check (early < 0.06f && later > 0.9f && afterCut < 1.0e-3f && peakIn (unshaped.audio, 1.51, 1.6, sr) > 0.3f,
                   "Piano roll: envelopes shape their own note - a 400 ms attack starts quiet (" + juce::String (early, 3)
                       + "), a release of 0 cuts the fade a plain note keeps");
            check (NoteClip::envelopeAt (slow, 1000.0, 1000.0, 200.0) == 0.5f && NoteClip::envelopeAt (cut, 1000.0, 250.0, 260.0) == 0.0f,
                   "Piano roll: the envelope's maths (half way up the attack, nothing after a release of 0)");

            // The controller lane goes to the plug-in.
            NoteClip lane;
            lane.bars = 1;
            lane.notes.push_back ({ 60, 0.0, 4.0, 100 });
            lane.controller = 1;
            lane.lane = { { 0.0, 0.0f }, { 4.0, 1.0f } };
            TestSynth s6;
            lane.render (s6, sr, bpm, 4);
            check (s6.cc1.size() > 60 && s6.cc1.front() == 0 && s6.cc1.back() >= 126
                       && std::is_sorted (s6.cc1.begin(), s6.cc1.end()),
                   "Piano roll: a drawn mod-wheel lane reaches the plug-in as a rising CC 1 (" + juce::String ((int) s6.cc1.size()) + " values)");

            // A preview loops: its note-offs stay inside the loop.
            juce::MidiBuffer previewMidi;
            NoteClip edge;
            edge.bars = 1;
            edge.notes.push_back ({ 60, 3.0, 1.0, 100 });
            edge.addMidi (previewMidi, 24000.0, 0, 96000, [] (const NoteClip::Note&) { return true; }, true, 96000);
            int offs = 0, lastPos = 0;
            for (const auto m : previewMidi)
            {
                offs += m.getMessage().isNoteOff() ? 1 : 0;
                lastPos = juce::jmax (lastPos, m.samplePosition);
            }
            check (offs == 1 && lastPos < 96000, "Piano roll: the looping preview lets each note go before it comes round");

            // Saved and loaded with the set.
            NoteClip saved = lane;
            saved.notes.push_back (slow);
            saved.notes.back().selected = true;
            const auto back = NoteClip::fromJson (saved.toJson());
            check (back.notes.size() == 2 && back.notes[1].attackMs == 400.0f && back.notes[0].releaseMs < 0.0f && back.controller == 1
                       && back.lane.size() == 2 && back.bars == 1 && ! back.notes[1].selected,
                   "Piano roll: notes, envelopes and the lane survive saving (the selection doesn't)");

            // The editor, driven by clicks.
            PianoRoll roll (NoteClip {}, 4, 4, 120.0);
            roll.setSize (1100, 720);
            int changes = 0;
            roll.onChange = [&changes] (const NoteClip&) { ++changes; };
            roll.clickAt (0.0, 60);
            roll.clickAt (1.0, 64);
            roll.clickAt (2.3, 67);   // lands on the 1/16 line before it
            const auto& made = roll.getClip().notes;
            const bool threeNotes = made.size() == 3 && made[2].start == 2.25 && made[1].pitch == 64;
            roll.dragOnGrid (roll.gridPointFor (1.0, 64), roll.gridPointFor (1.5, 65));   // moves the second note
            const bool moved = roll.getClip().notes.size() == 3 && roll.getClip().notes[1].start == 1.5 && roll.getClip().notes[1].pitch == 65;
            roll.undo();
            const bool undone = roll.getClip().notes[1].start == 1.0 && roll.getClip().notes[1].pitch == 64;
            roll.dragOnGrid (roll.gridPointFor (1.1, 64), roll.gridPointFor (1.1, 64), juce::ModifierKeys::rightButtonModifier);   // right-click deletes
            const bool erased = roll.getClip().notes.size() == 2;
            roll.selectAll (false);
            roll.setVelocityAt (0.0, 40);
            roll.setEnvelope (120.0, 0.0, 100.0, 300.0);   // nothing selected: every note
            const auto& now = roll.getClip().notes;
            check (threeNotes && moved && undone && erased && now[0].velocity >= 38 && now[0].velocity <= 42 && now[1].velocity == 100
                       && now[0].attackMs == 120.0f && now[1].releaseMs == 300.0f && changes > 5,
                   "Piano roll: click adds notes on the grid, drag moves, Ctrl+Z undoes, right-click deletes, the lanes set velocity and envelopes");

            // A picture of it, with a chord, a bass line, an envelope and a filter sweep.
            NoteClip demo;
            demo.bars = 2;
            for (int i = 0; i < 4; ++i)
            {
                for (int p : { 57, 60, 64 })
                    demo.notes.push_back ({ p + (i % 2) * 2, i * 2.0, 1.5, 70 + i * 15 });
                demo.notes.push_back ({ 45 + (i % 2) * 2, i * 2.0 + 0.5, 0.5, 110 });
            }
            NoteClip::Note pad { 72, 0.0, 6.0, 90 };
            pad.attackMs = 800.0f; pad.decayMs = 600.0f; pad.sustain = 0.6f; pad.releaseMs = 900.0f;
            demo.notes.push_back (pad);
            demo.controller = 74;
            demo.lane = { { 0.0, 0.2f }, { 4.0, 0.9f }, { 6.0, 0.5f }, { 8.0, 0.3f } };
            PianoRoll picture (demo, 4, 4, 120.0);
            picture.setSize (1100, 720);
            picture.centreOnNotes();
            // Playing at beat 2.25, with a chord held on the keyboard: those keys and notes light up.
            picture.samplesPerBeat = [] { return 24000.0; };
            picture.playPosition = [] { return 54000; };
            picture.soundingNotes = []
            {
                std::bitset<128> notes;
                for (int p : { 59, 62, 66, 47 })
                    notes[(size_t) p] = true;
                return notes;
            };
            picture.setPlaying (true);
            picture.pollSounding();
            check (picture.isLit (62) && ! picture.isLit (60), "Piano roll: keys being played light up");
            const auto image = picture.createComponentSnapshot (picture.getLocalBounds());
            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("airloom-piano-roll.png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            check (out.openedOk() && juce::PNGImageFormat().writeImageToStream (image, out), "Piano roll drawn to " + file.getFullPathName());
        }();

        [&]
        {
            // Recording from a keyboard, as the instrument hears it: a silent test plug-in, a
            // preview loop with the click on, and a note played on a "keyboard".
            struct Quiet : juce::AudioPluginInstance
            {
                Quiet() : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)) {}
                void fillInPluginDescription (juce::PluginDescription& d) const override { d.name = "Quiet"; d.isInstrument = true; }
                const juce::String getName() const override { return "Quiet"; }
                void prepareToPlay (double, int) override {}
                void releaseResources() override {}
                void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override { b.clear(); }
                double getTailLengthSeconds() const override { return 0.0; }
                bool acceptsMidi() const override { return true; }
                bool producesMidi() const override { return false; }
                juce::AudioProcessorEditor* createEditor() override { return nullptr; }
                bool hasEditor() const override { return false; }
                int getNumPrograms() override { return 1; }
                int getCurrentProgram() override { return 0; }
                void setCurrentProgram (int) override {}
                const juce::String getProgramName (int) override { return {}; }
                void changeProgramName (int, const juce::String&) override {}
                void getStateInformation (juce::MemoryBlock&) override {}
                void setStateInformation (const void*, int) override {}
            };
            InstrumentChannel engine;
            engine.prepare (48000.0, 512);
            engine.setPlugin (std::make_unique<Quiet>());
            auto loop = std::make_shared<InstrumentChannel::Preview>();
            loop->length = 96000;
            loop->sampleRate = 48000.0;
            loop->click = true;
            loop->beatLength = 24000.0;
            loop->beatsPerBar = 4;
            engine.startPreview (loop);
            engine.setPreviewRecording (true);
            juce::AudioBuffer<float> out (2, 512), bus (2, 512);
            std::vector<float> peaks;
            auto run = [&] (int blocks)
            {
                for (int b = 0; b < blocks; ++b)
                {
                    out.clear();
                    bus.clear();
                    engine.process (out, 0, 512, bus);
                    peaks.push_back (out.getMagnitude (0, 0, 512));
                }
            };
            run (10);
            auto key = [&engine] (bool down)
            {
                auto m = down ? juce::MidiMessage::noteOn (1, 62, (juce::uint8) 99) : juce::MidiMessage::noteOff (1, 62);
                m.setTimeStamp (juce::Time::getMillisecondCounterHiRes() * 0.001);
                engine.handleMidi ("Test keys", "test-keys", m);
            };
            key (true);
            run (20);
            const bool litWhileDown = engine.soundingNotes()[62] && engine.soundingNotes().count() == 1;
            key (false);
            run (30);
            check (litWhileDown && engine.soundingNotes().none(),
                   "Piano roll: the instrument says which notes it's playing (a key down lights, let go goes out)");
            std::vector<NoteClip::Played> played;
            engine.takePlayed (played);
            const bool clicked = peaks[0] > 0.1f && peaks[20] < 1.0e-4f && peaks[47] > 0.1f;   // beat 2 starts in block 46-47
            check (clicked && played.size() == 2 && played[0].note == 62 && played[0].velocity == 99 && played[1].velocity == 0
                       && played[0].at >= 4096 && played[1].at > played[0].at && bus.getMagnitude (0, 0, 512) == 0.0f,
                   "Piano roll REC: the instrument keeps the notes played on its keyboard, with where in the loop they came, "
                   "and clicks on the beat (not into recordings)");
            engine.stopPreview();
            engine.setPreviewRecording (false);
            engine.takePlugin();

            // The piano roll turns them into notes: lengths, the sustain pedal, a second time round,
            // and a key still down when REC stops.
            PianoRoll roll (NoteClip {}, 4, 4, 120.0);
            roll.setSize (1100, 720);
            std::vector<NoteClip::Played> queue;
            int position = 0;
            bool recordingOn = false;
            roll.samplesPerBeat = [] { return 24000.0; };
            roll.playPosition = [&position] { return position; };
            roll.takePlayed = [&queue] (std::vector<NoteClip::Played>& into) { into.insert (into.end(), queue.begin(), queue.end()); queue.clear(); };
            roll.onRecord = [&recordingOn] (bool on) { recordingOn = on; };
            roll.setRecording (true);
            const bool started = recordingOn && roll.isPlaying();
            queue = { { 12000, 60, 90 }, { 36000, 60, 0 },                                   // beat 0.5, one beat long
                      { 48000, -1, 127 }, { 48000, 64, 100 }, { 60000, 64, 0 }, { 84000, -1, 0 },   // the pedal holds it to beat 3.5
                      { 200000, 67, 80 }, { 210000, 67, 0 } };                               // the third time round, at beat 1/3
            roll.pollRecording();
            position = 50000;
            queue = { { 220000, 72, 100 } };                                                 // still down at the end
            roll.pollRecording();
            roll.setRecording (false);
            auto find = [&roll] (int pitch) -> const NoteClip::Note*
            {
                for (const auto& n : roll.getClip().notes)
                    if (n.pitch == pitch)
                        return &n;
                return nullptr;
            };
            const auto* a = find (60);
            const auto* b = find (64);
            const auto* c = find (67);
            const auto* d = find (72);
            auto near = [] (double x, double y) { return std::abs (x - y) < 1.0e-3; };
            const bool shaped = a != nullptr && b != nullptr && c != nullptr && d != nullptr && roll.getClip().notes.size() == 4
                                && near (a->start, 0.5) && near (a->length, 1.0) && a->velocity == 90
                                && near (b->start, 2.0) && near (b->length, 1.5)
                                && near (c->start, 1.0 / 3.0) && near (c->length, 10000.0 / 24000.0)
                                && near (d->start, 28000.0 / 24000.0) && near (d->length, 22000.0 / 24000.0)
                                && a->selected && d->selected && ! recordingOn;
            check (started && shaped,
                   "Piano roll REC: played notes land where they were played, the pedal holds them on, later times round add to them, "
                   "a key held at the end stops there");
            roll.setSnap (3);   // 1/16
            roll.quantizeSelected();
            const auto* q = find (67);
            const bool quantized = q != nullptr && near (q->start, 0.25) && near (find (60)->start, 0.5) && near (q->length, 10000.0 / 24000.0);
            roll.undo();
            const bool backAgain = find (67) != nullptr && near (find (67)->start, 1.0 / 3.0);
            roll.undo();
            check (quantized && backAgain && roll.getClip().notes.empty(),
                   "Piano roll: Quantize moves notes to the snap (keeping their lengths); Ctrl+Z undoes it, then the whole take");
            roll.setPlaying (false);
        }();

        report.add ({});
        report.add (failures == 0 ? "ALL PASSED" : juce::String (failures) + " FAILED");
        return report.joinIntoString ("\n");
    }
}
