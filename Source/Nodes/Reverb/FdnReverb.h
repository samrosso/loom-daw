#pragma once

#include "ShimmerShifter.h"

#include <array>
#include <cstdint>
#include <vector>

namespace loom
{

/**
    Stereo feedback-delay-network reverb tank, the engine behind
    ReverbProcessor. Pure DSP: no AudioProcessor, no params, no allocation
    outside prepare().

    Signal path, per channel then shared:
      1. Input diffusion: four Schroeder allpasses in series per channel, so
         the tank is fed a dense smear instead of discrete echoes.
      2. Eight delay lines mixed by a normalised 8x8 Hadamard matrix. The
         matrix is orthogonal, so the loop itself is lossless; all decay
         comes from step 3.
      3. Per-line absorption: a one-pole lowpass whose DC gain gives the
         requested low-frequency RT60 for that line's own length, and whose
         gain at highRefHz gives the shorter high-frequency RT60 Damping
         asks for. Each line decays at the same rate per second regardless
         of its length, which is what keeps the tail even.
      4. Slow sine modulation of every line's read position, read through a
         first-order allpass interpolator. This breaks up the fixed modal
         pattern that makes an unmodulated tank sound metallic. Allpass,
         not Hermite or linear: a polynomial interpolator is a lowpass, and
         inside a feedback loop it compounds every pass, which made the
         highs decay faster than Damping asked and a frozen tail sag.
      5. Two orthogonal output taps over the eight lines, one per side.

    Freeze is a near-infinite RT60 with damping off and the tank input
    faded out, so the frozen tail keeps its spectrum and still has a tiny
    loss that keeps rounding error from ever building up.

    Parameter changes are applied per process() call: setSettings() computes
    new per-line targets and process() ramps every length and coefficient
    linearly to them across that call. ReverbProcessor calls it in short
    chunks, so a moving knob or a modulation route glides instead of
    stepping.

    v2 additions, each a no-op at its legacy value so an old project renders
    bit for bit as before (ReverbProcessorTests' fingerprint):
      - Mode picks a table of line lengths, LFO rates, diffuser gains and
        modulation depth. Hall is the original table. A mode change glides
        the line lengths over modeGlideSeconds instead of jumping.
      - Diffusion scales the input allpass gains; 1 is the mode's own gains.
      - Bass Decay multiplies the RT60 below Crossover: a first-order low
        shelf after each line's absorption filter, solved per line like
        the absorption itself. At x1 the shelf is skipped entirely.
      - Shimmer crossfades the feedback of lines 0 and 1 toward a pitch
        shifted copy (ShimmerShifter), so each pass moves more of the tail
        up the interval. A crossfade never adds energy, so the shimmer
        decays with Decay. An earlier draft added the shifted output to the
        tank input instead; at long decays that loop gain passed 1 and the
        tail sustained itself forever.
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

    // Size as the scale applied to the mode's line lengths. Shared with the
    // early reflections so both grow together.
    static float sizeScale (float size) noexcept;

    // Message or audio thread before processing starts. Allocates.
    void prepare (double sampleRate);

    // Clears every buffer and filter state. No allocation.
    void reset() noexcept;

    // Audio thread. Takes effect over the next process() call.
    void setSettings (const Settings& newSettings) noexcept;

    // Audio thread. Writes the wet signal only. Outputs may alias inputs.
    void process (const float* inL, const float* inR, float* outL, float* outR, int numSamples) noexcept;

    // RT60 the engine actually runs at for these settings, freeze included.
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
        // First-order allpass (Thiran) fractional read. `state` is the
        // interpolator's previous output, owned by the caller per line.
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

    // The mode whose LFO rates and diffuser gains are applied, and how many
    // samples of a mode change's length glide are left.
    Mode appliedMode = legacyMode;
    float appliedDiffusion = 1.0f;
    int modeGlideRemaining = 0;

    // Bass shelf: shared one-pole coefficient, per-line (k - 1) where k is
    // the shelf's DC gain, and per-line lowpass state.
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

    // Current (ramping) and target per-line state.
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

    // Per-line LFO as a rotating phasor: cheap, drift-free after the
    // per-call renormalisation in process().
    std::array<float, numLines> lfoCos {};
    std::array<float, numLines> lfoSin {};
    std::array<float, numLines> lfoRotCos {};
    std::array<float, numLines> lfoRotSin {};

    bool primed = false;
};

} // namespace loom
