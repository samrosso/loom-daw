#pragma once

#include "AutomationCurve.h"
#include "GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <unordered_map>

namespace loom
{

class ParameterizedNode;

/**
    RT-safe delivery of Control-rate modulation (an LFO's output, say) into
    another node's parameter, once per audio block, additively and with a
    per-connection depth — see AGENTS.md/the modulation-system plan for the
    product shape. Owned by GraphModel, driven once per block by
    LoomAudioEngine right after graph.processBlock().

    GraphModel's own edge/topology maps are message-thread-only and, unlike
    juce::AudioProcessorGraph's internal render sequence (which JUCE
    double-buffers for exactly this reason), aren't safe to read from the
    audio thread. This class is the RT-safe side channel that closes that
    gap, in two parts:

    - A triple-buffered table of "resolved routes" (message thread writes
      via publish(), audio thread reads via deliverBlock()). NOT the naive
      "3 fixed slots plus one atomic published-index, writer round-robins
      through them" shape this class started with (the shape
      PianoRollProcessor.h's own DESIGN NOTE describes and still uses) -
      that scheme is only safe if the writer can never publish 3 times
      while a single deliverBlock() call is still in progress, which is an
      assumption, not a guarantee: a real gesture (dragging the
      modulation-amount knob, say) fires previewEdgeAmount -> setEdgeAmount
      -> republishModulationRoutes -> publish() on every pointer-move tick,
      easily dozens of times a second, and a background-thread stress test
      exercising exactly that (GraphModelTests.cpp's
      runModulationConcurrencyStressTest) reproducibly crashed against it -
      the writer lapping the reader and both threads touching the same
      slot at once, torn reads of a Node::Ptr among them. Fixed here with
      the standard lock-free triple-buffer *exchange* scheme instead
      (Fabian Giesen's, aka the "GDC" pattern): the writer and reader each
      privately and exclusively own one buffer at a time; the single
      buffer neither currently owns is handed off between them via one
      atomic exchange() on a packed [index:dirty] state word, so ownership
      of any given buffer transfers atomically and instantaneously - there
      is never a moment where both threads believe they own the same one.
      See publish()/deliverBlock()'s own comments for the exact protocol.

    - Two lifetime problems a plain triple buffer doesn't solve on its own,
      because a route needs live *pointers*, not just plain data:
        1. A route's target lives inside another node's juce::AudioProcessor,
           which GraphModel::removeNode() can destroy at any time. Solved by
           holding a juce::AudioProcessorGraph::Node::Ptr per route -
           AudioProcessorGraph::Node is itself a ReferenceCountedObject, so
           this is the exact mechanism the graph's own render sequence
           already relies on to keep a node alive under concurrent
           mutation/processBlock, reused here rather than reinvented.
        2. A route's source value (the LFO's current output) and a target
           param's live base value both need a stable address a route can
           point at *before* the corresponding node is even guaranteed to
           still exist by the time a stale-by-one-block snapshot is read.
           Solved by never storing these values inside a live AudioProcessor
           at all: getOrCreateSourceValueCell/getOrCreateBaseValueCell
           lazily allocate a small, permanently-stable heap cell per
           (node, [param/port]) here, in the router itself, and hand routes a
           raw pointer into it. These cells are deliberately never freed,
           even after the owning node is removed - node ids never recycle
           (ProjectController::nextNodeId is monotonic), and leaking a
           float-sized atomic per historical mapping is free compared to
           the alternative of having to prove it's safe to reclaim one
           while some stale route might still reference it.

    deliverBlock() runs after graph.processBlock() computed the block, so
    without compensation a route would deliver the *previous* block's
    source value (one block of scheduling latency). That is now removed:
    deliverBlock() delivers a one-block-ahead LINEAR EXTRAPOLATION of the
    source signal instead (2*current - previous, per sample), clamped to
    the source's own declared native range so a sharp corner can't
    overshoot past anything the source could really output. SourceValueBlock
    keeps the previous block's samples for this; extrapolation is skipped
    for a MIDI-mapping route (a doubled CC jump would overshoot an audible
    target), for the first block a source publishes, and for a block that
    is flat end-to-end (a static source, or a sample-and-hold between steps
    - linearly extrapolating a hold IS the overshoot to avoid). See
    predictedSourceSample() in the .cpp.

    deliverBlock() resolves each route's contribution per sample (not once
    per block) whenever its source genuinely varied within the block, OR
    whenever a contributing route's source is set to Quality = High
    (ModulationRoute::forcePerSample, from the source node's
    kControlSourceQualityParamId) - see SourceValueBlock's own comment for
    why a single scalar isn't enough - and hands the result to the target
    via ParameterizedNode::setParamValueRamp (see ParameterizedNode.h) so a
    target whose smoothed params are ModulatableParam-backed (every native
    node with a modulatable knob today) can track it sample-for-sample
    rather than stepping once per block. A cheap change-gated fallback (a
    single setParamValue() call, exactly this class's pre-per-sample
    behaviour) is used whenever a route's source barely moved within the
    block and no route forces per-sample, so the added per-sample cost is
    paid only by routes that are actually modulating audibly or explicitly
    asked for it.
*/

// A source's real per-sample output for the block most recently rendered -
// not just its final value. deliverBlock() needs this (rather than a single
// scalar) to reproduce a fast modulation source's actual shape: a
// free-running 20Hz LFO at 48kHz completes ~2.4 cycles within one
// 512-sample block, so interpolating between two block-boundary scalars
// would flatten the waveform into a near-straight line rather than
// reproduce it. Every source processor (Lfo/NoiseModulator)
// already computes a true per-sample value internally via its own phase
// accumulator - this cell just stops discarding it before publishing.
//
// Owned by ModulationRouter via getOrCreateSourceValueCell, same
// never-freed/router-owned-cell lifetime contract as every other cell type
// in this file (see class comment). Unlike baseValueCells/liveValueCells,
// which genuinely are written from the message thread (a user's knob edit;
// deliverBlock's own UI-readout write) and so must stay plain
// std::atomic<float>, this cell has no cross-thread hazard at all: it's
// written directly by the source processor's own processBlock() and read
// directly by deliverBlock(), and both calls happen on the audio thread,
// in the same callback, strictly sequentially - LoomAudioEngine calls
// graph.processBlock() (which is what actually calls the source's
// processBlock()) and only then deliverBlock(), never the reverse, never
// concurrently. A plain (non-atomic) struct is correct here, not just
// convenient.
struct SourceValueBlock
{
    // A generous upper bound on samples-per-block - real-time audio
    // devices in practice never approach this (an 8192-sample buffer is
    // ~170ms at 48kHz, far outside anything a real-time DAW session would
    // practically choose), so a fixed capacity here means this array never
    // needs to be resized or reallocated on the audio thread - same
    // "bounded so nothing here ever allocates" precedent
    // ModulationSnapshot::maxRoutes already established below.
    static constexpr int maxSamples = 8192;

