#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "ScaleFitProcessor.h"
#include "SequencerProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
using SP = SequencerProcessor;

// Retired outs; restoreEdge then rejects their edges.
void removeRetiredControlOuts (NodeDescriptor& d)
{
    std::erase_if (d.ports, [] (const PortDescriptor& p)
    {
        return p.direction == PortDirection::Out
            && (p.id == SP::retiredGateOutPortId || p.id == SP::retiredValueOutPortId);
    });
}

// Defaults keep older projects sounding unchanged.
void addGrooveParams (NodeDescriptor& d)
{
    addParamIfMissing (d, SequencerProcessor::swingParamId, "Swing", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, SequencerProcessor::directionParamId, "Direction", 0.0f,
                       { 0.0f, (float) SequencerProcessor::numDirections - 1.0f }, true);
    addParamIfMissing (d, SequencerProcessor::scaleParamId, "Scale", 0.0f,
                       { 0.0f, (float) SequencerProcessor::numScaleChoices - 1.0f }, true);
}

// Key and Octave labels live in DeviceNode.tsx.
// Velocity and Decay are per-step; mods are shared.
void buildSequencer (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    // Port id 2: saved edges depend on ids.
    d.ports.push_back ({ 2, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.patternLengthBeats = 4.0;   // 16 steps at a sixteenth note each
    d.params.push_back ({ SequencerProcessor::keyParamId, "Key", 0.0f,
                           { 0.0f, (float) SequencerProcessor::numKeys - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ SequencerProcessor::octaveParamId, "Octave", 0.0f,
                           { (float) SequencerProcessor::minOctave, (float) SequencerProcessor::maxOctave },
                           true, std::nullopt, true });
    d.params.push_back ({ SequencerProcessor::velocityModParamId, "Velocity Mod", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ SequencerProcessor::decayModParamId, "Decay Mod", 0.0f, { -2.0f, 2.0f }, true });
    // Only written via setSequencerRate, which rescales steps.
    d.params.push_back ({ SequencerProcessor::rateParamId, "Rate", (float) SequencerProcessor::defaultRateDivisionIndex,
                           { 0.0f, 9.0f }, true, std::nullopt, true });
    // Appended after Rate, so no id renumbers.
    d.params.push_back ({ SequencerProcessor::oneShotParamId, "One-Shot", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Shared semitone offset, modulatable.
    d.params.push_back ({ SequencerProcessor::pitchModParamId, "Pitch Mod", 0.0f,
                           { (float) SequencerProcessor::minStepPitchOffset, (float) SequencerProcessor::maxStepPitchOffset }, true });
    // Shared Chance offset, and the roll's Seed.
    d.params.push_back ({ SequencerProcessor::chanceModParamId, "Chance Mod", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ SequencerProcessor::seedParamId, "Seed", (float) SequencerProcessor::defaultSeedForNode (d.id),
                           { 0.0f, (float) SequencerProcessor::maxSeed }, true });
    addGrooveParams (d);
}

void restoreSequencer (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter&)
{
    auto* sequencer = dynamic_cast<SequencerProcessor*> (&processor);
    if (sequencer == nullptr)
        return;

    sequencer->setPattern (d.midiNotes, d.patternLengthBeats);
}

void pollSequencer (const NodePollContext& ctx)
{
    if (auto* sequencer = dynamic_cast<SequencerProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.sequencerAnchorChanges.push_back ({ ctx.id, sequencer->getLiveAnchorPpq(), sequencer->getLiveStep() });
}

void loadSequencer (NodeDescriptor& d, const juce::ValueTree& vt)
{
    // Sequencer steps default a missing velocity to silent 0.
    loadPatternState (d, vt, 0.0);

    // Backfill. Default 0 keeps old sound.
    addParamIfMissing (d, SequencerProcessor::pitchModParamId, "Pitch Mod", 0.0f,
                       { (float) SequencerProcessor::minStepPitchOffset, (float) SequencerProcessor::maxStepPitchOffset });

    // Backfill keeps old sound.
    addParamIfMissing (d, SequencerProcessor::chanceModParamId, "Chance Mod", 0.0f, { -1.0f, 1.0f });
    addParamIfMissing (d, SequencerProcessor::seedParamId, "Seed", (float) SequencerProcessor::defaultSeedForNode (d.id),
                       { 0.0f, (float) SequencerProcessor::maxSeed });

    // Widen old saved Decay Mod ranges. Value unchanged.
    for (auto& p : d.params)
        if (p.id == SequencerProcessor::decayModParamId)
            p.range = { -2.0f, 2.0f };

    addGrooveParams (d);
    removeRetiredControlOuts (d);
}

void writeSequencerBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writePatternBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& sequencerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Sequencer,
        .wireName = "sequencer",
        .buildDescriptor = &buildSequencer,
        .createProcessor = &makeNodeProcessor<SequencerProcessor>,
        .restoreLiveState = &restoreSequencer,
        .pollState = &pollSequencer,
        .saveState = &savePatternState,
        .loadState = &loadSequencer,
        .writeBridgeState = &writeSequencerBridge,
    };
    return traits;
}

} // namespace loom
