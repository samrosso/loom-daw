#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// What kind of MIDI message a mapping was captured from. Deliberately no
// 14-bit CC pair variant yet: the M-MIDI plan's data-model section mentions
// one, but capturing a pair means correlating two separate CC messages
// (MSB/LSB) rather than reading one in isolation, extra complexity this
// milestone's "capture only" scope doesn't ask for. Left as a documented
// gap, not silently dropped.
enum class MidiMappingMessageType
{
    controllerChange,
    noteOn,
    noteOff,
    pitchBend
};

// M-MIDI.9: how a STEPPED/boolean target's jump path (ProjectController::
// applyMidiMappingValue) reconciles a hardware control's physical position
// with the target's current value. A CONTINUOUS target is unaffected, since
// it never jumps at all (M-MIDI.5's additive-modulation path has no
// absolute position to reconcile). Ignored entirely when
// MidiMapping::relative below is true, since a relative encoder has nothing
// to reconcile.
//   jump   - M-MIDI.4's original behavior: the target snaps to the incoming
//            value instantly, every message. Still the default.
//   pickup - AKA "soft takeover"/"catch": incoming messages are ignored
//            until the hardware's value crosses (or lands within one MIDI
//            step of) the target's current value, at which point it tracks
//            1:1 from then on. No jump, at the cost of a dead zone until the
//            physical control catches up.
//   scale  - AKA "value scaling": responds to the very first message (no
//            dead zone), but rescales the hardware's remaining travel so
//            both it and the target reach their respective extremes
//            together. See ProjectController's "scale anchor" comment for
//            the piecewise-linear formula.
// Both pickup and scale re-arm (forget they were ever caught up/anchored)
// the instant something other than this mapping changes the target's live
// value (an undo, automation, another mapping, a mouse drag), so the
// hardware has to reconcile again.
enum class MidiTakeoverMode
{
    jump,
    pickup,
    scale
};

// Post-M-MIDI.11 addition: what a mapping actually drives. `param` is every
// mapping this class supported before this: a (targetNodeId, targetParamId)
// pair, delivered per applyMidiMappingValue/updateMidiMappingSourceValue.
// `switchInput` is a MidiSwitch/AudioSwitch node's per-input "select this
// input" button (targetNodeId, targetPortId, a switchable PORT id, not a
// param id); pressing the mapped control just queues that input the same
// way clicking the button does (ProjectController::queueMidiSwitchInput/
// queueAudioSwitchInput), so it needs neither applyMidiMappingValue's
// stepped-target reconciliation nor M-MIDI.5's ModulationRouter route.
// MidiBridge's mappingTriggered callback branches on this before either.
// `buttonMacro` is a third shape: a Button Macro node's per-button "press"
// gesture (targetNodeId, targetPortId, the button's Control Out port id,
// already uniquely identifying the button). Unlike switchInput (a
// single-fire click), a button press has a genuine down/up shape, so a
// captured mapping for this target kind is always forced momentary == true
// at capture time (see MidiMappingManager::handleMessage's
// capture-completion branch); the UI never exposes a "Mom" toggle for one.
// See the button-macro design spec's "MIDI mapping integration" section.
enum class MidiMappingTargetKind
{
    param,
    switchInput,
    buttonMacro
};

// A stable identity for one captured mapping, assigned by MidiMappingManager
// at capture time (a monotonic counter, same "never recycled" contract as
// ProjectController::nextNodeId). Needed starting M-MIDI.5: ModulationRouter
// keys a MIDI-driven virtual source's cell by this, not by (targetNodeId,
// targetParamId), since more than one mapping can legitimately target the
// same param, each needing its own value/amount/unipolar. 0 is never
// assigned, reserved as "invalid/unset", same convention as
// invalidNodeId/invalidEdgeId.
using MidiMappingId = uint32_t;
constexpr MidiMappingId invalidMidiMappingId = 0;