    std::array<float, maxSamples> samples {};
    int numSamples = 0;   // how many of `samples` are valid for the last-rendered block; 0 = never published

    // The block BEFORE `samples` - deliverBlock() copies samples ->
    // previousSamples at its own tail, once per source cell, so on the next
    // callback it has both blocks N-1 and N in hand and can deliver a
    // one-block-ahead linear extrapolation (2*N - (N-1)) instead of the
    // block-stale value N. previousNumSamples == 0 means "no history yet"
    // (first block a source publishes), in which case no extrapolation
    // happens. Audio-thread only, same as `samples` - see this struct's own
    // comment.
    std::array<float, maxSamples> previousSamples {};
    int previousNumSamples = 0;

    // False for a source whose output is steps and holds driven by outside
    // events (MidiToControl): its next block cannot be guessed from the last
    // two, and 2*cur - prev doubles every step and overshoots every glide.
    // predictedSourceSample() then delivers the current block as is, like a
    // MIDI-mapping route. Written by the source's own processBlock, same
    // thread as deliverBlock(), so plain.
    bool extrapolate = true;

    // Convenience: the block's final sample - exactly what this cell used
    // to hold back when it was a single scalar. 0.0f if nothing has been
    // published yet, matching the old cell's own 0.0f-initialized default.
    float last() const noexcept { return numSamples > 0 ? samples[(size_t) numSamples - 1] : 0.0f; }
};

// Resolved once, message-thread-only (GraphModel::resolveParamTarget), from
// a live juce::AudioProcessor + paramId - the same dispatch
// GraphModel::setParam already performs for a live user edit. Exactly one
// of the two pointers is non-null. Cached in a ModulationRoute rather than
// re-resolved every audio block.
struct ResolvedParamTarget
{
    ParameterizedNode* nativeTarget = nullptr;
    uint32_t nativeParamId = 0;
    juce::AudioProcessorParameter* pluginTarget = nullptr;
};

// Resolves `processor`'s parameter `paramId` to whichever of the two
// dispatch shapes this codebase's live processors use (see
// ParameterizedNode.h) - a native node implementing ParameterizedNode, or a
// plugin instance's own juce::AudioProcessorParameter (in-process or
// sandboxed - see SandboxedPluginNode::pushParamValue). Both pointers null
// if paramId doesn't resolve to anything on `processor`.
[[nodiscard]] ResolvedParamTarget resolveParamTarget (juce::AudioProcessor& processor, uint32_t paramId);

// Pushes `value` into whichever target resolveParamTarget found - a no-op
// if neither pointer is set. Callable from any thread per both dispatch
// targets' own contracts (SmoothedValue::setTargetValue /
// AudioProcessorParameter::setValue - see SandboxedPluginNode::
// pushParamValue's identical "lock-free atomic store" claim for the
// sandboxed-plugin case).
void applyResolvedValue (const ResolvedParamTarget& target, float value);

// A param value as a fraction of its knob's sweep, [0, 1]: linear in the
// range, or along the knob's logarithmic taper (the same curve
// ui/src/lib/knob/Knob.tsx draws). Arrangement automation stores its
// curves in this space.
[[nodiscard]] float paramValueToFraction (float value, juce::Range<float> range, bool logarithmic) noexcept;

// paramValueToFraction's inverse: a fraction of the knob's sweep back to a
// value in `range`.
[[nodiscard]] float paramFractionToValue (float fraction, juce::Range<float> range, bool logarithmic) noexcept;

// The depth math every route shares, pulled out so the automation recorder
// computes the exact value the audio side delivers (the removed spec 2026-11-07-automation-record-design (git history), "MIDI controller hook").
//
// One route's contribution for one source sample, in the space the sum
// happens in: a fraction of the sweep for a logarithmic target, value units
// otherwise. A bipolar source is halved, so full depth swings half the
// knob's travel either side; a unipolar one is first mapped to [0, 1] of
// `sourceRange`.
[[nodiscard]] float modulationContribution (float sourceSample, float amount, bool unipolar, juce::Range<float> sourceRange,
                                            juce::Range<float> targetRange, bool logarithmic) noexcept;

// `base` plus a summed contribution, clamped to `range`, in value units.
[[nodiscard]] float applyModulationSum (float base, float sum, juce::Range<float> range, bool logarithmic) noexcept;

struct ModulationRoute
{
    // Keeps the target's live AudioProcessor alive for as long as this
    // route sits in a still-readable published slot - see this file's
    // class comment.
    juce::AudioProcessorGraph::Node::Ptr targetNode;
    ResolvedParamTarget target;

