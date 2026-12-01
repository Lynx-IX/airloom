#pragma once

#include <JuceHeader.h>

// The visuals feed (docs/visuals-feed.md): what every loop, sample, group, input and instrument is
// doing - level, hits, on/off - and the beat, sent to a visuals app on this computer (LumaTRX) as
// one small JSON packet over UDP to 127.0.0.1:9123, about 30 times a second.
//
// Thread model: message thread only (called from MainComponent's timer).
class VisualsFeed
{
public:
    static constexpr int port = 9123;

    ~VisualsFeed()   { setEnabled (false); }

    void setEnabled (bool on)
    {
        if (on == (socket != nullptr))
            return;
        if (on)
        {
            socket = std::make_unique<juce::DatagramSocket> (false);
            socket->bindToPort (0, "127.0.0.1");
        }
        else
        {
            sendText (R"({"app":"Airloom","v":1,"bye":true})");
            socket.reset();
            states.clear();
        }
    }

    bool isEnabled() const   { return socket != nullptr; }

    // One packet: begin(), add() for each source, then send().
    void begin (double bpm, double beat, int beatsPerBar, bool running)
    {
        packet = new juce::DynamicObject();
        packet->setProperty ("app", "Airloom");
        packet->setProperty ("v", 1);
        packet->setProperty ("seq", seq);
        seq = (seq + 1) & 0x7fffffff;
        packet->setProperty ("bpm", std::round (bpm * 1000.0) / 1000.0);
        packet->setProperty ("beat", std::round (beat * 1000.0) / 1000.0);
        packet->setProperty ("beatsPerBar", beatsPerBar);
        packet->setProperty ("running", running);
        sources = juce::Array<juce::var>();
    }

    void add (const juce::String& id, const juce::String& name, const juce::String& group, const juce::String& kind, float level, bool on)
    {
        auto* s = new juce::DynamicObject();
        s->setProperty ("id", id);
        s->setProperty ("name", name);
        s->setProperty ("group", group);
        s->setProperty ("kind", kind);
        s->setProperty ("level", std::round ((double) level * 1000.0) / 1000.0);
        s->setProperty ("hits", countHits (id, level));
        s->setProperty ("on", on);
        sources.add (juce::var (s));
    }

    // The packet as text (what send() sends).
    juce::String text() const
    {
        if (packet == nullptr)
            return {};
        packet->setProperty ("sources", sources);
        return juce::JSON::toString (juce::var (packet.get()), true);
    }

    void send()   { sendText (text()); }

    // Hits: a level rising well above this source's recent average (and its last reading), at most
    // one per 90 ms - so a held pad counts once, as it starts. Public for the self-test.
    int countHits (const juce::String& id, float level, double nowMs = juce::Time::getMillisecondCounterHiRes())
    {
        auto& st = states[id];
        if (level > 0.08f && level > st.average * 1.5f + 0.02f && level > st.previous * 1.3f && nowMs - st.lastHitMs >= 90.0)
        {
            ++st.hits;
            st.lastHitMs = nowMs;
        }
        st.average += (level - st.average) * 0.15f;
        st.previous = level;
        return st.hits;
    }

private:
    void sendText (const juce::String& t)
    {
        if (socket != nullptr && t.isNotEmpty())
        {
            const auto utf8 = t.toUTF8();
            socket->write ("127.0.0.1", port, utf8.getAddress(), (int) std::strlen (utf8.getAddress()));
        }
    }

    struct State { float average = 0.0f, previous = 0.0f; double lastHitMs = -1.0e9; int hits = 0; };

    std::unique_ptr<juce::DatagramSocket> socket;
    juce::DynamicObject::Ptr packet;
    juce::Array<juce::var> sources;
    std::map<juce::String, State> states;
    int seq = 0;
};