// A captured MIDI Learn result. depth/curve/invert/takeover-mode (all named
// in the plan's "mapping data model" section) land one per milestone,
// matching the one-field-per-milestone discipline M-MIDI.1/M-MIDI.2
// followed: M-MIDI.4 added routing (no new field, see mappingTriggered),
// M-MIDI.5 (below) adds `amount`/`unipolar` (curve needs no new field,
// reusing the target's ParamDescriptor::logarithmic exactly as a real
// Control edge's route does), M-MIDI.9 (below) adds `takeoverMode`/
// `relative`, M-MIDI.10 adds `momentary`. `invert` is still a documented
// gap. Every field here is persisted as of M-MIDI.6 (see
// ProjectController::persistMidiMappings/loadPersistedMidiMappings); this
// class stays unaware of that, same Graph/Persistence-decoupling precedent
// as everywhere else.
struct MidiMapping
{
    MidiMappingId id = invalidMidiMappingId;
    juce::String deviceIdentifier;   // MidiControllerHub::getOpenDeviceIdentifier() at capture time
    int channel = 0;                 // 1-16, as juce::MidiMessage::getChannel() reports
    MidiMappingMessageType messageType = MidiMappingMessageType::controllerChange;
    int number = 0;                  // controller number or note number; unused (0) for pitchBend
    NodeId targetNodeId = invalidNodeId;
    uint32_t targetParamId = 0;

    // Post-M-MIDI.11 addition: which of targetParamId above / targetPortId
    // below is actually live for this mapping - see MidiMappingTargetKind's
    // own comment. Defaults to `param`, so every mapping captured before
    // this field existed (and every ordinary knob/checkbox mapping since)
    // needs no migration.
    MidiMappingTargetKind targetKind = MidiMappingTargetKind::param;

    // Post-M-MIDI.11 addition: meaningful only when targetKind ==
    // switchInput. The switchable input PORT id (MidiSwitch/AudioSwitch,
    // e.g. MidiSwitchInputRow's own port.id) this mapping selects when it
    // fires. 0 (never a valid PortId, ids start at 1) when targetKind ==
    // param.
    PortId targetPortId = 0;

    // M-MIDI.5: bipolar depth, mirrors Edge::amount exactly (see its comment
    // in GraphTypes.h). Meaningful only for a route actually built through
    // ModulationRouter, i.e. a CONTINUOUS (non-stepped) target; a stepped/
    // boolean target keeps M-MIDI.4's jump-to-value delivery and never reads
    // this field (see ProjectController::updateMidiMappingSourceValue).
    // Defaults to 0 (inert), same "a freshly dropped modulation cable
    // doesn't instantly swing its target" reasoning as Edge::amount's
    // default; the user dials in a depth afterward via the yellow sub-knob.
    float amount = 0.0f;

    // M-MIDI.5: mirrors Edge::unipolar exactly (see its comment). Same
    // "continuous target only" scope as `amount` above. Defaults to false
    // (bipolar), matching Edge::unipolar's default.
    bool unipolar = false;

    // M-MIDI.9: see MidiTakeoverMode's comment. Only ever consulted by
    // ProjectController::applyMidiMappingValue (the stepped/boolean jump
    // path) and only when `relative` below is false. Defaults to jump, the
    // M-MIDI.4 behavior every mapping already had, so nothing changes for an
    // existing mapping until the user opts in via MidiPanel.tsx.
    MidiTakeoverMode takeoverMode = MidiTakeoverMode::jump;

    // M-MIDI.9: true only for a controllerChange mapping manually flagged
    // (MidiPanel.tsx's "Rel" toggle) as coming from an endless/relative
    // encoder rather than an absolute knob/fader. MIDI Learn captures the
    // identical CC message either way, so this can't be inferred from the
    // captured message; it's a manual, post-capture choice. When true,
    // handleMessage decodes each incoming CC value as a signed delta
    // (two's-complement relative encoding, see decodeRelativeDelta in the
    // .cpp) and accumulates it into relativeAccumulated below instead of
    // reading the message's value as an absolute position. Meaningless (left
    // false, never read) for noteOn/noteOff/pitchBend, and makes
    // takeoverMode above moot: a relative delta has no absolute physical
    // position to reconcile, so it's always applied directly.
    bool relative = false;

