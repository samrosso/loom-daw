#include "FdnReverb.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
constexpr double twoPi = 6.283185307179586;

// One table per Mode. Line lengths are at Size = 1, spread over roughly an
// octave and chosen with no small common ratios, so the lines' modes
// interleave instead of piling up on shared frequencies. LFO rates: one per
// line, none a simple multiple of another. maxModulationMs is the peak
// read-position excursion at Modulation = 1.
//
// Hall is the original v1 table, value for value: it is what every project
// saved before Mode existed renders with.
struct ModeTable
{
    std::array<float, FdnReverb::numLines> lengthsMs;
    std::array<float, FdnReverb::numLines> lfoRatesHz;
    std::array<float, 4> diffuserGains;
    float maxModulationMs;
};

constexpr std::array<ModeTable, FdnReverb::numModes> modeTables {{
    // Room: short lines, light modulation, a touch less diffusion.
    { { 17.3f, 19.1f, 21.7f, 23.9f, 26.3f, 29.3f, 31.1f, 34.7f },
      { 0.37f, 0.51f, 0.61f, 0.73f, 0.83f, 0.97f, 1.07f, 1.21f },
      { 0.7f, 0.7f, 0.6f, 0.6f }, 0.4f },
    // Chamber: between Room and Hall.
    { { 27.1f, 30.7f, 33.9f, 37.3f, 41.9f, 45.1f, 49.7f, 53.3f },
      { 0.33f, 0.47f, 0.57f, 0.71f, 0.81f, 0.93f, 1.03f, 1.17f },
      { 0.72f, 0.72f, 0.62f, 0.62f }, 0.6f },
    // Hall: the original table.
    { { 43.1f, 47.3f, 53.9f, 59.3f, 67.7f, 73.1f, 79.9f, 89.3f },
      { 0.31f, 0.43f, 0.53f, 0.67f, 0.79f, 0.89f, 0.97f, 1.13f },
      { 0.75f, 0.75f, 0.625f, 0.625f }, 0.8f },
    // Plate: short, dense, fast build-up, faster modulation.
    { { 13.1f, 17.3f, 20.9f, 25.7f, 29.9f, 33.1f, 38.3f, 41.9f },
      { 0.61f, 0.79f, 0.97f, 1.13f, 1.31f, 1.49f, 1.67f, 1.87f },
      { 0.8f, 0.8f, 0.7f, 0.7f }, 0.5f },
    // Ambient: long lines, slow and deep modulation.
    { { 71.9f, 83.3f, 97.1f, 107.3f, 119.9f, 131.7f, 149.3f, 163.1f },
      { 0.13f, 0.19f, 0.23f, 0.29f, 0.37f, 0.41f, 0.47f, 0.53f },
      { 0.75f, 0.75f, 0.65f, 0.65f }, 2.0f },
}};

const ModeTable& modeTable (FdnReverb::Mode mode) noexcept
{
    return modeTables[(size_t) std::clamp ((int) mode, 0, FdnReverb::numModes - 1)];
}

// Size 0 still leaves a small room rather than a comb filter.
constexpr float minSizeScale = 0.1f;

// Input diffusers. The right side is detuned slightly from the left so the
// two halves of the tank start decorrelated.
constexpr std::array<float, 4> diffuserMsL { 4.771f, 3.595f, 12.73f, 9.307f };
constexpr std::array<float, 4> diffuserMsR { 4.993f, 3.811f, 12.31f, 9.689f };

// A mode change slides every line to its new length over this long: a short
// pitch glide instead of a click.
constexpr double modeGlideSeconds = 0.08;

// Share of lines 0 and 1's feedback replaced by its shifted copy at
// Shimmer = 1.
constexpr float maxShimmerMix = 0.8f;

// Bass Decay's RT60 limits, so x2 on a 20 s Decay stays a finite number.
constexpr double minBassDecaySeconds = 0.1;
constexpr double maxBassDecaySeconds = 40.0;

