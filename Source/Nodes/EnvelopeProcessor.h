#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <bitset>

namespace loom
{

struct SourceValueBlock;

/**
    A tempo-synced, MIDI-gated ADSR-shaped control-rate source, backing
    NodeKind::Envelope — structurally similar to LfoProcessor/
    NoiseModulatorProcessor (see LfoProcessor.h's own header comment for the
    shared lifetime/RT-safety rationale that still applies unchanged: no
    audio buses, an externally-owned SourceValueBlock output cell, a real
    MIDI "Retrigger" input, wired the ordinary wireLiveConnection MIDI way
    like a plugin's MIDI In). What's different, and the whole point of this
    node, is that it does NOT free-run: with nothing ever wired into
    Retrigger, or before the first Note On it has ever received, this node
    sits genuinely idle — Mod Out published as 0 every sample, completely
    unaffected by the transport's play/stop state, Rate/Sync settings, or
    host position availability. A MIDI Note On on the Retrigger port always
    (re)starts Attack from level 0 — whether the node was idle, mid-cycle,
    or holding at Sustain — exactly like a real synth's envelope gate.
    Attack ramps to full level, Decay ramps down to Sustain's level, and
    Sustain then HOLDS at that level for as long as any note is held (see
    `heldPitches` below — a chord/legato overlap of several Note Ons
    keeps the gate open until the last one's Note Off). Release begins the
    instant the gate closes: either the held-pitch set becoming empty, or
    — if Note Off arrives before Decay has even finished — immediately,
    fading from whatever level the shape had actually reached rather than
    snapping up to Sustain first (`releaseStartLevel`). Release ramps that
    starting level down to 0 over its own configured time; once it reaches
    0 the node stops and holds output at exactly 0 until the next Note On.

    DESIGN NOTE, why gated rather than free-running: an earlier version of
    this node ran exactly like Lfo/NoiseModulator — its own free-running
    clock, phase-locked onto the transport's absolute position on Play,
    repeating forever, with a Retrigger Note On only an optional early
    restart rather than what started it. That shape makes sense for a
    periodic waveform, which has no natural "start" to wait for and isn't
    misrepresented by cycling with nobody listening. An ADSR shape is
    different: its entire identity is "the contour a note produces," so an
    envelope that reshapes itself over and over with no note ever played
    isn't a usable envelope, just an Lfo with a different formula. Gating
    on Note On/Off — rather than, say, a separate Trigger param — reuses
    the exact mechanism Lfo/NoiseModulator already have for "restart the
    cycle" (see LfoProcessor.h's own "MIDI retrigger" DESIGN NOTE), extended
    to also track Note Off the way SamplerProcessor's own per-voice ADSR
    already does (Source/Nodes/SamplerProcessor.h/.cpp — the reference this
    fix was modeled on). One consequence worth calling out: getPlayHead()
    is read ONLY for the current BPM, to resolve a synced stage's length —
    never for play/stop state or absolute position. Unlike Lfo, this node
    never locks its own timing onto the transport at all; starting,
    holding, and stopping the shape is entirely MIDI-gated.

    DESIGN NOTE, a genuine ADSR fix (2026-08-29): an earlier version of this
    node ran Attack -> Decay -> Release as a fixed-length ONE-SHOT, entirely
    ignoring Note Off — Release began automatically the instant Decay ended,
    on a timer, whether or not the note was still held, and a held note
    reaching Sustain would immediately roll into Release anyway. That is not
    how an ADSR behaves (reported by the user: "it goes right to release
    once decay time is done instead of staying at sustain when note is
    held," and "it goes through all decay when note is released instead of
    release"). Fixed to genuinely gate on note-held state, matching
    SamplerProcessor's own ADSR contract exactly (see that class's own
    "Full four-stage ADSR envelope" doc comment) — see git history for the
    removed one-shot shape.

    DESIGN NOTE, stage timing: there is no single shared cycle period
    (an earlier version had a Rate/Sync pair sizing one overall period,
    with Attack/Decay/Release carved out of it as ms-fractions, rescaled
    down if their sum overflowed it — removed, see git history for that
    shape). Each of Attack/Decay/Release instead resolves its OWN duration
    independently: in Free mode a literal millisecond value, in Sync mode a
    tempo-relative note length (division + Straight/Dotted/Triplet, exactly
    DelayProcessor's own Division/Mod pair, one independent picker per
    stage rather than DelayProcessor's one-pair-per-channel). Sustain has no
    duration parameter of its own — real time, held open by MIDI note state,
    not a fraction of anything. Attack/Decay/Release durations therefore no
    longer need to sum to any particular total or guard against overflowing
    a shared period; each just resolves its own seconds independently.
    Sustain stays exactly what a real ADSR's Sustain is — a LEVEL, not a
    time — Decay ramps down to it and Release ramps down from it (or from
    whatever level Release actually started at, if it began before Decay
    reached Sustain).

    DESIGN NOTE, output range: unlike every other current Control source
    (Lfo/NoiseModulator/Macro, all bipolar [-1, 1] per GraphTypes.h's
    controlSourceRange()), this node's Mod Out publishes its genuine native
    range, unipolar [0, 1] — idle/rest (whether never yet triggered, or a
    completed release holding) is exactly 0, full envelope openness is
    exactly 1, with no *2-1 remap applied before it's written into the
    output cell. See controlSourceRange()'s own NodeKind::Envelope comment
    in GraphTypes.h for why that's actually load-bearing (how
    ModulationRouter's default bipolar edge path treats a source's raw
    sample) rather than just a labeling choice.

    DESIGN NOTE, per-stage curve shape and a 0ms Attack: each stage's ramp
    was originally hard-linear (value proportional to elapsed fraction of
    that stage). Attack/Decay/Release each now carry their own additional
    Curve param, [-1, 1], warping that fraction through
    fraction^curveExponent(curve) before it's used — see the .cpp's
    curveExponent() for the exact formula. 0 is exactly the old linear
    shape (existing projects are unaffected), positive eases fast-then-
    slow, negative slow-then-fast. Attack's own ms range was also opened
    down to 0 (was clamped to a 1ms floor): a 0ms Attack still resolves
    safely with no separate branch — processBlock()'s per-stage increment
    is deliberately sized so a ~0s stage overflows its own [0, 1] progress
    on the very first sample, landing on that stage's end value (1.0 for
    Attack) immediately rather than lingering at some intermediate ramp
    value.

    DESIGN NOTE, output cell ownership: identical to LfoProcessor.h's own
    DESIGN NOTE of the same name — see that file rather than repeating the
    reasoning here.

    DESIGN NOTE, held-pitch tracking and phase readout: `heldPitches` is a
    128-bit set of which MIDI pitches currently have an outstanding Note On
    (no matching Note Off yet) — a SET, deliberately not a count, and
    keyed by pitch even though there is no per-pitch voice here (a real
    Note On always restarts the shape from Attack regardless of what else
    is already held, so there's nothing to distinguish or steal between
    concurrent pitches the way SamplerProcessor's voices do). The reason it
    can't be a plain increment/decrement counter: a Retrigger source can
    legitimately send the same pitch's Note On more than once with no Note
    Off in between (a repeating trigger, an arpeggiator note replayed
    before its own release, MIDI running-status quirks) — inserting into a
    SET is idempotent for a pitch that's already held, so one matching Note
    Off is always enough to clear it, however many times that same pitch's
    Note On arrived. A count-based gate does not have this property: it
    would need one Note Off per Note On received, so a repeated Note On
    with no Note Off between them could permanently strand the gate open,
    with Release becoming unreachable from any real MIDI source that works
    this way. Release begins only once the set is empty, which is what lets
    a chord/legato overlap (a second, distinct pitch's Note On arriving
    while the first is still held) keep Sustain open through an interior
    Note Off rather than cutting the envelope early. A stray Note Off for a
    pitch that was never held is a safe no-op (clearing an already-clear
    bit). `getCurrentPhase()`'s [0, 1] UI readout
    can no longer be a literal fraction of total elapsed time the way
    Lfo/CurveLfo's own phase is — Sustain has no fixed duration to measure
    a fraction of — so it's instead mapped onto the same visual layout
    ui/src/nodes/EnvelopeNode.tsx draws (Attack/Decay/a fixed-width Sustain
    plateau/Release each occupying their own slice of [0, 1]); see the
    .cpp's kSustainPlateauFraction, duplicated in both files by the same
    "identical table" convention beatsPerDivision already uses here.
*/
class EnvelopeProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Matches ProjectController::buildDescriptor's NodeKind::Envelope case -
    // see ModulationRouter::getOrCreateSourceValueCell's own "keyed by
    // port, not just node" comment for why this needs to be a named,
    // look-up-able id.
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t syncEnabledParamId = 1;
    static constexpr uint32_t attackMsParamId = 2;
    static constexpr uint32_t attackDivisionParamId = 3;
    static constexpr uint32_t attackNoteModParamId = 4;
    static constexpr uint32_t decayMsParamId = 5;
    static constexpr uint32_t decayDivisionParamId = 6;
    static constexpr uint32_t decayNoteModParamId = 7;
    static constexpr uint32_t sustainLevelParamId = 8;
    static constexpr uint32_t releaseMsParamId = 9;
    static constexpr uint32_t releaseDivisionParamId = 10;
    static constexpr uint32_t releaseNoteModParamId = 11;