    // M-MIDI.9: running [0, 1] position for a `relative` mapping, nudged by
    // +-(delta / 127) per incoming message rather than ever set absolutely
    // (see handleMessage). Deliberately the SAME [0, 1] shape an absolute
    // mapping's normalizedValue has, so it flows through the existing
    // stepped/continuous fork with zero further special-casing. Starts
    // centered (0.5) rather than synced to the target's live value, since
    // this class has no Graph/ParamDescriptor access (see class comment): a
    // documented rough edge. Runtime-only, never persisted
    // (ProjectState::PersistedMidiMapping has no mirroring field), so a
    // mapping rehydrated via restoreMappings comes back centered too.
    float relativeAccumulated = 0.5f;

    // M-MIDI.10: true only for a noteOn/noteOff mapping manually flagged
    // (MidiPanel.tsx's "Mom" toggle) as a momentary/pad control rather than
    // an absolute-position one: a real drum pad or momentary button reads as
    // "active while held, inactive on release," not as a single jump per
    // press. When true, handleMessage additionally matches the PAIRED
    // note-off/note-on for this mapping's device+channel+number even though
    // only ONE of the two was captured by MIDI Learn (messageType stays
    // whichever was learned), and forces the routed value to exactly 1.0 on
    // a press / 0.0 on a release, not the message's velocity-derived
    // fraction, so a soft hit can never misfire as "still off." Meaningless
    // (left false, never read) for controllerChange/pitchBend. Also makes
    // takeoverMode above moot, same reason as `relative`: a momentary
    // press/release IS the absolute value.
    bool momentary = false;
};

