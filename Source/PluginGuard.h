#pragma once

#include <JuceHeader.h>
#include "AppFolder.h"

// When a plug-in crashes, it takes Airloom with it (they share one process). This finds out which
// one it was, and keeps one that crashes while loading from crashing Airloom again at every start:
//   - Inside: while Airloom is inside a plug-in (processing audio, opening its window), its name is
//     marked where the crash handler can read it without allocating.
//   - Loading: plug-ins being loaded are listed in a file; one still listed after a crash is skipped
//     next time (crashed-plugins.txt) until it's tried again from the Set menu.
namespace PluginGuard
{
    inline constexpr int maxNames = 64;
    inline char names[maxNames][128] {};
    inline std::atomic<int> nextName { 0 };
    inline std::atomic<int> inAudio { -1 }, inMain { -1 };   // a name slot, or -1

    // Message thread: a slot holding a plug-in's name, which other threads then mark by number.
    inline int nameSlot (const juce::String& name)
    {
        const int i = nextName.fetch_add (1) % maxNames;
        name.copyToUTF8 (names[i], sizeof (names[i]) - 1);
        return i;
    }

    // Marks 'where' as inside the plug-in in slot 'id' for this scope.
    struct Inside
    {
        Inside (std::atomic<int>& w, int id) : where (w), previous (w.exchange (id, std::memory_order_relaxed)) {}
        ~Inside()   { where.store (previous, std::memory_order_relaxed); }
        std::atomic<int>& where;
        int previous;
    };

    // The plug-in Airloom is inside right now (audio first), or empty.
    inline juce::String current()
    {
        for (const auto* where : { &inAudio, &inMain })
            if (const int i = where->load(); juce::isPositiveAndBelow (i, maxNames) && names[i][0] != 0)
                return juce::String (juce::CharPointer_UTF8 (names[i]));
        return {};
    }

    inline juce::File loadingFile()   { return AppFolder::get().getChildFile ("loading-plugins.txt"); }
    inline juce::File crashedFile()   { return AppFolder::get().getChildFile ("crashed-plugins.txt"); }
    inline juce::File culpritFile()   { return AppFolder::get().getChildFile ("crash-plugin.txt"); }

    inline juce::StringArray linesOf (const juce::File& f)
    {
        auto lines = juce::StringArray::fromLines (f.loadFileAsString());
        lines.removeEmptyStrings();
        return lines;
    }

    // A plug-in is about to be loaded / has loaded (one line each: "identifier|name").
    inline void loading (const juce::String& id, const juce::String& name)
    {
        loadingFile().getParentDirectory().createDirectory();   // Airloom's folder, on a computer it hasn't run on yet
        loadingFile().appendText (id + "|" + name + "\n");
    }
    inline void loaded (const juce::String& id)
    {
        auto lines = linesOf (loadingFile());
        for (int i = 0; i < lines.size(); ++i)
            if (lines[i].upToFirstOccurrenceOf ("|", false, false) == id)
            {
                lines.remove (i);
                break;
            }
        if (lines.isEmpty()) loadingFile().deleteFile();
        else                 loadingFile().replaceWithText (lines.joinIntoString ("\n") + "\n");
    }

    // At startup, after a crash: what was loading then is skipped from now on. After a proper
    // quit, nothing was (the list is just cleared).
    inline void afterStart (bool crashed)
    {
        crashedFile().getParentDirectory().createDirectory();
        if (crashed)
            for (const auto& line : linesOf (loadingFile()))
                if (! linesOf (crashedFile()).contains (line))
                    crashedFile().appendText (line + "\n");
        loadingFile().deleteFile();
    }

    inline bool crashedBefore (const juce::String& id)
    {
        for (const auto& line : linesOf (crashedFile()))
            if (line.upToFirstOccurrenceOf ("|", false, false) == id)
                return true;
        return false;
    }

    inline juce::StringArray crashedNames()
    {
        juce::StringArray result;
        for (const auto& line : linesOf (crashedFile()))
            result.addIfNotAlreadyThere (line.fromFirstOccurrenceOf ("|", false, false));
        return result;
    }

    inline void forgetCrashes()   { crashedFile().deleteFile(); }
}
