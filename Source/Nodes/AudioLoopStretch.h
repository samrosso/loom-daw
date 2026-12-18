#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <cstdint>

namespace loom
{

/**
    Overlap-add buffer for both stretch engines.
    Audio-thread only. Positions are relative to the front.
    consume() shifts the buffer: simpler than a ring.
*/
class OlaAccumulator
{
public:
    // Oversized blocks degrade to zero padding.
    static constexpr int capacity = 4096;

    void reset();

    // Sums one windowed grain at `hopPosition`.
    // `hopPosition` MUST be non-decreasing across calls.
    void addGrain (const float* l, const float* r, int grainLen, int hopPosition);

    // Front samples no later grain will touch.
    int completeAvailable() const { return completeLocal; }

    // Copies out, zero-padding if short, then shifts.
    void consume (float* outL, float* outR, int count);

    // After a reset, the first `length` samples lack full overlap.
    // consume() divides them by the summed window instead.
    void beginStartup (int length, float steadySum);
    [[nodiscard]] bool inStartup() const { return startupLeft > 0; }
    void addEnvelope (const float* window, int grainLen, int hopPosition, bool squared);

    // Mean overlap sum of `window` at `hop`.
    [[nodiscard]] static float steadySumOf (const float* window, int grainLen, int hop, bool squared);

    static constexpr int declickSamples = 64;

private:
    std::array<float, (size_t) capacity> bufferL {};
    std::array<float, (size_t) capacity> bufferR {};
    std::array<float, (size_t) capacity> envelope {};
    int completeLocal = 0;
    int startupLeft = 0;
    int startupLength = 0;
    float steady = 1.0f;
};

/**
    WSOLA time-stretcher, pitch independent.
    Cross-correlates the left channel only, halving cost.
*/
class WsolaEngine
{
public:
    WsolaEngine();

    void reset();

    // pitchRatio transposes without changing timing.
    void render (const juce::AudioBuffer<float>& source, int sourceChannelR,
                double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                float* outL, float* outR, int numSamples, double pitchRatio = 1.0);

private:
    static constexpr int grainLength = 1024;
    static constexpr int hop = grainLength / 2;
    static constexpr int searchRadius = 128;
    static constexpr int correlationWindow = 128;
    static constexpr double continuityToleranceSamples = 2.0;

    void synthesizeGrain (const juce::AudioBuffer<float>& source, int sourceChannelR,
                          double naturalRatio, double lengthRatio, double pitchRatio);

    OlaAccumulator accum;
    std::array<float, (size_t) grainLength> windowTable {};
    float steadySum = 1.0f;
    std::array<float, (size_t) (grainLength + 2 * searchRadius)> candidateL {}, candidateR {};
    std::array<float, (size_t) correlationWindow> templateL {}, templateR {};   // R only satisfies extractResampledFrame

    // idealReadCursor ignores search offsets, so none accumulate.
    // chosenGrainStart only seeds the next template.
    double idealReadCursor = 0.0;
    double chosenGrainStart = 0.0;
    bool hasPrevGrain = false;
    double expectedNextIdealNaturalSource = 0.0;
    bool hasPrior = false;
    int nextHopLocal = 0;
};

/**
    FFT phase-vocoder time-stretcher, pitch independent.
    FFT and window are shared across voices.
*/
class PhaseVocoderEngine
{
public:
    static constexpr int fftOrder = 11;
    static constexpr int fftSize = 1 << fftOrder;
    static constexpr int hop = fftSize / 4;   // 75% overlap
    static constexpr int numBins = fftSize / 2 + 1;

    void reset();

    // pitchRatio: same contract as WsolaEngine::render.
    void render (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                const juce::AudioBuffer<float>& source, int sourceChannelR,
                double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                float* outL, float* outR, int numSamples, double pitchRatio = 1.0);

private:
    static constexpr double continuityToleranceSamples = 2.0;

    void synthesizeGrain (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                          const juce::AudioBuffer<float>& source, int sourceChannelR,
                          double naturalRatio, double lengthRatio, double pitchRatio);

    OlaAccumulator accum;
    std::array<float, (size_t) (2 * fftSize)> fftScratchL {}, fftScratchR {};
    std::array<float, (size_t) numBins> prevPhaseL {}, prevPhaseR {}, synPhaseL {}, synPhaseR {};

    double sourceReadCursor = 0.0;
    double expectedNextIdealNaturalSource = 0.0;
    bool hasPrior = false;
    bool firstFrame = true;
    float synthesisGain = 1.0f;   // 1 / summed squared window
    int nextHopLocal = 0;
};

// Stretch state per `(trackIndex, clipIndex)`.
// `sampleTag` resets it when the content changes.
struct StretchVoice
{
    int trackIndex = -1;
    int clipIndex = -1;
    const juce::AudioBuffer<float>* sampleTag = nullptr;
    uint64_t lastTouchedTick = 0;
    WsolaEngine wsola;
    PhaseVocoderEngine phaseVocoder;
};

/**
    Bounded pool of voices, audio thread only.
    Unused slots are stolen by LRU.
*/
class StretchVoicePool
{
public:
    void prepare();

    StretchVoice& acquire (int trackIndex, int clipIndex, const juce::AudioBuffer<float>* sampleTag);

private:
    // ~100KB per voice. Extra clips steal via LRU.
    static constexpr int maxVoices = 16;

    std::array<StretchVoice, (size_t) maxVoices> voices;
    uint64_t tick = 0;
};

} // namespace loom