/**
    M-MIDI.3: "MIDI Learn, capture only", the third milestone of the
    11-milestone MIDI Controller Mapping plan. Owns the in-memory list of
    captured MidiMapping entries and the single global "listening for the
    next message" state a right-click "MIDI Learn" action puts the app into,
    and (as of M-MIDI.4, see below) delivers a captured mapping's live value
    to its target whenever a matching message arrives. Deliberately does NOT
    persist into ProjectState; that's M-MIDI.6.

    Threading: unlike MidiControllerHub (which has real RT constraints, its
    handleIncomingMidiMessage runs on JUCE's own MIDI callback thread),
    every method here is message-thread only, no exceptions. beginLearn/
    cancelLearn are called from a bridge function (the WebView bridge always
    invokes native functions on the message thread, see docs/juce-webview-
    bridge.md), and handleMessage/checkLearnTimeout are both called from
    MidiBridge's 30Hz tick, itself message-thread. So this class
    needs no atomics, no lock-free ring, nothing beyond ordinary member
    state: it is not a second MidiControllerHub, just a plain stateful
    helper that sits downstream of one.

    M-MIDI.4: "Routing, jump mode only" - handleMessage() now also matches
    every already-captured mapping against each incoming message and, on a
    match, invokes mappingTriggered (see its own comment) with a plain
    linear [0, 1] fraction of the message's own value range. Deliberately
    NOT routed through ModulationRouter - that class's whole design (a
    triple-buffered table delivered once per audio block, see its own
    class comment) exists to solve continuous audio-rate sources
    (Lfo/NoiseModulator/Macro) safely crossing into the audio thread. A
    MIDI-mapped knob is neither continuous (a CC message is a discrete,
    sparse event, not a per-sample stream) nor audio-thread-bound (it
    already arrived on the message thread, same as a UI-driven knob drag) -
    routing it is architecturally identical to a live previewParam() call,
    not to a modulation route, so this class hands the resolved fraction
    straight to a callback the same shape ProjectController::previewParam
    already accepts, rather than inventing a route type ModulationRouter
    would need special-casing to deliver. This is the "lightweight route
    type" side of the plan's own open architecture question, not the
    "invisible internal source node" side - see M-MIDI.4's history.md row
    for the fuller reasoning.

    M-MIDI.5: "Yellow depth sub-knob" - reopens the M-MIDI.4 architecture
    choice above for CONTINUOUS (non-stepped) targets specifically, per the
    user's own explicit direction: a continuous target's mapping is now
    ALSO built into a real ModulationRouter route (see GraphModel::
    republishModulationRoutes' MIDI-mapping loop), reusing that class's
    genuine amount/unipolar/logarithmic delivery math verbatim rather than
    the plain jump-to-value formula M-MIDI.4 used for every target. A
    stepped/boolean target is UNCHANGED - ModulationRouter's own
    pre-existing rule (GraphModel::setControlTarget: "continuously
    modulating a discrete choice is DSP-unstable") already forbids a
    stepped param from ever being a real modulation target, so a button
    mapping keeps M-MIDI.4's original jump path, and (per the plan's own
    "decide and implement the button-target behavior: hidden, or
    repurposed as threshold" requirement) the yellow depth knob simply
    never renders for one - not hidden-with-a-blank-space, structurally
    excluded from the new system entirely. This class itself stays
    unaware of which case applies to any given mapping - see
    mappingTriggered's own updated comment - that decision needs a
    ParamDescriptor, which only ProjectController (via GraphModel) has.

    M-MIDI.6: "Persistence and undo" - the mapping list itself gains no
    new fields (unlike every milestone above), but this class gains two
    new entry points bracketing its lifecycle: restoreMappings() rehydrates
    the in-memory list from ProjectState after a load/undo/redo, and
    previewMappingAmount() gives a live knob-drag tick a way to update
    `amount` WITHOUT firing mappingsChanged - now that mappingsChanged also
    triggers a ProjectState write (see ProjectController::
    persistMidiMappings), only setMappingAmount/setMappingUnipolar (commit)
    and capture completion should fire it. This class remains itself
    unaware that persistence exists at all - same Graph/Persistence-
    decoupling precedent as every earlier milestone; ProjectController
    (via MidiBridge's callback wiring) is what actually reads/writes
    ProjectState, translating through ProjectState::PersistedMidiMapping.

    M-MIDI.7: "Bottom MIDI mapping panel" - the mapping-list UI's last two
    missing mutations, remove and re-learn (edit was already covered by
    M-MIDI.5's depth knob, now also reachable from the panel). removeMapping
    is a plain erase-by-id. beginRelearn reuses the EXACT SAME learning/
    learnTargetNodeId/learnTargetParamId/learnDeadlineMs state beginLearn
    already uses (so a re-learn shows the normal "listening" ring on its
    target's own canvas knob too, no separate state machine) plus one new
    field, relearnTargetMappingId, that only changes what handleMessage does
    on completion: overwrite an existing mapping's source fields in place
    instead of appending a new one. Both fire mappingsChanged, so the panel
    (or any other observer) sees the same persist-and-resync response every
    other mutation already gets - no new synchronization concept needed.

    M-MIDI.9: "Soft takeover and relative encoders" - two independent,
    optional per-mapping refinements to the jump path only (see
    MidiTakeoverMode's own comment for why a continuous target's additive-
    modulation path, unchanged since M-MIDI.5, has nothing to reconcile).
    `takeoverMode` (jump/pickup/scale) is pure downstream behavior -
    ProjectController::applyMidiMappingValue's own job entirely, since
    reconciling against a live param value needs a ParamDescriptor this
    class deliberately doesn't have (same decoupling every earlier
    milestone already keeps). `relative` IS this class's own job, since
    decoding a CC value as a signed delta rather than an absolute position
    is pure MIDI-message classification, no Graph awareness needed:
    handleMessage checks it per matching mapping and, when true, replaces
    the plain linear fraction every other case already computes with a
    delta-accumulated one (decodeRelativeDelta, in the .cpp) that flows
    through the IDENTICAL mappingTriggered contract - zero changes needed
    to the stepped/continuous fork downstream, or to ModulationRouter,
    for a relative mapping to work on either kind of target.

    M-MIDI.10: "Momentary press mode" - one further per-mapping refinement,
    orthogonal to takeoverMode/relative above, scoped to noteOn/noteOff
    mappings only (see MidiMapping::momentary's own comment). Entirely this
    class's own job, unlike takeoverMode: pairing a captured note-on with
    its own note-off (or vice versa) and forcing the routed value to exactly
    1.0/0.0 is pure MIDI-message classification, the same "no Graph
    awareness needed" category `relative`'s decode already lives in -
    handleMessage's matching condition now also accepts the COMPLEMENTARY
    message type for a momentary mapping (not just messageType's own exact
    match), so a mapping captured from a single note-on still gets told
    about its matching note-off. ProjectController::applyMidiMappingValue
    treats `momentary` exactly like `relative` for one purpose only -
    skipping takeoverMode reconciliation entirely, since a momentary
    press/release already IS the absolute value with nothing to reconcile.

    M-MIDI.11: "Conflicts, hot-plug, polish" - the eleventh and final
    milestone of the 11-milestone MIDI Controller Mapping plan. This class's
    own share of it is conflict detection only (hot-plug lives entirely in
    MidiControllerHub, which this class stays as decoupled from as ever -
    see this class comment's opening paragraph). Before this milestone,
    nothing stopped two mappings sharing the identical
    (deviceIdentifier, channel, messageType, number) - handleMessage's
    routing loop just fired both, independently, every message, each
    silently driving its own target - a physically identical accidental
    double-learn was invisible until a hardware sweep visibly drove two
    params at once. handleMessage's capture-completion branch (both the
    fresh-capture and the M-MIDI.7 re-learn path) now BLOCKS instead of
    completing when the just-captured source collides with an existing
    mapping - the user's own explicit choice, over merely warning after the
    fact, when asked which behavior this milestone should have. Collision
    reuses the exact same COMPLEMENTARY-type rule M-MIDI.10's own routing
    match already established (an existing momentary mapping's claim already
    spans both press and release), rather than a second, subtly different
    definition of "the same control" - see handleMessage's own comment for
    the exact rule and getLastCaptureConflictMappingId's own comment for how
    a caller learns a block happened at all.
*/
class MidiMappingManager final
{
public:
    // `learnTimeoutMs` defaults to the real "a few seconds" production
    // value below but is constructor-injectable so
    // MidiMappingManagerTests.cpp's timeout test can use a short one instead
    // of a real multi-second wait.
    explicit MidiMappingManager (uint32_t learnTimeoutMsIn = defaultLearnTimeoutMs) : learnTimeoutMs (learnTimeoutMsIn) {}

