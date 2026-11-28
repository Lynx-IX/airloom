#pragma once

#include <JuceHeader.h>

// Finding out whether a newer Airloom is out: the project's release tags on GitHub (vX.Y.Z), read
// as plain version numbers - nothing about the user or the computer is sent. A newer one is
// downloaded from the shop.
namespace UpdateCheck
{
    inline const char* tagsUrl = "https://api.github.com/repos/Lynx-IX/airloom/tags?per_page=100";
    inline const char* shopUrl = "https://headless-uaqvmbpihri-innerrelix-140a.wix-site-host.com/products/airloom";

    // "v0.9.6" or "0.9.6" -> { 0, 9, 6 }; anything else (a "-beta" tag, say) -> { -1, -1, -1 }.
    inline std::array<int, 3> parse (juce::String version)
    {
        version = version.trim().trimCharactersAtStart ("vV");
        const auto parts = juce::StringArray::fromTokens (version, ".", "");
        if (parts.size() != 3 || ! version.containsOnly ("0123456789."))
            return { -1, -1, -1 };
        return { parts[0].getIntValue(), parts[1].getIntValue(), parts[2].getIntValue() };
    }

    inline bool isNewer (const juce::String& candidate, const juce::String& current)
    {
        const auto a = parse (candidate);
        return a[0] >= 0 && a > parse (current);
    }

    // The highest release version among GitHub's tags (its JSON), as "x.y.z"; empty if none.
    inline juce::String latestVersion (const juce::String& tagsJson)
    {
        juce::String best;
        const auto reply = juce::JSON::parse (tagsJson);   // kept: the list below lives inside it
        if (const auto* tags = reply.getArray())
            for (const auto& tag : *tags)
            {
                const auto name = tag.getProperty ("name", {}).toString();
                if (parse (name)[0] >= 0 && (best.isEmpty() || isNewer (name, best)))
                    best = name.trimCharactersAtStart ("vV");
            }
        return best;
    }

    // Blocking: call it off the message thread. Empty if GitHub couldn't be reached.
    inline juce::String fetchTags()
    {
        const auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                 .withExtraHeaders ("User-Agent: Airloom\r\nAccept: application/vnd.github+json")
                                 .withConnectionTimeoutMs (6000);
        if (auto stream = juce::URL (tagsUrl).createInputStream (options))
            return stream->readEntireStreamAsString();
        return {};
    }
}
