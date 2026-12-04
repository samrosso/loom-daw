#pragma once

#include <cstddef>
#include <memory>

namespace loom
{

/**
    Loom's one Ableton Link peer. A thin pimpl over ableton::Link so the
    Link SDK and its bundled asio stay inside LinkSession.cpp: asio needs
    winsock2.h ahead of windows.h, which every JUCE header would otherwise
    pull in first.

    Message thread only: every call captures or commits the app session
    state, which Link documents as the non-realtime side. Times are host
    seconds on JUCE's clock (Time::getMillisecondCounterHiRes() / 1000).
    Both that and Link's own clock read QueryPerformanceCounter, so the
    conversion is a fixed offset, re-measured per call.

    Constructing one joins no session; setEnabled(true) does. Link's own
    threads start with the object, so ExternalSync creates it only once
    Settings > Sync picks Ableton Link.
*/
class LinkSession
{
public:
    explicit LinkSession (double initialBpm);
    ~LinkSession();

    void setEnabled (bool enabled);
    [[nodiscard]] bool isEnabled() const;
    void setStartStopSync (bool enabled);
    [[nodiscard]] std::size_t getNumPeers() const;

    struct State
    {
        double bpm = 120.0;
        double beat = 0.0;      // at the time asked for, in the quantum's phase
        bool playing = false;
        double playingChangedAt = 0.0;   // host seconds of the last start/stop
    };

    [[nodiscard]] State capture (double hostSeconds, double quantum) const;

    void proposeTempo (double bpm, double hostSeconds);

    // Maps `phaseBeat` (Loom's position within its bar) to `hostSeconds`:
    // exactly when Loom is alone in the session, else to the first moment
    // at or after it where the session's phase matches. With `startPlaying`
    // it also starts the session there. Returns that moment, which is when
    // Loom should start.
    double alignStart (double phaseBeat, double hostSeconds, double quantum, bool startPlaying);
    void proposeStop (double hostSeconds);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace loom