    // Curve shape for each stage's own ramp, [-1, 1], 0 = linear (the exact
    // pre-existing shape, so old projects are unaffected by default) —
    // see EnvelopeProcessor.cpp's curveExponent() for the math. Appended
    // after the original 11 ids rather than interleaved, so no existing id
    // renumbers.
    static constexpr uint32_t attackCurveParamId = 12;
    static constexpr uint32_t decayCurveParamId = 13;
    static constexpr uint32_t releaseCurveParamId = 14;

    // "Log Sustain" — a boolean toggle for whether the Sustain knob (and any
    // modulation routed onto it) sweeps on the perceptual dB taper the
    // Sampler/Oscillator Sustain knobs always use, or stays linear (the
    // pre-existing shape, so old projects are unaffected). Deliberately has
    // NO effect inside this processor — Sustain is delivered as the same
    // linear 0..1 level either way; the flag only drives
    // ParamDescriptor::logarithmic on the sibling Sustain param (knob taper +
    // ModulationRouter depth scaling). setParamValue() below therefore falls
    // through its default case for this id. See ProjectController::
    // buildDescriptor / GraphModel::setParam / ProjectState for the wiring.
    static constexpr uint32_t sustainLogParamId = 15;

    // Matches DelayProcessor::NoteMod exactly (same three values, same
    // order) - each of Attack/Decay/Release's own synced note length uses
    // this independently, rather than DelayProcessor's one Mod per channel.
    enum class NoteMod { Straight = 0, Dotted = 1, Triplet = 2 };

    EnvelopeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread only, called once by GraphModel::addLiveNode right
    // after this processor is constructed - see LfoProcessor.h's identical
    // DESIGN NOTE. May be null, guarded in processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Message-thread-safe poll of this node's current position within the
    // visual ADSR layout, [0, 1] - 0 both before the first Note On and
    // after Release has finished holding at 0 - purely a UI-visualizer
    // readout (ui/src/nodes/EnvelopeNode.tsx's playhead), same "plain
    // atomic, not a ModulationRouter cell" shape as
    // LfoProcessor::getCurrentPhase(). See this class's own "held-note
    // counting and phase readout" header DESIGN NOTE for what it actually
    // measures now that Sustain has no fixed duration.
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Envelope"; }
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
    std::atomic<int> syncEnabled { 0 };    // 0/1, stepped

    std::atomic<float> attackMs { 10.0f };
    std::atomic<int> attackDivision { 3 };   // index into beatsPerDivision - see .cpp, matches Lfo's own default
    std::atomic<int> attackNoteMod { 0 };    // NoteMod, stepped

    std::atomic<float> decayMs { 150.0f };
    std::atomic<int> decayDivision { 3 };
    std::atomic<int> decayNoteMod { 0 };

    std::atomic<float> sustainLevel { 0.7f };   // always a level - never resolves against tempo, see header

    std::atomic<float> releaseMs { 300.0f };
    std::atomic<int> releaseDivision { 3 };
    std::atomic<int> releaseNoteMod { 0 };

    std::atomic<float> attackCurve { 0.0f };    // [-1, 1], 0 = linear - see curveExponent() in the .cpp
    std::atomic<float> decayCurve { 0.0f };
    std::atomic<float> releaseCurve { 0.0f };

    SourceValueBlock* outputCell = nullptr;   // never owned - see LfoProcessor.h's DESIGN NOTE
    std::atomic<float> currentPhase { 0.0f };   // [0, 1] visual-layout position - see this class's own
                                                 // "held-note counting and phase readout" header DESIGN NOTE

    // Audio-thread only.
    enum class EnvelopeStage { Idle, Attack, Decay, Sustain, Release };
    EnvelopeStage stage = EnvelopeStage::Idle;
    double stagePhase = 0.0;          // [0, 1] progress within the current stage - meaningless while Idle/Sustain
    float envelopeLevel = 0.0f;       // current output level, native [0, 1]
    float releaseStartLevel = 0.0f;   // envelopeLevel captured the instant Release begins - see this class's
                                       // header doc comment (lets an interrupted Attack/Decay fade from wherever
                                       // it actually was, not snap to Sustain first)
    std::bitset<128> heldPitches;     // which MIDI pitches have an outstanding Note On - see this class's own
                                       // "held-pitch tracking" header DESIGN NOTE for why a set, not a count
    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvelopeProcessor)
};

} // namespace loom