    // M-MIDI.4/M-MIDI.5: invoked synchronously from handleMessage(), once
    // per already-captured mapping a message matches, with that mapping's id
    // and a plain linear [0, 1] fraction of the message's value range (127
    // for a CC or note velocity, 16383 for pitch bend). Denormalizing that
    // fraction into the target param's actual (possibly logarithmic) range,
    // AND deciding whether this target is stepped (keep M-MIDI.4's jump
    // path) or continuous (feed ModulationRouter via M-MIDI.5's
    // getOrCreateMidiHeldValueCell), is deliberately the callback's job, so
    // this class stays free of any Graph/ParamDescriptor dependency. Unset
    // by default (a no-op, checked before every call) so tests that don't
    // care about routing don't need to supply one.
    using MappingTriggeredCallback =
        std::function<void (MidiMappingId mappingId, NodeId targetNodeId, uint32_t targetParamId, float normalizedValue)>;
    void setMappingTriggeredCallback (MappingTriggeredCallback callback) { mappingTriggered = std::move (callback); }

    // M-MIDI.5: fired whenever the mapping list's SHAPE changes in a way
    // ModulationRouter's published route table needs to know about (a new
    // mapping captured, or an existing one's amount/unipolar edited via
    // setMappingAmount/setMappingUnipolar below). NOT fired by
    // cancelLearn/checkLearnTimeout's timeout path, since neither touches
    // `mappings`. The owner (ProjectController, via MidiBridge's
    // constructor wiring) responds by rebuilding GraphModel's modulation
    // snapshot from the current mapping list, see
    // ProjectController::syncMidiModulationRoutes. Unset by default, same
    // no-op-if-unset contract as mappingTriggered above.
    using MappingsChangedCallback = std::function<void()>;
    void setMappingsChangedCallback (MappingsChangedCallback callback) { mappingsChanged = std::move (callback); }

    // M-MIDI.5: sets mapping `mappingId`'s bipolar depth, clamped to [-1, 1],
    // same clamp GraphModel::setEdgeAmount applies to Edge::amount. No-op
    // (logged) if `mappingId` doesn't resolve to a captured mapping. Fires
    // mappingsChanged on success.
    void setMappingAmount (MidiMappingId mappingId, float amount);

