#pragma once

#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SyncRelock.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    A free-running or tempo-synced control-rate source, backing
    NodeKind::Lfo. No audio buses at all (confirmed against
    juce::AudioProcessorGraph::createRenderingOpsForNode - every node still
    gets a process op and a processBlock() call every block regardless of
    its channel/MIDI count, so a fully bus-less node is not a special case
    JUCE needs to be told about) - its only output is a plain bipolar float
    in [-1, 1], written every sample into an externally-owned per-block
    cell (see setOutputCell and ModulationRouter::SourceValueBlock) that
    ModulationRouter reads once per block - the whole block's worth of
    samples, not just the last one, so a fast LFO's real waveform shape
    survives into deliverBlock() rather than collapsing to one scalar.
    That output never reaches
    another node through GraphModel::wireLiveConnection's audio/MIDI paths
    at all - only via ModulationRouter. It does, however, *accept* MIDI:
    one "Retrigger" input port (acceptsMidi() == true), wired the ordinary
    wireLiveConnection MIDI way like a plugin's MIDI In - see the retrigger
    DESIGN NOTE below. producesMidi() stays false; this node never emits
    MIDI of its own.

    Port/param ids match ProjectController::buildDescriptor's
    NodeKind::Lfo case exactly - see GainProcessor.h for the same
    convention on a simpler node.

    DESIGN NOTE, output cell ownership: currentValue deliberately doesn't
    live on this object. If it did, a route holding a raw pointer to it
    (ModulationRouter::ModulationRoute::sourceValue) would dangle the
    instant this node is removed while a stale-by-one-block snapshot slot
    still referenced it - GraphModel::removeNode() destroys this processor
    with no Node::Ptr protecting it the way a route's *target* is
    protected. Instead, GraphModel hands this node a pointer into a cell
    ModulationRouter itself owns (and never frees) via setOutputCell(),
    exactly the same "route points into router-owned memory, never into a
    live AudioProcessor" scheme the router's own class comment describes
    for the target side's base-value cell.

    DESIGN NOTE, tempo sync: reads getPlayHead() exactly like
    PianoRollProcessor, falling back to 120 BPM if no host position is
    available - a reasonable default for a control source with (as yet) no
    listener, not the "stay silent" contract a dropped audio block would
    need. Phase resets to 0 in prepareToPlay() as a last-resort default,
    but whenever a real host position IS available it also drives phase
    directly, mirroring PianoRollProcessor/SequencerProcessor/
    MidiSwitchProcessor's own getIsPlaying()/ppq-position gating rather than
    always free-running from this processor's own construction moment:
    while the transport is stopped, phase is pinned to 0 every block (not
    merely left wherever it was), matching TransportState::stop()'s own
    "position resets to zero, not merely freezes" contract - see that
    class's comment - so every LFO genuinely restarts from the top the next
    time Play is pressed, together. The first block after playback starts
    (freshly placed mid-playback, or just resumed from Stop) additionally
    locks phase onto the transport's own absolute position - beats-since-
    zero divided by the synced length in beats, or seconds-since-zero times
    Rate when free-running - so a newly-placed LFO starts already in phase
    with every other LFO at the same rate instead of restarting its own phase
    from its own placement moment. After that one-time lock, phase free-runs
    locally exactly as before (so MIDI retrigger, below, keeps working
    unchanged) until the next Stop/Play cycle re-locks it. With no host
    position available at all, none of this applies and phase just free-runs
    from 0 unconditionally, the original behaviour.

    DESIGN NOTE, MIDI retrigger: any Note On arriving on the Retrigger port
    resets phase to 0 at that event's own sample-accurate offset within the
    block - same merged per-sample-loop/MIDI-iterator shape SamplerProcessor::
    processBlock already established for note-accurate timing, reused here
    rather than batching every event to sample 0. A node with nothing wired
    into Retrigger simply never sees a Note On and free-runs exactly as
    before this feature existed.

    DESIGN NOTE, phase readout: currentPhase is a plain audio-thread-written,
    message-thread-read atomic (getCurrentPhase()), NOT one of
    ModulationRouter's stable cells - unlike outputCell, nothing holds a raw
    pointer to it across a block boundary (ProjectController::pollAllNodeState()'s
    LFO scan re-resolves the live processor by NodeId on every poll instead), so it
    doesn't need that scheme's lifetime protection. Purely a UI-visualizer
    readout (ui/src/nodes/LfoNode.tsx's waveform playhead); never read by
    any DSP path. Deliberately publishes raw `phase`, NOT the phase-offset
    DESIGN NOTE's `effectivePhase` below - see that note for why.

    DESIGN NOTE, phase offset: phaseOffsetParamId ("Phase", [0, 1) turns,
    default 0) is a constant added to the internal, transport-locked `phase`
    integrator - computed fresh per sample as `effectivePhase = wrap(phase +
    phaseOffset)` - rather than mutating `phase` itself. Every waveform
    formula consumes effectivePhase, so the real audio-rate output (and
    whatever it drives via ModulationRouter) genuinely shifts by this
    amount. currentPhase, however, is deliberately published from raw
    `phase`, not effectivePhase: the visualizer's playhead
    (ui/src/nodes/LfoNode.tsx) is meant to keep tracking the LFO's
    underlying running position - unaffected by Phase - while it's the
    drawn WAVEFORM SHAPE that translates left/right to show the offset
    instead (computed frontend-side from the Phase param's own live value,
    which the UI already has via the ordinary ParamKnob machinery - no
    extra backend plumbing needed for that). Left deliberately out of the
    tempo-sync/retrigger machinery above: it doesn't touch `phase` itself,
    so a retrigger's `phase = 0.0` still composes for free (the first
    sample after a retrigger simply reads as effectivePhase == phaseOffset,
    i.e. "start already offset into the cycle"), and two synced LFOs with
    different Phase values still share the same underlying transport-locked
    grid position, just with their outputs shifted apart.

    DESIGN NOTE, output amount/offset: amountParamId ("Amount", [-1, 1],
    default 1) and offsetParamId ("Offset", [-1, 1], default 0) are a final
    output-stage transform applied per sample after the waveform switch -
    `value = clamp(waveform * amount + offset, -1, 1)` - not a pre-waveform
    shape like Phase above. Amount is an attenuverter: 1 is unchanged, 0 is
    silent, negative inverts polarity. Offset is a DC bias in the port's own
    [-1, 1] output units. The clamp keeps the published signal inside the
    Mod Out port's declared bipolar range even when amount + |offset| would
    overshoot. Like Phase, currentPhase (the visualizer playhead) is
    deliberately left untouched - only the drawn waveform curve reflects
    Amount/Offset, computed frontend-side from those params' own live values
    via the ordinary ParamKnob machinery, no extra backend plumbing.
