#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include "FreeInstruments.h"
#include "AppFolder.h"

using namespace FreeInstruments;

juce::Array<juce::File> FreeInstruments::vst3Folders()
{
    const auto common = juce::SystemStats::getEnvironmentVariable ("CommonProgramFiles", "C:\\Program Files\\Common Files");
    juce::Array<juce::File> folders { juce::File (common).getChildFile ("VST3"),
                                      juce::File::getSpecialLocation (juce::File::windowsLocalAppData).getChildFile ("Programs\\Common\\VST3") };
    return folders;
}

juce::Array<juce::File> FreeInstruments::findInstalled (const Entry& e)
{
    juce::Array<juce::File> found;
    // A few folders deep (makers often put theirs in a folder of their own), but never inside a plug-in.
    std::function<void (const juce::File&, int)> look = [&] (const juce::File& folder, int depth)
    {
        for (const auto& f : folder.findChildFiles (juce::File::findFilesAndDirectories, false, "*"))
        {
            if (f.hasFileExtension ("vst3"))
            {
                if (f.getFileName().matchesWildcard (e.vst3, true))
                    found.add (f);
            }
            else if (f.isDirectory() && depth < 3)
            {
                look (f, depth + 1);
            }
        }
    };
    for (const auto& folder : vst3Folders())
        if (folder.isDirectory())
            look (folder, 0);
    return found;
}

bool FreeInstruments::resolve (const Entry& e, juce::String& url, juce::String& sha256, juce::String& error)
{
    const auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                             .withExtraHeaders ("User-Agent: Airloom\r\nAccept: application/vnd.github+json")
                             .withConnectionTimeoutMs (10000);
    std::unique_ptr<juce::InputStream> stream (juce::URL ("https://api.github.com/repos/" + juce::String (e.repo) + "/releases/latest")
                                                   .createInputStream (options));
    if (stream == nullptr)
    {
        error = "Couldn't reach GitHub - check the internet connection";
        return false;
    }
    const auto release = juce::JSON::parse (stream->readEntireStreamAsString());
    if (const auto* assets = release["assets"].getArray())
        for (const auto& a : *assets)
            if (a["name"].toString().matchesWildcard (e.asset, true))
            {
                url = a["browser_download_url"].toString();
                const auto digest = a["digest"].toString();
                sha256 = digest.startsWithIgnoreCase ("sha256:") ? digest.substring (7).toLowerCase() : juce::String();
                if (! isOfficial (e, url))
                {
                    error = "The download wasn't on " + juce::String (e.name) + "'s own page - not fetched";
                    return false;
                }
                return true;
            }
    error = "Couldn't find the Windows installer in " + juce::String (e.name) + "'s latest release";
    return false;
}

