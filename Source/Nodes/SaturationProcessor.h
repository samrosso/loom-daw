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

/** Multi-mode saturation backing NodeKind::Saturation. Spec:
    docs/superpowers/specs/2026-11-14-distortion-node-design.md, written
    when this node was called Distortion. It replaced the old tanh
    Saturation, whose saved nodes load as this one in Soft mode
    (ProjectState::migrateRetiredSaturationNodes).

    Signal flow per block, channel pairs processed together:

      Audio In -> Input Gain -> Low Keep LR4 split (base rate)
        high band -> M/S encode -> Emphasis shelf -> upsample
          -> [x + feedback] * drive -> shaper blend -> feedback tap -> downsample
          -> inverse Emphasis -> DC blocker -> Tone LP -> Crush S&H -> Gate -> M/S decode
        + low band (delayed by the oversampling latency)
      -> Auto Gain -> Mix against the dry signal (same delay) -> Output Gain

    DESIGN NOTE, dry reference: the dry signal for Mix is taken after Input
    Gain, the same point Auto Gain measures its input at. Both then agree on
    what "unity" means, so a partial Mix blends two signals of equal loudness.
    With Input Gain at 0 dB and Mix at 0 the node is bit-transparent (IIR) or
    a pure delay of the reported latency (FIR).

    DESIGN NOTE, shaper: every mode is a pure, allocation-free function of
    (x, shape), bounded to [-1, 1] for any finite x, NaN mapped to 0
    (SaturationProcessor::shape). Bias sits inside the drive, and its static
    DC is removed as f(x) - f(drive * bias), so output is bounded to [-2, 2]
    before the gain stages. Morph crossfades the two shaper OUTPUTS. A Mode
    change crossfades the old and new function outputs over 20 ms; a change
    that lands while a crossfade is still running waits for it to finish
    rather than jumping out of the middle of one.

    DESIGN NOTE, oversampling: all eight juce::dsp::Oversampling engines
    (2x..16x, IIR and FIR) are built in prepareToPlay, so a factor or filter
    change never allocates. A change fades the whole output out over 2 ms,
    swaps and resets the engine at that exact sample (the block is split
    there), holds silence while the reset engine refills (its latency plus
    16 samples), then fades back in over 2 ms. The dry and low-band delay lines
    switch to the new latency during the silent instant, so nothing clicks.
    IIR reports 0 latency: its phase delay is small and
    fractional. FIR reports its integer latency, and GraphModel::
    syncNodeLatency rebuilds the graph when Oversampling or OS Filter moves
    it (NodeKindTraits::syncLatency). A partial Mix with IIR shows a slight
    phase colour from that uncompensated delay; accepted.

    DESIGN NOTE, block-rate filters: Tone, Emphasis, Emphasis Freq, Low Keep,
    Feedback Tone, Crush Rate and Response recompute their coefficients once
    per processed chunk from the smoothed value, the same trade the Filter
    node's shelf/peak types make. Their smoothers still advance per sample,
    so ramp timing matches every other param.

    DESIGN NOTE, detectors: Dynamics and Gate read the Key In bus while a
    cable is plugged into it, silent or not, and the main input otherwise,
    exactly like Compressor's sidechain (KeyInputNode). They run at base rate and their values are held
    across the oversampled sub-samples. Sag reads the shaper output itself,
    one base sample late, which is what closes its "sagging supply" loop.

    DESIGN NOTE, feedback: one oversampled sample of delay through a one-pole
    low-pass at Feedback Tone, coefficients for the OS rate. Every shaper is
    bounded and Feedback stays below 1, so the loop cannot run away. Known
    behaviour, documented rather than compensated: the feedback colour shifts
    with the oversampling factor. The loop lives inside this processor, so
    GraphModel::connect's cycle check never sees it.

    DESIGN NOTE, custom curve: setCustomCurve() (message thread) rasterizes
    the drawn points into a customTableSize + 1 entry table over shaper input
    [-1, 1] with evaluateOneShotCurve (no closing segment, holds past the
    ends), and publishes it through a TripleBuffer, as CurveLfoProcessor
    does. computeTransferCurve() runs on the message thread, which may never
    read a TripleBuffer slot, so it reads `lastCustomTable`, the writer's own
    copy of the newest table. The audio thread interpolates linearly and clamps
    past the endpoints, so the curve hard-clips at its own end values. */
