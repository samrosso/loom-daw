#pragma once

#include <cstddef>
#include <memory>

namespace loom
{

/**
    Loom's one Link peer. A pimpl keeps Link and asio in the .cpp.
    asio needs winsock2.h before windows.h, which JUCE pulls in.

    Message thread only: Link's app session state is not realtime safe.
    Times are host seconds on JUCE's millisecond counter.
    The offset to Link's clock is measured per call.

    Link's threads start with the object.
    So ExternalSync creates it only once Link is picked.
    setEnabled joins the session.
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

    // Maps `phaseBeat` within the bar to `hostSeconds`.
    // Alone, exactly. With peers, the next matching phase.
    // `startPlaying` also starts the session. Returns Loom's start time.
    double alignStart (double phaseBeat, double hostSeconds, double quantum, bool startPlaying);
    void proposeStop (double hostSeconds);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace loom
