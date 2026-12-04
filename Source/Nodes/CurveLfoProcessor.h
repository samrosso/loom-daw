#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SyncRelock.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

struct SourceValueBlock;

// CurveLfoPoint itself lives in GraphTypes.h (included above) alongside
// MidiNoteDescriptor and friends - it's part of NodeDescriptor's own
// persisted shape (NodeDescriptor::curvePoints), not just an implementation
// detail of this processor, the same "shared descriptor struct, not a
// processor-local one" precedent MidiNoteDescriptor/PianoRollProcessor
// already set.

// Evaluates a CurveLfoPoint curve at a given phase, [0, 1) - the core of
// CurveLfoProcessor::processBlock's per-sample lookup (audio thread, reading
// a published snapshot), pulled out to a free function so NodeProcessorTests
// can exercise the segment-search-plus-tension-bend math directly rather
// than only indirectly through a full processBlock() run. `points` must
// already be sorted ascending by `x`, with `count` at least 1 and never more
// than CurveLfoProcessor::maxPoints - see that class's own DESIGN NOTEs for
// the closing-the-loop and tension-bend shape this implements. The frontend
// curve preview (ui/src/nodes/CurveLfoNode.tsx) duplicates this same formula
// in TypeScript rather than calling into this function, matching Lfo/
// Envelope's own precedent for their per-sample waveform formulas — no
// shared C++/TS schema exists to call across that boundary (AGENTS.md
// gotcha #8).
float evaluateCurve (const CurveLfoPoint* points, int count, float phase) noexcept;

// Wrapped linear interpolation into a precomputed single-cycle table - the
// O(1) replacement for evaluateCurve()'s O(pointCount) per-sample segment
// scan, used by CurveLfoProcessor::processBlock's audio-thread hot path
// (see CurveLfoProcessor::tableSize's own comment for why this table exists
// at all). Mirrors OscillatorProcessor::renderWaveform's own Custom-
// waveform case verbatim. `table` must hold exactly `tableSize` samples
// spanning one full [0, 1) cycle, and `tableSize` must be a power of two (so
// the wrap can mask instead of modulo) - both true of every table this file
// builds via evaluateCurve(). Pulled out to a free function, same "so
// NodeProcessorTests can exercise this directly" rationale evaluateCurve()
// itself documents.
float sampleCurveTable (const float* table, int tableSize, float phase) noexcept;

// The tension giving the same segment midpoint the old quadratic-Bezier
// bend `legacyCurve` gave between y0 and y1. See the "tension-bend shape"
// DESIGN NOTE. A flat segment returns 0: the new shape cannot bulge it.
float legacyCurveToTension (float y0, float y1, float legacyCurve) noexcept;

// Converts a whole curve saved with the old Bezier bend, closing segment
// included, in place. Used by ProjectState when it reads a legacy point.
void migrateLegacyCurve (std::vector<CurveLfoPoint>& points);

// The curve as One Shot plays it, phase [0, 1]: the closing segment is
// dropped, so the value holds the first point's y before it and the last
// point's y after it. See CurveLfoProcessor's "One Shot" DESIGN NOTE.
// ui/src/nodes/curveLfoShared.ts duplicates it (evaluateOneShotCurve).
float evaluateOneShotCurve (const CurveLfoPoint* points, int count, float phase) noexcept;

// Clamped, non-wrapping linear interpolation into a one-shot table of
// `tableSize + 1` entries spanning phase [0, 1] inclusive. Phase past 1
// holds the final entry.
float sampleOneShotTable (const float* table, int tableSize, float phase) noexcept;