    // M-MIDI.5: sets mapping `mappingId`'s unipolar/bipolar toggle, same
    // contract as GraphModel::setEdgeUnipolar. No-op (logged) if
    // `mappingId` doesn't resolve to a captured mapping. Fires
    // mappingsChanged on success.
    void setMappingUnipolar (MidiMappingId mappingId, bool unipolar);

    // M-MIDI.6: the live-preview counterpart to setMappingAmount, same
    // previewEdgeAmount/setEdgeAmount split: updates the value (same [-1, 1]
    // clamp) but does NOT fire mappingsChanged, since the owner's
    // mappingsChanged handler now also persists the mapping list to
    // ProjectState (undo-tracked). Persisting on every pointer-move tick of
    // a knob drag would cost an undo step per tick. The caller
    // (MidiBridge's handlePreviewMidiMappingAmount) still explicitly
    // resyncs ModulationRouter itself afterward. No-op (logged) if
    // `mappingId` doesn't resolve to a captured mapping.
    void previewMappingAmount (MidiMappingId mappingId, float amount);

    // M-MIDI.9: sets mapping `mappingId`'s takeover mode, a discrete 3-way
    // choice, not a drag gesture, so unlike amount/unipolar there's no
    // separate live-preview variant. No-op (logged) if `mappingId` doesn't
    // resolve to a captured mapping. Fires mappingsChanged on success (same
    // commit-and-persist response every other mutation gets, even though
    // this field never affects ModulationRouter's route table).
    void setMappingTakeoverMode (MidiMappingId mappingId, MidiTakeoverMode mode);

    // M-MIDI.9: sets mapping `mappingId`'s relative-encoder flag. No-op
    // (logged) if `mappingId` doesn't resolve to a captured mapping. Fires
    // mappingsChanged on success. Resets relativeAccumulated back to
    // centered (0.5) on every toggle, either direction, so flipping this
    // mid-stream can't let a stale accumulated position (built up while the
    // OTHER mode was active) suddenly apply.
    void setMappingRelative (MidiMappingId mappingId, bool relative);

    // M-MIDI.10: sets mapping `mappingId`'s momentary/pad flag. No-op
    // (logged) if `mappingId` doesn't resolve to a captured mapping. Fires
    // mappingsChanged on success. No accumulator to re-center (unlike
    // setMappingRelative): momentary has no persistent runtime position,
    // every press/release is applied fresh.
    void setMappingMomentary (MidiMappingId mappingId, bool momentary);

    // M-MIDI.11: the id of the existing mapping a capture/re-learn attempt
    // most recently collided with and was blocked over (see handleMessage's
    // comment on the collision rule), or invalidMidiMappingId if the most
    // recent learn session either hasn't completed yet or completed cleanly.
    // Reset to invalid at the START of every beginLearn/beginRelearn call,
    // so a stale conflict from a prior session never bleeds into the next.
    // A caller (MidiBridge's midi-learn-state push) can read this once a
    // session's `learning` flag goes back to false and tell "captured" apart
    // from "blocked" without a separate event.
    [[nodiscard]] MidiMappingId getLastCaptureConflictMappingId() const noexcept { return lastCaptureConflictMappingId; }

    // M-MIDI.6: replaces the in-memory mapping list wholesale, to rehydrate
    // from ProjectState after a project load, undo, or redo (none of which
    // this class participates in; see this class's comment on why it's not
    // ValueTree-backed). Resets nextMappingId past every restored id, same
    // "ids never repeat, even across a reload" contract as
    // ProjectController::loadProjectFromFile for nextNodeId. Cancels any
    // in-progress learn session first, so a wholesale swap doesn't leave a
    // stale learn target pointing at a node that may no longer exist. Does
    // NOT fire mappingsChanged; the caller explicitly resyncs
    // ModulationRouter afterward as one follow-up step (see
    // MidiBridge::resyncMidiMappingsFromProjectState).
    void restoreMappings (std::vector<MidiMapping> restoredMappings);

    // Starts listening for the next CC/note-on/note-off/pitch-bend message
    // to bind to (targetNodeId, targetParamId). Replacing a learn already
    // in progress for a different target is allowed; the previous one is
    // abandoned, no mapping created for it. Always starts a
    // brand-new-mapping capture, even if a re-learn (see beginRelearn below)
    // was in progress: resets relearnTargetMappingId back to invalid, so the
    // next completed message appends a new mapping rather than overwriting
    // whatever the abandoned re-learn was for.
    void beginLearn (NodeId targetNodeId, uint32_t targetParamId);

