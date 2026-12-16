#pragma once

#include <JuceHeader.h>

// Writes the set to disk on a thread of its own. With a few plug-ins' settings in it a set is
// megabytes of text, and writing that on the message thread holds up knobs and pads.
//
// Jobs run one at a time, in order, so the last one given is what ends up on disk.
class SetSaver
{
public:
    ~SetSaver() { finish(); }

    void add (std::function<void()> job) { thread.addJob (std::move (job)); }

    // Waits for everything given so far: before the set file is moved, or written by anyone else.
    void finish() const
    {
        while (thread.getNumJobs() > 0)
            juce::Thread::sleep (1);
    }

    // The session as Airloom picks it up next time, in its settings file. Any thread.
    static void writeSession (juce::PropertiesFile& settings, const juce::XmlElement& set, const juce::File& setFile)
    {
        settings.setValue ("session", &set);
        settings.setValue ("setFile", setFile.getFullPathName());
        settings.saveIfNeeded();
    }

private:
    juce::ThreadPool thread { juce::ThreadPoolOptions{}.withNumberOfThreads (1) };
};