// Damping sets the RT60 at this frequency relative to the low RT60.
constexpr double highRefHz = 5000.0;
// Damping = 1 decays highs ten times faster than lows.
constexpr float maxDampingRatio = 0.9f;

// Freeze: long enough to read as infinite, short enough that rounding can
// never accumulate.
constexpr float freezeDecaySeconds = 1000.0f;

// Injection and output gains. With both, the default 2.5 s tail fed white
// noise settles near unity wet gain. Freeverb ran about 3 dB hotter than
// that at a 1.2 s tail; matching it would make long decays blare.
constexpr float injectGain = 0.5f;
constexpr float outputGain = 0.59f;

constexpr float inverseSqrt8 = 0.35355339f;

inline void hadamard8 (float* v) noexcept
{
    for (int span = 1; span < FdnReverb::numLines; span <<= 1)
        for (int i = 0; i < FdnReverb::numLines; i += span << 1)
            for (int j = i; j < i + span; ++j)
            {
                const float a = v[j];
                const float c = v[j + span];
                v[j] = a + c;
                v[j + span] = a - c;
            }

    for (int i = 0; i < FdnReverb::numLines; ++i)
        v[i] *= inverseSqrt8;
}

int nextPowerOfTwo (int n)
{
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}
} // namespace

void FdnReverb::DelayLine::allocate (int minLength)
{
    const int size = nextPowerOfTwo (std::max (16, minLength));
    buffer.assign ((size_t) size, 0.0f);
    mask = size - 1;
    writePos = 0;
}

void FdnReverb::DelayLine::clear() noexcept
{
    std::fill (buffer.begin(), buffer.end(), 0.0f);
    writePos = 0;
}

float FdnReverb::DelayLine::readAllpass (float delaySamples, float& state) const noexcept
{
    // Split the delay into an integer part and a fraction kept in
    // [0.5, 1.5), where the allpass coefficient stays well away from -1
    // (a pole that would ring) and its phase delay is close to flat.
    // The newest sample sits at writePos - 1, so delay m reads writePos - m.
    const int m = (int) std::floor (delaySamples - 0.5f);
    const float frac = delaySamples - (float) m;
    const float eta = (1.0f - frac) / (1.0f + frac);

    const float newer = buffer[(size_t) ((writePos - m) & mask)];
    const float older = buffer[(size_t) ((writePos - m - 1) & mask)];

    state = eta * newer + older - eta * state;
    return state;
}

void FdnReverb::Allpass::allocate (int newLength, float newGain)
{
    length = std::max (1, newLength);
    buffer.assign ((size_t) length, 0.0f);
    pos = 0;
    gain = newGain;
}

void FdnReverb::Allpass::clear() noexcept
{
    std::fill (buffer.begin(), buffer.end(), 0.0f);
    pos = 0;
}

void FdnReverb::prepare (double newSampleRate)
{
    sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;

    // Every line is sized for the longest mode, so a mode change never
    // allocates.
    float maxLengthMs = 0.0f;
    for (const auto& table : modeTables)
        maxLengthMs = std::max (maxLengthMs,
                                *std::max_element (table.lengthsMs.begin(), table.lengthsMs.end()) + table.maxModulationMs);
    const int maxLengthSamples = (int) std::ceil (maxLengthMs * 0.001 * sampleRate) + 8;
    for (auto& line : lines)
        line.allocate (maxLengthSamples);

    for (size_t i = 0; i < diffuserL.size(); ++i)
    {
        diffuserL[i].allocate ((int) std::lround (diffuserMsL[i] * 0.001 * sampleRate), 0.5f);
        diffuserR[i].allocate ((int) std::lround (diffuserMsR[i] * 0.001 * sampleRate), 0.5f);
    }

    shimmerShifter.prepare (sampleRate);
    shimmerShifter.setSemitones (settings.shimmerSemitones);
    appliedSemitones = settings.shimmerSemitones;

    applyModeTables();

    // 10 ms fade for the tank input when Freeze engages or releases.
    inputGainCoeff = (float) (1.0 - std::exp (-1.0 / (0.01 * sampleRate)));

    reset();
}