    // Both point into cells this ModulationRouter owns (see
    // getOrCreate*ValueCell) - never into memory owned by a live
    // AudioProcessor. See this file's class comment for why.
    const SourceValueBlock* sourceValue = nullptr;   // the source's real per-sample output for the last block
    std::atomic<float>* baseValue = nullptr;             // the target param's live "knob" value

    // UI-display-only: deliverBlock() publishes the exact post-clamp value it
    // just wrote into the target here too, so the frontend can poll "what is
    // this modulated param's live value right now" (ProjectController::
    // pollAllNodeState()'s modulation scan) without reading it back off the live
    // AudioProcessor/plugin - which would need a dispatch as heavy as
    // resolveParamTarget just to read, and still couldn't distinguish "the
    // router wrote this" from "the plugin's own GUI/automation wrote this"
    // the way syncPluginParams() needs to (see that method's own comment on
    // why it must NOT treat a modulated param's live value as a base change).
    // Same cell-per-(nodeId,paramId) shape as baseValue, never freed.
    std::atomic<float>* liveValue = nullptr;

    float amount = 0.0f;              // bipolar depth, fraction of the target's range

    // Mirrors the SOURCE node's "Quality" param (kControlSourceQualityParamId):
    // when set, deliverBlock() always resolves this route's target per sample
    // (the "expensive path") regardless of whether the source's own block
    // happened to vary enough to trip the automatic flatness gate. Set by
    // GraphModel::republishModulationRoutes from the source's descriptor.
    bool forcePerSample = false;

