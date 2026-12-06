#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SyncRelock.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <vector>

namespace loom
{

struct SourceValueBlock;

/**
    Random control source, NodeKind::NoiseModulator.

    DESIGN NOTE: pure in Seed and position.
    Sample In is the exception.
    DESIGN NOTE: later stages default to no-ops.
    DESIGN NOTE: one retrigger per sample.
    DESIGN NOTE: stopped locks phase and silences Gate.
    DESIGN NOTE: computeScope() shares the evaluator.
*/
class NoiseModulatorProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Later ports sit above minted "mod" ports.
    static constexpr uint32_t modOutPortId = 1;
    static constexpr uint32_t retriggerPortId = 2;
    static constexpr uint32_t outBPortId = 100;
    static constexpr uint32_t gateOutPortId = 101;
    static constexpr uint32_t sampleInPortId = 102;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t syncEnabledParamId = 2;
    // Cycle in beats. Name and id are legacy.
    static constexpr uint32_t syncDivisionParamId = 3;
    static constexpr uint32_t smoothParamId = 4;
    static constexpr uint32_t seedParamId = 5;
    static constexpr uint32_t amountParamId = 6;
    static constexpr uint32_t offsetParamId = 7;
    static constexpr uint32_t unipolarParamId = 8;
    static constexpr uint32_t chanceParamId = 9;
    static constexpr uint32_t stepsParamId = 10;
    static constexpr uint32_t biasParamId = 11;
    static constexpr uint32_t loopLengthParamId = 12;
    static constexpr uint32_t mutateParamId = 13;
    static constexpr uint32_t freezeParamId = 14;
    static constexpr uint32_t spreadParamId = 15;
    static constexpr uint32_t jitterParamId = 16;
    static constexpr uint32_t curveParamId = 17;
    static constexpr uint32_t riseFallParamId = 18;
    static constexpr uint32_t octavesParamId = 19;
    static constexpr uint32_t roughParamId = 20;
    static constexpr uint32_t retrigParamId = 21;
    static constexpr uint32_t corrBParamId = 22;
    static constexpr uint32_t gateLengthParamId = 23;
    static constexpr uint32_t rootParamId = 24;
    static constexpr uint32_t rangeParamId = 25;
    // Hidden depth target for Sample In.
    static constexpr uint32_t sampleInParamId = 26;
    // Hidden, set by the UI with Freeze.
    static constexpr uint32_t freezePassParamId = 27;

    static constexpr int maxSeed = 9999;
    static constexpr int maxSteps = 24;
    static constexpr int chanceLookbackCycles = 1024;
    static constexpr int maxLoopLength = 32;
    static constexpr int loopLookbackPasses = 64;
    static constexpr int maxOctaves = 5;
    static constexpr float maxJitter = 0.9f;
    static constexpr float minGateLength = 0.05f;
    static constexpr int maxRange = 48;
    static constexpr int maxFreezePass = 16777215;   // exact in float
    static constexpr int historySize = 64;            // > maxLoopLength + the scope window

    enum class Curve { Ease = 0, Linear, Exp };
    enum class Retrig { Next = 0, Reset, Hold };

    // Hash stream offsets: branch, plus layerStride per octave.
    static constexpr uint32_t branchA = 0;
    static constexpr uint32_t branchB = 0x55555u;
    static constexpr uint32_t layerStride = 0x1000u;

    // Fixed cycle-space grid, so scrolling doesn't shimmer.
    static constexpr int scopeCyclesBefore = 6;
    static constexpr int scopeCyclesAfter = 2;
    static constexpr int scopeSamplesPerCycle = 24;

    // Params, read once per block or poll.
    struct Shape
    {
        uint32_t seed = 0;
        float smooth = 1.0f;
        float chance = 1.0f;
        int steps = 1;
        float bias = 0.0f;
        bool unipolar = false;
        float amount = 1.0f;
        float offset = 0.0f;
        int loopLength = 1;        // < 2 is Off
        float mutate = 0.1f;
        bool frozen = false;
        int64_t freezePass = 0;
        float spread = 0.5f;
        float jitter = 0.0f;
        Curve curve = Curve::Ease;
        float riseFall = 0.0f;
        int octaves = 1;
        float rough = 0.5f;
        float corrB = 0.0f;
        float gateLength = 0.5f;
        int root = 48;
        int range = 24;

