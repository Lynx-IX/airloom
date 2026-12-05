#pragma once

#include <JuceHeader.h>
#include "LiveSet.h"
#include "Theme.h"

// The Settings window: Audio (the device), Look (theme, zoom), Layout (how the page behaves),
// Sync (MIDI clock to and from other apps and gear), Updates (whether to check for a newer Airloom).
class SettingsPanel : public juce::Component
{
public:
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

        tabs.setCurrentTabIndex (juce::jlimit (0, 5, tab), false);
        setSize (560, 560);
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
