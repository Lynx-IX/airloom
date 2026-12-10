#pragma once

#include <JuceHeader.h>
#include "LiveSet.h"
#include "Theme.h"

// The Settings window: Audio (the device), MIDI (controllers and learned controls), Plug-ins (what's
// found, scanning, ones being skipped), Look (theme, zoom), Layout (how the page behaves), Cue,
// Sync (MIDI clock to and from other apps and gear), Updates (whether to check for a newer Airloom).
class SettingsPanel : public juce::Component
{
public:
    enum Tab { audioTab, midiTab, pluginsTab, lookTab, layoutTab, cueTab, syncTab, updatesTab };
    static constexpr int panelWidth = 760, panelHeight = 580;

    std::function<void (int)> onTheme;
    std::function<void (float)> onZoom;
    std::function<void (bool)> onRearrange, onDockFolded, onSamplesFolded;
    juce::ToggleButton captureToggle;   // Look: draw in software, so OBS Window Capture sees the window
    juce::Label captureNote;

    SettingsPanel (juce::AudioDeviceManager& devices, int tab, float zoom, bool rearrange, bool dockFolded, bool samplesFolded)
    {
        addAndMakeVisible (tabs);
        tabs.setTabBarDepth (38);
        tabs.setOutline (0);
        tabs.setIndent (0);

        tabs.addTab ("Audio", Theme::panel, new AudioPage (devices), true);
        tabs.addTab ("MIDI", Theme::panel, &midi, false);
        tabs.addTab ("Plug-ins", Theme::panel, &plugins, false);

        auto* look = new juce::Component();
        look->addAndMakeVisible (themeLabel);
        look->addAndMakeVisible (themeBox);
        look->addAndMakeVisible (zoomLabel);
        look->addAndMakeVisible (zoomSlider);
        look->addAndMakeVisible (captureToggle);
        look->addAndMakeVisible (captureNote);
        captureToggle.setButtonText ("Show up in screen capture (OBS Window Capture)");
        captureNote.setText ("Draws the window without the graphics card, so apps like OBS can capture it. "
                             "Uses a little more CPU. Off is smoother on most computers.", juce::dontSendNotification);
        captureNote.setColour (juce::Label::textColourId, Theme::textDim);
        captureNote.setFont (juce::FontOptions (12.5f));
        themeLabel.setText ("Theme", juce::dontSendNotification);
        for (int i = 0; i < Theme::numPalettes; ++i)
            themeBox.addItem (Theme::palettes[i].name, i + 1);
        themeBox.setSelectedId (Theme::currentPalette + 1, juce::dontSendNotification);
        themeBox.onChange = [this] { if (onTheme) onTheme (themeBox.getSelectedId() - 1); };
        zoomLabel.setText ("Zoom", juce::dontSendNotification);
        zoomSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        zoomSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 60, 24);
        zoomSlider.setRange (60.0, 160.0, 10.0);
        zoomSlider.setValue (juce::roundToInt (zoom * 100.0f), juce::dontSendNotification);
        zoomSlider.textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v)) + "%"; };
        zoomSlider.updateText();
        zoomSlider.onDragEnd = [this] { if (onZoom) onZoom ((float) zoomSlider.getValue() / 100.0f); };
        zoomSlider.onValueChange = [this] { if (! zoomSlider.isMouseButtonDown() && onZoom) onZoom ((float) zoomSlider.getValue() / 100.0f); };
        look->setComponentID ("look");
        tabs.addTab ("Look", Theme::panel, look, true);

        auto* layout = new juce::Component();
        for (auto* t : { &rearrangeToggle, &dockToggle, &samplesToggle })
            layout->addAndMakeVisible (t);
        rearrangeToggle.setButtonText ("Rearrange groups to fit the window (off: keep the layout, scroll sideways)");
        dockToggle.setButtonText ("Fold the LIVE dock away");
        samplesToggle.setButtonText ("Fold the samples list away");
        rearrangeToggle.setToggleState (rearrange, juce::dontSendNotification);
        dockToggle.setToggleState (dockFolded, juce::dontSendNotification);
        samplesToggle.setToggleState (samplesFolded, juce::dontSendNotification);
        rearrangeToggle.onClick = [this] { if (onRearrange) onRearrange (rearrangeToggle.getToggleState()); };
        dockToggle.onClick = [this] { if (onDockFolded) onDockFolded (dockToggle.getToggleState()); };
        samplesToggle.onClick = [this] { if (onSamplesFolded) onSamplesFolded (samplesToggle.getToggleState()); };
        layout->setComponentID ("layout");
        tabs.addTab ("Layout", Theme::panel, layout, true);

        tabs.addTab ("Cue", Theme::panel, &cuePage, false);
        tabs.addTab ("Sync", Theme::panel, &sync, false);
        tabs.addTab ("Updates", Theme::panel, &updates, false);

        tabs.setCurrentTabIndex (juce::jlimit (0, (int) updatesTab, tab), false);
        setSize (panelWidth, panelHeight);
    }

    void paint (juce::Graphics& g) override   { g.fillAll (Theme::panel); }

    void resized() override
    {
        tabs.setBounds (getLocalBounds());

        // Each page sits under the tab bar: its controls go from its own top-left.
        const auto page = juce::Rectangle<int> (0, 0, getWidth(), getHeight() - tabs.getTabBarDepth()).reduced (28, 24);
        auto look = page;
        auto row = look.removeFromTop (30);
        themeLabel.setBounds (row.removeFromLeft (80));
        themeBox.setBounds (row.removeFromLeft (220));
        look.removeFromTop (14);
        row = look.removeFromTop (30);
        zoomLabel.setBounds (row.removeFromLeft (80));
        zoomSlider.setBounds (row.removeFromLeft (320));
        look.removeFromTop (18);
        captureToggle.setBounds (look.removeFromTop (30));
        captureNote.setBounds (look.removeFromTop (40).withTrimmedLeft (26));

        auto layout = page;
        for (auto* t : { &rearrangeToggle, &dockToggle, &samplesToggle })
        {
            t->setBounds (layout.removeFromTop (30));
            layout.removeFromTop (8);
        }
    }

    // A list in a page: rows of text, and a button drawn at the right end of each row.
    struct ListPage : public juce::Component, public juce::ListBoxModel, private juce::Timer
    {
        struct Row
        {
            juce::String main, second, tag, key;   // key: what the row's button acts on
        };

        ListPage()
        {
            addAndMakeVisible (list);
            list.setModel (this);
            list.setRowHeight (30);
            list.setColour (juce::ListBox::backgroundColourId, Theme::background);
            list.setColour (juce::ListBox::outlineColourId, Theme::panelEdge);
            list.setOutlineThickness (1);
            startTimer (1000);   // devices come and go, assignments get learned, scans finish
        }

        std::function<std::vector<Row>()> getRows;
        std::function<void (const juce::String& key)> onRowButton;
        juce::String rowButtonText;   // empty: no button on the rows
        juce::String emptyText;

        void refresh()
        {
            auto now = getRows ? getRows() : std::vector<Row> {};
            juce::String sig;
            for (const auto& r : now)
                sig << r.main << '|' << r.second << '|' << r.tag << '\n';
            if (sig != signature || ! built)
            {
                built = true;
                signature = sig;
                rows = std::move (now);
                list.updateContent();
                list.repaint();
                repaint();
            }
            refreshed();   // the text around the list, which can change on its own
        }

        int getNumRows() override   { return (int) rows.size(); }

        juce::Rectangle<int> buttonArea (int width, int height) const
        {
            return rowButtonText.isEmpty() ? juce::Rectangle<int>()
                                           : juce::Rectangle<int> (width - 78, 4, 70, height - 8);
        }

        void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool) override
        {
            if (! juce::isPositiveAndBelow (row, (int) rows.size()))
                return;
            const auto& r = rows[(size_t) row];
            if (row % 2 == 1)
                g.fillAll (Theme::panel.withAlpha (0.35f));
            auto area = juce::Rectangle<int> (0, 0, width, height).reduced (10, 0);
            if (auto b = buttonArea (width, height); ! b.isEmpty())
            {
                area.setRight (b.getX() - 8);
                g.setColour (Theme::raised);
                g.fillRoundedRectangle (b.toFloat(), 4.0f);
                g.setColour (Theme::text);
                g.setFont (juce::FontOptions (12.5f));
                g.drawText (rowButtonText, b, juce::Justification::centred);
            }
            const int third = area.getWidth() / 3;
            g.setColour (Theme::text);
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            g.drawText (r.main, area.removeFromLeft (third + third / 2).withTrimmedRight (8), juce::Justification::centredLeft, true);
            g.setColour (Theme::textDim);
            g.setFont (juce::FontOptions (13.0f));
            g.drawText (r.tag, area.removeFromRight (juce::jmin (110, area.getWidth() / 3)), juce::Justification::centredRight, true);
            g.drawText (r.second, area.withTrimmedRight (8), juce::Justification::centredLeft, true);
        }

        void listBoxItemClicked (int row, const juce::MouseEvent& e) override
        {
            if (! juce::isPositiveAndBelow (row, (int) rows.size()) || ! onRowButton)
                return;
            if (buttonArea (list.getVisibleRowWidth(), list.getRowHeight()).contains (e.getPosition()))
            {
                const auto key = rows[(size_t) row].key;
                juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<ListPage> (this), key]
                {
                    if (safe != nullptr && safe->onRowButton)
                    {
                        safe->onRowButton (key);
                        safe->refresh();
                    }
                });
            }
        }

        void paintOverChildren (juce::Graphics& g) override
        {
            if (rows.empty() && emptyText.isNotEmpty())
            {
                g.setColour (Theme::textDim);
                g.setFont (juce::FontOptions (13.5f));
                g.drawFittedText (emptyText, list.getBounds().reduced (16), juce::Justification::centred, 3);
            }
        }

    protected:
        virtual void refreshed() {}
        juce::ListBox list;
        std::vector<Row> rows;

    private:
        void timerCallback() override
        {
            if (isShowing())
                refresh();
        }
        juce::String signature;
        bool built = false;
    };

    // MIDI: what each connected controller does, and every control learned (with a way to forget one).
    struct MidiPage : public ListPage
    {
        MidiPage()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &devicesTitle, &devices, &learnedTitle, &hint })
                addAndMakeVisible (c);
            devicesTitle.setText ("Controllers", juce::dontSendNotification);
            learnedTitle.setText ("Learned controls", juce::dontSendNotification);
            for (auto* l : { &devicesTitle, &learnedTitle })
                l->setFont (juce::FontOptions (15.0f, juce::Font::bold));
            devices.setColour (juce::Label::textColourId, Theme::text);
            devices.setFont (juce::FontOptions (13.5f));
            devices.setJustificationType (juce::Justification::topLeft);
            hint.setText ("To give anything a MIDI control: right-click its fader, button or knob > Learn MIDI control, then move "
                          "the control. Ones marked \"this set\" travel with the set; the rest stay on this computer.",
                          juce::dontSendNotification);
            hint.setColour (juce::Label::textColourId, Theme::textDim);
            hint.setFont (juce::FontOptions (13.0f));
            hint.setJustificationType (juce::Justification::topLeft);
            rowButtonText = "Forget";
            emptyText = "Nothing learned yet.";
        }

        std::function<juce::StringArray()> getDevices;

        void resized() override
        {
            auto r = getLocalBounds().reduced (28, 20);
            devicesTitle.setBounds (r.removeFromTop (24));
            devices.setBounds (r.removeFromTop (juce::jlimit (22, 120, deviceLines * 17 + 6)));
            r.removeFromTop (12);
            auto titleRow = r.removeFromTop (24);
            learnedTitle.setBounds (titleRow);
            hint.setBounds (r.removeFromBottom (40));
            r.removeFromBottom (6);
            list.setBounds (r);
        }

        juce::Label devicesTitle, devices, learnedTitle, hint;

    private:
        void refreshed() override
        {
            learnedTitle.setText ("Learned controls (" + juce::String ((int) rows.size()) + ")", juce::dontSendNotification);
            const auto lines = getDevices ? getDevices() : juce::StringArray();
            devices.setText (lines.isEmpty() ? juce::String ("No MIDI controllers connected.") : lines.joinIntoString ("\n"),
                             juce::dontSendNotification);
            if (std::exchange (deviceLines, juce::jmax (1, lines.size())) != deviceLines)
                resized();
        }
        int deviceLines = 1;
    };
    MidiPage midi;

    // Plug-ins: the VST3s found, scanning for more, and any being skipped because they crashed.
    struct PluginsPage : public ListPage
    {
        PluginsPage()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &summary, &scanButton, &freeButton, &problems, &retryButton })
                addAndMakeVisible (c);
            summary.setFont (juce::FontOptions (15.0f, juce::Font::bold));
            scanButton.setButtonText ("Scan for plug-ins...");
            freeButton.setButtonText ("Free instruments...");
            retryButton.setButtonText ("Try them again");
            for (auto* b : { &scanButton, &freeButton, &retryButton })
                b->setWantsKeyboardFocus (false);
            scanButton.onClick = [this] { if (onScan) onScan(); };
            freeButton.onClick = [this] { if (onFreeInstruments) onFreeInstruments(); };
            retryButton.onClick = [this] { if (onRetry) onRetry(); refresh(); };
            problems.setColour (juce::Label::textColourId, Theme::warn);
            problems.setFont (juce::FontOptions (13.0f));
            problems.setJustificationType (juce::Justification::topLeft);
            emptyText = "No plug-ins found yet. Scan for plug-ins finds the VST3 instruments and effects on this computer.";
        }

        std::function<void()> onScan, onFreeInstruments, onRetry;
        std::function<juce::StringArray()> getProblems;   // plug-ins being skipped, and why

        void resized() override
        {
            auto r = getLocalBounds().reduced (28, 20);
            auto top = r.removeFromTop (30);
            freeButton.setBounds (top.removeFromRight (150));
            top.removeFromRight (8);
            scanButton.setBounds (top.removeFromRight (160));
            summary.setBounds (top);
            r.removeFromTop (12);
            if (problemLines > 0)
            {
                auto bottom = r.removeFromBottom (juce::jmax (32, problemLines * 18 + 6));
                retryButton.setBounds (bottom.removeFromRight (130).withHeight (28));
                bottom.removeFromRight (10);
                problems.setBounds (bottom);
                r.removeFromBottom (8);
            }
            problems.setVisible (problemLines > 0);
            retryButton.setVisible (problemLines > 0);
            list.setBounds (r);
        }

        juce::Label summary, problems;
        juce::TextButton scanButton, freeButton, retryButton;

    private:
        void refreshed() override
        {
            int instruments = 0;
            for (const auto& r : rows)
                instruments += r.tag.startsWith ("Instrument") ? 1 : 0;
            summary.setText (rows.empty() ? juce::String ("No plug-ins yet")
                                          : juce::String (instruments) + (instruments == 1 ? " instrument, " : " instruments, ")
                                                + juce::String ((int) rows.size() - instruments)
                                                + ((int) rows.size() - instruments == 1 ? " effect" : " effects"),
                             juce::dontSendNotification);
            const auto lines = getProblems ? getProblems() : juce::StringArray();
            problems.setText (lines.joinIntoString ("\n"), juce::dontSendNotification);
            if (std::exchange (problemLines, lines.size()) != problemLines)
                resized();
        }
        int problemLines = 0;
    };
    PluginsPage plugins;

    // The cue output: headphones on outputs 3-4 - a click, previews, and some of the main mix.
    struct CuePage : public juce::Component
    {
        CuePage()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &onToggle, &status, &clickLabel, &clickBox, &clickLevelLabel,
                                                                     &clickLevel, &mainLabel, &mainLevel, &about })
                addAndMakeVisible (c);
            onToggle.setButtonText ("Cue output on outputs 3-4 (headphones)");
            status.setColour (juce::Label::textColourId, Theme::textDim);
            clickLabel.setText ("Click", juce::dontSendNotification);
            clickBox.addItem ("Off", 1);
            clickBox.addItem ("While counting in and recording", 2);
            clickBox.addItem ("Always", 3);
            clickLevelLabel.setText ("Click level", juce::dontSendNotification);
            mainLabel.setText ("Main mix in the cue", juce::dontSendNotification);
            for (auto* s : { &clickLevel, &mainLevel })
            {
                s->setSliderStyle (juce::Slider::LinearHorizontal);
                s->setRange (0.0, 1.0, 0.01);
                s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 60, 24);
                s->textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; };
            }
            about.setText ("The cue is for your ears only: the click, samples you preview (CUE in the sample editor, or a "
                           "sample's menu > Preview), and as much of the main mix as you like - the audience hears outputs 1-2 "
                           "as always. On a MOTU M4, outputs 3-4 are LINE OUT 3 and 4 on the back (the headphone socket plays "
                           "1-2): for headphones, an adapter from those two jacks to a 3.5 mm socket, or a small headphone amp.",
                           juce::dontSendNotification);
            about.setColour (juce::Label::textColourId, Theme::textDim);
            about.setFont (juce::FontOptions (13.5f));
            about.setJustificationType (juce::Justification::topLeft);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (28, 24);
            auto row = r.removeFromTop (30);
            onToggle.setBounds (row.removeFromLeft (320));
            status.setBounds (row);
            for (auto [label, control] : { std::pair<juce::Component*, juce::Component*> { &clickLabel, &clickBox },
                                           { &clickLevelLabel, &clickLevel }, { &mainLabel, &mainLevel } })
            {
                r.removeFromTop (12);
                row = r.removeFromTop (30);
                label->setBounds (row.removeFromLeft (180));
                control->setBounds (row.removeFromLeft (300));
            }
            r.removeFromTop (16);
            about.setBounds (r.removeFromTop (140));
        }

        juce::ToggleButton onToggle;
        juce::Label status, clickLabel, clickLevelLabel, mainLabel, about;
        juce::ComboBox clickBox;
        juce::Slider clickLevel, mainLevel;
    };
    CuePage cuePage;

    // MIDI clock: send Airloom's tempo to another app or device, or follow one.
    struct SyncPage : public juce::Component
    {
        SyncPage()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &linkToggle, &linkStatus, &outLabel, &outBox, &inLabel, &inBox, &about, &visualsToggle })
                addAndMakeVisible (c);
            visualsToggle.setButtonText ("Send to visuals (LumaTRX) - each loop's level and hits, on this computer");
            linkToggle.setButtonText ("Ableton Link (Live, Bitwig, iPad apps... on this network)");
            linkStatus.setColour (juce::Label::textColourId, Theme::textDim);
            outLabel.setText ("Send MIDI clock to", juce::dontSendNotification);
            inLabel.setText ("Follow MIDI clock from", juce::dontSendNotification);
            about.setText ("Link shares tempo and the bar with apps on the same network, wired or Wi-Fi; with others in the "
                           "session, Airloom follows it (loops already playing keep their timing).\n\n"
                           "MIDI clock shares a tempo with FL Studio, drum machines and most music software. Sending: the other side "
                           "follows Airloom's BPM, and starts on the bar when loops start (Stop when everything stops). Following: "
                           "Airloom's BPM follows the other side, and its Start becomes bar 1.\n\n"
                           "With FL Studio on this computer, use a virtual MIDI cable such as loopMIDI: pick it here, and in FL's "
                           "MIDI settings set it to receive (External sync) or send (Send master sync). Between two computers, "
                           "use a MIDI cable or interface.",
                           juce::dontSendNotification);
            about.setColour (juce::Label::textColourId, Theme::textDim);
            about.setFont (juce::FontOptions (13.5f));
            about.setJustificationType (juce::Justification::topLeft);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (28, 24);
            auto row = r.removeFromTop (30);
            linkToggle.setBounds (row.removeFromLeft (360));
            linkStatus.setBounds (row);
            r.removeFromTop (18);
            row = r.removeFromTop (30);
            outLabel.setBounds (row.removeFromLeft (180));
            outBox.setBounds (row.removeFromLeft (280));
            r.removeFromTop (12);
            row = r.removeFromTop (30);
            inLabel.setBounds (row.removeFromLeft (180));
            inBox.setBounds (row.removeFromLeft (280));
            r.removeFromTop (12);
            visualsToggle.setBounds (r.removeFromTop (30));
            r.removeFromTop (12);
            about.setBounds (r.removeFromTop (180));
        }

        juce::ToggleButton linkToggle, visualsToggle;
        juce::Label linkStatus, outLabel, inLabel, about;
        juce::ComboBox outBox, inBox;
    };
    SyncPage sync;

    // Whether Airloom looks for a newer version, and what it says about it.
    struct UpdatesPage : public juce::Component
    {
        UpdatesPage()
        {
            for (auto* c : std::initializer_list<juce::Component*> { &checkToggle, &checkNow, &about, &status })
                addAndMakeVisible (c);
            checkToggle.setButtonText ("Check for a newer Airloom when it starts (once a day)");
            checkNow.setButtonText ("Check now");
            about.setText ("Airloom asks GitHub, where its source code lives, for the latest version number - nothing about you "
                           "or your computer is sent. When a newer one is out, an UPDATE button appears at the top of the window; "
                           "it opens the shop page where you got Airloom, to download the new installer.",
                           juce::dontSendNotification);
            about.setColour (juce::Label::textColourId, Theme::textDim);
            about.setFont (juce::FontOptions (13.5f));
            about.setJustificationType (juce::Justification::topLeft);
            status.setFont (juce::FontOptions (14.0f));
            status.setJustificationType (juce::Justification::topLeft);
            checkNow.setWantsKeyboardFocus (false);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced (28, 24);
            checkToggle.setBounds (r.removeFromTop (30));
            r.removeFromTop (8);
            about.setBounds (r.removeFromTop (76));
            r.removeFromTop (10);
            auto row = r.removeFromTop (32);
            checkNow.setBounds (row.removeFromLeft (130));
            row.removeFromLeft (14);
            status.setBounds (row);
        }

        juce::ToggleButton checkToggle;
        juce::TextButton checkNow;
        juce::Label about, status;
    };
    UpdatesPage updates;

private:
    // The device picker, with a word on getting the lowest latency under it.
    struct AudioPage : public juce::Component
    {
        explicit AudioPage (juce::AudioDeviceManager& devices)
            : selector (devices, 0, LiveSet::maxDeviceInputs, 0, 2, false, false, true, false)
        {
            addAndMakeVisible (selector);
            addAndMakeVisible (hint);
            hint.setText ("For the lowest delay when playing live, choose ASIO as the type and pick your interface's ASIO driver "
                          "(most interfaces come with one). Then use the smallest buffer that plays without crackles.",
                          juce::dontSendNotification);
            hint.setColour (juce::Label::textColourId, Theme::textDim);
            hint.setFont (juce::FontOptions (13.5f));
            hint.setJustificationType (juce::Justification::topLeft);
        }

        void resized() override
        {
            auto r = getLocalBounds();
            hint.setBounds (r.removeFromBottom (56).reduced (20, 6));
            selector.setBounds (r);
        }

        juce::AudioDeviceSelectorComponent selector;
        juce::Label hint;
    };

    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    juce::Label themeLabel, zoomLabel;
    juce::ComboBox themeBox;
    juce::Slider zoomSlider;
    juce::ToggleButton rearrangeToggle, dockToggle, samplesToggle;
};