void FdnReverb::applyModeTables() noexcept
{
    const auto& table = modeTable (settings.mode);
    const float diffusion = std::clamp (settings.diffusion, 0.0f, 1.0f);

    for (size_t i = 0; i < diffuserL.size(); ++i)
    {
        diffuserL[i].gain = table.diffuserGains[i] * diffusion;
        diffuserR[i].gain = table.diffuserGains[i] * diffusion;
    }

    for (int i = 0; i < numLines; ++i)
    {
        const double w = twoPi * table.lfoRatesHz[(size_t) i] / sampleRate;
        lfoRotCos[(size_t) i] = (float) std::cos (w);
        lfoRotSin[(size_t) i] = (float) std::sin (w);
    }

    appliedMode = settings.mode;
    appliedDiffusion = settings.diffusion;
}

float FdnReverb::sizeScale (float size) noexcept
{
    return minSizeScale + (1.0f - minSizeScale) * std::clamp (size, 0.0f, 1.0f);
}

void FdnReverb::reset() noexcept
{
    for (auto& line : lines)
        line.clear();
    for (auto& d : diffuserL)
        d.clear();
    for (auto& d : diffuserR)
        d.clear();

    filterState.fill (0.0f);
    interpState.fill (0.0f);
    shelfState.fill (0.0f);
    shimmerShifter.reset();
    shimmerActive = false;

    // Spread the LFO phases evenly so the lines never move in step.
    for (int i = 0; i < numLines; ++i)
    {
        const double phase = twoPi * i / numLines;
        lfoCos[(size_t) i] = (float) std::cos (phase);
        lfoSin[(size_t) i] = (float) std::sin (phase);
    }

    targetsDirty = true;
    primed = false;
}

void FdnReverb::setSettings (const Settings& s) noexcept
{
    if (s.size == settings.size && s.decaySeconds == settings.decaySeconds && s.damping == settings.damping
        && s.modulation == settings.modulation && s.freeze == settings.freeze && s.mode == settings.mode
        && s.diffusion == settings.diffusion && s.bassMultiplier == settings.bassMultiplier
        && s.crossoverHz == settings.crossoverHz && s.shimmer == settings.shimmer
        && s.shimmerSemitones == settings.shimmerSemitones)
        return;

    if (s.mode != settings.mode && primed)
        modeGlideRemaining = (int) (modeGlideSeconds * sampleRate);

    settings = s;
    targetsDirty = true;
}

float FdnReverb::effectiveDecaySeconds (const Settings& s) noexcept
{
    return s.freeze ? freezeDecaySeconds : std::clamp (s.decaySeconds, minDecaySeconds, maxDecaySeconds);
}

