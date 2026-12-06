#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "KeyInputNode.h"
#include "ModulatableParam.h"
#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/** Multi-mode saturation, NodeKind::Saturation.

    DESIGN NOTE, dry reference: taken after Input Gain.
    DESIGN NOTE, shaper: pure, bounded modes. NaN maps to 0.
    DESIGN NOTE, oversampling: engines prebuilt. Swaps fade out.
    DESIGN NOTE, block-rate filters: coefficients per chunk.
    DESIGN NOTE, detectors: Key In while wired, else input.
    DESIGN NOTE, feedback: internal one-sample loop, always bounded.
    DESIGN NOTE, custom curve: message thread publishes via
    TripleBuffer, and never reads its slots. */
class SaturationProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // Persisted value; order matches DeviceNode.tsx labels.
    enum class Mode { Soft = 0, Hard, Tube, Fuzz, Fold, SineFold, Rectify, Crush, Custom };
    static constexpr int modeCount = 9;

    enum class StereoMode { LeftRight = 0, MidSide };
    enum class OsFilter { Iir = 0, Fir };

    // Oversampling param: 0 = Off, n = 2^n x, up to 16x.
    static constexpr int maxOversamplingIndex = 4;

    // Main bus before key bus, as routing expects.
    static constexpr PortId audioInPortId = 1;
    static constexpr PortId keyInPortId = 2;
    static constexpr PortId audioOutPortId = 3;
    PortId keyInputPortId() const noexcept override { return keyInPortId; }

    static constexpr uint32_t modeAParamId = 1;
    static constexpr uint32_t modeBParamId = 2;
    static constexpr uint32_t morphParamId = 3;
    static constexpr uint32_t driveParamId = 4;
    static constexpr uint32_t shapeAParamId = 5;
    static constexpr uint32_t shapeBParamId = 6;
    static constexpr uint32_t biasParamId = 7;
    static constexpr uint32_t inputGainParamId = 8;
    static constexpr uint32_t outputGainParamId = 9;
    static constexpr uint32_t mixParamId = 10;
    static constexpr uint32_t autoGainParamId = 11;
    static constexpr uint32_t toneParamId = 12;
    static constexpr uint32_t emphasisParamId = 13;
    static constexpr uint32_t emphasisFreqParamId = 14;
    static constexpr uint32_t lowKeepParamId = 15;
    static constexpr uint32_t stereoModeParamId = 16;
    static constexpr uint32_t spreadParamId = 17;
    static constexpr uint32_t dynamicsParamId = 18;
    static constexpr uint32_t responseParamId = 19;
    static constexpr uint32_t sagParamId = 20;
    static constexpr uint32_t gateParamId = 21;
    static constexpr uint32_t feedbackParamId = 22;
    static constexpr uint32_t feedbackToneParamId = 23;
    static constexpr uint32_t crushRateParamId = 24;
    static constexpr uint32_t oversamplingParamId = 25;
    static constexpr uint32_t osFilterParamId = 26;
    static constexpr int paramCount = 26;

    // Stages are bypassed in code at these values.
    static constexpr float toneOffHz = 20000.0f;
    static constexpr float lowKeepOffHz = 20.0f;
    static constexpr float gateOffDb = -90.0f;
    static constexpr float crushRateOffHz = 48000.0f;

    // One row per param, in id order.
    struct ParamSpec
    {
        uint32_t id;
        const char* name;
        float minValue;
        float maxValue;
        float defaultValue;
        bool stepped;
        bool logarithmic;   // forced log taper for Hz and ms
    };

    static constexpr std::array<ParamSpec, (size_t) paramCount> paramSpecs { {
        { modeAParamId,        "Mode A",        0.0f,    8.0f,     0.0f,     true,  false },
        { modeBParamId,        "Mode B",        0.0f,    8.0f,     4.0f,     true,  false },
        { morphParamId,        "Morph",         0.0f,    1.0f,     0.0f,     false, false },
        { driveParamId,        "Drive",         0.0f,    48.0f,    12.0f,    false, false },
        { shapeAParamId,       "Shape A",       0.0f,    1.0f,     0.5f,     false, false },
        { shapeBParamId,       "Shape B",       0.0f,    1.0f,     0.5f,     false, false },
        { biasParamId,         "Bias",          -1.0f,   1.0f,     0.0f,     false, false },
        { inputGainParamId,    "Input Gain",    -24.0f,  24.0f,    0.0f,     false, false },
        { outputGainParamId,   "Output Gain",   -24.0f,  12.0f,    0.0f,     false, false },
        { mixParamId,          "Mix",           0.0f,    1.0f,     1.0f,     false, false },
        { autoGainParamId,     "Auto Gain",     0.0f,    1.0f,     1.0f,     true,  false },
        { toneParamId,         "Tone",          1000.0f, 20000.0f, 20000.0f, false, true  },
        { emphasisParamId,     "Emphasis",      -12.0f,  12.0f,    0.0f,     false, false },
        { emphasisFreqParamId, "Emphasis Freq", 200.0f,  5000.0f,  1000.0f,  false, true  },
        { lowKeepParamId,      "Low Keep",      20.0f,   500.0f,   20.0f,    false, true  },
        { stereoModeParamId,   "Stereo Mode",   0.0f,    1.0f,     0.0f,     true,  false },
        { spreadParamId,       "Spread",        0.0f,    1.0f,     0.0f,     false, false },
        { dynamicsParamId,     "Dynamics",      -1.0f,   1.0f,     0.0f,     false, false },
        { responseParamId,     "Response",      1.0f,    200.0f,   20.0f,    false, true  },
        { sagParamId,          "Sag",           0.0f,    1.0f,     0.0f,     false, false },
        { gateParamId,         "Gate",          -90.0f,  -20.0f,   -90.0f,   false, false },
        { feedbackParamId,     "Feedback",      0.0f,    0.95f,    0.0f,     false, false },
        { feedbackToneParamId, "Feedback Tone", 200.0f,  12000.0f, 3000.0f,  false, true  },
        { crushRateParamId,    "Crush Rate",    200.0f,  48000.0f, 48000.0f, false, true  },
        { oversamplingParamId, "Oversampling",  0.0f,    4.0f,     2.0f,     true,  false },
        { osFilterParamId,     "OS Filter",     0.0f,    1.0f,     0.0f,     true,  false },
    } };

    [[nodiscard]] static const ParamSpec* findParamSpec (uint32_t paramId) noexcept;

    // Entries cover shaper input [-1, 1] inclusive.
    static constexpr int customTableSize = 4096;
    using CustomTable = std::array<float, (size_t) customTableSize + 1>;

    // Live transfer display resolution.
    static constexpr int transferPointCount = kSaturationTransferPointCount;
    using TransferCurve = SaturationTransferCurve;

    // The spec's default curve, a gentle saturation S.
    [[nodiscard]] static std::vector<CurveLfoPoint> defaultCustomCurve();

    // Sorted points: x 0..1 is input, y output.
    static void rasterizeCustomCurve (const CurveLfoPoint* points, int count, CustomTable& table) noexcept;

    // Bounded to [-1, 1]; NaN reads as 0.
    // `customTable` is only read by Mode::Custom.
    [[nodiscard]] static float shape (Mode mode, float x, float shapeAmount, const float* customTable) noexcept;

    // Latency in samples. 0 for Off and IIR.
    [[nodiscard]] static int latencyFor (int oversamplingIndex, int osFilter);

    // Public so tests can model the DC blocker.
    [[nodiscard]] static float dcBlockerPole (double sampleRate) noexcept;

    SaturationProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        const auto* spec = findParamSpec (paramId);
        return spec != nullptr && ! spec->stepped;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread only. True when latency changed,
    // so the caller must rebuild compensation.
    bool syncLatencyToSettings();

    // Message thread only. `points` sorted by x.
    // An empty list keeps the current curve.
    void setCustomCurve (const std::vector<CurveLfoPoint>& points);

    // Message thread only. Reading resets the peaks.
    struct LiveReadout
    {
        float inputPeak = 0.0f;    // after Input Gain
        float outputPeak = 0.0f;
        float shaperPeak = 0.0f;   // |x| reaching the shaper, drive included
        float autoGainDb = 0.0f;
    };
    LiveReadout takeLiveReadout() noexcept;

    // Message thread only. Static curve, post-modulation.
    // Omits filters, Dynamics, Sag and Feedback.
    void computeTransferCurve (TransferCurve& out) const;

    // Message thread only. Backs "Copy Mode A".
    [[nodiscard]] std::vector<float> sampleModeA (int count) const;

    const juce::String getName() const override { return "Saturation"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    static constexpr int numChannels = 2;
    static constexpr int engineCount = maxOversamplingIndex * 2;   // 2x..16x, IIR and FIR

    // -1 for Off, otherwise an index into `engines`.
    [[nodiscard]] static int engineIndexFor (int oversamplingIndex, int osFilter) noexcept;

    struct Biquad
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        std::array<float, (size_t) numChannels> z1 {}, z2 {};

        float process (int ch, float x) noexcept
        {
            const auto y = b0 * x + z1[(size_t) ch];
            z1[(size_t) ch] = b1 * x - a1 * y + z2[(size_t) ch];
            z2[(size_t) ch] = b2 * x - a2 * y;
            return y;
        }

        void reset() noexcept { z1.fill (0.0f); z2.fill (0.0f); }
    };

    using ShapeFn = float (*) (float, float, const float*) noexcept;
    [[nodiscard]] static ShapeFn shapeFnFor (Mode mode) noexcept;

    // A shaper slot with its switch crossfade.
    struct ModeSlot
    {
        Mode current = Mode::Soft;
        Mode previous = Mode::Soft;
        float fade = 1.0f;   // 1 = settled on `current`
        ShapeFn currentFn = nullptr;
        ShapeFn previousFn = nullptr;

        void bindShapers() noexcept
        {
            currentFn = shapeFnFor (current);
            previousFn = shapeFnFor (previous);
        }

        float evaluate (float x, float shapeAmount, const float* table) const noexcept
        {
            const auto now = currentFn (x, shapeAmount, table);
            if (fade >= 1.0f)
                return now;
            return now * fade + previousFn (x, shapeAmount, table) * (1.0f - fade);
        }
    };

    void processChunk (const float* const* in, const float* const* key, int keyChannels,
                       float* const* out, int numSamples) noexcept;
    void runShaper (float* const* data, int numBaseSamples, int factor) noexcept;
    void updateBlockFilters (int numSamples) noexcept;
    void swapEngine (int newEngine) noexcept;
    void resetDspState() noexcept;

    // Continuous params, indexed by param id. Stepped ids unused.
    std::array<ModulatableParam, (size_t) paramCount + 1> params;

    std::atomic<int> modeATarget { 0 };
    std::atomic<int> modeBTarget { 4 };
    std::atomic<bool> autoGainEnabled { true };
    std::atomic<int> stereoMode { 0 };
    std::atomic<int> oversamplingIndex { 2 };
    std::atomic<int> osFilter { 0 };

    // Last used values, for the transfer display. Relaxed.
    std::atomic<float> liveDriveDb { 12.0f }, liveBias { 0.0f }, liveShapeA { 0.5f },
                       liveShapeB { 0.5f }, liveMorph { 0.0f };
    std::atomic<int> liveModeA { 0 }, liveModeB { 4 };

    std::atomic<float> inputPeak { 0.0f }, outputPeak { 0.0f }, shaperPeak { 0.0f };
    std::atomic<float> autoGainDbReadout { 0.0f };

    // Custom curve hand-off.
    TripleBuffer<CustomTable> customTables;   // message writes, audio reads.
    CustomTable lastCustomTable {};           // message thread only.
    const float* activeCustomTable = nullptr;   // audio, per block.

    // --- Audio-thread state, sized in prepareToPlay -----------------------
    double currentSampleRate = 44100.0;
    int maxBlock = 0;

    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, (size_t) engineCount> engines;
    std::array<int, (size_t) engineCount> engineLatency {};
    int activeEngine = -2;   // -2 = not chosen. First block snaps.
    int activeLatency = 0;

    enum class EngineFade { None, Out, In };
    EngineFade engineFade = EngineFade::None;
    float engineGain = 1.0f;
    float engineFadeStep = 1.0f;
    int pendingEngine = -1;
    // Silence after a swap, hiding startup transients.
    int engineHold = 0;

    ModeSlot slotA, slotB;
    float modeFadeStep = 1.0f;

    juce::AudioBuffer<float> work, dryBuffer, lowBuffer;
    std::vector<float> dynDb, gateGain;   // per base sample of a chunk

    juce::dsp::LinkwitzRileyFilter<float> crossover;
    bool lowKeepActive = false;
    Biquad emphasisPre, emphasisPost, toneFilter;
    bool emphasisActive = false, toneActive = false;

    // Latency-matched dry and low paths.
    std::array<std::vector<float>, (size_t) numChannels> dryDelay, lowDelay;
    int delayCapacity = 1;
    int delayWrite = 0;

    std::array<float, (size_t) numChannels> dcX1 {}, dcY1 {};
    float dcPole = 0.9995f;

    std::array<float, (size_t) numChannels> crushHeld {};
    double crushPhase = 1.0;
    double crushIncrement = 1.0;
    bool crushActive = false;

    std::array<float, (size_t) numChannels> fbLp {}, fbOut {};
    float fbCoeff = 1.0f;

    float dynEnv = 0.0f, dynCoeff = 1.0f;
    float sagEnv = 0.0f, sagAttack = 1.0f, sagRelease = 1.0f;
    float gateEnv = 0.0f, gateGainState = 1.0f, gateEnvRelease = 1.0f;
    float gateAttack = 1.0f, gateRelease = 1.0f;
    float cachedGateDb = 1.0e9f, cachedGateLinear = 0.0f;

    float gateThresholdFor (float db) noexcept
    {
        if (db != cachedGateDb)
        {
            cachedGateDb = db;
            cachedGateLinear = juce::Decibels::decibelsToGain (db);
        }
        return cachedGateLinear;
    }
    int gateHoldSamples = 0, gateHoldCounter = 0;
    bool gateActive = false;

    float inMs = 0.0f, wetMs = 0.0f, rmsCoeff = 1.0f;
    float autoGain = 1.0f, autoGainSmooth = 1.0f;   // linear wet correction
    float cachedDriveDb = 0.0f, cachedDriveGain = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SaturationProcessor)
};

} // namespace loom