    // Live-edited override for `amount` - see
    // ModulationRouter::getOrCreateEdgeAmountCell's own comment.
    // deliverBlock() reads through this when non-null instead of the
    // snapshot-frozen `amount` above, so a live preview drag doesn't need
    // a full republishModulationRoutes() every tick. Only set for a route
    // built from a real Control edge (not a MIDI Learn mapping - those
    // have no EdgeId to key a cell by).
    std::atomic<float>* amountCell = nullptr;

    // Audio-thread-written, message-thread-read: this route's OWN final-
    // sample contribution for the block just delivered, in FRACTION space -
    // roughly [-1, 1] for a unipolar route at full depth and full source
    // excursion, [-0.5, 0.5] for a bipolar one (see depthScale's own comment
    // in deliverBlock() for why bipolar is halved) - deliberately NOT the
    // real target-range-unit contribution added into the target's actual
    // sum (deliverBlock()'s own `contribution`, which for a non-logarithmic
    // target could be anything from a fraction of a dB to thousands of Hz
    // depending what it's modulating). A consumer with no way to know each
    // edge's own target range - the canvas Signal Field background this
    // exists for - needs the unitless fraction, not raw units it has no
    // reference to normalize by. Distinct from `amountCell` above, which is
    // the user-facing depth knob's live value, not the actual flowing
    // signal - a Control edge with amount fixed at 1.0 still has a
    // `contributionCell` that swings with its source's live output, while
    // `amountCell` for that same edge sits perfectly still. Only set for a
    // route built from a real Control edge, same "no EdgeId, no cell"
    // restriction amountCell itself already documents.
    std::atomic<float>* contributionCell = nullptr;

    juce::Range<float> targetRange;   // for clamping the summed result

    // Mirrors the target param's own ParamDescriptor::logarithmic (see its
    // comment) — deliverBlock() branches on this to sum this route's
    // contribution in logarithmic-fraction space rather than raw linear
    // units, so `amount` reads as a consistent percentage of the knob's
    // rotation regardless of where `base` currently sits.
    bool logarithmic = false;

    // Mirrors Edge::unipolar (see its own comment) — deliverBlock() remaps
    // this route's source sample to a [0, 1] fraction of `sourceRange`
    // before applying `amount` whenever this is set, so the route only
    // ever pushes the target away from base in one direction instead of
    // swinging both ways.
    bool unipolar = false;

    // Mirrors the source port's own PortDescriptor::controlRangeMin/Max
    // (see its comment) — the native value range the connected source
    // actually publishes. Only consulted when `unipolar` is set (the
    // `unipolar == false`/bipolar path uses the raw source sample directly,
    // completely unchanged from this class's original behaviour). Defaults
    // to [-1, 1] to match PortDescriptor's own default — the range every
    // current Control source (Lfo/NoiseModulator/Macro) actually publishes,
    // see controlSourceRange()'s own comment in GraphTypes.h.
    juce::Range<float> sourceRange { -1.0f, 1.0f };

    // M-MIDI.5: both non-null only for a route generated from a MIDI Learn
    // mapping rather than a real Control edge — see ModulationRouter::
    // getOrCreateMidiHeldValueCell's own comment. deliverBlock() refreshes
    // `sourceValue`'s single sample from `midiHeldValue`, on the audio
    // thread, immediately before reading it in the SAME per-route pass —
    // a separate, non-const pointer to the identical SourceValueBlock
    // `sourceValue` already points to, needed purely because `sourceValue`
    // itself is typed const (ModulationRouter never writes it for any
    // other route — only the owning source node's own processBlock()
    // does; a MIDI route is the one case ModulationRouter writes its own
    // source value, so it needs its own non-const pointer to do that
    // through, rather than the generic accumulation loop below needing to
    // know or care).
    const std::atomic<float>* midiHeldValue = nullptr;
    SourceValueBlock* midiSourceValueBlockForRefresh = nullptr;
};

// Arrangement automation (the removed spec 2026-11-05-arrangement-automation-design (git history)): one automated param. Unlike a ModulationRoute it
// does not add to the knob's base value, it replaces it: inside a clip, the
// curve IS the base, and any Control edge or MIDI mapping on the same param
// still adds on top. Outside every clip, while stopped, or while detached,
// the knob's own base value applies.
struct AutomationRoute
{
    juce::AudioProcessorGraph::Node::Ptr targetNode;   // keeps the target alive, as ModulationRoute does
    ResolvedParamTarget target;
    std::atomic<float>* baseValue = nullptr;            // the knob's own value, used outside clips
    std::atomic<float>* liveValue = nullptr;            // UI readout, same cell ModulationRoute::liveValue uses
    juce::Range<float> targetRange;
    bool logarithmic = false;