void FdnReverb::computeTargets() noexcept
{
    if (settings.mode != appliedMode || settings.diffusion != appliedDiffusion)
        applyModeTables();

    if (settings.shimmerSemitones != appliedSemitones)
    {
        shimmerShifter.setSemitones (settings.shimmerSemitones);
        appliedSemitones = settings.shimmerSemitones;
    }

    const auto& table = modeTable (settings.mode);
    const float scale = sizeScale (settings.size);
    const double t60Low = effectiveDecaySeconds (settings);
    const double hfRatio = settings.freeze ? 1.0 : 1.0 - maxDampingRatio * std::clamp (settings.damping, 0.0f, 1.0f);
    const double t60High = t60Low * hfRatio;
    const double cosW = std::cos (twoPi * std::min (highRefHz, 0.45 * sampleRate) / sampleRate);

    // Bass Decay: off in Freeze, which wants one flat RT60 everywhere.
    const double bassMultiplier = std::clamp ((double) settings.bassMultiplier, (double) minBassMultiplier, (double) maxBassMultiplier);
    const bool bassShelf = ! settings.freeze && bassMultiplier != 1.0;
    const double t60Bass = std::clamp (t60Low * bassMultiplier, minBassDecaySeconds, maxBassDecaySeconds);
    const double crossoverHz = std::clamp ((double) settings.crossoverHz, (double) minCrossoverHz,
                                           std::min ((double) maxCrossoverHz, 0.45 * sampleRate));
    shelfCoeff = (float) (1.0 - std::exp (-twoPi * crossoverHz / sampleRate));

    for (int i = 0; i < numLines; ++i)
    {
        const double lengthSamples = table.lengthsMs[(size_t) i] * 0.001 * scale * sampleRate;
        const double gDc = std::pow (10.0, -3.0 * lengthSamples / (t60Low * sampleRate));
        const double gHf = std::pow (10.0, -3.0 * lengthSamples / (t60High * sampleRate));

        // One-pole y = b x + p y[-1] with gain gDc at DC and gHf at highRefHz:
        // solving |H(w)| = gHf for p gives p^2 - 2Bp + 1 = 0, B >= 1 always.
        const double r = gHf / gDc;
        double pole = 0.0;
        if (r < 0.99999)
        {
            const double bigB = (1.0 - r * r * cosW) / (1.0 - r * r);
            pole = bigB - std::sqrt (bigB * bigB - 1.0);
        }

        auto& t = target[(size_t) i];
        t.length = (float) lengthSamples;
        t.p = (float) pole;
        t.b = (float) (gDc * (1.0 - pole));

        // The shelf's DC gain k turns this line's low-band loss from gDc
        // into the one the bass RT60 asks for; it is near 1 above the
        // crossover, so the mid and high RT60s stay as solved above.
        const double gDcBass = std::pow (10.0, -3.0 * lengthSamples / (t60Bass * sampleRate));
        targetShelfDelta[(size_t) i] = bassShelf ? (float) (gDcBass / gDc - 1.0) : 0.0f;
    }

    targetModDepth = (float) (std::clamp (settings.modulation, 0.0f, 1.0f) * table.maxModulationMs * 0.001 * sampleRate);
    targetInputGain = settings.freeze ? 0.0f : 1.0f;
    targetShimmerGain = std::clamp (settings.shimmer, 0.0f, 1.0f) * maxShimmerMix;
}

