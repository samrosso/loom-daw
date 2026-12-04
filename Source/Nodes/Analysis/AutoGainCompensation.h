#pragma once

#include <array>

namespace loom
{

/**
    Static loudness compensation for a filter or EQ curve, shared by
    FilterProcessor and ParametricEqProcessor's Auto Gain param.

    The node describes its current response as a chain of normalised
    biquads (a0 == 1). This class evaluates that chain's power |H(f)|^2 at
    probeCount log-spaced frequencies between 20 Hz and min(20 kHz,
    0.45 * sampleRate), averages the power equally per octave (what pink
    noise would see), and returns the gain in dB that brings that average
    back to unity, clamped to +/- maxCompensationDb.

    DESIGN NOTE, power not dB: averaging the curve's dB values would read a
    1 kHz low-pass as roughly -30 dB and boost by the clamp, because the
    stopband's dB keeps falling forever. Averaging power instead counts the
    stopband as "almost nothing" rather than "infinitely negative", so the
    same low-pass reads about -2.5 dB, which is what it really removes from
    a broadband signal. A narrow boost likewise counts by its energy, not
    its height.

    DESIGN NOTE, probe density: 256 probes is ~26 per octave. The narrowest
    band either node allows (EQ Q 18, about 0.08 octave wide) still spans
    two probes, so sweeping one does not make the compensation jitter as it
    passes between probe points.

    Cost: probe cos tables are filled in prepare(); every evaluation is
    plain arithmetic on fixed std::arrays, so it is RT-safe. One biquad is
    ~256 multiply-adds; the caller decides how often to re-evaluate.
*/
class AutoGainCompensation
{
public:
    static constexpr int probeCount = 256;
    static constexpr double minHz = 20.0;
    static constexpr double maxHz = 20000.0;
    static constexpr float maxCompensationDb = 12.0f;

    /** Fills the probe tables for `sampleRate`. Call from prepareToPlay. */
    void prepare (double sampleRate) noexcept;

    /** Resets the accumulated response to flat (unity power everywhere). */
    void beginResponse() noexcept;

    /** Multiplies the accumulated response by a normalised biquad
        (b0 + b1 z^-1 + b2 z^-2) / (1 + a1 z^-1 + a2 z^-2), `repeat` times
        over, for N identical cascaded stages. A first-order section is
        b2 = a2 = 0. */
    void addBiquad (double b0, double b1, double b2, double a1, double a2, int repeat = 1) noexcept;

    /** Mean power gain of the accumulated response, equal weight per octave. */
    double meanPower() const noexcept;

    /** The gain in dB that cancels meanPower(), clamped. Exactly 0 for a
        flat response. */
    float compensationDb() const noexcept;

private:
    std::array<double, probeCount> cosW {};
    std::array<double, probeCount> cos2W {};
    std::array<double, probeCount> power {};
};

} // namespace loom
