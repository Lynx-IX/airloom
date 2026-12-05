#pragma once

#include <JuceHeader.h>

// Where Airloom keeps this computer's settings, session, recordings and crash log:
// %APPDATA%\Airloom. Computers that ran it as Live Rig keep %APPDATA%\LiveRig - the session and
// unsaved recordings there are referred to by full path, so the folder isn't moved.
namespace AppFolder
{
    // Set by --settings-folder <folder> (for trying Airloom as a new install): used instead.
    inline juce::File& overridden()   { static juce::File f; return f; }
    // Development, with --settings-folder: "--dev-chop" chops the opened set's first channel.
    inline bool& devChop()            { static bool b = false; return b; }
    // "--dev-card N" opens channel N's card (the first group's), for screenshots.
    inline int& devCard()             { static int n = -1; return n; }

    inline juce::String name()
    {
        if (overridden() != juce::File())
            return overridden().getFileName();
        const auto appData = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
        return appData.getChildFile ("LiveRig").isDirectory() && ! appData.getChildFile ("Airloom").isDirectory()
                   ? "LiveRig" : "Airloom";
    }

    inline juce::File get()
    {
        if (overridden() != juce::File())
            return overridden();
        return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile (name());
    }
}