class SaturationProcessor final : public juce::AudioProcessor, public ParameterizedNode, public KeyInputNode
{
public:
    // Declaration order is the persisted Mode A/B value and the order of
    // STEPPED_OPTION_LABELS["saturation"] in ui/src/nodes/DeviceNode.tsx.
    enum class Mode { Soft = 0, Hard, Tube, Fuzz, Fold, SineFold, Rectify, Crush, Custom };
    static constexpr int modeCount = 9;

    enum class StereoMode { LeftRight = 0, MidSide };
    enum class OsFilter { Iir = 0, Fir };

    // Oversampling param: 0 = Off, n = 2^n x, up to 16x.
    static constexpr int maxOversamplingIndex = 4;

    // Ports, see SaturationTraits.cpp. Main bus before key bus, the order
    // GraphModel::audioChannelRangeForPort relies on (CompressorProcessor.h's
    // "sidechain bus" DESIGN NOTE).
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

    // The "off" ends of the bypassable stages (spec: bypassed in code at
    // these values, not merely inaudible).
    static constexpr float toneOffHz = 20000.0f;
    static constexpr float lowKeepOffHz = 20.0f;
    static constexpr float gateOffDb = -90.0f;
    static constexpr float crushRateOffHz = 48000.0f;

    // One row per param, in id order. The single source for the descriptor
    // (SaturationTraits.cpp), the processor's own clamping, and the tests.
    struct ParamSpec
    {
        uint32_t id;
        const char* name;
        float minValue;
        float maxValue;
        float defaultValue;
        bool stepped;
        bool logarithmic;   // forced log taper, for Hz/ms names the name heuristic misses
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

    // Custom curve table: customTableSize + 1 entries over shaper input
    // [-1, 1] inclusive. 4096 segments keeps the interpolation error far
    // under the 16-bit Crush floor.
    static constexpr int customTableSize = 4096;
    using CustomTable = std::array<float, (size_t) customTableSize + 1>;

    // The live transfer display's resolution (pollState push).
    // Defined in NodeDisplayTypes.h, so NodeStateSnapshot.h needs no processor.
    static constexpr int transferPointCount = kSaturationTransferPointCount;
    using TransferCurve = SaturationTransferCurve;

    // The spec's default curve, a gentle saturation S.
    [[nodiscard]] static std::vector<CurveLfoPoint> defaultCustomCurve();

    // Rasterizes sorted points (x 0..1 = input -1..+1, y output) into a table.
    static void rasterizeCustomCurve (const CurveLfoPoint* points, int count, CustomTable& table) noexcept;

    // One shaper mode at shaper input x (already driven, bias included).
    // Bounded to [-1, 1] for every finite x; NaN reads as 0. `customTable`
    // is only read by Mode::Custom and may be null for every other mode.
    [[nodiscard]] static float shape (Mode mode, float x, float shapeAmount, const float* customTable) noexcept;

    // Reported latency, in samples, of an Oversampling index and OS Filter
    // choice. 0 for Off and every IIR engine. Sample-rate independent.
    [[nodiscard]] static int latencyFor (int oversamplingIndex, int osFilter);

    // The one-pole DC blocker's pole at a given rate. Public so the tests can
    // model the always-on DC blocker exactly.
    [[nodiscard]] static float dcBlockerPole (double sampleRate) noexcept;

    SaturationProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread only. Sets the reported latency from the current
    // Oversampling and OS Filter. True when it changed, so the caller
    // rebuilds the graph's latency compensation (LimiterProcessor's
    // syncLatencyToLookahead contract).
    bool syncLatencyToSettings();

    // Message thread only. See the "custom curve" DESIGN NOTE. `points` must
    // be sorted by x (ProjectController::setSaturationCurve guarantees it).
    // An empty list keeps the current curve.
    void setCustomCurve (const std::vector<CurveLfoPoint>& points);

    // Live display readings since the previous call. Peaks are linear and
    // reset by the read; the audio thread max-accumulates them, so a peak
    // between two 30Hz polls is never lost. Message thread only.
    struct LiveReadout
    {
        float inputPeak = 0.0f;    // after Input Gain
        float outputPeak = 0.0f;
        float shaperPeak = 0.0f;   // |x| reaching the shaper, drive included
        float autoGainDb = 0.0f;
    };
    LiveReadout takeLiveReadout() noexcept;

