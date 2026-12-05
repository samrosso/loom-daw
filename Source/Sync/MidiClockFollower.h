#pragma once

#include <array>
#include <cstdint>

namespace loom
{

/** A clock related MIDI message, stamped in host seconds. */
struct MidiClockEvent
{
    enum class Type : uint8_t { pulse, start, resume, stop, songPosition };

    Type type = Type::pulse;
    int songPosition16ths = 0;   // songPosition only
    double time = 0.0;
};

/**
    Master tempo and song position from MIDI clock.
    24 pulses per beat.
    Message thread only, no locks or allocation.

    DESIGN NOTE: tempo is a least squares fit over `windowPulses`.
    USB stamps jitter by a millisecond or more.
    One interval at 120 BPM reads 114 to 126.
    beatAt() extrapolates from the fitted last pulse too.

    DESIGN NOTE: after Start or Continue, pulse one is the position.
    Stop parks on the pulse Continue would play.
    Song Position Pointer, in sixteenths, moves only a stopped master.
*/
class MidiClockFollower
{
public:
    static constexpr int pulsesPerBeat = 24;
    static constexpr int windowPulses = 48;
    static constexpr int minPulsesForTempo = 6;
    static constexpr double timeoutSeconds = 0.5;

    void handle (const MidiClockEvent& event) noexcept;
    void reset() noexcept;

    // A pulse arrived within the last timeoutSeconds.
    [[nodiscard]] bool isReceiving (double now) const noexcept;
    [[nodiscard]] bool hasTempo() const noexcept { return count >= minPulsesForTempo && slope > 0.0; }
    [[nodiscard]] double getBpm() const noexcept;
    [[nodiscard]] bool isRunning() const noexcept { return running; }

    // Where the master stopped, or its last pulse while running.
    [[nodiscard]] double getPosition() const noexcept { return position; }

    // Song beat at host `time`. Parked while stopped or tempoless.
    // Negative before the first pulse after Start is due.
    [[nodiscard]] double beatAt (double time) const noexcept;

    // Due time of the first pulse after Start or Continue.
    // Negative once it came, or without a tempo.
    [[nodiscard]] double firstPulseDueAt() const noexcept;

private:
    void addPulseTime (double time) noexcept;
    void refit() noexcept;
    [[nodiscard]] double fittedLastPulseTime() const noexcept { return intercept + slope * (double) (count - 1); }

    std::array<double, (size_t) windowPulses> times {};
    int head = 0;    // next write slot
    int count = 0;   // valid entries
    double slope = 0.0;       // seconds per pulse
    double intercept = 0.0;   // fitted time of the oldest pulse in the window
    double lastPulseTime = -1.0;

    bool running = false;
    bool awaitingFirstPulse = false;
    bool pulsedSinceStart = false;
    double startTime = 0.0;
    double position = 0.0;
};

/** What ExternalSync does to keep Loom on the master's beat. */
struct SyncCorrection
{
    double bpm = 0.0;
    bool seek = false;
    double seekBeat = 0.0;
};

/**
    The phase lock both sources share. `quantum` > 0 compares bar phase,
    for Link. 0 compares absolute beats, for MIDI clock.

    DESIGN NOTE: small errors get a tempo nudge, so nothing jumps.
    A 10 ms lag plays 1% fast, about a second.
    Errors past seekThresholdSeconds seek: nudging takes too long.
    Inside deadBandSeconds the tempo passes untouched.
    So noise never republishes the tempo map.
*/
struct SyncPll
{
    static constexpr double seekThresholdSeconds = 0.025;
    static constexpr double deadBandSeconds = 0.0002;
    static constexpr double gainPerSecond = 1.0;
    static constexpr double maxNudge = 0.01;

    [[nodiscard]] static double wrapToQuantum (double beats, double quantum) noexcept;

    [[nodiscard]] static SyncCorrection correct (double masterBpm, double masterBeat, double loomBeat,
                                                 double quantum) noexcept;
};

} // namespace loom
