// First: asio needs winsock2.h before windows.h. See LinkSession.h.
#include <ableton/Link.hpp>

#include "LinkSession.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace loom
{

struct LinkSession::Impl
{
    explicit Impl (double bpm) : link (bpm) {}

    // Link and JUCE both read QueryPerformanceCounter, offset origins.
    [[nodiscard]] std::chrono::microseconds toLink (double hostSeconds) const
    {
        const double nowHost = juce::Time::getMillisecondCounterHiRes() * 0.001;
        const auto nowLink = link.clock().micros();
        return nowLink + std::chrono::microseconds ((int64_t) std::llround ((hostSeconds - nowHost) * 1.0e6));
    }

    [[nodiscard]] double toHost (std::chrono::microseconds linkTime) const
    {
        const double nowHost = juce::Time::getMillisecondCounterHiRes() * 0.001;
        const auto nowLink = link.clock().micros();
        return nowHost + (double) (linkTime - nowLink).count() * 1.0e-6;
    }

    ableton::Link link;
};

LinkSession::LinkSession (double initialBpm) : impl (std::make_unique<Impl> (initialBpm)) {}

LinkSession::~LinkSession()
{
    impl->link.enable (false);
}

void LinkSession::setEnabled (bool enabled) { impl->link.enable (enabled); }
bool LinkSession::isEnabled() const { return impl->link.isEnabled(); }
void LinkSession::setStartStopSync (bool enabled) { impl->link.enableStartStopSync (enabled); }
std::size_t LinkSession::getNumPeers() const { return impl->link.numPeers(); }

LinkSession::State LinkSession::capture (double hostSeconds, double quantum) const
{
    const auto session = impl->link.captureAppSessionState();
    State s;
    s.bpm = session.tempo();
    s.beat = session.beatAtTime (impl->toLink (hostSeconds), quantum);
    s.playing = session.isPlaying();
    s.playingChangedAt = impl->toHost (session.timeForIsPlaying());
    return s;
}

void LinkSession::proposeTempo (double bpm, double hostSeconds)
{
    auto session = impl->link.captureAppSessionState();
    session.setTempo (bpm, impl->toLink (hostSeconds));
    impl->link.commitAppSessionState (session);
}

double LinkSession::alignStart (double phaseBeat, double hostSeconds, double quantum, bool startPlaying)
{
    auto session = impl->link.captureAppSessionState();
    const auto at = impl->toLink (hostSeconds);
    if (startPlaying)
        session.setIsPlayingAndRequestBeatAtTime (true, at, phaseBeat, quantum);
    else
        session.requestBeatAtTime (phaseBeat, at, quantum);
    impl->link.commitAppSessionState (session);

    // Rounding can land a hair before the request.
    return std::max (hostSeconds, impl->toHost (session.timeAtBeat (phaseBeat, quantum)));
}

void LinkSession::proposeStop (double hostSeconds)
{
    auto session = impl->link.captureAppSessionState();
    session.setIsPlaying (false, impl->toLink (hostSeconds));
    impl->link.commitAppSessionState (session);
}

} // namespace loom
