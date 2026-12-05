#pragma once

#include "ShimmerShifter.h"

#include <array>
#include <cstdint>
#include <vector>

namespace loom
{

/**
    Feedback delay network reverb tank. No allocation outside prepare().

    Four input allpasses, then eight Hadamard mixed lines.
    Absorption is solved per length, so lines decay evenly.
    Modulated allpass reads avoid metallic modes.
    A lowpass read would darken the tail and sag freezes.

    Freeze: near infinite RT60, no damping, input faded out.
    Targets ramp across the next process() call.
    Added settings are no-ops at legacy values. Tests fingerprint that.
*/
class FdnReverb
{
public:
    static constexpr int numLines = 8;
    static constexpr float minDecaySeconds = 0.2f;
    static constexpr float maxDecaySeconds = 20.0f;

    // Param order: ReverbProcessor's Mode choice and the UI's labels.
    enum class Mode : int { Room = 0, Chamber, Hall, Plate, Ambient };
    static constexpr int numModes = 5;
    static constexpr Mode legacyMode = Mode::Hall;

    static constexpr float minBassMultiplier = 0.5f;
    static constexpr float maxBassMultiplier = 2.0f;
    static constexpr float minCrossoverHz = 100.0f;
    static constexpr float maxCrossoverHz = 1000.0f;

    struct Settings
    {
        float size = 0.5f;          // 0..1, scales every delay line
        float decaySeconds = 2.5f;  // low-frequency RT60
        float damping = 0.5f;       // 0..1, how much faster the highs decay
        float modulation = 0.3f;    // 0..1, delay-line modulation depth
        bool freeze = false;

        Mode mode = legacyMode;
        float diffusion = 1.0f;         // 0..1, scales the mode's diffuser gains
        float bassMultiplier = 1.0f;    // RT60 below crossoverHz, as a multiple of decaySeconds
        float crossoverHz = 250.0f;
        float shimmer = 0.0f;           // 0..1, pitch-shifted feedback amount
        float shimmerSemitones = 12.0f;
    };

    // Line length scale. Shared with early reflections.
    static float sizeScale (float size) noexcept;

    // Message or audio thread before processing starts. Allocates.
    void prepare (double sampleRate);

    // Clears every buffer and filter state. No allocation.
    void reset() noexcept;

    // Audio thread. Takes effect over the next process() call.
    void setSettings (const Settings& newSettings) noexcept;

    // Audio thread. Writes the wet signal only. Outputs may alias inputs.
    void process (const float* inL, const float* inR, float* outL, float* outR, int numSamples) noexcept;

    // Effective RT60 for these settings, freeze included.
    static float effectiveDecaySeconds (const Settings& s) noexcept;

private:
    struct DelayLine
    {
        std::vector<float> buffer;
        int mask = 0;
        int writePos = 0;

        void allocate (int minLength);
        void clear() noexcept;
        void write (float x) noexcept
        {
            buffer[(size_t) writePos] = x;
            writePos = (writePos + 1) & mask;
        }
        // Thiran allpass fractional read. Caller owns `state` per line.
        float readAllpass (float delaySamples, float& state) const noexcept;
    };

    struct Allpass
    {
        std::vector<float> buffer;
        int length = 1;
        int pos = 0;
        float gain = 0.5f;

        void allocate (int newLength, float newGain);
        void clear() noexcept;
        float process (float x) noexcept
        {
            const float delayed = buffer[(size_t) pos];
            const float w = x + gain * delayed;
            buffer[(size_t) pos] = w;
            if (++pos >= length)
                pos = 0;
            return delayed - gain * w;
        }
    };

    struct LineTargets
    {
        float length = 1.0f;
        float b = 0.0f;   // absorption feed-forward gain
        float p = 0.0f;   // absorption pole
    };

    void computeTargets() noexcept;
    void applyModeTables() noexcept;

    double sampleRate = 44100.0;
    Settings settings;
    bool targetsDirty = true;

    // Applied mode, and samples left of its length glide.
    Mode appliedMode = legacyMode;
    float appliedDiffusion = 1.0f;
    int modeGlideRemaining = 0;

    // Bass shelf state. Per line DC gain, minus one.
    float shelfCoeff = 0.0f;
    std::array<float, numLines> shelfDelta {};
    std::array<float, numLines> targetShelfDelta {};
    std::array<float, numLines> shelfState {};

    // Shimmer feedback.
    ShimmerShifter shimmerShifter;
    float shimmerGain = 0.0f;
    float targetShimmerGain = 0.0f;
    float appliedSemitones = 12.0f;
    bool shimmerActive = false;

    std::array<DelayLine, numLines> lines;
    std::array<Allpass, 4> diffuserL;
    std::array<Allpass, 4> diffuserR;

    // Ramping and target state per line.
    std::array<float, numLines> length {};
    std::array<float, numLines> b {};
    std::array<float, numLines> p {};
    std::array<float, numLines> filterState {};
    std::array<float, numLines> interpState {};
    std::array<LineTargets, numLines> target {};

    float modDepth = 0.0f;
    float targetModDepth = 0.0f;
    float inputGain = 1.0f;
    float targetInputGain = 1.0f;
    float inputGainCoeff = 0.0f;

    // Rotating phasor LFOs: cheap, renormalised per call.
    std::array<float, numLines> lfoCos {};
    std::array<float, numLines> lfoSin {};
    std::array<float, numLines> lfoRotCos {};
    std::array<float, numLines> lfoRotSin {};

    bool primed = false;
};

} // namespace loom
