#pragma once

#include <JuceHeader.h>
#include "Theme.h"

// Free instruments, kept out of Airloom's own download so nobody pays for space they don't want.
// Set > Free instruments (or the instrument menus, or the tick box in Airloom's setup) offers them:
//  - Surge XT, Odin 2 and Dexed are open source (GPLv3). Airloom fetches each one's own installer
//    from its official GitHub releases (the latest version), checks it, and starts it: the
//    installer asks before it installs anything, as usual.
//  - Vital and Zyklop are free but not open source, and need an account: Airloom opens their
//    official pages.
// Whatever is installed is picked up straight away - no scanning needed.
namespace FreeInstruments
{
    struct Entry
    {
        const char* name;
        const char* by;
        const char* about;
        const char* licence;
        const char* repo;       // GitHub owner/name of its official releases; empty = a page to visit
        const char* asset;      // the Windows installer among the release's files (wildcard)
        const char* page;       // its official page
        const char* vst3;       // what its plug-in is called on disk (wildcard)
        int megabytes;          // roughly, the download
    };

    inline const std::vector<Entry>& all()
    {
        static const std::vector<Entry> entries {
            { "Surge XT", "the Surge Synth Team", "A big hybrid synth with thousands of presets: pads, basses, leads, textures.",
              "GPLv3", "surge-synthesizer/releases-xt", "surge-xt-win64-*-setup.exe", "https://surge-synthesizer.github.io/", "Surge XT*.vst3", 185 },
            { "Odin 2", "TheWaveWarden", "A warm, analogue-style synth with three oscillators and a lot of character.",
              "GPLv3", "TheWaveWarden/odin2", "*WinInstaller.exe", "https://thewavewarden.com/odin2", "Odin2*.vst3", 40 },
            { "Dexed", "Pascal Gauthier and contributors", "FM synth modelled on the Yamaha DX7: electric pianos, bells, glassy keys, basses.",
              "GPLv3", "asb2m10/dexed", "Dexed-*-win.exe", "https://asb2m10.github.io/dexed/", "Dexed*.vst3", 13 },
            { "Vital", "Matt Tytel", "Spectral wavetable synth with a huge sound. Free with an account on its site.",
              "free, its own licence", "", "", "https://vital.audio/", "Vital*.vst3", 0 },
            { "Zyklop", "Dawesome", "Rhythmic, pulsing synth. Free with a Tracktion account.",
              "free, its own licence", "", "", "https://www.dawesomemusic.com/zyklop", "Zyklop*.vst3", 0 },
        };
        return entries;
    }

    // Where Windows keeps VST3 plug-ins: for everyone, and for this user.
    juce::Array<juce::File> vst3Folders();

    // The installed plug-in files (.vst3) that look like this entry's, in the VST3 folders.
    juce::Array<juce::File> findInstalled (const Entry& e);

    // The installer to fetch: its address in the latest official release, and its SHA-256 when GitHub
    // gives one. Blocking (call it off the message thread). False, with 'error' set, if it can't be found.
    bool resolve (const Entry& e, juce::String& url, juce::String& sha256, juce::String& error);

    // Only these addresses are ever fetched: the entry's own releases on GitHub.
    inline bool isOfficial (const Entry& e, const juce::String& url)
    {
        return juce::String (e.repo).isNotEmpty() && url.startsWith ("https://github.com/" + juce::String (e.repo) + "/releases/download/")
            && ! url.containsAnyOf (" \"'<>\\");
    }

    // Starts the installer (Windows asks for permission if it needs it) and waits until it's closed or
    // 'stop' says to give up. False if it couldn't be started.
    bool runInstaller (const juce::File& installer, std::function<bool()> stop);
}

// The window: each instrument with who made it, its licence, and a button to get it.
class FreeInstrumentsPanel : public juce::Component, private juce::Timer, private juce::Thread
{
public:
    // Is it known to Airloom already? And: add these plug-in files to Airloom's list (message thread).
    std::function<bool (const FreeInstruments::Entry&)> isKnown;
    std::function<void (const juce::Array<juce::File>&)> addPlugins;
    std::function<void()> onScan;   // "Find my own plug-ins": the plug-in scanner

    FreeInstrumentsPanel();
    ~FreeInstrumentsPanel() override;

    void installAll();   // every open-source one that isn't installed, one after another
    void refresh();
    void pickUpInstalled();   // plug-ins installed meanwhile join Airloom's list

    void paint (juce::Graphics& g) override;
    void resized() override;

private:
    struct Row
    {
        juce::Label title, credit, about, status;
        juce::TextButton button;
        juce::HyperlinkButton site;
    };

    void timerCallback() override;
    void run() override;
    void queue (int index);
    void setStatus (int index, const juce::String& s);
    juce::String statusOf (int index);

    juce::Label heading, explanation, footnote;
    juce::TextButton allButton { "Install all three" }, scanButton { "Find my own plug-ins..." };
    juce::OwnedArray<Row> rows;

    juce::CriticalSection lock;
    std::vector<int> waiting;           // queued for the worker
    int working = -1;                   // the one the worker is on
    std::map<int, juce::String> statuses;
    int ticks = 0;
};
