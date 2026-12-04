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
    A free-running or tempo-synced random control source, backing
    NodeKind::NoiseModulator. Structurally close to LfoProcessor: same
    Control Out cell ownership, MIDI Retrigger, tempo sync and transport
    lock (see that header's DESIGN NOTEs). Kept as its own NodeKind so
    "Noise" stays a separately palette-addable node.

    DESIGN NOTE, deterministic noise: the output is a pure function of
    (Seed, position) plus the shape params. Each cycle k owns one random
    target v(k), drawn from a counter-based hash of (seed, k), never from a
    stateful RNG. The position comes from the transport lock (beats /
    length, or seconds * Rate), then counts up. So a playback from the same
    point always produces the same values, a seek or loop wrap lands on the
    values that position always has, and an export matches what was heard.
    Retrigger moves the position, which keeps a repeated playback with the
    same notes repeatable too. The one exception is Sample In, see below.

    DESIGN NOTE, the chain: one pure function, in this order. Every stage
    defaults to a no-op, so a project saved before a stage existed renders
    sample for sample as before.
      1 Clock      position -> cycle k and phase t. Jitter moves every
                   cycle boundary to k + Jitter * (hash - 0.5), so cycles
                   get uneven lengths but stay in order (Jitter <= 0.9).
      2 Draw       Chance: the latest cycle j <= k that fired holds the
                   target, a bounded walk of chanceLookbackCycles. With
                   none in the window a per-seed base value stands in.
      3 Loop       Length L >= 2: j takes the value of j - L, walking back
                   pass by pass until a cycle fired Mutate (bounded to
                   loopLookbackPasses, then a per-step base value). Mutate
                   100% is plain noise, 0% a fixed loop. Freeze plays the
                   pattern of pass Freeze Pass, which the UI sets to the
                   pass playing when Freeze is switched on.
      4 Distribution  u -> v: Spread (power curve around the centre, 50%
                   is uniform), Bias (power curve on u), Steps (equal bins).
      5 Glide      holds v(k) for (1 - Smooth) of the cycle, then glides to
                   v(k + 1). Curve picks the glide (smoothstep, linear,
                   exponential); Rise/Fall shortens rising or falling
                   glides.
      6 Layers     Octaves 2..5 replay stages 1-5 at 2, 4, 8, 16 times the
                   rate on their own hash streams, weighted Rough^n.
      7 Outputs    Mod Out is the output stage of that sum. Out B replays
                   the chain on a second stream and mixes Mod Out in by
                   Corr B (-100% mirrors it). Gate Out plays a note on
                   every cycle that fired Chance, for Gate Len of the cycle,
                   at Root + v * Range.
    Each stage's own hash stream is offset by its branch and layer, so layer
    0 of Mod Out keeps exactly the streams the node always used.

    DESIGN NOTE, Sample In: with a cable in Sample In, layer 0 of Mod Out
    stops drawing from the hash. At each cycle start it samples the input
    instead, the Turing-machine way: Chance and Loop still decide whether
    the cycle takes the new sample, holds, or replays the cycle one Length
    back. That is state, kept in a short ring (historySize cycles), so this
    path alone is not replayable. The future is unknown, so the glide leads
    instead of trailing: it goes from the previous value to the new one
    over the first Smooth of the cycle, then holds. The scope draws the
    past only while Sample In is patched.

    DESIGN NOTE, retrigger: a Note On on Retrigger follows Retrig. Next
    jumps to the next cycle's start, Reset to the start of the next loop
    pass (the next cycle when Length is Off), both at the note's sample
    offset. Notes on the same sample count as one retrigger, so a chord
    moves one cycle. Layer 0's start is then blended toward the last output by
    Smooth: stepped noise jumps to a fresh value at once, smooth noise
    restarts from where it sits, click free. Hold freezes the clock while
    any note is held.

    DESIGN NOTE, transport: stopped pins phase to 0 and stops advancing,
    exactly like Lfo, but the lock onto the transport position also runs
    on entering Stop, so the output while stopped is the value the song
    starts with, and Play continues from it without a jump. A seek while
    stopped locks again. A Note On still re-rolls while stopped. Gate Out
    is silent while stopped. Every lock is a new pass: a seek or loop wrap
    back into the cycle just played fires its gate and samples again.

    DESIGN NOTE, Gate Out: this node now produces MIDI. Retrigger input is
    consumed, never passed through. The sounding pitch is remembered, so a
    Root or Range change mid-note still releases the note it started.

    DESIGN NOTE, output stage: after shaping, the raw bipolar value goes
    through Unipolar ((v + 1) / 2) then the Lfo-identical attenuverter and
    bias: clamp(v * Amount + Offset, -1, 1). Out B uses the same stage.

    DESIGN NOTE, scope readout: the UI draws a scrolling scope from
    computeScope(), which runs the same evaluator as processBlock on the
    message thread over a window of cycles around getCurrentPosition(). The
    live cycle uses the live retrigger blend; earlier cycles are drawn as
    the pure function, so a past retrigger is not shown. The backend
    computes the curve so the UI never re-implements the hash, same choice
    as Saturation's transfer curve.
*/
class NoiseModulatorProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Matches buildNoiseModulator's ports, see
    // ModulationRouter::getOrCreateSourceValueCell. The ports added later
    // sit far above the "mod" ports setControlTarget mints from 3 upward,
    // so a project saved with those keeps its wiring.
    static constexpr uint32_t modOutPortId = 1;
    static constexpr uint32_t retriggerPortId = 2;
    static constexpr uint32_t outBPortId = 100;
    static constexpr uint32_t gateOutPortId = 101;
    static constexpr uint32_t sampleInPortId = 102;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t syncEnabledParamId = 2;
    // The synced cycle length in beats, continuous, shown as a
    // Bars.Beat.16th LengthField. Was a stepped index into a 10-entry
    // division table; the name and id are kept from then, see
    // LfoProcessor::syncDivisionParamId's identical migration.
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
    // Sample In's depth target, a hidden param whose Control In port is
    // part of the node, like a Math input (MathProcessor.h).
    static constexpr uint32_t sampleInParamId = 26;
    // The pass Freeze plays, hidden, set by the UI with Freeze.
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
    static constexpr int maxFreezePass = 16777215;   // exact in a float
    static constexpr int historySize = 64;            // > maxLoopLength + the scope window

    enum class Curve { Ease = 0, Linear, Exp };
    enum class Retrig { Next = 0, Reset, Hold };

    // Hash stream offsets: branch, plus layerStride per octave.
    static constexpr uint32_t branchA = 0;
    static constexpr uint32_t branchB = 0x55555u;
    static constexpr uint32_t layerStride = 0x1000u;

    // Scope window: scopeCyclesBefore cycles behind the current position
    // and scopeCyclesAfter ahead, sampled scopeSamplesPerCycle times per
    // cycle (twice that from 3 Octaves) on a grid fixed in cycle space, so
    // the drawn curve scrolls without shimmering.
    static constexpr int scopeCyclesBefore = 6;
    static constexpr int scopeCyclesAfter = 2;
    static constexpr int scopeSamplesPerCycle = 24;

    // Every shape/output param, read once per block on the audio thread or
    // once per poll on the message thread.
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

    // The pure noise function, shared by processBlock and computeScope.
    // `stream` is a branch plus layer offset; branchA is Mod Out's layer 0.
    [[nodiscard]] static float targetValue (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    [[nodiscard]] static float targetValue (const Shape& shape, int64_t cycle) noexcept
    {
        return targetValue (shape, branchA, cycle);
    }
    // How far cycle k's start sits from k, in cycles, under Jitter.
    [[nodiscard]] static double boundaryOffset (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    // The cycle the position (whole + frac) falls in, Jitter included.
    [[nodiscard]] static int64_t locateCycle (const Shape& shape, uint32_t stream, int64_t whole, double frac) noexcept;
    // Whether cycle k fired Chance (draws a new value, plays a gate).
    [[nodiscard]] static bool firesChance (const Shape& shape, uint32_t stream, int64_t cycle) noexcept;
    [[nodiscard]] static float distribute (const Shape& shape, double u) noexcept;
    [[nodiscard]] static float rawCurve (float start, float end, float smooth, double t) noexcept;
    // Stage 5 with Curve and Rise/Fall. `leading` glides first, then holds.
    [[nodiscard]] static float glide (const Shape& shape, float start, float end, double t, bool leading = false) noexcept;
    [[nodiscard]] static float outputStage (const Shape& shape, float raw) noexcept;
    // Out B's raw value from Mod Out's raw and its own independent stream.
    [[nodiscard]] static float mixB (const Shape& shape, float a, float independent) noexcept;
    // Gate Out's note for a cycle value in [-1, 1].
    [[nodiscard]] static int gatePitch (const Shape& shape, float value) noexcept;
    // A default seed for a node that has none yet, spread by node id so two
    // fresh Noise nodes never move in lockstep.
    [[nodiscard]] static int defaultSeedForNode (uint32_t nodeId) noexcept;

    NoiseModulatorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only, called once by GraphModel::addLiveNode right
    // after this processor is constructed - see LfoProcessor.h's identical
    // DESIGN NOTE. May be null, guarded in processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }
    void setOutputCellB (SourceValueBlock* cell) noexcept { outputCellB = cell; }

    // Message thread: the router's base-value cell for the synced Rate, see
    // LfoProcessor::setRateBaseCell and SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Message-thread-safe poll of the phase within the current cycle,
    // [0, 1), same plain-atomic shape as LfoProcessor::getCurrentPhase().
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    // Cycle index plus phase, for the scope. See "scope readout".
    double getCurrentPosition() const noexcept { return currentPosition.load (std::memory_order_relaxed); }

    // Whether Sample In drives layer 0, see "Sample In".
    bool isSampling() const noexcept { return sampleIn.modulationMode() > 0; }

    // Message thread. The scope window around getCurrentPosition(): `a` and
    // `b` hold output-stage samples of Mod Out and Out B on the fixed grid,
    // values[j] at position (first + j) / samplesPerCycle. `gates` holds
    // [start, end) position pairs, `loopStarts` the start of every loop
    // pass. pastOnly: the window stops at the live position.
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
    // One layer's cached cycle: the evaluator relocates only when the
    // position leaves it.
    struct Cursor
    {
        bool valid = false;
        int64_t k = 0;
        double off0 = 0.0, off1 = 0.0;   // boundaryOffset of k and k + 1
        float start = 0.0f, end = 0.0f;
    };

    // A retrigger's blended start for layer 0 of one cycle.
    struct Override
    {
        bool active = false;
        int64_t cycle = 0;
        float start = 0.0f;
    };

    struct Eval
    {
        float a = 0.0f, b = 0.0f;   // raw Mod Out and Out B
        int64_t baseCycle = 0;      // layer 0 of Mod Out
        double baseT = 0.0;
        float baseStart = 0.0f;     // that cycle's pure start
        float baseValue = 0.0f;     // that cycle's own value (Gate Out's pitch)
    };

    // Evaluates the chain at a position, caching one Cursor per layer.
    // `sampler` non-null: layer 0 of Mod Out reads its Sample In history.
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

    SourceValueBlock* outputCell = nullptr;    // never owned - see LfoProcessor.h's DESIGN NOTE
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
    double stoppedLockBase = 0.0;   // the stop position last locked onto, in cycles
    PlayheadJumpDetector jumpDetector;   // arrangement panel: re-lock after a seek or loop wrap
    SyncRelockDetector syncRelock;       // re-lock after a user edit of the synced Rate or Sync, see SyncRelock.h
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
