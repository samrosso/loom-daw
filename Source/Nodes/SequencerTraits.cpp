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

// The retired Gate and Value Control outs (SequencerProcessor's beyond-MIDI
// DESIGN NOTE). A project saved while they existed still lists them; they
// go here, and restoreEdge then rejects any edge that named them.
void removeRetiredControlOuts (NodeDescriptor& d)
{
    std::erase_if (d.ports, [] (const PortDescriptor& p)
    {
        return p.direction == PortDirection::Out
            && (p.id == SP::retiredGateOutPortId || p.id == SP::retiredValueOutPortId);
    });
}

// Groove pass (SequencerProcessor's groove DESIGN NOTE): Swing is a
// modulatable continuous param like Drum Pattern's; Direction and Scale
// are stepped selects. All three default to today's sound, so a project
// saved before them loads, through addParamIfMissing, unchanged.
void addGrooveParams (NodeDescriptor& d)
{
    addParamIfMissing (d, SequencerProcessor::swingParamId, "Swing", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, SequencerProcessor::directionParamId, "Direction", 0.0f,
                       { 0.0f, (float) SequencerProcessor::numDirections - 1.0f }, true);
    addParamIfMissing (d, SequencerProcessor::scaleParamId, "Scale", 0.0f,
                       { 0.0f, (float) SequencerProcessor::numScaleChoices - 1.0f }, true);
}

// A single-pitch step gate sequencer, see SequencerProcessor.h.
// One "MIDI Out" port, same wiring precedent as PianoRoll. Starts
// with an empty 16-step pattern (16 steps * a sixteenth note each,
// see ui/src/nodes/sequencerShared.ts's STEP_LENGTH_BEATS); the user
// fills it in via setSequencerSteps (the frontend's per-step column
// editor, SequencerNode.tsx). Velocity and Decay stay per-step,
// carried on each step's own MidiNoteDescriptor (velocity/
// lengthBeats), not node-level knobs. The shared pitch (Key, 0 = C
// .. 11 = B, the same 12-choice stepped-param shape as
// ScaleFitProcessor::rootParamId; ui/src/nodes/DeviceNode.tsx's
// STEPPED_OPTION_LABELS["sequencer"]["Key"] must match
// SequencerProcessor::numKeys's declaration order) and Octave (0 = no
// shift) are node-level stepped params, and Velocity Mod/Decay Mod
// are node-level continuous params: a shared modulation offset
// applied to every step alike, deliberately not one pair of
// modulation targets per step (a scope call confirmed with the user,
// see SequencerProcessor.h's top-of-file comment). Velocity Mod/Decay
// Mod need no `stepped`/mappedControlPort set here, same as any other
// freshly-added modulatable param; GraphModel::setControlTarget mints
// their Control-In port on demand, the first time the frontend's
// "mod" toggle is used.
void buildSequencer (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    // Trigger pass: a Note On restarts the pattern at its own
    // sample-accurate position, in both Loop and One-Shot mode; see
    // SequencerProcessor.h's top-of-file DESIGN NOTE. Port id 2: id
    // 1 is already MIDI Out and must not be renumbered, since
    // existing saved projects persist edges by node id plus port id.
    d.ports.push_back ({ 2, "Trigger", PortKind::Midi, PortDirection::In, 0 });
    d.patternLengthBeats = 4.0;   // 16 steps at a sixteenth note each
    d.params.push_back ({ SequencerProcessor::keyParamId, "Key", 0.0f,
                           { 0.0f, (float) SequencerProcessor::numKeys - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ SequencerProcessor::octaveParamId, "Octave", 0.0f,
                           { (float) SequencerProcessor::minOctave, (float) SequencerProcessor::maxOctave },
                           true, std::nullopt, true });
    d.params.push_back ({ SequencerProcessor::velocityModParamId, "Velocity Mod", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ SequencerProcessor::decayModParamId, "Decay Mod", 0.0f, { -2.0f, 2.0f }, true });
    // Rate pass: a stepped index into SequencerProcessor::
    // beatsPerDivision, same shape as CurveLfo/NoiseModulator's own
    // Rate param — stepped=true both renders it as a Select and (via
    // GraphModel::setControlTarget's DSP-instability rule) keeps it
    // from ever being made a modulation target. Only ever written
    // through ProjectController::setSequencerRate, never the generic
    // setParam path, so the stored pattern rescales in lockstep.
    d.params.push_back ({ SequencerProcessor::rateParamId, "Rate", (float) SequencerProcessor::defaultRateDivisionIndex,
                           { 0.0f, 9.0f }, true, std::nullopt, true });
    // Trigger pass: "play one pass, then go silent," armed by a
    // Trigger Note On or by transport start; see
    // SequencerProcessor.h's top-of-file DESIGN NOTE. Appended after
    // Rate (id 5) rather than interleaved, so no existing id
    // renumbers; this is 6, not the design spec's original 5, since
    // Rate claimed 5 in a later pass than the spec's draft.
    d.params.push_back ({ SequencerProcessor::oneShotParamId, "One-Shot", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Step pitch pass: shared semitone offset, modulatable like
    // Velocity Mod/Decay Mod. See SequencerProcessor::pitchModParamId.
    d.params.push_back ({ SequencerProcessor::pitchModParamId, "Pitch Mod", 0.0f,
                           { (float) SequencerProcessor::minStepPitchOffset, (float) SequencerProcessor::maxStepPitchOffset }, true });
    // Chance pass: shared offset on every step's own Chance, and the Seed
    // its roll hashes. See SequencerProcessor::chanceModParamId.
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
    // Sequencer steps default a missing velocity to 0 (silent).
    loadPatternState (d, vt, 0.0);

    // "Pitch Mod" was added after the node shipped. Default 0 sounds
    // exactly like the pre-change project.
    addParamIfMissing (d, SequencerProcessor::pitchModParamId, "Pitch Mod", 0.0f,
                       { (float) SequencerProcessor::minStepPitchOffset, (float) SequencerProcessor::maxStepPitchOffset });

    // Chance pass. An older project has every step at Chance 1, so neither
    // backfill changes its sound.
    addParamIfMissing (d, SequencerProcessor::chanceModParamId, "Chance Mod", 0.0f, { -1.0f, 1.0f });
    addParamIfMissing (d, SequencerProcessor::seedParamId, "Seed", (float) SequencerProcessor::defaultSeedForNode (d.id),
                       { 0.0f, (float) SequencerProcessor::maxSeed });

    // Decay Mod widened from +-1.2 to +-2.0 steps with the 200% Decay
    // change. A saved range is restored as stored, so an older project or
    // a default preset kept the old, narrower knob. Widening keeps the
    // stored value and its sound.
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