    // False while a live knob move detached the lane: the knob wins until
    // Stop or Resume republishes it attached.
    bool attached = true;

    // DESIGN NOTE, shared_ptr on the audio thread: built on the message
    // thread and never copied or released by deliverBlock(). A snapshot slot
    // is only ever overwritten inside publish(), on the message thread, so
    // the last reference to a curve always drops there too.
    std::shared_ptr<const AutomationCurve> curve;
};

// Where the transport will be for the delivery deliverBlock() prepares: the
// position right after the pass just rendered, so automation reaches the
// next pass on time instead of one pass late.
struct AutomationClock
{
    bool playing = false;
    double ppq = 0.0;
    double beatsPerSample = 0.0;
    int numSamples = 0;   // length of the next pass
};

struct ModulationSnapshot
{
    // Generous for a hand-authored graph - PianoRollProcessor::maxNotes
    // (256) is the closest precedent for "bounded but roomy," and a session
    // with 64 simultaneous modulation connections is already an extreme
    // outlier for this app. Bounded so deliverBlock() never allocates.
    static constexpr int maxRoutes = 64;
    std::array<ModulationRoute, maxRoutes> routes;
    int count = 0;

    // One per automation lane: arrangementLimits::maxAutomationLanes.
    static constexpr int maxAutomations = 32;
    std::array<AutomationRoute, maxAutomations> automations;
    int automationCount = 0;
};

class ModulationRouter
{
public:
    ModulationRouter() = default;

    // Message-thread only. Rebuilds and republishes the whole route table -
    // called by GraphModel whenever Control topology or a route's amount
    // changes (connect/restoreEdge/disconnect/removeNode/setControlTarget/
    // setEdgeAmount). Batches the same way every other topology mutation in
    // this codebase does (once per gesture/call, never per audio block) -
    // though, unlike those, can still legitimately fire many times a
    // second during a knob-drag gesture (previewEdgeAmount), which is
    // exactly the load this class's own comment describes needing a real
    // lock-free exchange for rather than a naive round-robin.
    //
    // Writes `next` into whichever buffer this thread currently privately
    // owns (writeSlot), then atomically exchanges that buffer's index for
    // the shared "spare" slot's - the exchange result becomes this thread's
    // new writeSlot for next time. See this file's class comment for why.
    void publish (ModulationSnapshot next);

    // Audio-thread only, called once per block by LoomAudioEngine right
    // after graph.processBlock(). Groups routes sharing the same target
    // (multiple incoming Control edges into one param) and sums their
    // contributions before writing once per target - a naive per-route
    // apply would have a second incoming edge overwrite, not add to, the
    // first.
    //
    // Before reading, claims whatever's newest via the same exchange
    // protocol publish() uses, in the opposite direction: hands away this
    // thread's currently-owned buffer (readSlot) as the new shared spare,
    // and takes back whatever the exchange returns as the new readSlot.
    // Wait-free (a single exchange(), no retry loop) and safe to call even
    // when nothing new was published since the last call - it just claims
    // the same buffer back.
    //
    // The clock tells automation routes where the next pass starts. The
    // no-argument form is a stopped clock: every automated param sits at
    // its knob value.
    void deliverBlock() noexcept { deliverBlock (AutomationClock {}); }
    void deliverBlock (const AutomationClock& clock) noexcept;

    // Audio-thread only. Reads the audio thread's own claimed snapshot, so a
    // newly published route takes effect on the callback after deliverBlock()
    // claims it.
    [[nodiscard]] bool hasRoutesOnAudioThread() const noexcept
    {
        const auto& slot = slots[(size_t) readSlot];
        return slot.count > 0 || slot.automationCount > 0;
    }

