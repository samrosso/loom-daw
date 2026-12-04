#pragma once

#include <array>
#include <cstdint>

namespace loom
{

/** One MIDI realtime message that matters to clock following, stamped on
    the host clock (Time::getMillisecondCounterHiRes() / 1000). */
struct MidiClockEvent
{
    enum class Type : uint8_t { pulse, start, resume, stop, songPosition };

    Type type = Type::pulse;
    int songPosition16ths = 0;   // songPosition only
    double time = 0.0;
};

/**
    The master's tempo and song position, rebuilt from incoming MIDI clock:
    24 pulses a beat, Start, Continue, Stop and Song Position Pointer.
    Message thread only, no locks, no allocation; MidiClockInput feeds it.

    DESIGN NOTE, tempo is a least-squares line through the last
    `windowPulses` pulse times, not the last interval. USB MIDI stamps
    jitter by a millisecond or more, so one interval at 120 BPM (about
    21 ms) reads anywhere from 114 to 126. Two beats of pulses read within a
    few hundredths. The same line smooths the phase: beatAt() extrapolates
    from where the fit puts the last pulse, not from its jittered stamp.

    DESIGN NOTE, beats per the MIDI spec: after Start (or Continue) the
    first pulse is the song position itself, each later one adds 1/24. Stop
    parks the position on the next pulse a Continue would play. Song
    Position Pointer, in sixteenths, only moves a stopped master.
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

    // The song position the master stopped on, or the beat of its last
    // pulse while it runs.
    [[nodiscard]] double getPosition() const noexcept { return position; }

    // The master's song beat at host time `time`. The parked position while
    // stopped or before any tempo is known. Before the first pulse after a
    // Start it is negative: that pulse is still due.
    [[nodiscard]] double beatAt (double time) const noexcept;

    // When the first pulse after a Start or Continue is due, or a negative
    // value when that pulse already came (or no tempo is known yet).
    [[nodiscard]] double firstPulseDueAt() const noexcept;

private:
    void addPulseTime (double time) noexcept;
    void refit() noexcept;
    [[nodiscard]] double fittedLastPulseTime() const noexcept { return intercept + slope * (double) (count - 1); }

    std::array<double, (size_t) windowPulses> times {};
    int head = 0;    // next write slot
    int count = 0;   // valid entries, oldest at (head - count)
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
    The phase lock both sync sources share. `quantum` > 0 compares phase
    within a bar of that many beats (Ableton Link); 0 compares absolute song
    beats (MIDI clock).

    DESIGN NOTE, nudge the tempo, seek only when far off: an error under
    seekThresholdSeconds is closed by playing up to maxNudge faster or
    slower, so nothing audible jumps; at gainPerSecond 1 a 10 ms lag plays
    1% fast and is gone in about a second. A larger error (a missed Start,
    a seek, a loop wrap on Loom's side) is a seek, because nudging it in
    would take seconds of audibly wrong time. Inside deadBandSeconds the
    master tempo goes through untouched, so the tempo map is not
    republished for noise.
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