/**
    A free-running or tempo-synced control-rate source whose waveform is a
    user-drawn curve rather than a fixed formula, backing NodeKind::CurveLfo.
    Structurally the same shape as LfoProcessor (see that class's own header
    comment for the full lifetime/RT-safety rationale, which applies here
    unchanged: no audio buses, an externally-owned SourceValueBlock output
    cell via setOutputCell, the same stop-pins-phase-to-0/placed-nodes-lock-
    onto-the-transport's-absolute-position tempo-sync behaviour, a real MIDI
    "Retrigger" input, a Phase param, and a bipolar [-1, 1] Mod Out — the
    default controlSourceRange(), unlike Envelope's unipolar override). What
    replaces Lfo's Waveform enum/switch is a user-editable list of
    CurveLfoPoint breakpoints (see that struct's own comment).

    DESIGN NOTE, point hand-off: setCurve() is message-thread-only, called
    from GraphModel in response to a bridge setCurveLfoPoints call - never
    from the audio thread. The hand-off is a TripleBuffer (exchange scheme,
    see its class comment), as for SequencerProcessor and PianoRollProcessor.
    It replaced a round-robin of three slots and one published index, which
    a fast burst of edits could lap mid-read. What each slot
    actually holds is a precomputed table, not the raw points - see
    tableSize's own comment.

    DESIGN NOTE, precomputed table: setCurve() still takes raw
    CurveLfoPoints (the external contract, matching GraphModel/ProjectState's
    own persisted shape), but rasterizes them into a tableSize-entry table via
    evaluateCurve() once, on the message thread, before publishing - the same
    "pre-render to a wavetable so the audio thread never walks the point
    list" move OscillatorProcessor::setWaveformCurve already makes for its
    own Custom waveform (see that class's WaveformSnapshot). Without this,
    processBlock's per-sample evaluateCurve() call is an O(pointCount) linear
    scan - up to maxPoints (256) segment comparisons every single sample - and
    would only get worse once segment types (stairs/wave) replace the plain
    Bezier scan with pricier per-segment math. sampleCurveTable()'s masked
    linear interpolation is O(1) regardless of how many points the user drew
    or how expensive any one segment's own shape is to evaluate, at the cost
    of a one-time O(tableSize x pointCount) rasterization per edit (rare) and
    the table's own quantization error (bounded by 1/tableSize, invisible in
    practice - see tableSize's own comment).

    DESIGN NOTE, closing the loop: a curve is meant to be a single, cleanly-
    looping cycle, so the space between the LAST point and phase 1.0 (which
    wraps to the FIRST point's own value at phase 0.0) is itself a real,
    evaluated segment - not a discontinuous jump. evaluateCurve() treats the
    first point, shifted by +1.0 on x, as an implicit point one cycle after
    the last, bent by the last point's own `curve` value, exactly like every
    other segment. A curve the user draws with matching y at x=0 and its
    last point therefore loops with no audible click; one that doesn't is
    exactly as discontinuous as the user actually drew it, matching this
    node's "loops cleanly unless intentionally drawn otherwise" contract.

    DESIGN NOTE, tension-bend shape: for a segment from (x0, y0) to (x1, y1)
    with tension c in [-1, 1], let t = (phase - x0) / (x1 - x0). The value is
    y0 + (y1 - y0) * automationTensionShape(t, c), the exact exponential bend
    the arrangement automation lanes use (Graph/AutomationCurve.h). Positive
    c moves early toward y1, negative moves late; -c mirrors c. It stays a
    function of phase by construction, so the curve can never fold back over
    an earlier x. c = 0 is a straight line, so an all-zero curve is a plain
    connect-the-dots polyline. A flat segment (y0 == y1) stays flat whatever
    its tension, same as an automation lane.

    The shape used to be a quadratic Bezier with c as the control point's
    vertical offset. Projects saved then store it under the old
    curvePointCurve attribute; ProjectState converts those on load through
    migrateLegacyCurve() (declared above), matching each segment's midpoint.

    DESIGN NOTE, trigger: a Note On on Retrigger, the first block after
    Play, and a transport jump all count as a trigger. A jump re-arms like
    a fresh Play, same rule Sequencer One-Shot follows. Each trigger
    restarts the Delay/Rise clock. A stopped transport freezes the node at
    its trigger state, as before.

    DESIGN NOTE, One Shot: a trigger starts the phase at 0 and it runs once
    to 1, then holds. The closing segment is never played: past the last
    point the value holds that point's y (evaluateOneShotCurve). It does not
    lock onto the transport position the way Loop does, since its start is
    the trigger itself. Phase offsets the start point inside the single
    pass, clamped at 1, never wrapping.

    DESIGN NOTE, Delay/Rise: an amplitude envelope on the output. Delay
    holds the output at 0, then Rise ramps it linearly to full. In Loop the
    phase keeps running underneath, so a synced loop stays on the grid. In
    One Shot the pass itself waits out the Delay, otherwise it would be
    spent silently. Both read ms with Sync off and beats with Sync on,
    separate params like Rate's Hz/beats pair.

    DESIGN NOTE, output stage: per sample, after the table read,
      unipolar maps the drawn [-1, 1] to [0, 1] ((v + 1) / 2),
      Delay/Rise multiplies by its gain (so a unipolar curve fades in from
        0, not from its midline),
      Amount and Offset scale and shift it exactly as LfoProcessor's
        "output amount/offset" DESIGN NOTE does, clamped to [-1, 1],
      Slew runs a one-pole lowpass over the result.
    Slew sits last on purpose: it also rounds a retrigger's jump back to
    phase 0, an Offset knob step and the edge of a painted step, which are
    all the clicks a hard-edged curve makes on an audio-rate target. Its
    time constant is in ms whatever Sync says. Slew 0 is a pass-through,
    bit-exact with the node before these params existed. The slew state
    resets with prepareToPlay and when the transport stops, so Play
    always starts from the curve's real value, not a glide from silence.
*/
class CurveLfoProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Matches ProjectController::buildDescriptor's NodeKind::CurveLfo case -
    // see LfoProcessor.h's identical comment for why a named id.
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t syncEnabledParamId = 2;
    // The synced cycle length in beats, continuous, shown as a
    // Bars.Beat.16th LengthField. Was a stepped index into a 10-entry
    // division table; the name and id are kept from then, see
    // LfoProcessor::syncDivisionParamId's identical migration.
    static constexpr uint32_t syncDivisionParamId = 3;
    static constexpr uint32_t phaseOffsetParamId = 4;
    // See the "One Shot" and "Delay/Rise" DESIGN NOTEs above.
    static constexpr uint32_t oneShotParamId = 5;
    static constexpr uint32_t delayMsParamId = 6;
    static constexpr uint32_t riseMsParamId = 7;
    static constexpr uint32_t delayBeatsParamId = 8;
    static constexpr uint32_t riseBeatsParamId = 9;
    // See the "output stage" DESIGN NOTE above.
    static constexpr uint32_t amountParamId = 10;
    static constexpr uint32_t offsetParamId = 11;
    static constexpr uint32_t slewMsParamId = 12;
    static constexpr uint32_t unipolarParamId = 13;
    static constexpr float maxTimeMs = 5000.0f;     // same ceiling as Envelope's Attack
    static constexpr float maxTimeBeats = 64.0f;    // same ceiling as the synced Rate
    static constexpr float maxSlewMs = 1000.0f;

    // One Shot, Delay and Rise, in descriptor order.
    static std::vector<ParamDescriptor> makeOneShotParams();

    // Amount, Offset, Slew and Unipolar, in descriptor order, resetValue
    // already set.
    static std::vector<ParamDescriptor> makeOutputParams();

    // Every param added after the first four, the One Shot group then the
    // output group. The single source for ProjectController::buildDescriptor
    // and for ProjectState's backfill of projects saved before they existed.
    static std::vector<ParamDescriptor> makeAddedParams();

    // Only ever read on the message thread: setCurve() rasterizes the points
    // into fixed tables, so the audio thread never sees the count. 256 fits
    // a painted step on every cell of a 64 grid (two points a step) with
    // room to spare. Oscillator's Custom waveform shares the limit.
    static constexpr int maxPoints = 256;

    // Length of the precomputed single-cycle table processBlock's per-sample
    // hot path actually reads from - see this class's own "precomputed
    // table" DESIGN NOTE. A power of two so sampleCurveTable()'s wrap can
    // mask instead of modulo, matching OscillatorProcessor::kWavetableSize's
    // exact reasoning (and value): 2048 resolves a 64-step paint at 32
    // entries a step, at a 3-slot total of about 48KB for both tables.
    static constexpr int tableSize = 2048;

    CurveLfoProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread: the router's base-value cell for the synced Rate, see
    // LfoProcessor::setRateBaseCell and SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Message-thread only - see this class's own "point hand-off" DESIGN
    // NOTE. `points` must be sorted ascending by x (the caller - GraphModel,
    // via ProjectController::setCurveLfoPoints - is responsible for that,
    // same "trusted caller" contract Sequencer::setPattern already has for
    // its own notes); silently clamped to at most maxPoints and left
    // unchanged if `points` is empty (a curve can never have zero points to
    // evaluate).
    void setCurve (const std::vector<CurveLfoPoint>& points);

    // Message-thread only, called once by GraphModel::addLiveNode right
    // after this processor is constructed - see LfoProcessor.h's identical
    // DESIGN NOTE. May be null (a node not yet fully wired up), guarded in
    // processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Message-thread-safe poll of this node's current cycle position,
    // [0, 1) - purely a UI-visualizer readout (ui/src/nodes/
    // CurveLfoNode.tsx's playhead), same "plain atomic, not a
    // ModulationRouter cell" shape as LfoProcessor::getCurrentPhase().
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Custom Curve"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    std::atomic<float> rateHz { 1.0f };
    std::atomic<int> syncEnabled { 0 };    // 0/1, stepped
    std::atomic<float> syncLengthBeats { 1.0f };   // cycle length in beats, default a quarter note like Lfo
    std::atomic<float> phaseOffset { 0.0f };   // [0, 1) turns - see LfoProcessor.h's identical "phase offset" DESIGN NOTE
    std::atomic<int> oneShot { 0 };            // 0/1, stepped
    std::atomic<float> delayMs { 0.0f };
    std::atomic<float> riseMs { 0.0f };
    std::atomic<float> delayBeats { 0.0f };
    std::atomic<float> riseBeats { 0.0f };
    std::atomic<float> amount { 1.0f };
    std::atomic<float> offset { 0.0f };
    std::atomic<float> slewMs { 0.0f };
    std::atomic<int> unipolar { 0 };           // 0/1, stepped

    // Triple-buffered curve data - see this class's "point hand-off"/
    // "precomputed table" DESIGN NOTEs. Mirrors
    // OscillatorProcessor::WaveformSnapshot's exact shape (a table, not raw
    // points), itself modeled on SequencerProcessor::PatternSnapshot's own
    // triple-buffer slot shape. Both tables are built on every edit so a
    // One Shot toggle never has to wait on a rebuild.
    struct CurveSnapshot
    {
        std::array<float, (size_t) tableSize> table {};
        std::array<float, (size_t) tableSize + 1> oneShotTable {};   // phase [0, 1] inclusive
    };
    TripleBuffer<CurveSnapshot> curves;   // message thread writes, audio thread reads

    SourceValueBlock* outputCell = nullptr;   // never owned - see LfoProcessor.h's DESIGN NOTE
    std::atomic<float> currentPhase { 0.0f };   // [0, 1)

    // Audio-thread only.
    double phase = 0.0;         // [0, 1) in Loop, [0, 1] in One Shot
    double samplesSinceTrigger = 0.0;   // the Delay/Rise clock, see the "trigger" DESIGN NOTE
    bool phaseLockedToTransport = false;   // see LfoProcessor.h's "tempo sync" DESIGN NOTE; also "armed since Play"
    PlayheadJumpDetector jumpDetector;   // arrangement panel: re-lock phase after a seek or loop wrap
    SyncRelockDetector syncRelock;       // re-lock after a user edit of the synced Rate or Sync, see SyncRelock.h
    RelockDeclick relockDeclick;
    double currentSampleRate = 44100.0;
    float slewState = 0.0f;       // the one-pole's last output, see the "output stage" DESIGN NOTE
    bool slewPrimed = false;      // false: the next sample seeds slewState instead of gliding to it

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CurveLfoProcessor)
};

} // namespace loom