    // The static transfer curve: input -1..+1 across transferPointCount
    // points, through Drive, Bias, Morph and both Shapes as the audio thread
    // last saw them (post-modulation), DC term removed. Filters, Dynamics,
    // Sag and Feedback are left out. Message thread only.
    void computeTransferCurve (TransferCurve& out) const;

    // Mode A's own shape at unit drive, no bias: `count` evenly spaced
    // samples of shaper input -1..+1. Backs the editor's "Copy Mode A".
    // Message thread only.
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

    // A shaper slot (Mode A or Mode B) with its 20 ms switch crossfade.
    struct ModeSlot
    {
        Mode current = Mode::Soft;
        Mode previous = Mode::Soft;
        float fade = 1.0f;   // 1 = settled on `current`

        float evaluate (float x, float shapeAmount, const float* table) const noexcept
        {
            const auto now = shape (current, x, shapeAmount, table);
            if (fade >= 1.0f)
                return now;
            return now * fade + shape (previous, x, shapeAmount, table) * (1.0f - fade);
        }
    };

    void processChunk (const float* const* in, const float* const* key, int keyChannels,
                       float* const* out, int numSamples) noexcept;
    void runShaper (float* const* data, int numBaseSamples, int factor) noexcept;
    void updateBlockFilters (int numSamples) noexcept;
    void swapEngine (int newEngine) noexcept;
    void resetDspState() noexcept;

    // Continuous params, indexed by param id (stepped ids stay unused).
    std::array<ModulatableParam, (size_t) paramCount + 1> params;

    std::atomic<int> modeATarget { 0 };
    std::atomic<int> modeBTarget { 4 };
    std::atomic<bool> autoGainEnabled { true };
    std::atomic<int> stereoMode { 0 };
    std::atomic<int> oversamplingIndex { 2 };
    std::atomic<int> osFilter { 0 };

    // Post-modulation values the audio thread last used, for the live
    // transfer curve (computeTransferCurve). Relaxed: a display readout.
    std::atomic<float> liveDriveDb { 12.0f }, liveBias { 0.0f }, liveShapeA { 0.5f },
                       liveShapeB { 0.5f }, liveMorph { 0.0f };
    std::atomic<int> liveModeA { 0 }, liveModeB { 4 };

    std::atomic<float> inputPeak { 0.0f }, outputPeak { 0.0f }, shaperPeak { 0.0f };
    std::atomic<float> autoGainDbReadout { 0.0f };

    // Custom curve hand-off, see the "custom curve" DESIGN NOTE.
    TripleBuffer<CustomTable> customTables;   // message thread writes, audio thread reads
    CustomTable lastCustomTable {};           // message thread only, the newest published table
    const float* activeCustomTable = nullptr;   // audio thread, per block

    // --- Audio-thread state, sized in prepareToPlay -----------------------
    double currentSampleRate = 44100.0;
    int maxBlock = 0;

    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, (size_t) engineCount> engines;
    std::array<int, (size_t) engineCount> engineLatency {};
    int activeEngine = -2;   // -2 = not yet chosen (first block snaps, no fade)
    int activeLatency = 0;

    enum class EngineFade { None, Out, In };
    EngineFade engineFade = EngineFade::None;
    float engineGain = 1.0f;
    float engineFadeStep = 1.0f;
    int pendingEngine = -1;
    // Samples of silence held after a swap before the fade in starts: the
    // fresh engine's latency plus a little, so its startup transient (an
    // empty FIR pipeline, IIR state settling) never reaches the output.
    int engineHold = 0;

    ModeSlot slotA, slotB;
    float modeFadeStep = 1.0f;

    juce::AudioBuffer<float> work, dryBuffer, lowBuffer;
    std::vector<float> dynDb, gateGain;   // per base sample of a chunk

    juce::dsp::LinkwitzRileyFilter<float> crossover;
    bool lowKeepActive = false;
    Biquad emphasisPre, emphasisPost, toneFilter;
    bool emphasisActive = false, toneActive = false;

    // Delay lines for the dry and low paths, see the "oversampling" note.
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
    int gateHoldSamples = 0, gateHoldCounter = 0;
    bool gateActive = false;

    float inMs = 0.0f, wetMs = 0.0f, rmsCoeff = 1.0f;
    float autoGain = 1.0f, autoGainSmooth = 1.0f;   // linear wet correction
    float cachedDriveDb = 0.0f, cachedDriveGain = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SaturationProcessor)
};

} // namespace loom
