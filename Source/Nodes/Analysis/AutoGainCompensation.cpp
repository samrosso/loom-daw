#include "AutoGainCompensation.h"

#include <algorithm>
#include <cmath>

namespace loom
{

void AutoGainCompensation::prepare (double sampleRate) noexcept
{
    const double fs = sampleRate > 0.0 ? sampleRate : 44100.0;
    const double hi = std::min (maxHz, fs * 0.45);
    const double ratio = hi / minHz;
    constexpr double twoPi = 6.283185307179586;

    for (int i = 0; i < probeCount; ++i)
    {
        // Midpoint of each of probeCount equal log-frequency slices.
        const double f = minHz * std::pow (ratio, ((double) i + 0.5) / (double) probeCount);
        const double w = twoPi * f / fs;
        cosW[(size_t) i] = std::cos (w);
        cos2W[(size_t) i] = std::cos (2.0 * w);
    }

    beginResponse();
}

void AutoGainCompensation::beginResponse() noexcept
{
    power.fill (1.0);
}

void AutoGainCompensation::addBiquad (double b0, double b1, double b2, double a1, double a2, int repeat) noexcept
{
    if (repeat <= 0)
        return;

    // |sum b_k e^(-jkw)|^2 expanded: the cross terms of k and k+1 meet at
    // cos w, the k and k+2 term at cos 2w. Same for the denominator.
    const double numC = b0 * b0 + b1 * b1 + b2 * b2;
    const double numC1 = 2.0 * (b0 * b1 + b1 * b2);
    const double numC2 = 2.0 * b0 * b2;
    const double denC = 1.0 + a1 * a1 + a2 * a2;
    const double denC1 = 2.0 * (a1 + a1 * a2);
    const double denC2 = 2.0 * a2;

    for (int i = 0; i < probeCount; ++i)
    {
        const double c1 = cosW[(size_t) i];
        const double c2 = cos2W[(size_t) i];
        const double num = std::max (0.0, numC + numC1 * c1 + numC2 * c2);
        const double den = std::max (1.0e-30, denC + denC1 * c1 + denC2 * c2);
        const double p = num / den;

        double total = p;
        for (int r = 1; r < repeat; ++r)
            total *= p;
        power[(size_t) i] *= total;
    }
}

double AutoGainCompensation::meanPower() const noexcept
{
    double sum = 0.0;
    for (const auto p : power)
        sum += p;
    return sum / (double) probeCount;
}

float AutoGainCompensation::compensationDb() const noexcept
{
    const double mean = meanPower();
    if (mean == 1.0)
        return 0.0f;

    const double db = -10.0 * std::log10 (std::max (1.0e-12, mean));
    return (float) std::clamp (db, (double) -maxCompensationDb, (double) maxCompensationDb);
}

} // namespace loom
