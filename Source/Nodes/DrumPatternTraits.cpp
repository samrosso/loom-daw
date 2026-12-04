#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "DrumPatternProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
using DP = DrumPatternProcessor;

// 16 lanes on notes 36..51, see DrumPatternProcessor.h. Ports follow the
// Sequencer's: MIDI Out id 1, Trigger id 2. Starts with an empty 16-step
// pattern of sixteenths.
void buildDrumPattern (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.ports.push_back ({ 2, "Trigger", PortKind::Midi, PortDirection::In, 0 });
    d.patternLengthBeats = 16.0 * DP::stepBeatsForRate (DP::defaultRateDivisionIndex);

    // Rate: stepped, only ever written through ProjectController::
    // setDrumPatternRate so the stored pattern rescales with it, the
    // Sequencer Rate precedent.
    d.params.push_back ({ DP::rateParamId, "Rate", (float) DP::defaultRateDivisionIndex,
                          { 0.0f, (float) DP::numRateDivisions - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DP::swingParamId, "Swing", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ DP::oneShotParamId, "One-Shot", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
}

void restoreDrumPattern (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter&)
{
    if (auto* pattern = dynamic_cast<DrumPatternProcessor*> (&processor))
        pattern->setPattern (d.midiNotes, d.patternLengthBeats);
}

// Shares the Sequencer's anchor vector and push event, see
// SequencerAnchorChange.
void pollDrumPattern (const NodePollContext& ctx)
{
    if (auto* pattern = dynamic_cast<DrumPatternProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.sequencerAnchorChanges.push_back ({ ctx.id, pattern->getLiveAnchorPpq() });
}

void loadDrumPattern (NodeDescriptor& d, const juce::ValueTree& vt)
{
    loadPatternState (d, vt, 1.0);
}

void writeDrumPatternBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writePatternBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& drumPatternTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::DrumPattern,
        .wireName = "drumPattern",
        .buildDescriptor = &buildDrumPattern,
        .createProcessor = &makeNodeProcessor<DrumPatternProcessor>,
        .restoreLiveState = &restoreDrumPattern,
        .pollState = &pollDrumPattern,
        .saveState = &savePatternState,
        .loadState = &loadDrumPattern,
        .writeBridgeState = &writeDrumPatternBridge,
    };
    return traits;
}

} // namespace loom
