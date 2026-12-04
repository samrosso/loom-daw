#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    A simple monophonic step gate sequencer, backing NodeKind::Sequencer.
    (Originally single-pitch; the step pitch pass below lets each step carry
    its own semitone offset, see pitchModParamId.)
    Reuses PianoRollProcessor's exact data shape and TripleBuffer hand-off
    (see that class's own DESIGN NOTEs, which apply here unchanged) rather
    than inventing a parallel mechanism: each active step is one
    MidiNoteDescriptor, `startBeat` placing it in the loop and `lengthBeats`
    doubling as that step's own Decay (gate length) — there is no separate
    per-node Decay/Velocity param, since both are per-step values carried on
    the note itself.

    The one deliberate difference from PianoRollProcessor: every note this
    class ever emits shares one pitch, regardless of what a
    MidiNoteDescriptor's own `pitch` field says — "it only ever sounds one
    pitch" is enforced here as well as at the ProjectController boundary, so
    a Sequencer node can never drive more than one pitch at once even if a
    future bug upstream forgot to clamp a step's own stored pitch. That
    single-pitch guarantee is also what lets this class simplify
    PianoRollProcessor's own note-ownership/stale-note-off-suppression
    machinery from a per-pitch (128-wide) structure down to a single scalar
    — see processBlock()'s comments.

    That one shared pitch is no longer hardcoded, though (key/transpose pass)
    — it's `fixedPitch + key`, where `key` is a node-level stepped Key param
    (0 = C .. 11 = B, ParameterizedNode::setParamValue), the same "12-choice
    pitch class" shape ScaleFitProcessor::rootParamId already established.
    `fixedPitch` (60, C3) is kept as the base/octave anchor for Key = C, so a
    project saved before this param existed (Key defaulting to 0) still
    sounds identical to before.

    Octave pass: a second node-level stepped param, `octave` (0 = no shift,
    same backward-compatibility contract as Key), shifts that same shared
    pitch by whole octaves — `fixedPitch + key + octave * 12`. Rendered right
    next to Key on the frontend (ui/src/nodes/SequencerNode.tsx), same
    ParamKnob(kind="sequencer")-as-a-Select shape.

    Modulation pass: per-step Velocity/Decay stay plain per-note data (no
    per-step backend param — up to MAX_STEPS=64 steps would mean up to 128
    dynamically-minted Control ports, an explicit scope call confirmed with
    the user rather than the smaller alternative below). Instead, two
    node-level params — `velocityModParamId`/`decayModParamId` — are a
    *shared* additive offset applied to every step alike, exactly like any
    other modulatable param (Delay's "L Offset"/"R Offset" are the closest
    existing precedent: a plain offset around a nominal value, wired through
    ModulationRouter/GraphModel::setControlTarget with zero special-casing).
    velocityModOffset is read once per block and applied when a note-on
    event is built (velocity has no lifetime beyond that one instant, so no
    further bookkeeping is needed). decayModOffset instead needs its value
    *locked in* at the exact block a step's own note-on fires — see
    `soundingEnd` below — because a note's note-off may not fire until
    several blocks later, and re-sampling a live-modulating offset on every
    one of those later blocks would let the computed end position jump
    around while the note is still sounding (in the worst case, jump
    backward past a window boundary already consumed, dropping the note-off
    and leaving the step stuck on).

    DESIGN NOTE, Trigger and One-Shot: a Note On on the Trigger port (any
    pitch/channel, matching Lfo/Envelope/CurveLfo's own pitch-agnostic
    Retrigger convention) restarts the pattern at its own sample-accurate
    position, cutting whatever step is currently sounding - in both Loop
    and One-Shot mode alike, since the trigger mechanism itself doesn't
    care which mode is active. One-Shot (a stepped 0/1 param) instead
    changes what happens once a pass reaches the pattern's own length:
    loop forever (today's behavior, unchanged) when unchecked, go silent
    when checked - armed either by a trigger, or by the host transport
    starting. A trigger requires the host transport to already be
    playing; one arriving while stopped is ignored outright, queuing or
    arming nothing for later. `triggerAnchorPpq` is the single mechanism
    behind all of this: every position calculation that used to read raw
    `ppq` now reads `ppq - triggerAnchorPpq` instead, and only a trigger or
    a stopped-to-playing transition (the latter only while One-Shot is
    checked) ever moves it. See processBlock()'s own DESIGN NOTE for the
    Loop-versus-One-Shot windowing split this unlocks.

    Bug fix: switching One-Shot back off must also drop whatever anchor a
    trigger or the transport-start re-arm left behind, or Loop mode's own
    `fmod(ppq - triggerAnchorPpq, lengthBeats)` stays phase-shifted by that
    stale value forever afterward (only a fresh Trigger, never simply
    unchecking One-Shot, would otherwise move it again). This bit real
    users: copying a One-Shot node while the transport was already playing
    left its brand-new processor instance's own `wasPlayingLastBlock`
    edge-detection (defaults false) firing the transport-start re-arm on
    its very first block at whatever ppq the transport happened to already
    be at, not 0, and switching that copy back to Loop mode never undid
    it. `wasOneShotLastBlock` (below) edge-detects exactly that One-Shot-
    to-Loop transition so processBlock() can reset the anchor to 0.0
    there, restoring the exact transport-locked phase every other Loop
    sequencer already has.

    No audio buses at all (a pure MIDI generator) — same isMidiEffect()
    shape as PianoRollProcessor.
*/
class SequencerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int fixedPitch = 60;   // C3 at Key = C, Octave = 0 — see this class's own comment
    static constexpr uint32_t keyParamId = 1;
    static constexpr int numKeys = 12;      // C .. B, matches ScaleFitProcessor::numRoots

    static constexpr uint32_t octaveParamId = 2;
    // Kept symmetric and small enough that fixedPitch + key + octave*12 can
    // never leave [0, 127] even at the extremes (Key = B, Octave = maxOctave):
    // 60 + 11 + 4*12 = 119. Values are the shift itself (0 = no shift), not
    // an index — matches Delay's L/R Offset params' own "signed, zero-centred"
    // shape more than Key's own 0-based enumeration.
    static constexpr int minOctave = -4;
    static constexpr int maxOctave = 4;

    // Modulation pass: a shared additive offset applied to every step alike
    // — see this class's own top-of-file comment. velocityModOffset is in
    // the same normalized [0, 1] units as MidiNoteDescriptor::velocity;
    // decayModOffset is in "fraction of one step" units, the same unit
    // ui/src/nodes/sequencerShared.ts's decayFractionOf already established
    // for a step's own Decay knob, converted to beats via stepLengthBeats
    // below before being added to a note's own lengthBeats.
    static constexpr uint32_t velocityModParamId = 3;
    static constexpr uint32_t decayModParamId = 4;

    // Rate pass: the step grid's own note-value, a stepped index into
    // beatsPerDivision below rather than a continuous beat count — see this
    // class's own top-of-file comment and ProjectController::setSequencerRate
    // for why a rate CHANGE also rescales the whole stored pattern (this
    // processor itself only ever reads the CURRENT rate; it has no notion of
    // "the rate changed"). Identical table to EnvelopeProcessor's and
    // DelayProcessor's own Division params.
    static constexpr uint32_t rateParamId = 5;
    static constexpr double beatsPerDivision[10] =
    {
        0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0
    };
    // Index 1 (0.25 beats, a sixteenth note at 4/4) — must match
    // ui/src/nodes/sequencerShared.ts's own DEFAULT_STEP_LENGTH_BEATS
    // exactly, and is the Rate param's own default/reset value, so a project
    // saved before this param existed (Rate defaulting to index 1) still
    // sounds identical to before — same back-compat contract Key/Octave
    // already established.
    static constexpr int defaultRateDivisionIndex = 1;

    // Trigger pass: One-Shot ("play one pass, then go silent," armed by a
    // Trigger Note On or by transport start) is a stepped 0/1 param, same
    // shape as SamplerProcessor::oneShotParamId. Appended after rateParamId
    // (5) rather than interleaved, so no existing id renumbers.
    static constexpr uint32_t oneShotParamId = 6;

    // Step pitch pass: each step's own semitone offset is carried on its
    // MidiNoteDescriptor::pitch as `fixedPitch + offset`, so a project saved
    // before this existed (every step forced to fixedPitch) reads back as
    // offset 0. Pitch Mod is a shared, modulatable semitone offset applied to
    // every step alike, same shape as Velocity Mod/Decay Mod. Both are
    // rounded to whole semitones and locked in at a step's own note-on via
    // currentPitch, so a live-modulating Pitch Mod can never strand a
    // note-off on the wrong pitch. The node stays monophonic.
    static constexpr int minStepPitchOffset = -36;
    static constexpr int maxStepPitchOffset = 36;
    static constexpr uint32_t pitchModParamId = 7;

    // DESIGN NOTE, Chance: each step carries its own play probability on
    // MidiNoteDescriptor::chance (default 1, so older projects never skip).
    // Chance Mod is a shared additive offset on every step alike, same
    // shape as Velocity Mod. The roll is seeded, not random: a hash of Seed,
    // the step's grid index, the pass number and the trigger anchor
    // (SeededHash.h, the Noise node's own hash). Each loop pass rolls
    // fresh, yet playback, seeks and song export always repeat. A failed
    // roll is a rest, exactly like a disabled step: no note-on, and any
    // still-sounding voice keeps its own gate.
    static constexpr uint32_t chanceModParamId = 8;
    static constexpr uint32_t seedParamId = 9;
    static constexpr int maxSeed = 9999;   // NoiseModulatorProcessor::maxSeed

    // DESIGN NOTE, groove and movement (release 2 of the sequencer plan).
    // Playback walks time SLOTS, not notes: slot k of a pass starts at
    // k * stepBeats, and plays whichever step Direction maps it to. Forward
    // maps slot k to step k, so a project that never touches the new params
    // plays exactly as before. Every new piece defaults to today's sound.
    // - Swing (param 10, 0..1): odd slots start late by Swing * half a
    //   step, the Arpeggiator's and Drum Pattern's meaning. Swing is a
    //   property of time, so it follows the slot, not the step.
    // - Direction (param 11): Forward, Reverse, Ping-Pong (a 2N-2 slot
    //   cycle counted across passes, ends not repeated) or Random (a seeded
    //   pick per slot and pass, same hash and anchor stream as Chance, so a
    //   render repeats).
    // - Scale (param 12): 0 is Off. Otherwise each step's final pitch is
    //   snapped to that scale rooted at Key, nearest tone, lower on a tie
    //   (ScaleFitProcessor::fitPitch). The table skips ScaleFit's Custom.
    // - Ratchet (MidiNoteDescriptor::ratchet, 1..4): the step fires that
    //   many evenly spaced hits inside its slot, after any swing delay.
    //   Each hit's gate is the step's gate divided by the ratchet.
    // - Condition (MidiNoteDescriptor::condition): which passes the step
    //   plays on. Always, 1:2, 2:2, 1:4 .. 4:4, First, Not first. The ratio
    //   conditions count passes from the anchor, so they stay locked to the
    //   song position and a render repeats. First is the pass playback
    //   starts in (Play, a seek, a loop wrap), or pass 0 after a Trigger or
    //   a One-Shot re-arm. Chance still rolls on a passing step.
    // Hit ends are no longer kept per note: one voice sounds at a time, so
    // the sounding hit's end is one scalar (soundingEnd), and a hit turned
    // on inside a block schedules its own off in that block when it fits.
    static constexpr uint32_t swingParamId = 10;
    static constexpr uint32_t directionParamId = 11;
    static constexpr uint32_t scaleParamId = 12;

    enum class Direction { forward = 0, reverse, pingPong, random };
    static constexpr int numDirections = 4;

    static constexpr int maxRatchet = 4;

    enum class Condition { always = 0, oneOfTwo, twoOfTwo, oneOfFour, twoOfFour, threeOfFour, fourOfFour, first, notFirst };
    static constexpr int numConditions = 9;

    // Scale choices: Off, then ScaleFitProcessor::Scale values 0..10 and
    // 12..21 (Custom left out). Order must match
    // ui/src/nodes/sequencerShared.ts's SCALE_LABELS.
    static constexpr int numScaleChoices = 22;
    [[nodiscard]] static int scaleMaskForChoice (int choice) noexcept;

    // Pure pieces of the walk, exposed for tests.
    [[nodiscard]] static int sourceStep (Direction direction, int slot, int64_t pass, int numSlots,
                                         uint32_t seed, double anchorPpq) noexcept;
    // `firstPass` is the pass First and Not first compare against.
    [[nodiscard]] static bool conditionPlays (int condition, int64_t pass, int64_t firstPass = 0) noexcept;

    // DESIGN NOTE, beyond MIDI (release 3 of the sequencer plan).
    // Release 3 first shipped two Control outs, Gate (port 3) and Value
    // (port 4, a per-step `mod` value). Both were removed with the user:
    // the node stays a pure MIDI source, and a patch that wants a Control
    // signal from its notes wires MIDI Out into a MIDI-to-Control node.
    // Port ids 3 and 4 stay retired; loadSequencer strips them from an
    // older project, and restoreEdge then drops any edge still naming them.
    // Tie (MidiNoteDescriptor::link == 1): the step's last hit holds until
    // the next slot in play order starts, then hands over legato: the same
    // pitch sends nothing and keeps the voice, another pitch sends the new
    // note-on before the old note-off. A tie into a rest ends a hair after
    // the boundary. Slide is not here yet: Loom's own Oscillator has no
    // glide to make it audible (a decision taken with the plan).
    static constexpr uint32_t midiOutPortId = 1;
    static constexpr uint32_t triggerInPortId = 2;
    static constexpr uint32_t retiredGateOutPortId = 3;
    static constexpr uint32_t retiredValueOutPortId = 4;
    static constexpr int maxLink = 1;   // 0 none, 1 tie

    // The step the walk is on at the end of the last block, after
    // Direction, or -1 while stopped or past a One-Shot pass. Read by the
    // UI's step LED for a non-Forward Direction, same atomic-mirror shape
    // as getLiveAnchorPpq().
    int getLiveStep() const noexcept { return liveStep.load (std::memory_order_relaxed); }

    // A fresh node's Seed, so two Sequencers with the same pattern don't
    // skip the same steps in lockstep. Stable per node id.
    [[nodiscard]] static int defaultSeedForNode (uint32_t nodeId) noexcept;

    // Pure: does the step at `stepIndex` play on pass `passIndex` of a
    // pattern anchored at `anchorPpq`? Exposed for tests.
    [[nodiscard]] static bool stepPlays (float chance, uint32_t seed, int stepIndex,
                                         int64_t passIndex, double anchorPpq) noexcept;

    SequencerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    // Message-thread only. Same TripleBuffer hand-off as
    // PianoRollProcessor, see its DESIGN NOTE.
    void setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats);

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread-safe poll of this Sequencer's live pattern anchor -
    // mirrors triggerAnchorPpq, published once per processBlock. Same
    // "audio-thread-written, message-thread-read atomic" precedent as
    // LfoProcessor::getCurrentPhase(); backs the step playhead
    // (ui/src/nodes/SequencerNode.tsx), which can't derive its own position
    // from raw ppq alone once a Trigger or the One-Shot transport-start
    // re-arm has moved the anchor - see this class's own top-of-file DESIGN
    // NOTE.
    double getLiveAnchorPpq() const noexcept { return liveAnchorPpq.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Sequencer"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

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
    struct PatternSnapshot
    {
        static constexpr int maxNotes = 128;
        std::array<MidiNoteDescriptor, maxNotes> notes {};
        int count = 0;
        double lengthBeats = 2.0;
    };

    TripleBuffer<PatternSnapshot> patterns;   // message thread writes, audio thread reads

    // Read every block; written only via setParamValue (message thread) -
    // a plain atomic int is enough, same "small stepped choice" precedent
    // ScaleFitProcessor::root already sets. 0 = C, matching numKeys/Key's
    // declaration order in ProjectController::buildDescriptor.
    std::atomic<int> key { 0 };
    std::atomic<int> octave { 0 };   // 0 = no shift — see octaveParamId's own comment

    // Modulation pass: the shared, currently-live base value of each of the
    // two modulation-target params above (ModulationRouter's own
    // per-block-continuous delivery model calls setParamValue with the
    // resolved base+modulation sum every block whenever either is wired to
    // a Control edge — see this class's own top-of-file comment). Plain
    // atomics, same shape as `key`/`octave`.
    std::atomic<float> velocityModOffset { 0.0f };
    std::atomic<float> decayModOffset { 0.0f };
    std::atomic<float> pitchModOffset { 0.0f };   // semitones, see pitchModParamId
    std::atomic<float> chanceModOffset { 0.0f };  // see chanceModParamId
    std::atomic<int> seed { 0 };
    std::atomic<float> swing { 0.0f };
    std::atomic<int> direction { 0 };
    std::atomic<int> scaleMask { 0 };     // 0 = Off; set from the Scale choice on the message thread
    std::atomic<int> liveStep { -1 };

    // Rate pass: which beatsPerDivision entry decayModOffset (a step-length
    // fraction) is converted to beats against — see rateParamId's own
    // comment. Plain atomic, same shape as key/octave.
    std::atomic<int> rateDivisionIndex { defaultRateDivisionIndex };

    // Trigger pass: message-thread writes via setParamValue, audio-thread
    // reads once per block - same shape as rateDivisionIndex just above.
    std::atomic<int> oneShot { 0 };

    // Audio-thread only. Every note this processor emits shares the same
    // fixed pitch, so — unlike PianoRollProcessor's own per-pitch (128-wide)
    // version of this — a single scalar is enough to identify which pattern-
    // note index (if any) currently "owns" the one voice this node can ever
    // sound. -1 means nothing is sounding.
    bool releaseOnNextBlock = true;
    int soundingNoteIndex = -1;
    // The sounding hit holds into the next slot (a Tie), see the
    // beyond-MIDI DESIGN NOTE.
    bool soundingTied = false;
    // The sounding hit: slot * maxRatchet + sub-hit, so two hits of one
    // step (a ratchet) or one step on two slots (Random) never share an
    // owner. -1 with soundingNoteIndex.
    int soundingHit = -1;
    double currentSampleRate = 44100.0;

    // Trigger pass, audio-thread only: the pattern-relative beat offset
    // every position calculation in processBlock() is measured FROM,
    // rather than from raw ppq directly - see this class's own top-of-file
    // DESIGN NOTE. Defaults to 0.0, the exact anchor today's plain
    // fmod(ppq, lengthBeats) already implies, so a fresh instance that
    // never receives a trigger and never has One-Shot checked behaves
    // bit-identically to before this feature existed.
    double triggerAnchorPpq = 0.0;

    // Message-thread-safe mirror of triggerAnchorPpq above, published once
    // per processBlock - see getLiveAnchorPpq()'s own comment. Same
    // "audio-thread double + atomic mirror" shape as LfoProcessor's own
    // phase/currentPhase pair.
    std::atomic<double> liveAnchorPpq { 0.0 };

    // Edge-detects a stopped-to-playing transition, for the transport-start
    // One-Shot re-arm in processBlock().
    bool wasPlayingLastBlock = false;

    // Edge-detects a One-Shot-to-Loop mode switch, so processBlock() can
    // drop whatever triggerAnchorPpq a trigger or the transport-start
    // re-arm left behind while One-Shot was active - see this class's own
    // top-of-file DESIGN NOTE for why an unreset anchor would otherwise
    // leave Loop mode's own fmod(...) phase-shifted forever.
    bool wasOneShotLastBlock = false;

    // The pass playback started in, for First and Not first. Audio thread
    // only; see the groove DESIGN NOTE.
    int64_t firstPass = 0;

    // Arrangement panel: a seek or loop wrap releases the sounding step and
    // re-arms a One-Shot pass, see processBlock's held-state DESIGN NOTE.
    PlayheadJumpDetector jumpDetector;

    // Audio-thread only - same "member buffer sized once, never
    // reallocated" precedent as PianoRollProcessor::scratchOutput /
    // SaturationProcessor::dryBuffer.
    juce::MidiBuffer scratchOutput;

    // The block's candidate events, a member so the 2-window, 4-ratchet
    // worst case never sits on the audio thread's stack.
    struct Event
    {
        int sampleOffset;
        bool noteOn;
        float velocity;
        int noteIndex;
        int hit;
        int pitch;
        double start;   // hit start, pattern-relative (ons only)
        double end;     // hit end, pattern-relative, unwrapped (ons only)
        bool tied;      // holds into the next slot (ons only)
    };
    static constexpr int maxSlots = 128;
    std::array<Event, maxSlots * maxRatchet * 4 + 8> events {};

    // The pitch soundingNoteIndex's voice was actually turned on with -
    // locked in at that note-on, same "don't re-read a live value while a
    // note is still sounding" rationale as soundingEnd below (Key/Octave
    // can change mid-note; the eventual note-off must target the SAME pitch
    // its own note-on used, not whatever pitch happens to be live by then).
    // Only meaningful while soundingNoteIndex != -1.
    int currentPitch = fixedPitch;

    // Modulation pass: the sounding hit's pattern-relative end beat (its
    // start + effective gate, Decay Mod folded in, NOT yet loop-wrapped),
    // locked in at its own note-on and read by every later block's
    // note-off check while it still owns the voice. Re-sampling a live
    // Decay Mod on those later blocks could move the end backward past a
    // window already consumed and strand the note. Only meaningful while
    // soundingHit != -1.
    double soundingEnd = 0.0;
    // Pattern-relative start of the sounding hit, for the live-edit gate
    // re-check below. Equal to its step's startBeat for Forward with no
    // swing or ratchet.
    double soundingHitStart = 0.0;

    // DESIGN NOTE, live pattern edits: a pattern change used to cut the
    // sounding voice unconditionally, so ticking any step or turning any
    // knob while playing chopped a long gate. Now the voice survives when
    // the pattern length is unchanged and a step still sits at the
    // sounding step's own startBeat (a step's identity, see
    // sequencerShared.ts's findStep). That step's NEW gate is re-checked
    // against how far into it playback already is: already past it cuts
    // now, otherwise the note-off moves to the new end. A removed step or
    // a length/Rate change still cuts, as before.
    double soundingStartBeat = 0.0;       // the sounding step's own startBeat, its identity
    double lastPatternLengthBeats = 0.0;  // the snapshot length the voice was scheduled against
    bool recheckSoundingGate = false;     // set by a kept voice, resolved once position is known

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SequencerProcessor)
};

} // namespace loom