    // Post-M-MIDI.11 addition: beginLearn's exact analogue for a MidiSwitch/
    // AudioSwitch input-select button. Binds to (targetNodeId, targetPortId)
    // instead of a param, and the resulting mapping carries targetKind ==
    // switchInput. Same "replacing an in-progress learn just abandons it"
    // and "always a fresh capture" contracts as beginLearn.
    void beginLearnForSwitchInput (NodeId targetNodeId, PortId targetPortId);

    // Button Macro addition: beginLearn's exact analogue for a Button Macro
    // button's Control Out port. Binds to (targetNodeId, targetPortId) the
    // same way beginLearnForSwitchInput does, and the resulting mapping
    // carries targetKind == buttonMacro (and is forced momentary == true on
    // capture, see MidiMappingTargetKind's comment). Same "replacing an
    // in-progress learn just abandons it" and "always a fresh capture"
    // contracts as beginLearn/beginLearnForSwitchInput.
    void beginLearnForButtonMacro (NodeId targetNodeId, PortId targetPortId);

    // M-MIDI.7: starts listening for the next CC/note-on/note-off/pitch-bend
    // message to REBIND an already-captured mapping's source, the "Relearn"
    // button on a mapping-panel row. Unlike beginLearn, the completing
    // message overwrites `mappingId`'s deviceIdentifier/channel/messageType/
    // number IN PLACE rather than appending a new mapping; its id, target,
    // amount, and unipolar are left untouched. learnTargetNodeId/
    // targetParamId are set from the existing mapping's target, so the usual
    // isLearning()/getLearnTargetNodeId()/getLearnTargetParamId() query
    // surface keeps working unchanged for a re-learn too. No-op (logged) if
    // `mappingId` doesn't resolve to a captured mapping.
    void beginRelearn (MidiMappingId mappingId);

    // M-MIDI.7: which mapping a currently-in-progress learn session is
    // REBINDING, or invalidMidiMappingId if this is a brand-new-mapping
    // capture (beginLearn) or no learn is in progress. Lets a caller (the
    // mapping-panel's per-row "Relearn" state, or pushMidiLearnStateEvent)
    // distinguish the two without duplicating the learning/target
    // bookkeeping beginLearn/beginRelearn already share.
    [[nodiscard]] MidiMappingId getRelearnMappingId() const noexcept { return relearnTargetMappingId; }

    // M-MIDI.7: the mapping-panel row's "✕" remove button. Erases
    // `mappingId` from the list outright (no undo here; the owner's
    // mappingsChanged handler persists the shorter list as one undo step via
    // ProjectController::persistMidiMappings). Cancels an in-progress
    // re-learn targeting this exact mapping first, if any. Fires
    // mappingsChanged on success (both the live ModulationRouter resync and
    // the persist; a full republish from the shorter list drops a removed
    // mapping's route with no special-casing). No-op (logged) if `mappingId`
    // doesn't resolve to a captured mapping.
    void removeMapping (MidiMappingId mappingId);

    // Cancels an in-progress learn with no mapping created. No-op if none
    // is in progress.
    void cancelLearn();

    // Feeds one already-drained MIDI message through. Two independent
    // things can happen, in this order:
    //  1. Routing (M-MIDI.4): every already-captured mapping this message
    //     matches (deviceIdentifier + channel + messageType + number, all
    //     exact) fires mappingTriggered, regardless of whether a learn
    //     session for some OTHER target is in progress, so an existing
    //     mapping keeps driving its target while a new one is learned.
    //  2. Learn capture (M-MIDI.3): if a learn is in progress and this
    //     message is a CC/note-on/note-off/pitch-bend, it completes the
    //     learn: a new MidiMapping is appended to getMappings() and learn
    //     state clears. The completing message does NOT also fire routing
    //     for the mapping it just created; routing only considers mappings
    //     that existed when this call started. M-MIDI.11: completion is
    //     BLOCKED instead (no mapping appended or rebound, learn state still
    //     clears) if this exact (deviceIdentifier, channel, number) is
    //     already claimed by another mapping's messageType, OR by the
    //     COMPLEMENTARY type of an existing MOMENTARY mapping (which already
    //     answers to both halves of a press/release pair, so a second
    //     mapping from either half would double-fire at runtime). A re-learn
    //     is checked against every mapping EXCEPT the one being rebound, so
    //     relearning a mapping onto its own current source is never blocked.
    //     getLastCaptureConflictMappingId() reports which mapping the block
    //     was against.
    // A message that's neither a CC/note/pitch-bend (aftertouch, clock,
    // sysex, ...) does neither and is ignored. `deviceIdentifier` is
    // whichever device MidiControllerHub currently has open (single-device
    // scope, per M-MIDI.2).
    void handleMessage (const juce::MidiMessage& message, const juce::String& deviceIdentifier);

