#include <JuceHeader.h>
#include "FxSelfTest.h"
#include "PresetProbe.h"
#include "MainComponent.h"
#include "FreeInstruments.h"
#include "Chopper.h"
#include "TempoGuess.h"
#include "Remix.h"
#include "Theme.h"
#include "CrashLog.h"   // last: it brings in windows.h
#include "TitleBar.h"
#include "LinkSync.h"
#include "MemoryBudget.h"
#include "MemoryStats.h"
#include "TimeStretch.h"
#include "HitSpread.h"

class LiveRigApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    // One copy at a time, except the self-test, which can run beside it.
    bool moreThanOneInstanceAllowed() override          { return getCommandLineParameters().contains ("--fx-selftest")
                                                                      || getCommandLineParameters().contains ("--preset-probe")
                                                                      || getCommandLineParameters().contains ("--crash-test")
                                                                      || getCommandLineParameters().contains ("--link-test")
                                                                      || getCommandLineParameters().contains ("--free-instruments-test")
                                                                      || getCommandLineParameters().contains ("--chop-test")
                                                                      || getCommandLineParameters().contains ("--to-wav")
                                                                      || getCommandLineParameters().contains ("--half-test")
                                                                      || getCommandLineParameters().contains ("--fx-stress")
                                                                      || getCommandLineParameters().contains ("--remix-test")
                                                                      || getCommandLineParameters().contains ("--settings-folder"); }

    void initialise (const juce::String& commandLineIn) override
    {
        // --settings-folder <folder>: start as if new, with settings, session and logs kept there.
        auto commandLine = commandLineIn;
        if (commandLine.contains ("--settings-folder"))
        {
            const auto rest = commandLine.fromFirstOccurrenceOf ("--settings-folder", false, false).trim();
            const auto path = rest.startsWithChar ('"') ? rest.substring (1).upToFirstOccurrenceOf ("\"", false, false)
                                                        : rest.upToFirstOccurrenceOf (" ", false, false);
            AppFolder::overridden() = juce::File (path);
            AppFolder::overridden().createDirectory();
            AppFolder::devChop() = rest.contains ("--dev-chop");
            if (rest.contains ("--dev-card"))
                AppFolder::devCard() = rest.fromFirstOccurrenceOf ("--dev-card", false, false).trim().getIntValue();
            // Anything after the folder (a set to open) still counts.
            commandLine = (rest.startsWithChar ('"') ? rest.substring (1).fromFirstOccurrenceOf ("\"", false, false)
                                                     : rest.fromFirstOccurrenceOf (" ", false, false)).replace ("--dev-chop", "").upToFirstOccurrenceOf ("--dev-card", false, false).trim();
        }

        // Offline effects checks for development; writes a report and quits.
        if (commandLine.contains ("--fx-selftest"))
        {
            const juce::File report (commandLine.fromFirstOccurrenceOf ("--fx-selftest", false, false).trim().unquoted());
            juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);   // so its pictures look like the app
            const auto results = FxSelfTest::run();
            const auto memory = MemoryStats::read();   // the real reading, which the tests themselves can't reach
            report.replaceWithText (results + "\nINFO  " + MemoryBudget::describe (memory.airloom, memory.free, memory.total) + "\n");
            juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
            quit();
            return;
        }

        // Development: two Link peers in one process find each other and share a tempo (uses the network,
        // so it isn't part of the self-test); writes a report and quits.
        if (commandLine.contains ("--link-test"))
        {
            const juce::File report (commandLine.fromFirstOccurrenceOf ("--link-test", false, false).trim().unquoted());
            juce::String result;
            {
                LinkSync a, b;
                a.setEnabled (true);
                b.setEnabled (true);
                const auto start = juce::Time::getMillisecondCounter();
                while ((a.peers() < 1 || b.peers() < 1) && juce::Time::getMillisecondCounter() - start < 8000)
                    juce::Thread::sleep (50);
                result << "peers: a " << a.peers() << ", b " << b.peers() << " after " << (int) (juce::Time::getMillisecondCounter() - start) << " ms" << "\n";
                a.setTempo (97.5);
                double seen = 0.0;
                const auto changed = juce::Time::getMillisecondCounter();
                while (std::abs (seen - 97.5) > 0.001 && juce::Time::getMillisecondCounter() - changed < 5000)
                {
                    b.audio (4.0, 0, 48000.0);
                    seen = b.tempo();
                    juce::Thread::sleep (20);
                }
                result << "tempo set on a: 97.5, seen on b: " << juce::String (seen, 3) << " after " << (int) (juce::Time::getMillisecondCounter() - changed) << " ms" << "\n";
                a.audio (4.0, 0, 48000.0);
                b.audio (4.0, 0, 48000.0);
                result << "bar phase: a " << juce::String (a.barPhase(), 3) << ", b " << juce::String (b.barPhase(), 3) << " (quarters, should match)" << "\n";
                a.setEnabled (false);
                b.setEnabled (false);
            }
            report.replaceWithText (result);
            quit();
            return;
        }

        // Development: finds each free instrument's installer on GitHub (nothing is downloaded) and
        // draws the Free instruments window; writes a report and a picture beside it, and quits.
        // Development: a sample as Airloom reads it, written out as a WAV ("--to-wav <sample>|<wav>"), and quits.
        if (commandLine.contains ("--to-wav"))
        {
            const auto args = commandLine.fromFirstOccurrenceOf ("--to-wav", false, false).trim().unquoted();
            const juce::File sample (args.upToFirstOccurrenceOf ("|", false, false)), wavFile (args.fromFirstOccurrenceOf ("|", false, false));
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            juce::String error;
            if (auto clip = loadLoopClip (sample, formats, error))
            {
                wavFile.deleteFile();
                std::unique_ptr<juce::OutputStream> stream (wavFile.createOutputStream());
                juce::WavAudioFormat wav;
                if (auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (clip->sampleRate)
                                                                   .withNumChannels (clip->data.getNumChannels()).withBitsPerSample (24)))
                    writer->writeFromAudioSampleBuffer (clip->data, 0, clip->data.getNumSamples());
            }
            quit();
            return;
        }

        // Development: where Chop to pads would cut a sample ("--chop-test <sample>|<report>"), and quits.
        if (commandLine.contains ("--chop-test"))
        {
            const auto args = commandLine.fromFirstOccurrenceOf ("--chop-test", false, false).trim().unquoted();
            const juce::File sample (args.upToFirstOccurrenceOf ("|", false, false)), report (args.fromFirstOccurrenceOf ("|", false, false));
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            juce::String error, result;
            if (auto clip = loadLoopClip (sample, formats, error))
            {
                const double sr = clip->sampleRate;
                result << sample.getFileName() << ": " << juce::String (clip->data.getNumSamples() / sr, 3) << " s" << juce::newLine;
                for (const auto& c : Chopper::byHits (clip->data, sr, 0, clip->data.getNumSamples(), 32))
                    result << juce::String (c.start / sr, 3) << " s  " << Chopper::kindName (c.kind)
                           << "  (" << juce::String ((c.end - c.start) / sr, 3) << " s, strength " << juce::String (c.strength, 1) << ", new lows/mids/highs " << juce::String (c.rise[0], 2) << "/" << juce::String (c.rise[1], 2) << "/" << juce::String (c.rise[2], 2) << ")" << juce::newLine;

                // The kit Chop to pads makes, and how it sounds: the hits one after another (<report>.wav).
                const auto kit = Chopper::singleHits (clip->data, sr, 0, clip->data.getNumSamples(), 16);
                result << juce::newLine << "KIT (" << (int) kit.size() << " pads)" << juce::newLine;
                const int gap = (int) (0.35 * sr);
                int total = 0;
                for (const auto& c : kit)
                {
                    result << juce::String (c.start / sr, 3) << " s  " << Chopper::kindName (c.kind) << "  " << juce::String ((c.end - c.start) / sr, 3) << " s" << juce::newLine;
                    total += c.end - c.start + gap;
                }
                juce::AudioBuffer<float> preview (clip->data.getNumChannels(), juce::jmax (1, total));
                preview.clear();
                int at = 0;
                for (const auto& c : kit)
                {
                    const int n = c.end - c.start;
                    for (int ch = 0; ch < preview.getNumChannels(); ++ch)
                        preview.copyFrom (ch, at, clip->data, ch, c.start, n);
                    const int fade = juce::jmin ((int) (0.08 * sr), (int) (n * 0.4));   // as the pads fade
                    for (int ch = 0; ch < preview.getNumChannels(); ++ch)
                        preview.applyGainRamp (ch, at + n - fade, fade, 1.0f, 0.0f);
                    at += n + gap;
                }
                const auto wavFile = report.withFileExtension ("wav");
                wavFile.deleteFile();
                std::unique_ptr<juce::OutputStream> stream (wavFile.createOutputStream());
                juce::WavAudioFormat wav;
                if (auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (sr)
                                                                   .withNumChannels (preview.getNumChannels()).withBitsPerSample (24)))
                    writer->writeFromAudioSampleBuffer (preview, 0, preview.getNumSamples());
            }
            else
                result << "FAILED " << error;
            report.replaceWithText (result);
            quit();
            return;
        }

        // Development: every built-in effect chain in a set, run hard for a while with loud test
        // signals, to find one that runs away ("--fx-stress <set>|<report>"), and quits.
        if (commandLine.contains ("--fx-stress"))
        {
            const auto args = commandLine.fromFirstOccurrenceOf ("--fx-stress", false, false).trim().unquoted();
            const juce::File setFile (args.upToFirstOccurrenceOf ("|", false, false)), report (args.fromFirstOccurrenceOf ("|", false, false));
            juce::String result;
            if (auto xml = juce::XmlDocument::parse (setFile))
            {
                FxChain::tempoBpm = xml->getDoubleAttribute ("bpm", 120.0);
                const double sr = 48000.0;
                const int block = 512, seconds = 60;
                int index = 0;
                std::function<void (const juce::XmlElement&, juce::String)> walk = [&] (const juce::XmlElement& e, juce::String owner)
                {
                    const auto name = e.getStringAttribute ("name", e.getStringAttribute ("label", e.getStringAttribute ("pluginName")));
                    if (name.isNotEmpty())
                        owner = e.getTagName() + " " + name;
                    for (auto* c : e.getChildIterator())
                    {
                        if (c->hasTagName ("Fx"))
                        {
                            const auto fx = FxSettings::fromXml (c);
                            FxChain chain;
                            chain.prepare (sr, block);
                            chain.setSettings (fx);
                            const int before = FxChain::runaways.load();
                            juce::AudioBuffer<float> b (2, block);
                            juce::Random rnd (++index);
                            float peak = 0.0f;
                            double phase = 0.0;
                            for (int k = 0; k < (int) (seconds * sr / block); ++k)
                            {
                                // 6 s phases: full-scale noise, a 40 Hz sine, a 1 kHz sine, bursts, silence (tails).
                                const int phaseNo = (int) (k * block / sr / 6.0) % 5;
                                const double freq = phaseNo == 1 ? 40.0 : 1000.0;
                                for (int i = 0; i < block; ++i)
                                {
                                    float x = 0.0f;
                                    if (phaseNo == 0) x = rnd.nextFloat() * 2.0f - 1.0f;
                                    else if (phaseNo == 1 || phaseNo == 2) x = (float) std::sin (phase);
                                    else if (phaseNo == 3) x = ((k / 20) % 2 == 0) ? rnd.nextFloat() * 2.0f - 1.0f : 0.0f;
                                    phase += 2.0 * juce::MathConstants<double>::pi * freq / sr;
                                    b.setSample (0, i, x);
                                    b.setSample (1, i, phaseNo == 2 ? -x : x);
                                }
                                chain.process (b, 0, block);
                                peak = juce::jmax (peak, b.getMagnitude (0, block));
                            }
                            const int caught = FxChain::runaways.load() - before;
                            result << (caught > 0 ? "RUNAWAY x" + juce::String (caught) + "  " : "ok  ") << owner
                                   << "  peak " << juce::String (juce::Decibels::gainToDecibels (peak), 1) << " dB" << juce::newLine;
                        }
                        else
                        {
                            walk (*c, owner);
                        }
                    }
                };
                walk (*xml, "Set");
            }
            else
                result << "FAILED to read " << setFile.getFullPathName();
            report.replaceWithText (result);
            quit();
            return;
        }

        // Development: every Auto-chop preset of a sample, as WAVs in a folder, with a report
        // ("--remix-test <sample>|<folder>"), and quits.
        if (commandLine.contains ("--half-test"))
        {
            // Both half-times of a drum loop, to compare by ear ("--half-test <sample>|<folder>").
            const auto args = commandLine.fromFirstOccurrenceOf ("--half-test", false, false).trim().unquoted();
            const juce::File sample (args.upToFirstOccurrenceOf ("|", false, false)), folder (args.fromFirstOccurrenceOf ("|", false, false));
            folder.createDirectory();
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            juce::String error;
            if (auto clip = loadLoopClip (sample, formats, error))
            {
                const int target = clip->data.getNumSamples() * 2;
                auto write = [&] (const juce::String& name, const LoopClip* made)
                {
                    const auto file = folder.getChildFile (name + ".wav");
                    file.deleteFile();
                    if (made == nullptr)
                        return;
                    juce::WavAudioFormat wav;
                    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
                    if (auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (made->sampleRate)
                                                                       .withNumChannels (made->data.getNumChannels()).withBitsPerSample (24)))
                        writer->writeFromAudioSampleBuffer (made->data, 0, made->data.getNumSamples());
                };
                const auto name = sample.getFileNameWithoutExtension().substring (0, 24).trim();
                write (name + " - original", clip.get());
                write (name + " - half-time stretched", TimeStretch::stretchLoop (*clip, target).get());
                write (name + " - half-time drums", HitSpread::spread (*clip, target).get());
                juce::StringArray times;
                for (const auto& h : HitSpread::findHits (clip->data, clip->sampleRate))
                    times.add (juce::String (h.attack / clip->sampleRate, 4));
                folder.getChildFile (name + " - hits.txt").replaceWithText (times.joinIntoString ("\n"));
            }
            quit();
            return;
        }

        if (commandLine.contains ("--remix-test"))
        {
            const auto args = commandLine.fromFirstOccurrenceOf ("--remix-test", false, false).trim().unquoted();
            const juce::File sample (args.upToFirstOccurrenceOf ("|", false, false)), folder (args.fromFirstOccurrenceOf ("|", false, false));
            folder.createDirectory();
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            juce::String error, result;
            if (auto clip = loadLoopClip (sample, formats, error))
            {
                const double sr = clip->sampleRate, seconds = clip->data.getNumSamples() / sr;
                const auto fit = TempoGuess::nearest (seconds, TempoGuess::fromName (sample.getFileNameWithoutExtension()) > 0.0
                                                                   ? TempoGuess::fromName (sample.getFileNameWithoutExtension()) : 120.0, 4);
                Remix::Source src;
                src.audio = &clip->data;
                src.sampleRate = sr;
                src.to = clip->data.getNumSamples();
                src.beats = fit.bars * 4.0;
                src.hits = Chopper::byHits (clip->data, sr, 0, src.to, 256, 0.06);
                result << sample.getFileName() << ": " << fit.bars << " bars at " << fit.bpm << " BPM, " << (int) src.hits.size() << " hits" << juce::newLine;
                for (int p = 0; p < Remix::numPresets; ++p)
                {
                    juce::Random rnd (p + 1);
                    LoopClip out;
                    out.sampleRate = sr;
                    out.data = Remix::render (src, Remix::recipe (p, src, rnd));
                    juce::WavAudioFormat wav;
                    const auto file = folder.getChildFile (juce::String (p + 1).paddedLeft ('0', 2) + " " + Remix::name (p) + ".wav");
                    file.deleteFile();
                    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
                    if (auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (sr)
                                                                       .withNumChannels (out.data.getNumChannels()).withBitsPerSample (24)))
                        writer->writeFromAudioSampleBuffer (out.data, 0, out.data.getNumSamples());
                    result << Remix::name (p) << ": peak " << juce::String (out.data.getMagnitude (0, out.data.getNumSamples()), 2)
                           << ", level " << juce::String (juce::Decibels::gainToDecibels (out.data.getRMSLevel (0, 0, out.data.getNumSamples())), 1) << " dB" << juce::newLine;
                }
            }
            else
                result << "FAILED " << error;
            folder.getChildFile ("report.txt").replaceWithText (result);
            quit();
            return;
        }

        if (commandLine.contains ("--free-instruments-test"))
        {
            const juce::File report (commandLine.fromFirstOccurrenceOf ("--free-instruments-test", false, false).trim().unquoted());
            juce::String result;
            for (const auto& e : FreeInstruments::all())
            {
                if (juce::String (e.repo).isEmpty())
                {
                    result << e.name << ": page " << e.page << "\n";
                    continue;
                }
                juce::String url, sha, error;
                const bool ok = FreeInstruments::resolve (e, url, sha, error);
                result << e.name << ": " << (ok ? url + (sha.isNotEmpty() ? " (sha256 " + sha.substring (0, 12) + "...)" : " (no checksum)") : "FAILED " + error)
                       << " - installed: " << FreeInstruments::findInstalled (e).size() << "\n";
            }
            juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
            {
                FreeInstrumentsPanel panel;
                panel.refresh();
                const auto image = panel.createComponentSnapshot (panel.getLocalBounds());
                juce::FileOutputStream out (report.withFileExtension ("png"));
                out.setPosition (0);
                out.truncate();
                juce::PNGImageFormat().writeImageToStream (image, out);
            }
            juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
            report.replaceWithText (result);
            quit();
            return;
        }

        // What installed instruments report about their presets; writes a report and quits.
        if (commandLine.contains ("--preset-probe"))
        {
            const juce::File report (commandLine.fromFirstOccurrenceOf ("--preset-probe", false, false).trim().unquoted());
            report.replaceWithText (PresetProbe::run());
            quit();
            return;
        }

        // Development: checks the crash log by crashing (writes a dump and a log line, no running marker).
        if (commandLine.contains ("--crash-test"))
        {
            juce::SystemStats::setApplicationCrashHandler (CrashLog::onCrash);
            CrashLog::writeLine ("crash test starting");
            const PluginGuard::Inside inside (PluginGuard::inAudio, PluginGuard::nameSlot ("Crash Test Plug-in"));
            volatile int* nowhere = nullptr;
            *nowhere = 1;
        }

        CrashLog::start();
        MainComponent::startupWarning = CrashLog::previousRunProblem();
        running = true;

        // The theme is picked before any window is built, so everything starts in it.
        {
            juce::PropertiesFile props (MainComponent::settingsOptions());
            Theme::applyPalette (Theme::paletteIndex (props.getValue ("theme")));
            lookAndFeel.refreshColours();
        }
        juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
        mainWindow = std::make_unique<MainWindow> (getApplicationName() + " - Audio Performance Rig");
        Theme::onSwitched = [] { TitleBar::tintAll(); };
        openFile (commandLine);
    }

    // A set double-clicked while Airloom is already open arrives here (one copy at a time).
    void anotherInstanceStarted (const juce::String& commandLine) override
    {
        if (mainWindow == nullptr)
            return;
        mainWindow->setMinimised (false);
        mainWindow->toFront (true);
        openFile (commandLine);
    }

    // Once the last session has come back, so the set opened replaces it.
    void openFile (const juce::String& commandLine)
    {
        if (commandLine.trim().isEmpty())
            return;
        juce::MessageManager::callAsync ([this, commandLine]
        {
            if (mainWindow != nullptr)
                if (auto* main = dynamic_cast<MainComponent*> (mainWindow->getContentComponent()))
                    main->openFromCommandLine (commandLine);
        });
    }

    void shutdown() override
    {
        Theme::onSwitched = nullptr;
        mainWindow = nullptr;
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
        if (running)
            CrashLog::stop();   // a proper quit: no "closed unexpectedly" next time
    }

    bool running = false;   // the app proper (not a self-test) is running

    void systemRequestedQuit() override { quit(); }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (const juce::String& name)
            : DocumentWindow (name, Theme::background, DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            auto* main = new MainComponent();
            setContentOwned (main, true);
            setResizable (true, true);
            setResizeLimits (900, 560, 10000, 10000);

            // Where it was last time (size and place; maximised once it's showing - maximising a window
            // that isn't shown yet can leave it minimised); the first time, large in the middle.
            const auto state = main->savedWindowState().trim();
            const bool maximised = state.startsWithIgnoreCase ("fs");
            if (! restoreWindowStateFromString (maximised ? state.substring (2).trim() : state))
            {
                if (auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
                    centreWithSize (juce::jmin (1440, display->userArea.getWidth() * 9 / 10),
                                    juce::jmin (960, display->userArea.getHeight() * 9 / 10));
                else
                    centreWithSize (getWidth(), getHeight());
            }

            setVisible (true);
            tintTitleBar();
            if (maximised)
                juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainWindow> (this)]
                {
                    if (auto* w = safe.getComponent())
                    {
                        w->setMinimised (false);
                        w->setFullScreen (true);
                    }
                });
        }

        ~MainWindow() override
        {
            if (auto* main = dynamic_cast<MainComponent*> (getContentComponent()))
                main->rememberWindowState (getWindowStateAsString());
        }

        void tintTitleBar()   { TitleBar::tint (*this); }

        void closeButtonPressed() override
        {
            JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
    };

private:
    Theme::LookAndFeel lookAndFeel;
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION (LiveRigApplication)
