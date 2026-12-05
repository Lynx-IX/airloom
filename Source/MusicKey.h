#pragma once

#include <JuceHeader.h>
#include <regex>
#include "InstrumentChannel.h"

// A loop's or sample's musical key ("Bb major", "F# minor"), so Transpose can offer real keys
// instead of semitones. It's set in a channel's menu, or read from its name: "Pad Bb major",
// "bass_Ebm_120", "Loop A minor 2", or the group's name ("C Major").
namespace MusicKey
{
    struct Key
    {
        int root = -1;        // 0 = C ... 11 = B; -1 = not known
        bool minor = false;
        bool valid() const    { return root >= 0 && root < 12; }
        bool operator== (const Key& o) const   { return root == o.root && minor == o.minor; }
    };

    inline juce::String name (Key k)
    {
        return k.valid() ? juce::String (PadLayout::noteNames[k.root]) + (k.minor ? " minor" : " major") : juce::String();
    }

    // The first key named in the text, or none. Needs a mode (major/minor/maj/min/m) so a plain
    // letter (the B in "Bass") never counts.
    inline Key parse (const juce::String& text)
    {
        static const std::regex pattern (R"((^|[^A-Za-z])([A-Ga-g])(#|b|sharp|flat)?[ _\-]?(major|minor|maj|min|m)(?![A-Za-z]))",
                                         std::regex::ECMAScript | std::regex::icase);
        const std::string s = text.replace (juce::CharPointer_UTF8 ("\xe2\x99\xaf"), "#").replace (juce::CharPointer_UTF8 ("\xe2\x99\xad"), "b").toStdString();
        std::smatch m;
        if (! std::regex_search (s, m, pattern))
            return {};
        static const int letters[7] = { 9, 11, 0, 2, 4, 5, 7 };   // A B C D E F G
        int root = letters[std::toupper ((unsigned char) m[2].str()[0]) - 'A'];
        const auto accidental = juce::String (m[3].str()).toLowerCase();
        if (accidental == "#" || accidental == "sharp") root += 1;
        if (accidental == "b" || accidental == "flat")  root -= 1;
        const auto mode = juce::String (m[4].str());
        const bool minor = mode.equalsIgnoreCase ("minor") || mode.equalsIgnoreCase ("min") || mode == "m";
        // "M" alone (capital) is major in chord-chart style; anything else with "m" is minor.
        return { (root % 12 + 12) % 12, mode == "M" ? false : minor };
    }

    // How far to move 'from' to reach 'to': the nearest way, -5 to +6 semitones.
    inline int offset (int fromRoot, int toRoot)
    {
        int d = ((toRoot - fromRoot) % 12 + 12) % 12;
        return d > 6 ? d - 12 : d;
    }

    // The root a key of this mode needs to sit with 'target' (the relative major or minor if the modes differ).
    inline int matchingRoot (Key k, Key target)
    {
        if (k.minor == target.minor) return target.root;
        return k.minor ? (target.root + 9) % 12    // a minor loop with a major key: its relative minor
                       : (target.root + 3) % 12;   // a major loop with a minor key: its relative major
    }

    inline Key transposed (Key k, int semitones)
    {
        if (! k.valid()) return k;
        return { ((k.root + semitones) % 12 + 12) % 12, k.minor };
    }
}