        bool operator== (const Shape&) const = default;
    };

    // Shared by processBlock and computeScope.
    [[nodiscard]] static float targetValue (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    [[nodiscard]] static float targetValue (const Shape& shape, int64_t cycle) noexcept
    {
        return targetValue (shape, branchA, cycle);
    }
    // Jitter offset of cycle k, in cycles.
    [[nodiscard]] static double boundaryOffset (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    // Jitter included.
    [[nodiscard]] static int64_t locateCycle (const Shape& shape, uint32_t stream, int64_t whole, double frac) noexcept;
    // Cycle k draws and gates.
    [[nodiscard]] static bool firesChance (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    [[nodiscard]] static float distribute (const Shape& shape, double u) noexcept;
    [[nodiscard]] static float rawCurve (float start, float end, float smooth, double t) noexcept;
    // `leading` glides first, then holds.
    [[nodiscard]] static float glide (const Shape& shape, float start, float end, double t, bool leading = false) noexcept;
    [[nodiscard]] static float outputStage (const Shape& shape, float raw) noexcept;
    // Out B's raw value.
    [[nodiscard]] static float mixB (const Shape& shape, float a, float independent) noexcept;
    // Gate Out's note for a cycle value in [-1, 1].
    [[nodiscard]] static int gatePitch (const Shape& shape, float value) noexcept;
    // Spread by id, so fresh nodes differ.
    [[nodiscard]] static int defaultSeedForNode (uint32_t nodeId) noexcept;

    NoiseModulatorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override { return paramId == sampleInParamId; }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread, once. May be null.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }
    void setOutputCellB (SourceValueBlock* cell) noexcept { outputCellB = cell; }

    // Message thread. See SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Any thread, [0, 1).
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    // Cycle index plus phase, for the scope. See "scope readout".
    double getCurrentPosition() const noexcept { return currentPosition.load (std::memory_order_relaxed); }

    // Whether Sample In drives layer 0, see "Sample In".
    bool isSampling() const noexcept { return sampleIn.modulationMode() > 0; }

    // Message thread. `values[j]` sits at `(first + j) / samplesPerCycle`.
    // gates are [start, end) positions.
    struct Scope
    {
        int64_t first = 0;
        int samplesPerCycle = scopeSamplesPerCycle;
        bool pastOnly = false;
        std::vector<float> a, b;
        std::vector<double> gates, loopStarts;
    };
    void computeScope (Scope& scope) const;

    Shape currentShape() const noexcept;

    const juce::String getName() const override { return "Noise Modulator"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }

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
    // Cached cycle per layer.
    struct Cursor
    {
        bool valid = false;
        int64_t k = 0;
        double off0 = 0.0, off1 = 0.0;   // offsets of k and k + 1
        float start = 0.0f, end = 0.0f;
    };

    // Retrigger's blended start for one cycle.
    struct Override
    {
        bool active = false;
        int64_t cycle = 0;
        float start = 0.0f;
    };

    struct Eval
    {
        float a = 0.0f, b = 0.0f;   // raw outputs.
        int64_t baseCycle = 0;      // Mod Out layer 0.
        double baseT = 0.0;
        float baseStart = 0.0f;     // that cycle's pure start
        float baseValue = 0.0f;     // Gate Out's pitch
    };

    // `sampler` makes layer 0 read Sample In history.
    struct Evaluator
    {
        Evaluator (const Shape& s, const NoiseModulatorProcessor* source) noexcept : shape (s), sampler (source) {}
        void invalidate() noexcept;
        Eval evaluate (int64_t whole, double frac, const Override& ov, bool wantB) noexcept;

        Shape shape;
        const NoiseModulatorProcessor* sampler;
        std::array<Cursor, maxOctaves> a {}, b {};

    private:
        float target (uint32_t stream, bool sampled, int64_t k) const noexcept;
        void place (Cursor& c, uint32_t stream, bool sampled, int64_t whole, double frac) noexcept;
        float layerSum (std::array<Cursor, maxOctaves>& cursors, uint32_t branch, int64_t whole, double frac,
                        const Override* ov, Eval* base) noexcept;
    };

    struct HistoryEntry
    {
        std::atomic<int64_t> cycle { std::numeric_limits<int64_t>::min() };
        std::atomic<float> reg { 0.5f };     // the loop register, pre-Chance
        std::atomic<float> value { 0.5f };   // the cycle's u, post-Chance
    };

    void lockToPosition (bool synced, double lengthBeats, double hz, double ppq, double seconds) noexcept;
    void jumpToCycle (const Shape& shape, int64_t cycle) noexcept;
    void recordSample (const Shape& shape, int64_t cycle, float input) noexcept;
    bool historyValue (int64_t cycle, float& u) const noexcept;
    bool historyReg (int64_t cycle, float& reg) const noexcept;
    void clearHistory() noexcept;

    std::atomic<float> rateHz { 1.0f };
    std::atomic<int> syncEnabled { 0 };    // 0/1, stepped
    std::atomic<float> syncLengthBeats { 1.0f };
    std::atomic<float> smooth { 1.0f };
    std::atomic<int> seed { 0 };
    std::atomic<float> amount { 1.0f };
    std::atomic<float> offset { 0.0f };
    std::atomic<int> unipolar { 0 };
    std::atomic<float> chance { 1.0f };
    std::atomic<int> steps { 1 };
    std::atomic<float> bias { 0.0f };
    std::atomic<int> loopLength { 1 };
    std::atomic<float> mutate { 0.1f };
    std::atomic<int> freeze { 0 };
    std::atomic<int> freezePass { 0 };
    std::atomic<float> spread { 0.5f };
    std::atomic<float> jitter { 0.0f };
    std::atomic<int> curve { 0 };
    std::atomic<float> riseFall { 0.0f };
    std::atomic<int> octaves { 1 };
    std::atomic<float> rough { 0.5f };
    std::atomic<int> retrig { 0 };
    std::atomic<float> corrB { 0.0f };
    std::atomic<float> gateLength { 0.5f };
    std::atomic<int> root { 48 };
    std::atomic<int> range { 24 };
    ModulatableParam sampleIn { 0.0f };

    SourceValueBlock* outputCell = nullptr;    // never owned.
    SourceValueBlock* outputCellB = nullptr;
    std::atomic<float> currentPhase { 0.0f };   // [0, 1)
    std::atomic<double> currentPosition { 0.0 };   // cycle + phase
    std::atomic<bool> liveOverrideActive { false };
    std::atomic<int64_t> liveOverrideCycle { 0 };
    std::atomic<float> liveOverrideStart { 0.0f };

    std::array<HistoryEntry, historySize> history;

    // Audio-thread only.
    double phase = 0.0;         // [0, 1)
    int64_t cycleIndex = 0;
    bool phaseLockedToTransport = false;
    bool lockedWhileStopped = false;
    double stoppedLockBase = 0.0;   // last locked stop, in cycles.
    PlayheadJumpDetector jumpDetector;   // re-lock after jumps.
    SyncRelockDetector syncRelock;       // see SyncRelock.h.
    RelockDeclick relockDeclickA, relockDeclickB;
    double currentSampleRate = 44100.0;
    Override retrigOverride;
    float lastRaw = 0.0f;
    Evaluator evaluator { Shape {}, nullptr };
    bool evaluatorPrimed = false;
    bool wasSampling = false;
    int64_t lastRecordedCycle = std::numeric_limits<int64_t>::min();
    int heldNotes = 0;
    int64_t gateCycle = std::numeric_limits<int64_t>::min();
    bool gateOn = false;
    int gateSoundingPitch = 0;
    juce::MidiBuffer scratchOutput;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NoiseModulatorProcessor)
};

} // namespace loom
