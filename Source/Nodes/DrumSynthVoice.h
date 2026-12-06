#pragma once

#include "DrumSynthLayout.h"

#include <array>
#include <cstdint>
#include <vector>

namespace loom::drumsynth
{

using Knobs = std::array<float, maxKnobs>;

// TPT state-variable filter. Stable under any cutoff change.
struct Svf
{
    float g = 0.0f, k = 2.0f, a1 = 1.0f, a2 = 0.0f, a3 = 0.0f;
    float ic1 = 0.0f, ic2 = 0.0f;
    float lp = 0.0f, bp = 0.0f, hp = 0.0f;

    // Resonance 0..1. bp has unity peak gain.
    void set (float hz, float resonance, float sampleRate) noexcept;
    void reset() noexcept { ic1 = ic2 = lp = bp = hp = 0.0f; }
    void process (float x) noexcept;
};

// One exponential fall, value *= coef per sample.
struct Decay
{
    float value = 1.0f;
    float coef = 0.0f;

    void startTau (float tauSeconds, float sampleRate) noexcept;
    void startT60 (float t60Seconds, float sampleRate) noexcept;
    float next() noexcept
    {
        const float v = value;
        value *= coef;
        return v;
    }
};

// PolyBLEP square, phase 0..1.
struct Square
{
    float phase = 0.0f;
    float next (float dt) noexcept;
};

struct Metal
{
    std::array<Square, 6> squares {};
    std::array<float, 6> dts {};

    void tune (float hz, float spread, float sampleRate) noexcept;
    float next() noexcept;
};

struct NoiseSource
{
    uint32_t state = 22222u;
    float next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (float) state * (2.0f / 4294967296.0f) - 1.0f;
    }
};

// tanh(g x) / tanh(g): drive adds harmonics, peak stays put.
struct Drive
{
    float gain = 1.0f;
    float norm = 1.0f;
    void set (float amount) noexcept;
    float operator() (float x) const noexcept;
};

/**
    One hit of any Type. start() latches envelope knobs.
    update() takes live knobs and pitch at control rate.
    Audio thread, or message thread for a preview.

    DESIGN NOTE: every algorithm's state lives here.
    A Type change never allocates or reshapes a voice.
*/
class DrumVoice
{
public:
    // Samples between update() calls.
    static constexpr int controlInterval = 32;

    void start (DrumType type, const Knobs& knobs, float pitchRatio, float sampleRate, uint32_t seed) noexcept;
    void update (const Knobs& knobs, float pitchRatio) noexcept;

    // Adds into out with a linear gain ramp.
    void render (float* out, int numSamples, float gain, float gainStep) noexcept;

    [[nodiscard]] bool active() const noexcept { return samplesLeft > 0; }
    [[nodiscard]] DrumType type() const noexcept { return drumType; }
    void stop() noexcept { samplesLeft = 0; }

private:
    struct Kick
    {
        double phase = 0.0;
        Decay sweep, amp, click;
        int holdLeft = 0;
        float sweepSemis = 0.0f, clickAmount = 0.0f;
        float hz = 50.0f, lpCoef = 1.0f, lp = 0.0f;
        Drive drive;
    };

    struct Snare
    {
        double a = 0.0, b = 0.0;
        Decay bend, toneA, toneB, noise;
        Svf high, low;
        float bendSemis = 0.0f, hz = 185.0f, modes = 0.4f, snappy = 0.7f;
        Drive drive;
    };

    struct Clap
    {
        static constexpr int maxBursts = 6;
        std::array<int, maxBursts> starts {};
        int numBursts = 1, burst = 0, t = 0;
        Decay env;
        float burstCoef = 0.0f, tailCoef = 0.0f;
        Svf band;
        Drive drive;
    };

    struct Rim
    {
        double a = 0.0, b = 0.0;
        Decay modeA, modeB, click;
        Svf high;
        float hz = 460.0f, ratio = 3.7f, clickAmount = 0.7f;
        Drive drive;
    };

    struct Hat
    {
        Metal metal;
        Decay env;
        Svf band, high;
        float noise = 0.3f;
    };

    struct Cymbal
    {
        Metal metal;
        Decay body, shimmer;
        Svf low, high;
        float balance = 0.5f, noise = 0.4f;
    };

    struct Tom
    {
        double a = 0.0, b = 0.0;
        Decay bend, env, overtone, skinEnv;
        Svf skinBand;
        float bendSemis = 0.0f, hz = 110.0f, skin = 0.15f;
        Drive drive;
    };

    struct Cowbell
    {
        Square a, b;
        Decay snapEnv, env;
        Svf band;
        float dtA = 0.0f, dtB = 0.0f, snap = 0.6f;
    };

    DrumType drumType = DrumType::Kick;
    float sr = 44100.0f;
    float outputGain = 1.0f;
    int samplesLeft = 0;
    NoiseSource noise;

    Kick kick;
    Snare snare;
    Clap clap;
    Rim rim;
    Hat hat;
    Cymbal cymbal;
    Tom tom;
    Cowbell cowbell;

    [[nodiscard]] float maxHz() const noexcept { return sr * 0.45f; }
};

// One hit at Root, before Level. Message thread.
[[nodiscard]] std::vector<float> renderPreview (DrumType type, const Knobs& knobs, float sampleRate, float maxSeconds,
                                                uint32_t seed = 22222u);

} // namespace loom::drumsynth