    // Message-thread only: lazily allocates (or returns the existing)
    // stable cell for (nodeId, paramId)'s live base/"knob" value, or for a
    // source node's (nodeId, portId) live output value. Never freed - see
    // this file's class comment.
    //
    // Keyed by port, not just node, since a source could in principle
    // declare more than one Control Out port (each would need its own
    // independently-addressable cell) - every current source (LfoProcessor,
    // NoiseModulatorProcessor) only has one, so this just always passes that
    // port's own id here; nothing about this scheme is LFO-specific.
    [[nodiscard]] std::atomic<float>* getOrCreateBaseValueCell (NodeId nodeId, uint32_t paramId);

    // Message-thread creates/looks up, audio-thread reads every block - a
    // live-edited amount for one Control edge, independent of the
    // snapshot rebuild republishModulationRoutes() would otherwise
    // require. Mirrors getOrCreateBaseValueCell's own "persistent cell
    // survives a snapshot republish" precedent - see that method's own
    // comment. Never freed - EdgeIds are monotonic and never reused
    // within a session.
    [[nodiscard]] std::atomic<float>* getOrCreateEdgeAmountCell (EdgeId edgeId);

    // Same lazy-allocate/never-freed contract as getOrCreateEdgeAmountCell
    // just above, for ModulationRoute::contributionCell - see its own
    // comment for how the two differ (depth knob vs. actual flowing value).
    [[nodiscard]] std::atomic<float>* getOrCreateEdgeContributionCell (EdgeId edgeId);
    [[nodiscard]] SourceValueBlock* getOrCreateSourceValueCell (NodeId nodeId, PortId portId);

    // Message-thread only: same lazy-allocate contract as the two above, for
    // ModulationRoute::liveValue - see its own comment.
    [[nodiscard]] std::atomic<float>* getOrCreateLiveValueCell (NodeId nodeId, uint32_t paramId);

    // M-MIDI.5: a MIDI Learn mapping's own virtual-source cell, keyed by
    // MidiMapping::id (not (nodeId, paramId) - a target can carry more than
    // one mapping, each needing its own independent value/amount/unipolar,
    // same reasoning multiple real Control edges into one target already
    // need independent baseValue/sourceValue pairing per edge, not per
    // target). Unlike every other source cell in this file (all written
    // from a live AudioProcessor's own processBlock(), audio-thread only),
    // getOrCreateMidiHeldValueCell's atomic is written from the MESSAGE
    // thread - ProjectController::updateMidiMappingSourceValue, called
    // synchronously from MidiMappingManager's mappingTriggered callback the
    // instant a matching MIDI message arrives. That's exactly why this
    // needs a genuine atomic staging cell rather than writing straight into
    // a SourceValueBlock the way every other source does: SourceValueBlock
    // is documented (see its own class comment) as a plain, non-atomic
    // struct specifically because every existing writer is audio-thread
    // only - writing into it from the message thread here would be a real,
    // unsynchronized data race. getOrCreateMidiSourceValueBlock's block is
    // the audio-thread-only "final" cell deliverBlock()'s existing
    // per-route accumulation loop actually reads (via ModulationRoute::
    // sourceValue, identical to every other source) - deliverBlock() itself
    // refreshes it from this atomic once per block, on the audio thread,
    // before that loop runs, so the loop needs zero changes to also handle
    // a MIDI-driven route. A flat, single-sample block each refresh is
    // exactly right for a source that only changes at message-arrival
    // granularity, not per-sample - deliverBlock()'s own existing "flat
    // within this block" cheap path handles that correctly already.
    // Message-thread call, called from the mappingTriggered callback.
    [[nodiscard]] std::atomic<float>* getOrCreateMidiHeldValueCell (uint32_t mappingId);

    // Message-thread only, called from GraphModel::republishModulationRoutes()
    // when building a route for a MIDI-mapped target - see
    // getOrCreateMidiHeldValueCell's own comment for the write side and for
    // why this is a SEPARATE block from that atomic rather than the same
    // cell serving both roles.
    [[nodiscard]] SourceValueBlock* getOrCreateMidiSourceValueBlock (uint32_t mappingId);