void FdnReverb::process (const float* inL, const float* inR, float* outL, float* outR, int numSamples) noexcept
{
    if (numSamples <= 0)
        return;

    if (targetsDirty)
    {
        computeTargets();
        targetsDirty = false;
    }

    if (! primed)
    {
        for (int i = 0; i < numLines; ++i)
        {
            length[(size_t) i] = target[(size_t) i].length;
            b[(size_t) i] = target[(size_t) i].b;
            p[(size_t) i] = target[(size_t) i].p;
        }
        modDepth = targetModDepth;
        inputGain = targetInputGain;
        shelfDelta = targetShelfDelta;
        shimmerGain = targetShimmerGain;
        modeGlideRemaining = 0;
        primed = true;
    }

    // Where the lines land at the end of this call: the targets, or part of
    // the way there while a mode change glides.
    std::array<float, numLines> callLength {};
    if (modeGlideRemaining > 0)
    {
        const float f = std::min (1.0f, (float) numSamples / (float) modeGlideRemaining);
        for (int i = 0; i < numLines; ++i)
            callLength[(size_t) i] = length[(size_t) i] + (target[(size_t) i].length - length[(size_t) i]) * f;
        modeGlideRemaining = std::max (0, modeGlideRemaining - numSamples);
    }
    else
    {
        for (int i = 0; i < numLines; ++i)
            callLength[(size_t) i] = target[(size_t) i].length;
    }

    // Linear ramp from the current state to the targets across this call.
    const float inv = 1.0f / (float) numSamples;
    std::array<float, numLines> dLength {}, dB {}, dP {}, dShelf {};
    bool bassOn = false;
    for (int i = 0; i < numLines; ++i)
    {
        dLength[(size_t) i] = (callLength[(size_t) i] - length[(size_t) i]) * inv;
        dB[(size_t) i] = (target[(size_t) i].b - b[(size_t) i]) * inv;
        dP[(size_t) i] = (target[(size_t) i].p - p[(size_t) i]) * inv;
        dShelf[(size_t) i] = (targetShelfDelta[(size_t) i] - shelfDelta[(size_t) i]) * inv;
        bassOn = bassOn || shelfDelta[(size_t) i] != 0.0f || targetShelfDelta[(size_t) i] != 0.0f;
    }
    if (! bassOn)
        shelfState.fill (0.0f);
    const float dMod = (targetModDepth - modDepth) * inv;

    // A shifter that sat idle holds a stale tail; clear it before it is
    // heard again.
    const bool shimmerOn = shimmerGain > 0.0f || targetShimmerGain > 0.0f;
    if (shimmerOn && ! shimmerActive)
        shimmerShifter.reset();
    shimmerActive = shimmerOn;
    const float dShimmer = (targetShimmerGain - shimmerGain) * inv;

    float y[numLines];

    for (int n = 0; n < numSamples; ++n)
    {
        inputGain += (targetInputGain - inputGain) * inputGainCoeff;
        float xl = inL[n] * inputGain * injectGain;
        float xr = inR[n] * inputGain * injectGain;

        for (auto& d : diffuserL)
            xl = d.process (xl);
        for (auto& d : diffuserR)
            xr = d.process (xr);

        modDepth += dMod;

        for (int i = 0; i < numLines; ++i)
        {
            const auto k = (size_t) i;
            length[k] += dLength[k];
            b[k] += dB[k];
            p[k] += dP[k];

            const float c = lfoCos[k];
            const float s = lfoSin[k];
            lfoCos[k] = c * lfoRotCos[k] - s * lfoRotSin[k];
            lfoSin[k] = s * lfoRotCos[k] + c * lfoRotSin[k];

            const float r = lines[k].readAllpass (length[k] + modDepth * s, interpState[k]);
            filterState[k] = b[k] * r + p[k] * filterState[k];
            float yk = filterState[k];
            if (bassOn)
            {
                shelfDelta[k] += dShelf[k];
                shelfState[k] += shelfCoeff * (yk - shelfState[k]);
                yk += shelfDelta[k] * shelfState[k];
            }
            y[i] = yk;
        }

        // Two orthogonal sign patterns: the sides share no common component.
        const float wetL = (y[0] + y[1] - y[2] - y[3] + y[4] + y[5] - y[6] - y[7]) * outputGain;
        const float wetR = (y[0] - y[1] + y[2] - y[3] + y[4] - y[5] + y[6] - y[7]) * outputGain;

        hadamard8 (y);

        // Shimmer: crossfade two lines' feedback toward a pitch-shifted copy
        // of itself. A crossfade of two uncorrelated signals never adds
        // energy, so the shifted tail decays with Decay like the rest.
        if (shimmerOn)
        {
            shimmerGain += dShimmer;
            float sl, sr;
            shimmerShifter.read (sl, sr);
            shimmerShifter.write (y[0], y[1]);
            y[0] += shimmerGain * (sl - y[0]);
            y[1] += shimmerGain * (sr - y[1]);
        }

        y[0] += xl;
        y[2] -= xl;
        y[4] += xl;
        y[6] -= xl;
        y[1] += xr;
        y[3] -= xr;
        y[5] += xr;
        y[7] -= xr;

        for (int i = 0; i < numLines; ++i)
            lines[(size_t) i].write (y[i]);

        outL[n] = wetL;
        outR[n] = wetR;
    }

    // Land exactly on the targets so float drift never accumulates.
    for (int i = 0; i < numLines; ++i)
    {
        const auto k = (size_t) i;
        length[k] = callLength[k];
        b[k] = target[k].b;
        shelfDelta[k] = targetShelfDelta[k];
        p[k] = target[k].p;

        const float c = lfoCos[k];
        const float s = lfoSin[k];
        const float norm = 1.0f / std::sqrt (c * c + s * s);
        lfoCos[k] = c * norm;
        lfoSin[k] = s * norm;
    }
    modDepth = targetModDepth;
    shimmerGain = targetShimmerGain;
}

} // namespace loom
