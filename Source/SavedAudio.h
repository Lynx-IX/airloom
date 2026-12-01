#pragma once

#include <JuceHeader.h>

// The audio interface Airloom used last time, as JUCE saved it (Settings > Audio): its driver type,
// name and setup. At startup, an interface that isn't connected is waited for, like one unplugged
// mid-set, instead of falling back to the computer's own speakers and mic.
namespace SavedAudio
{
    struct Choice
    {
        juce::String type, name;
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        bool isSet() const   { return name.isNotEmpty(); }
    };

    inline Choice read (const juce::XmlElement* xml)
    {
        Choice c;
        if (xml == nullptr)
            return c;

        c.type = xml->getStringAttribute ("deviceType");
        auto& s = c.setup;
        s.outputDeviceName = xml->getStringAttribute ("audioOutputDeviceName", xml->getStringAttribute ("audioDeviceName"));
        s.inputDeviceName = xml->getStringAttribute ("audioInputDeviceName", xml->getStringAttribute ("audioDeviceName"));
        s.sampleRate = xml->getDoubleAttribute ("audioDeviceRate", 0.0);
        s.bufferSize = xml->getIntAttribute ("audioDeviceBufferSize", 0);
        s.useDefaultInputChannels = ! xml->hasAttribute ("audioDeviceInChans");
        s.useDefaultOutputChannels = ! xml->hasAttribute ("audioDeviceOutChans");
        s.inputChannels.parseString (xml->getStringAttribute ("audioDeviceInChans", "11"), 2);
        s.outputChannels.parseString (xml->getStringAttribute ("audioDeviceOutChans", "11"), 2);
        c.name = s.outputDeviceName.isNotEmpty() ? s.outputDeviceName : s.inputDeviceName;
        return c;
    }
}