bool FreeInstruments::runInstaller (const juce::File& installer, std::function<bool()> stop)
{
    const auto path = installer.getFullPathName();
    SHELLEXECUTEINFOW info {};
    info.cbSize = sizeof (info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"open";
    info.lpFile = path.toWideCharPointer();
    info.nShow = SW_SHOWNORMAL;
    if (! ShellExecuteExW (&info) || info.hProcess == nullptr)
        return false;   // not started (or permission refused)

    while (WaitForSingleObject (info.hProcess, 250) == WAIT_TIMEOUT)
        if (stop != nullptr && stop())
            break;
    CloseHandle (info.hProcess);
    return true;
}

//==============================================================================
FreeInstrumentsPanel::FreeInstrumentsPanel() : juce::Thread ("Free instruments")
{
    heading.setText ("Free instruments", juce::dontSendNotification);
    heading.setFont (Theme::heading (17.0f, 0.12f));
    explanation.setText ("Instruments to play from your keyboard or Fire, free from the people who make them. They aren't part of "
                         "Airloom's download, so you only get the ones you want. Each comes from its official page, and its own "
                         "installer asks before installing.", juce::dontSendNotification);
    explanation.setColour (juce::Label::textColourId, Theme::textDim);
    explanation.setMinimumHorizontalScale (1.0f);
    footnote.setText ("Surge XT, Odin 2 and Dexed are open source (GNU GPL v3); their source is on their pages. Vital and Zyklop "
                      "are free under their own licences. Thank you to everyone who made them.", juce::dontSendNotification);
    footnote.setColour (juce::Label::textColourId, Theme::textDim);
    footnote.setFont (juce::FontOptions (12.5f));
    for (auto* c : std::initializer_list<juce::Component*> { &heading, &explanation, &footnote, &allButton, &scanButton })
        addAndMakeVisible (c);
    allButton.onClick = [this] { installAll(); };
    scanButton.onClick = [this] { if (onScan) onScan(); };
    scanButton.setTooltip ("Already have VST3 instruments? Scan for them");

    const auto& entries = FreeInstruments::all();
    for (int i = 0; i < (int) entries.size(); ++i)
    {
        const auto& e = entries[(size_t) i];
        auto* r = rows.add (new Row());
        r->title.setText (e.name, juce::dontSendNotification);
        r->title.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        r->credit.setText ("by " + juce::String (e.by) + "  -  " + e.licence
                               + (e.megabytes > 0 ? "  -  about " + juce::String (e.megabytes) + " MB" : juce::String()),
                           juce::dontSendNotification);
        r->credit.setColour (juce::Label::textColourId, Theme::textDim);
        r->credit.setFont (juce::FontOptions (12.5f));
        r->about.setText (e.about, juce::dontSendNotification);
        r->about.setFont (juce::FontOptions (13.5f));
        r->status.setFont (juce::FontOptions (12.5f));
        r->status.setColour (juce::Label::textColourId, Theme::accent);
        r->site.setButtonText ("Its page");
        r->site.setURL (juce::URL (e.page));
        r->site.setFont (juce::FontOptions (12.5f), false, juce::Justification::centredLeft);
        r->site.setColour (juce::HyperlinkButton::textColourId, Theme::accent);
        r->button.onClick = [this, i]
        {
            const auto& entry = FreeInstruments::all()[(size_t) i];
            if (juce::String (entry.repo).isEmpty())
            {
                juce::URL (entry.page).launchInDefaultBrowser();
                setStatus (i, "Opened its page - once it's installed, it shows up here and in Airloom");
            }
            else
            {
                queue (i);
            }
        };
        for (auto* c : std::initializer_list<juce::Component*> { &r->title, &r->credit, &r->about, &r->status, &r->button, &r->site })
            addAndMakeVisible (c);
    }

    setSize (640, 120 + 74 * (int) entries.size() + 100);
    pickUpInstalled();
    refresh();
    startTimer (500);
}

FreeInstrumentsPanel::~FreeInstrumentsPanel()
{
    stopTimer();
    signalThreadShouldExit();
    stopThread (4000);
}

void FreeInstrumentsPanel::paint (juce::Graphics& g)
{
    g.fillAll (Theme::panel);
    g.setColour (Theme::panelEdge);
    for (auto* r : rows)
        g.fillRect (r->title.getX(), r->title.getY() - 7, getWidth() - 2 * r->title.getX(), 1);
}

void FreeInstrumentsPanel::resized()
{
    auto area = getLocalBounds().reduced (22, 18);
    auto top = area.removeFromTop (28);
    allButton.setBounds (top.removeFromRight (150).withSizeKeepingCentre (150, 28));
    heading.setBounds (top);
    explanation.setBounds (area.removeFromTop (56));
    area.removeFromTop (10);
    auto bottom = area.removeFromBottom (70);
    scanButton.setBounds (bottom.removeFromTop (28).removeFromLeft (190));
    footnote.setBounds (bottom.withTrimmedTop (4));
    for (auto* r : rows)
    {
        auto row = area.removeFromTop (74).withTrimmedTop (4);
        auto right = row.removeFromRight (150);
        r->button.setBounds (right.removeFromTop (30));
        r->site.setBounds (right.removeFromTop (22));
        auto line = row.removeFromTop (22);
        r->title.setBounds (line.removeFromLeft (100));
        r->credit.setBounds (line);
        r->about.setBounds (row.removeFromTop (20));
        r->status.setBounds (row.removeFromTop (20));
    }
}

void FreeInstrumentsPanel::setStatus (int index, const juce::String& s)
{
    const juce::ScopedLock sl (lock);
    statuses[index] = s;
}

juce::String FreeInstrumentsPanel::statusOf (int index)
{
    const juce::ScopedLock sl (lock);
    auto it = statuses.find (index);
    return it != statuses.end() ? it->second : juce::String();
}

void FreeInstrumentsPanel::queue (int index)
{
    {
        const juce::ScopedLock sl (lock);
        if (working == index || std::find (waiting.begin(), waiting.end(), index) != waiting.end())
            return;
        waiting.push_back (index);
        statuses[index] = working >= 0 ? "Waiting for the one before it..." : "Starting...";
    }
    if (! isThreadRunning())
        startThread();
    refresh();
}

void FreeInstrumentsPanel::installAll()
{
    const auto& entries = FreeInstruments::all();
    for (int i = 0; i < (int) entries.size(); ++i)
        if (juce::String (entries[(size_t) i].repo).isNotEmpty() && ! (isKnown != nullptr && isKnown (entries[(size_t) i]))
            && FreeInstruments::findInstalled (entries[(size_t) i]).isEmpty())
            queue (i);
}

// Plug-ins installed (by us, by hand, or from a page we opened) that Airloom doesn't know yet join its list.
void FreeInstrumentsPanel::pickUpInstalled()
{
    if (addPlugins == nullptr || isKnown == nullptr)
        return;
    for (const auto& e : FreeInstruments::all())
        if (! isKnown (e))
            if (const auto files = FreeInstruments::findInstalled (e); ! files.isEmpty())
                addPlugins (files);
}

void FreeInstrumentsPanel::refresh()
{
    const auto& entries = FreeInstruments::all();
    int busy;
    {
        const juce::ScopedLock sl (lock);
        busy = working;
    }
    bool anyToInstall = false;
    for (int i = 0; i < rows.size(); ++i)
    {
        const auto& e = entries[(size_t) i];
        auto* r = rows[i];
        const bool installed = (isKnown != nullptr && isKnown (e)) || ! FreeInstruments::findInstalled (e).isEmpty();
        const bool queued = [&]
        {
            const juce::ScopedLock sl (lock);
            return busy == i || std::find (waiting.begin(), waiting.end(), i) != waiting.end();
        }();
        const bool open = juce::String (e.repo).isNotEmpty();
        if (open && ! installed)
            anyToInstall = true;

        r->button.setButtonText (installed ? "Installed" : queued ? "Working..." : open ? "Install" : "Get it (opens its page)");
        r->button.setEnabled (! installed && ! queued);
        auto status = statusOf (i);
        if (installed && ! queued)
            status = "Ready - add it with + on an instrument group";
        r->status.setText (status, juce::dontSendNotification);
    }
    allButton.setEnabled (anyToInstall);
}

void FreeInstrumentsPanel::timerCallback()
{
    if (++ticks % 6 == 0)   // every 3 s: anything installed meanwhile joins Airloom's list
        pickUpInstalled();
    refresh();
}

void FreeInstrumentsPanel::run()
{
    const auto folder = AppFolder::get().getChildFile ("downloads");
    folder.createDirectory();

    for (;;)
    {
        int index;
        {
            const juce::ScopedLock sl (lock);
            if (waiting.empty() || threadShouldExit())
            {
                working = -1;
                return;
            }
            index = waiting.front();
            waiting.erase (waiting.begin());
            working = index;
        }
        const auto& e = FreeInstruments::all()[(size_t) index];

        setStatus (index, "Finding the latest version...");
        juce::String url, sha256, error;
        if (! FreeInstruments::resolve (e, url, sha256, error))
        {
            setStatus (index, error);
            continue;
        }

        // Download, showing how far it's got.
        const auto file = folder.getChildFile (url.fromLastOccurrenceOf ("/", false, false));
        file.deleteFile();
        bool ok = false;
        {
            int status = 0;
            const auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                     .withExtraHeaders ("User-Agent: Airloom")
                                     .withConnectionTimeoutMs (15000)
                                     .withStatusCode (&status)
                                     .withNumRedirectsToFollow (8);
            std::unique_ptr<juce::InputStream> in (juce::URL (url).createInputStream (options));
            juce::FileOutputStream out (file);
            if (in != nullptr && out.openedOk() && (status == 0 || status == 200))
            {
                const auto total = in->getTotalLength();
                juce::HeapBlock<char> buffer (1 << 16);
                juce::int64 got = 0, lastShown = -1;
                ok = true;
                while (! in->isExhausted() && ! threadShouldExit())
                {
                    const int n = in->read (buffer, 1 << 16);
                    if (n < 0)
                    {
                        ok = false;
                        break;
                    }
                    if (n == 0)
                    {
                        if (in->isExhausted())
                            break;
                        continue;
                    }
                    out.write (buffer, (size_t) n);
                    got += n;
                    const auto shown = got / (1 << 20);
                    if (shown != lastShown)
                    {
                        lastShown = shown;
                        setStatus (index, "Downloading " + juce::String (shown) + " MB"
                                              + (total > 0 ? " of " + juce::String (total / (1 << 20)) + " MB" : juce::String()) + "...");
                    }
                }
                ok = ok && ! threadShouldExit() && got > 0 && (total <= 0 || got == total);
            }
            out.flush();
        }
        if (! ok)
        {
            file.deleteFile();
            setStatus (index, threadShouldExit() ? juce::String() : juce::String ("The download didn't finish - try again"));
            continue;
        }

        if (sha256.isNotEmpty())
        {
            juce::FileInputStream check (file);
            if (juce::SHA256 (check).toHexString().toLowerCase() != sha256)
            {
                file.deleteFile();
                setStatus (index, "The download didn't match its checksum - not installed. Try again later");
                continue;
            }
        }

        setStatus (index, "The installer is open - follow its steps (Windows may ask for permission)");
        const bool started = FreeInstruments::runInstaller (file, [this] { return threadShouldExit(); });
        file.deleteFile();
        if (! started)
        {
            setStatus (index, "The installer didn't start (or permission was refused)");
            continue;
        }

        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<FreeInstrumentsPanel> (this)]
        {
            if (auto* self = safe.getComponent())
            {
                self->pickUpInstalled();
                self->refresh();
            }
        });
        setStatus (index, FreeInstruments::findInstalled (e).isEmpty() ? "The installer closed - if you cancelled it, press Install again"
                                                                       : "Installed");
    }
}