*/
class LfoProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Matches ProjectController::buildDescriptor's NodeKind::Lfo case - the
    // Control Out port GraphModel::addLiveNode looks up to wire this
    // processor's output cell (see ModulationRouter::
    // getOrCreateSourceValueCell's own "keyed by port, not just node"
    // comment for why this needs to be a named, look-up-able id rather than
    // an implicit "port 1" the two sides just have to agree on).
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t waveformParamId = 2;
    static constexpr uint32_t syncEnabledParamId = 3;

    // syncDivisionParamId's raw value IS the synced cycle length directly,
    // in beats (continuous, not a stepped index into a fixed division
    // table) - a 3-segment Bars.Beat.16th LengthField on the UI side (see
    // LfoNode.tsx's own bespoke Rate row), same "continuous Bars.Beat.16th
    // picker" migration MidiSwitch/AudioSwitch's own Grid param already
    // went through - see ProjectController::buildDescriptor's NodeKind::Lfo
    // case. The name (kept from the old fixed-division param, id
    // unchanged too) is a historical artifact, not a hint at the current
    // representation.
    static constexpr uint32_t syncDivisionParamId = 4;
    static constexpr uint32_t phaseOffsetParamId = 5;

    // Output-stage attenuverter + DC bias - see this class's "output
    // amount/offset" DESIGN NOTE. (500 = shared Quality param, so 6/7 are
    // the next free ids.)
    static constexpr uint32_t amountParamId = 6;
    static constexpr uint32_t offsetParamId = 7;

    enum class Waveform { Sine = 0, Triangle = 1, Square = 2, Saw = 3 };

    LfoProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread: the router's base-value cell for the synced Rate, so a
    // user edit of it re-locks the phase even while it is modulated. See
    // SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Message-thread only, called once by GraphModel::addLiveNode right
    // after this processor is constructed - see this class's own DESIGN
    // NOTE above. May be null (a node not yet fully wired up), guarded in
    // processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Message-thread-safe poll of this LFO's current cycle position, [0, 1)
    // - see this class's own "phase readout" DESIGN NOTE above.
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "LFO"; }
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
    std::atomic<int> waveform { 0 };       // Waveform, stored as int for atomic<>
    std::atomic<int> syncEnabled { 0 };    // 0/1, stepped
    std::atomic<float> syncLengthBeats { 1.0f };   // cycle length in beats, not an index - see syncDivisionParamId's own comment; default 1 beat = a quarter note
    std::atomic<float> phaseOffset { 0.0f };   // [0, 1) turns - see this class's "phase offset" DESIGN NOTE
    std::atomic<float> amount { 1.0f };   // [-1, 1] output attenuverter, applied before offset - see "output amount/offset" DESIGN NOTE
    std::atomic<float> offset { 0.0f };   // [-1, 1] DC bias added after amount; output then clamped to the port's [-1, 1]

    SourceValueBlock* outputCell = nullptr;   // never owned - see this class's DESIGN NOTE
    std::atomic<float> currentPhase { 0.0f };   // [0, 1) - see this class's "phase readout" DESIGN NOTE

    // Audio-thread only.
    double phase = 0.0;         // [0, 1)
    bool phaseLockedToTransport = false;   // see this class's "tempo sync" DESIGN NOTE
    PlayheadJumpDetector jumpDetector;   // arrangement panel: re-lock phase after a seek or loop wrap
    SyncRelockDetector syncRelock;       // re-lock after a user edit of the synced Rate or Sync, see SyncRelock.h
    RelockDeclick relockDeclick;
    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LfoProcessor)
};

} // namespace loom