    // Call once per tick (MidiBridge's 30Hz tick, alongside the drain
    // that feeds handleMessage above). Cancels an in-progress learn that's
    // been waiting longer than learnTimeoutMs with no matching message
    // arriving.
    void checkLearnTimeout();

    [[nodiscard]] bool isLearning() const noexcept { return learning; }
    [[nodiscard]] NodeId getLearnTargetNodeId() const noexcept { return learnTargetNodeId; }
    [[nodiscard]] uint32_t getLearnTargetParamId() const noexcept { return learnTargetParamId; }

    // Post-M-MIDI.11 addition: which kind of target the in-progress learn
    // session is binding to, and (only meaningful when getLearnTargetKind()
    // == switchInput) which port. MidiSwitchInputRow/AudioSwitchInputRow's
    // "listening" ring reads these instead of getLearnTargetParamId().
    [[nodiscard]] MidiMappingTargetKind getLearnTargetKind() const noexcept { return learnTargetKind; }
    [[nodiscard]] PortId getLearnTargetPortId() const noexcept { return learnTargetPortId; }

    [[nodiscard]] const std::vector<MidiMapping>& getMappings() const noexcept { return mappings; }

private:
    // "Timeout after a few seconds with no input" per the plan; 8s gives a
    // real hardware gesture (reach over, find the knob, move it) comfortable
    // room without leaving learn mode open indefinitely.
    static constexpr uint32_t defaultLearnTimeoutMs = 8000;

    const uint32_t learnTimeoutMs;

    bool learning = false;
    NodeId learnTargetNodeId = invalidNodeId;
    uint32_t learnTargetParamId = 0;
    MidiMappingTargetKind learnTargetKind = MidiMappingTargetKind::param;
    PortId learnTargetPortId = 0;
    uint32_t learnDeadlineMs = 0;

    // M-MIDI.7: invalidMidiMappingId while `learning` is a brand-new-mapping
    // capture (beginLearn) or no learn is in progress; the mapping being
    // rebound while `learning` is a re-learn (beginRelearn). Reset to
    // invalid by beginLearn, cancelLearn, AND the capture-completion branch
    // of handleMessage: every path that can end a learn session clears it,
    // so it's never left pointing at a mapping a later unrelated learn
    // session shouldn't touch.
    MidiMappingId relearnTargetMappingId = invalidMidiMappingId;

    // M-MIDI.11: see getLastCaptureConflictMappingId's comment. Cleared (set
    // back to invalid) at the start of beginLearn/beginRelearn, set to the
    // colliding mapping's id by handleMessage's capture-completion branch
    // when it blocks. Never touched anywhere else, so it's a
    // "most recent capture attempt" signal, not tied to any mapping's
    // lifecycle (removing the mapping it refers to does not clear it).
    MidiMappingId lastCaptureConflictMappingId = invalidMidiMappingId;

    std::vector<MidiMapping> mappings;

    // M-MIDI.5: monotonic, never recycled, same "ids never repeat" contract
    // as ProjectController::nextNodeId, needed now that a mapping's id is a
    // real externally-referenced key (ModulationRouter's midiSourceCells
    // map, setMappingAmount/Unipolar's lookup below).
    MidiMappingId nextMappingId = 1;

    MappingTriggeredCallback mappingTriggered;
    MappingsChangedCallback mappingsChanged;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiMappingManager)
};

} // namespace loom
