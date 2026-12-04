#pragma once

#include <array>

namespace loom
{

/**
    Static loudness compensation for filter and EQ Auto Gain.

    Evaluates the biquad chain's power at log-spaced probes.
    Returns the gain restoring per-octave average power to unity.

    DESIGN NOTE: average power, not dB.
    Stopband dB falls forever and would force max boost.

    DESIGN NOTE: 256 probes, about 26 per octave.
    The narrowest EQ band spans two, avoiding jitter.

    RT-safe: tables are filled in prepare().
    The caller decides how often to re-evaluate.
*/
class AutoGainCompensation
{
public:
    static constexpr int probeCount = 256;
    static constexpr double minHz = 20.0;
    static constexpr double maxHz = 20000.0;
    static constexpr float maxCompensationDb = 12.0f;

    /** Fills probe tables. Call from prepareToPlay. */
    void prepare (double sampleRate) noexcept;

    /** Resets to flat. */
    void beginResponse() noexcept;

    /** Multiplies in a normalised biquad `repeat` times.
        First order means b2 = a2 = 0. */
    void addBiquad (double b0, double b1, double b2, double a1, double a2, int repeat = 1) noexcept;

    /** Mean power gain, equal weight per octave. */
    double meanPower() const noexcept;

    /** Clamped dB cancelling meanPower(). Exactly 0 when flat. */
    float compensationDb() const noexcept;

private:
    std::array<double, probeCount> cosW {};
    std::array<double, probeCount> cos2W {};
    std::array<double, probeCount> power {};
};

} // namespace loom