    // Message-thread only, read-only: ProjectController::pollAllNodeState()'s
    // modulation scan. Non-mutating on purpose (unlike the getOrCreate* calls above,
    // which republishModulationRoutes() uses while building routes) - a
    // param with no route ever built against it (mod toggled on, nothing
    // wired in yet) correctly reports "nothing to show" rather than
    // conjuring a stale zero-valued cell into existence just by being asked.
    [[nodiscard]] std::optional<float> tryGetLiveValue (NodeId nodeId, uint32_t paramId) const;

    // Same non-mutating contract as tryGetLiveValue just above, for
    // ModulationRoute::contributionCell - a Control edge with no route
    // ever built against it (not yet targeting a param) correctly reports
    // "nothing to show" rather than conjuring a stale zero-valued cell.
    [[nodiscard]] std::optional<float> tryGetEdgeContribution (EdgeId edgeId) const;

private:
    // Three physical buffers. At any instant, exactly one is exclusively
    // owned by the writer (writeSlot, message-thread only), exactly one is
    // exclusively owned by the reader (readSlot, audio-thread only), and
    // the remaining one is the shared "spare," referenced only by
    // spareSlotState - see this file's class comment for the protocol that
    // keeps those three sets from ever overlapping.
    std::array<ModulationSnapshot, 3> slots;

    // Packed [index:2 bits][dirty:1 bit] state for the spare slot -
    // exchanged (never merely loaded-then-stored) by both publish() and
    // deliverBlock(), which is what makes the handoff atomic: whichever
    // thread's exchange() runs first indivisibly claims the spare and
    // leaves its own former buffer as the new spare for the other side.
    // dirty=1 means "this is unread data from a publish()," used only by
    // deliverBlock() to decide whether claiming the spare is worthwhile;
    // publish() always sets it (a write is always "new"), deliverBlock()
    // always clears it (a read makes the buffer it gives away "already
    // seen," even though a fresh publish() can immediately re-dirty it -
    // that's fine, the next deliverBlock() call will pick it up).
    static constexpr uint8_t dirtyBit = 0b001;
    static constexpr int indexShift = 1;
    std::atomic<uint8_t> spareSlotState { 0u };   // slot 0, not dirty - matches writeSlot/readSlot's initial 1/2 below

    int writeSlot = 1;   // message-thread only
    int readSlot = 2;    // audio-thread only

    // (nodeId, paramId) for base/live value cells, or (nodeId, portId) for
    // source value cells - same plain "two ids" shape either way, so one key
    // type serves both without needing to be told which it's keying.
    struct ParamKey
    {
        NodeId nodeId;
        uint32_t paramId;
        bool operator== (const ParamKey& other) const noexcept
        {
            return nodeId == other.nodeId && paramId == other.paramId;
        }
    };

    struct ParamKeyHash
    {
        size_t operator() (const ParamKey& k) const noexcept
        {
            return std::hash<NodeId>{} (k.nodeId) ^ (std::hash<uint32_t>{} (k.paramId) << 1);
        }
    };

    std::unordered_map<ParamKey, std::unique_ptr<std::atomic<float>>, ParamKeyHash> baseValueCells;
    std::unordered_map<EdgeId, std::unique_ptr<std::atomic<float>>> edgeAmountCells;
    std::unordered_map<EdgeId, std::unique_ptr<std::atomic<float>>> edgeContributionCells;
    std::unordered_map<ParamKey, std::unique_ptr<SourceValueBlock>, ParamKeyHash> sourceValueCells;
    std::unordered_map<ParamKey, std::unique_ptr<std::atomic<float>>, ParamKeyHash> liveValueCells;

    // M-MIDI.5: see getOrCreateMidiHeldValueCell's own comment. One entry
    // per MidiMapping::id ever captured this session, never freed (same
    // "never freed" contract as every cell above), keyed flat by mapping id
    // rather than the (nodeId, paramId)-shaped ParamKey the maps above use,
    // since a mapping id already uniquely identifies both this cell and
    // (indirectly) whichever target it currently names.
    struct MidiSourceCell
    {
        std::atomic<float> heldValue { 0.0f };   // message-thread writes
        SourceValueBlock block;                    // audio-thread-only, refreshed from heldValue each block
    };
    [[nodiscard]] MidiSourceCell& getOrCreateMidiSourceCell (uint32_t mappingId);
    std::unordered_map<uint32_t, std::unique_ptr<MidiSourceCell>> midiSourceCells;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ModulationRouter)
};

} // namespace loom
