// The Link library's headers (asio, winsock) first, before anything brings in windows.h.
#include <ableton/Link.hpp>
#include "LinkSync.h"

struct LinkSync::Impl
{
    ableton::Link link { 120.0 };
};

LinkSync::LinkSync() : impl (std::make_unique<Impl>()) {}

LinkSync::~LinkSync()
{
    impl->link.enable (false);
}

void LinkSync::setEnabled (bool on)
{
    impl->link.enable (on);
    if (! on)
        sessionTempo = 0.0;
}

bool LinkSync::isEnabled() const   { return impl->link.isEnabled(); }
int LinkSync::peers() const        { return (int) impl->link.numPeers(); }

void LinkSync::setTempo (double quarterBpm)
{
    if (! impl->link.isEnabled() || quarterBpm <= 0.0)
        return;
    auto state = impl->link.captureAppSessionState();
    state.setTempo (quarterBpm, impl->link.clock().micros());
    impl->link.commitAppSessionState (state);
}

void LinkSync::audio (double quantum, int outputLatencySamples, double sampleRate)
{
    if (! impl->link.isEnabled() || sampleRate <= 0.0)
        return;

    // When this block will be heard: now, plus the time to reach the speakers.
    const auto latency = std::chrono::microseconds ((long long) (outputLatencySamples / sampleRate * 1.0e6));
    const auto heard = impl->link.clock().micros() + latency;
    const auto state = impl->link.captureAudioSessionState();
    sessionTempo.store (state.tempo());
    phase.store (state.phaseAtTime (heard, juce::jmax (1.0, quantum)));
}
