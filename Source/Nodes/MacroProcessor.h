#pragma once

#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    A bank of 1..16 plain user-driven control knobs, backing NodeKind::Macro.

    Structurally a sibling of LfoProcessor/NoiseModulatorProcessor - no audio
    buses at all, no inputs of any kind (not even LfoProcessor's "Retrigger"
    MIDI port: this node has literally nothing to react to, only knobs a user
    drags), publishing into externally-owned ModulationRouter cells that
    ModulationRouter reads once per block. What makes it different from those
    two is that it's a *static* source: an LFO computes a new value every
    sample from its own phase accumulator, whereas a Macro knob holds
    whatever the user last set until they move it again.

    DESIGN NOTE, several output cells: this is the first source node to
    actually use ModulationRouter's (NodeId, PortId)-keyed source cells for
    more than one port at once. That generalization landed with the
    (since-deleted) MidiPitch node and has sat unused since - see
    ModulationRouter::getOrCreateSourceValueCell's own comment. Each knob N
    gets its own Control Out port and its own cell, so N knobs can drive N
    independent modulation targets from one node. Cells are handed in by
    GraphModel::addLiveNode/maybeGrowMacroKnob via setOutputCell(index, cell)
    rather than owned here, for exactly the lifetime reason LfoProcessor.h's
    own "output cell ownership" DESIGN NOTE spells out: a route holding a raw
    pointer into a cell owned by this AudioProcessor would dangle the instant
    GraphModel::removeNode() destroyed it, while a stale-by-one-block route
    snapshot might still reference it.

    DESIGN NOTE, bipolar [-1, 1] (Macro range unification pass): a knob
    publishes its raw value straight through, and its declared range is
    [-1, 1] - the same range every other Control source in this codebase
    (LfoProcessor, NoiseModulatorProcessor) already uses. This was
    originally unipolar [0, 1] - "a knob at its minimum contributes
    nothing" read as the more natural default for "amount of this thing" -
    but that made a Macro knob the one source with genuinely different
    modulation math than everything else, and the center-offset bug the
    unipolar/bipolar edge-toggle feature's first cut shipped with (see
    ModulationRouter.cpp's applyUnipolar) was a direct symptom: code that
    assumed every source was bipolar [-1, 1] silently mishandled Macro's
    different native range. Requested directly by the user immediately
    after that fix landed, specifically so every Control source behaves by
    one constant, uniform rule - see PortDescriptor::controlRangeMin/Max's
    own comment for how this now degrades `controlSourceRange()` to a
    project-wide constant. The per-edge depth knob (Edge::amount) and the
    unipolar/bipolar edge toggle are still what decide how far and in
    which direction each target actually moves; a knob at 0 (now its
    range's CENTER, not its minimum) is the natural "no push yet" resting
    point for a bipolar control, matching Pan's own 0-centered precedent.

    DESIGN NOTE, why processBlock fills a whole block of identical samples:
    ModulationRouter::deliverBlock reads a SourceValueBlock's per-sample array
    and change-gates on it (see its `flatnessEpsilon` fast path), so a static
    source fills its block with one repeated value and is then automatically
    routed down the cheap single-setParamValue path rather than the expensive
    per-sample one - the knob costs no more to deliver than it did before
    per-sample delivery existed. Writing only `numSamples`/`last()` and
    leaving the array stale would break that gating.

    Port/param ids match ProjectController::buildDescriptor's NodeKind::Macro
    case exactly - see GainProcessor.h for the same convention on a simpler
    node. Knob N (1-based, N in [1, maxKnobs]) is param id N and Control Out
    port id N, deliberately the same number on both sides so
    GraphModel::maybeGrowMacroKnob can mint a matching pair without a lookup
    table.
*/
class MacroProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // The cap the user asked for. Also the size of the outputCells array
    // below, so this is a real hard bound, not just a UI convention -
    // GraphModel::maybeGrowMacroKnob refuses to grow past it.
    static constexpr int maxKnobs = 16;

    // Knob N's param id and Control Out port id are both simply N (1-based)
    // - see this class's own comment. Named helpers rather than raw literals
    // at each call site, mirroring LfoProcessor::modOutPortId's own "one
    // canonical, look-up-able id rather than a magic number the two sides
    // just have to agree on" rationale.
    static constexpr uint32_t paramIdForKnob (int knobIndex) noexcept { return (uint32_t) knobIndex; }
    static constexpr PortId portIdForKnob (int knobIndex) noexcept { return (PortId) knobIndex; }

    MacroProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread only, called by GraphModel::addLiveNode right after
    // this processor is constructed (once per currently-declared knob) and
    // again by maybeGrowMacroKnob for each freshly-grown one - see this
    // class's own DESIGN NOTE above. `knobIndex` is 1-based; out-of-range
    // indices are ignored. A cell may be null (a knob not yet fully wired
    // up), guarded in processBlock().
    void setOutputCell (int knobIndex, SourceValueBlock* cell) noexcept;

    const juce::String getName() const override { return "Macro"; }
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
    // Index 0 = knob 1. Written from the message thread (a knob drag, via
    // setParamValue) and read from the audio thread (processBlock) - a plain
    // atomic each, the same cross-thread shape LfoProcessor's own rateHz/
    // waveform params use, and unlike outputCells below, which are only ever
    // written once at wire-up time.
    std::array<std::atomic<float>, maxKnobs> values {};

    // Never owned - see this class's DESIGN NOTE. Null for any knob not
    // currently declared/wired.
    std::array<SourceValueBlock*, maxKnobs> outputCells {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MacroProcessor)
};

} // namespace loom
