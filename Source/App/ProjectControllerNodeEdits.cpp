// Kind-specific node edits: patterns, switches, curves, dynamic inputs
// (Mixer, Math, Macro, Button Macro, Audio Loop), tunnels, and the
// display-only state of Notes, Meters and Piano Rolls.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/NodeTraitsSupport.h"
#include "MidiFileIO.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MeterProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/SequencerProcessor.h"
#include "../Midi/MidiControllerHub.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace loom
{

void ProjectController::setPianoRollNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats)
{
    if (refuseFrozenEdit (id, "setPianoRollNotes"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return;

    assignMissingNoteIds (notes);
    graphModel.setPianoRollPattern (id, notes, patternLengthBeats);
    projectState.setMidiNotes (id, notes, patternLengthBeats);
}

bool ProjectController::setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes)
{
    if (refuseFrozenEdit (id, "setPianoRollLanes"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return false;

    lanes = sanitizePianoRollLanes (std::move (lanes));

    // Mirror-disconnect after GraphModel drops the edges of a removed mod
    // lane, same split as removeMacroKnob.
    std::vector<EdgeId> outgoing;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == id)
            outgoing.push_back (edgeId);

    projectState.beginUndoStep();
    const bool portsChanged = graphModel.setPianoRollLanes (id, lanes);
    projectState.setPianoRollLanesNoTransaction (id, lanes);
    if (portsChanged)
    {
        if (const auto* updated = graphModel.getNodeDescriptor (id))
            projectState.setNodePortsAndParamsNoTransaction (id, updated->ports, updated->params);
        for (const auto edgeId : outgoing)
            if (! graphModel.containsEdge (edgeId))
                projectState.disconnectNoTransaction (edgeId);
    }
    return true;
}

void ProjectController::previewPianoRollNote (NodeId id, int pitch, float velocity, bool on)
{
    if (auto* roll = dynamic_cast<PianoRollProcessor*> (graphModel.getLiveProcessor (id)))
        roll->queuePreview (pitch, velocity, on);
}

void ProjectController::releasePianoRollPreviews (NodeId id)
{
    if (auto* roll = dynamic_cast<PianoRollProcessor*> (graphModel.getLiveProcessor (id)))
        roll->releasePreviews();
}

ProjectController::PianoRollInput ProjectController::takePianoRollInputNotes (NodeId id)
{
    PianoRollInput result;
    if (auto* roll = dynamic_cast<PianoRollProcessor*> (graphModel.getLiveProcessor (id)))
    {
        for (const auto& n : roll->takeInputNotes())
            result.notes.emplace_back (n.pitch, n.velocity);
        result.held = roll->heldInputNotes();
    }
    return result;
}

bool ProjectController::finalizePianoRollTakes (std::vector<NodeId>* committedNodeIds, std::optional<NodeId> onlyNode)
{
    auto& transport = graphModel.getTransportState();
    const double nowBeat = transport.ppqAtSample (transport.getSamplePosition());
    bool committedAny = false;

    std::vector<NodeId> ids;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::PianoRoll && (! onlyNode.has_value() || *onlyNode == id))
            ids.push_back (id);

    for (const auto id : ids)
    {
        auto* roll = dynamic_cast<PianoRollProcessor*> (graphModel.getLiveProcessor (id));
        const auto* desc = graphModel.getNodeDescriptor (id);
        if (roll == nullptr || desc == nullptr)
            continue;

        auto taken = roll->takeCapturedNotes (nowBeat, true);
        if (taken.empty())
            continue;

        const double length = juce::jmax (0.0625, desc->patternLengthBeats);
        const bool song = roll->isArrangementMode();
        for (auto& n : taken)
        {
            if (song)
            {
                n.startBeat = juce::jmax (0.0, n.startBeat);
            }
            else
            {
                n.startBeat = std::fmod (n.startBeat, length);
                if (n.startBeat < 0.0)
                    n.startBeat += length;
                n.lengthBeats = juce::jlimit (1.0 / 64.0, juce::jmax (1.0 / 64.0, length - n.startBeat), n.lengthBeats);
            }
            n.id = 0;
        }

        // A recorded note replaces any same-pitch note it lands on, like an
        // edit in the editor does.
        auto notes = desc->midiNotes;
        notes.erase (std::remove_if (notes.begin(), notes.end(), [&] (const MidiNoteDescriptor& old)
                     {
                         return std::any_of (taken.begin(), taken.end(), [&] (const MidiNoteDescriptor& t)
                         {
                             return t.pitch == old.pitch && old.startBeat < t.startBeat + t.lengthBeats - 1e-9
                                    && t.startBeat < old.startBeat + old.lengthBeats - 1e-9;
                         });
                     }),
                     notes.end());
        notes.insert (notes.end(), taken.begin(), taken.end());
        if ((int) notes.size() > PianoRollProcessor::maxNotes)
            notes.resize ((size_t) PianoRollProcessor::maxNotes);

        setPianoRollNotes (id, std::move (notes), desc->patternLengthBeats);
        committedAny = true;
        if (committedNodeIds != nullptr)
            committedNodeIds->push_back (id);
    }
    return committedAny;
}

void ProjectController::setMidiRecorderNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiRecorder)
        return;

    graphModel.setMidiRecorderPattern (id, notes, patternLengthBeats);
    projectState.setMidiNotes (id, notes, patternLengthBeats);
}

bool ProjectController::importPianoRollMidi (NodeId id, const juce::File& file)
{
    if (refuseFrozenEdit (id, "importPianoRollMidi"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return false;

    std::vector<MidiNoteDescriptor> notes;
    double patternLengthBeats = 0.0;
    if (! readPatternFromMidiFile (file, notes, patternLengthBeats))
        return false;

    setPianoRollNotes (id, std::move (notes), patternLengthBeats);
    return true;
}

NodeId ProjectController::createPianoRollFromMidi (const juce::File& file, juce::Point<float> position,
                                                    NodeId parentGroupId)
{
    std::vector<MidiNoteDescriptor> notes;
    double patternLengthBeats = 0.0;
    if (! readPatternFromMidiFile (file, notes, patternLengthBeats))
        return invalidNodeId;

    const NodeId id = nextNodeId++;
    auto descriptor = buildDescriptor (NodeKind::PianoRoll, id, position);
    descriptor.parentGroupId = parentGroupId;
    descriptor.name = file.getFileNameWithoutExtension();
    assignMissingNoteIds (notes);
    descriptor.midiNotes = std::move (notes);
    descriptor.patternLengthBeats = patternLengthBeats;

    graphModel.addNode (descriptor);
    projectState.addNode (descriptor);
    return id;
}

bool ProjectController::exportPianoRollMidi (NodeId id, const juce::File& file) const
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return false;

    return writePatternToMidiFile (file, desc->midiNotes, desc->patternLengthBeats, getTempo(), arrangement.beatsPerBar, arrangement.beatUnit);
}

static int clampSequencerStepPitch (int pitch)
{
    return juce::jlimit (SequencerProcessor::fixedPitch + SequencerProcessor::minStepPitchOffset,
                         SequencerProcessor::fixedPitch + SequencerProcessor::maxStepPitchOffset,
                         pitch);
}

void ProjectController::setSequencerSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats)
{
    if (refuseFrozenEdit (id, "setSequencerSteps"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Sequencer)
        return;

    // Step pitch pass: a step's pitch is fixedPitch + its own semitone
    // offset. Clamped here into the declared offset range as
    // belt-and-suspenders on top of the frontend's own knob range.
    for (auto& note : notes)
    {
        note.pitch = clampSequencerStepPitch (note.pitch);
        note.chance = std::isfinite (note.chance) ? juce::jlimit (0.0f, 1.0f, note.chance) : 1.0f;
        note.ratchet = juce::jlimit (1, SequencerProcessor::maxRatchet, note.ratchet);
        note.condition = juce::jlimit (0, SequencerProcessor::numConditions - 1, note.condition);
        note.link = juce::jlimit (0, SequencerProcessor::maxLink, note.link);
    }

    graphModel.setSequencerPattern (id, notes, patternLengthBeats);
    projectState.setMidiNotes (id, notes, patternLengthBeats);
}

void ProjectController::setSequencerRate (NodeId id, int newDivisionIndex)
{
    if (refuseFrozenEdit (id, "setSequencerRate"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Sequencer)
        return;

    newDivisionIndex = juce::jlimit (0, 9, newDivisionIndex);

    const auto rateParamIt = std::find_if (desc->params.begin(), desc->params.end(),
                                            [] (const ParamDescriptor& p) { return p.id == SequencerProcessor::rateParamId; });
    const int oldDivisionIndex = rateParamIt != desc->params.end()
        ? juce::jlimit (0, 9, (int) std::round (rateParamIt->defaultValue))
        : SequencerProcessor::defaultRateDivisionIndex;

    if (oldDivisionIndex == newDivisionIndex)
        return;

    // Rescale, not reinterpret: every stored beat value (a step's own
    // startBeat/lengthBeats, and the pattern's own total length) multiplies
    // by the same ratio, so the exact same steps stay on/off and each step's
    // Decay FRACTION (lengthBeats / one step's own length) is preserved —
    // only the loop's total real-time duration changes, the same way a
    // hardware sequencer's clock-divide switch works. See this method's own
    // header comment.
    const double oldStepBeats = SequencerProcessor::beatsPerDivision[(size_t) oldDivisionIndex];
    const double newStepBeats = SequencerProcessor::beatsPerDivision[(size_t) newDivisionIndex];
    const double ratio = newStepBeats / oldStepBeats;

    auto notes = desc->midiNotes;
    for (auto& note : notes)
    {
        note.pitch = clampSequencerStepPitch (note.pitch);   // same belt-and-suspenders as setSequencerSteps
        note.startBeat *= ratio;
        note.lengthBeats *= ratio;
    }
    const double newPatternLengthBeats = desc->patternLengthBeats * ratio;

    // One undo transaction for both the param and the rescaled pattern —
    // see this method's own header comment for why undoing only one half
    // would leave the pattern and the Rate control disagreeing.
    graphModel.setParam (id, SequencerProcessor::rateParamId, (float) newDivisionIndex);
    graphModel.setSequencerPattern (id, notes, newPatternLengthBeats);
    projectState.setParam (id, SequencerProcessor::rateParamId, (float) newDivisionIndex);
    projectState.setMidiNotesNoTransaction (id, notes, newPatternLengthBeats);
}

void ProjectController::setMidiSwitchState (NodeId id, MidiSwitchMode mode, int, int,
                                            std::vector<MidiSwitchRotationStep> rotation,
                                            std::vector<MidiSwitchInputWeight> weights)
{
    if (refuseFrozenEdit (id, "setMidiSwitchState"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiSwitch)
        return;

    // The bridge caller doesn't reliably know the node's own CURRENT Grid
    // selection — committing a Rotation/Trigger-steps or Random-weights edit
    // used to pass a meaningless placeholder here (MidiSwitchNode.tsx's own
    // commitRotation/commitWeights), and MidiSwitchOutputProcessor::
    // setSwitchState rebuilds its whole schedule snapshot from scratch on
    // every call, so that placeholder silently clobbered the real Grid the
    // user had set — see midiSwitchGridFractionFromParams's own comment.
    // Re-deriving it fresh from the descriptor's own Grid param instead,
    // the same way a fresh live-node construction/republish already does,
    // means a rotation/weights/trigger-steps commit can never again reset
    // the grid to an unrelated value — Mode/Grid themselves still only ever
    // really change through the ordinary setParam/ParamKnob path, which
    // already preserves everything else in the live schedule.
    const auto [gridNumerator, gridDenominator] = midiSwitchGridFractionFromParams (desc->params);

    graphModel.setMidiSwitchState (id, mode, gridNumerator, gridDenominator, rotation, weights);
    projectState.setMidiSwitchState (id, mode, gridNumerator, gridDenominator, rotation, weights);
}

void ProjectController::setAudioSwitchState (NodeId id, AudioSwitchMode mode, int, int,
                                             std::vector<AudioSwitchRotationStep> rotation,
                                             std::vector<AudioSwitchInputWeight> weights)
{
    if (refuseFrozenEdit (id, "setAudioSwitchState"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindUsesAudioSwitchEngine (desc->kind))
        return;

    // Same re-derive-the-grid-fresh fix setMidiSwitchState's own comment
    // documents — see audioSwitchGridFractionFromParams's own comment.
    const auto [gridNumerator, gridDenominator] = audioSwitchGridFractionFromParams (desc->params);

    graphModel.setAudioSwitchState (id, mode, gridNumerator, gridDenominator, rotation, weights);
    projectState.setAudioSwitchState (id, mode, gridNumerator, gridDenominator, rotation, weights);
}

void ProjectController::setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points)
{
    if (refuseFrozenEdit (id, "setCurveLfoPoints"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::CurveLfo || points.empty())
        return;

    // Belt-and-suspenders on top of the frontend editor's own sorted-by-
    // construction dragging (a point can never be dragged past its
    // neighbour's x) - matches setSequencerSteps' own pitch-forcing
    // precedent just above. CurveLfoProcessor::evaluateCurve's segment
    // search assumes ascending x; clamping x/y/curve into their declared
    // ranges here means a malformed bridge call can't push an out-of-range
    // value into the live processor or the saved project either.
    for (auto& point : points)
    {
        point.x = juce::jlimit (0.0f, 1.0f, point.x);
        point.y = juce::jlimit (-1.0f, 1.0f, point.y);
        point.curve = juce::jlimit (-1.0f, 1.0f, point.curve);
    }
    std::sort (points.begin(), points.end(), [] (const auto& a, const auto& b) { return a.x < b.x; });

    graphModel.setCurveLfoPoints (id, points);
    projectState.setCurveLfoPoints (id, points);
}

void ProjectController::setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points)
{
    if (refuseFrozenEdit (id, "setOscillatorWaveform"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Oscillator || points.empty())
        return;

    // Identical belt-and-suspenders as setCurveLfoPoints just above — the
    // frontend editor already keeps points sorted and in range by
    // construction, but a malformed bridge call can't be allowed to push an
    // out-of-order or out-of-range point into the live processor or the
    // saved project. OscillatorProcessor::setWaveformCurve samples this into
    // its wavetable via the same evaluateCurve() that assumes ascending x.
    for (auto& point : points)
    {
        point.x = juce::jlimit (0.0f, 1.0f, point.x);
        point.y = juce::jlimit (-1.0f, 1.0f, point.y);
        point.curve = juce::jlimit (-1.0f, 1.0f, point.curve);
    }
    std::sort (points.begin(), points.end(), [] (const auto& a, const auto& b) { return a.x < b.x; });

    graphModel.setOscillatorWaveform (id, points);
    projectState.setOscillatorWaveform (id, points);
}

bool ProjectController::setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points)
{
    if (refuseFrozenEdit (id, "setSaturationCurve"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Saturation
        || points.size() < 2 || points.size() > (size_t) CurveLfoProcessor::maxPoints)
        return false;

    for (auto& point : points)
    {
        point.x = juce::jlimit (0.0f, 1.0f, point.x);
        point.y = juce::jlimit (-1.0f, 1.0f, point.y);
        point.curve = juce::jlimit (-1.0f, 1.0f, point.curve);
    }
    std::sort (points.begin(), points.end(), [] (const auto& a, const auto& b) { return a.x < b.x; });
    points.front().x = 0.0f;
    points.back().x = 1.0f;

    graphModel.setSaturationCurve (id, points);
    // ProjectState's CurvePoint writer is kind-agnostic: Saturation persists
    // its curve under the same VT::CurvePoint children CurveLfo uses.
    projectState.setCurveLfoPoints (id, points);
    return true;
}

std::vector<float> ProjectController::getSaturationModeACurve (NodeId id, int count) const
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Saturation)
        return {};

    if (auto* saturation = dynamic_cast<SaturationProcessor*> (graphModel.getLiveProcessor (id)))
        return saturation->sampleModeA (juce::jlimit (2, CurveLfoProcessor::maxPoints, count));
    return {};
}

void ProjectController::queueMidiSwitchInput (NodeId id, PortId inputPort)
{
    if (refuseFrozenEdit (id, "queueMidiSwitchInput"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiSwitch)
        return;

    // Arrangement panel: a live pick takes the lane off the arrangement
    // until the next Stop, before it is queued exactly as today.
    detachArrangementLaneForManualPick (id);
    graphModel.queueMidiSwitchInput (id, inputPort);
}

void ProjectController::queueAudioSwitchInput (NodeId id, PortId inputPort)
{
    if (refuseFrozenEdit (id, "queueAudioSwitchInput"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindUsesAudioSwitchEngine (desc->kind))
        return;

    detachArrangementLaneForManualPick (id);   // see queueMidiSwitchInput
    graphModel.queueAudioSwitchInput (id, inputPort);
}

bool ProjectController::addMidiSwitchInput (NodeId id)
{
    if (refuseFrozenEdit (id, "addMidiSwitchInput"))
        return false;

    const auto grown = graphModel.addMidiSwitchInput (id);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // A standalone user gesture (the "+" button), not a side effect of
    // connecting an edge, so it gets its own undo step — setNodePorts()
    // opens one. A grown MidiSwitch input has no accompanying param (unlike
    // a Macro knob), so the plain ports-only mirror is enough.
    projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);
    return true;
}

bool ProjectController::removeMidiSwitchInput (NodeId id, PortId portId)
{
    if (refuseFrozenEdit (id, "removeMidiSwitchInput"))
        return false;

    // Mirror-disconnect first, while the edge is still resolvable —
    // GraphModel::removeMidiSwitchInput drops any edge wired into the
    // removed port internally, but has no route back into ProjectState
    // (§3.1), same split ProjectController::removeMacroKnob already
    // handles this way.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id && edge.toPort == portId)
            affected.push_back (edgeId);

    if (! graphModel.removeMidiSwitchInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction for this whole operation; the mirror-
    // disconnect and the pruned Rotation/Weights mirror below both fold
    // into it.
    projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    // GraphModel already pruned any Rotation step/Random weight entry that
    // referenced the removed port (and any Midi-In port's display name that
    // shifted) — mirror the resulting descriptor state into the tree too,
    // same "GraphModel is the source of truth, ProjectState mirrors it"
    // contract every other mutator here follows. Mode/grid themselves are
    // unchanged by this call (they ride the generic Param path) — passing
    // Manual/0/0 here is harmless, since ProjectState::setMidiSwitchState
    // never reads those three arguments (see its own doc comment).
    projectState.setMidiSwitchStateNoTransaction (id, MidiSwitchMode::Manual, 0, 0,
                                                  desc->midiSwitchRotation, desc->midiSwitchWeights);

    // Arrangement panel: an Input segment on the removed port becomes Auto,
    // folded into this same undo step.
    pruneArrangementAfterGraphEdit();
    return true;
}

bool ProjectController::addAudioSwitchInput (NodeId id)
{
    if (refuseFrozenEdit (id, "addAudioSwitchInput"))
        return false;

    const auto grown = graphModel.addAudioSwitchInput (id);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // A standalone user gesture (the "+" button), not a side effect of
    // connecting an edge, so it gets its own undo step — mirrors
    // addMidiSwitchInput's own contract exactly. A Mod Clips input also
    // grew a hidden param (addMathInput's shape).
    if (desc->kind == NodeKind::ModSwitch)
        projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    else
        projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);
    return true;
}

bool ProjectController::removeAudioSwitchInput (NodeId id, PortId portId)
{
    if (refuseFrozenEdit (id, "removeAudioSwitchInput"))
        return false;

    // Mirror-disconnect first, while the edge is still resolvable — same
    // split removeMidiSwitchInput's own comment documents.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id && edge.toPort == portId)
            affected.push_back (edgeId);

    if (! graphModel.removeAudioSwitchInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction for this whole operation; the mirror-
    // disconnect and the pruned Rotation/Weights mirror below both fold
    // into it. Mod Clips also dropped the input's hidden param.
    if (desc->kind == NodeKind::ModSwitch)
        projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    else
        projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    // Mode/grid themselves are unchanged by this call (they ride the
    // generic Param path) — passing Manual/0/0 here is harmless, same
    // reasoning removeMidiSwitchInput's own comment documents.
    projectState.setAudioSwitchStateNoTransaction (id, AudioSwitchMode::Manual, 0, 0,
                                                   desc->audioSwitchRotation, desc->audioSwitchWeights);

    pruneArrangementAfterGraphEdit();   // same as removeMidiSwitchInput
    return true;
}

bool ProjectController::renameSwitchInput (NodeId id, PortId portId, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || (desc->kind != NodeKind::MidiSwitch && ! nodeKindUsesAudioSwitchEngine (desc->kind)))
        return false;

    const bool isMidi = desc->kind == NodeKind::MidiSwitch;
    auto isInput = [isMidi] (const PortDescriptor& p)
    {
        return isMidi ? isSwitchableMidiSwitchInputPort (p) : isSwitchableAudioSwitchInputPort (p);
    };

    auto ports = desc->ports;
    int ordinal = 0;
    bool found = false;
    for (auto& p : ports)
    {
        if (! isInput (p))
            continue;
        ++ordinal;
        if (p.id != portId)
            continue;

        name = name.trim().substring (0, 64);
        const juce::String prefix = isMidi ? "MIDI In " : (desc->kind == NodeKind::ModSwitch ? "Mod In " : "Audio In ");
        p.name = name.isNotEmpty() ? name : prefix + juce::String (ordinal);
        found = true;
        break;
    }

    if (! found)
        return false;

    // A name-only change: same ids, so setNodePorts orphans no edge.
    graphModel.setNodePorts (id, ports, desc->pluginInputBuses);
    projectState.setNodePorts (id, ports, desc->pluginInputBuses);   // opens the ONE transaction
    return true;
}

std::vector<NodeId> ProjectController::tunnelsOnChannel (const juce::String& channel) const
{
    std::vector<NodeId> ids;
    if (channel.isEmpty())
        return ids;

    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (nodeKindIsTunnel (desc.kind) && desc.tunnelChannel == channel)
            ids.push_back (id);

    std::sort (ids.begin(), ids.end());
    return ids;
}

void ProjectController::applyTunnelChanges (const std::vector<NodeId>& ids, const juce::String& channel, PortKind kind)
{
    std::vector<EdgeId> touching;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (std::find (ids.begin(), ids.end(), edge.fromNode) != ids.end()
            || std::find (ids.begin(), ids.end(), edge.toNode) != ids.end())
            touching.push_back (edgeId);

    projectState.beginUndoStep();

    for (const auto id : ids)
    {
        if (! graphModel.setTunnel (id, channel, kind))
            continue;

        if (const auto* desc = graphModel.getNodeDescriptor (id))
            projectState.setTunnelNoTransaction (id, desc->tunnelChannel, desc->ports);
    }

    for (const auto edgeId : touching)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);
}

bool ProjectController::setTunnelChannel (NodeId id, juce::String channel)
{
    if (refuseFrozenEdit (id, "setTunnelChannel"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindIsTunnel (desc->kind) || desc->ports.empty())
        return false;

    channel = channel.trim();
    if (channel == desc->tunnelChannel)
        return true;

    // An existing channel keeps its kind, taken from its Tunnel Ins first
    // since that is where the type is chosen.
    auto kind = desc->ports.front().kind;
    bool kindTaken = false;
    for (const auto otherId : tunnelsOnChannel (channel))
    {
        const auto* other = graphModel.getNodeDescriptor (otherId);
        if (other == nullptr || other->ports.empty())
            continue;

        if (other->kind == NodeKind::TunnelIn)
        {
            kind = other->ports.front().kind;
            break;
        }

        if (! kindTaken)
        {
            kind = other->ports.front().kind;
            kindTaken = true;
        }
    }

    // Same kind keeps the cables, so the move must not close a cycle. A
    // kind change drops them, and setTunnel skips the check.
    if (kind == desc->ports.front().kind && graphModel.tunnelChannelWouldCreateCycle (id, channel))
        return false;

    applyTunnelChanges ({ id }, channel, kind);
    return true;
}

bool ProjectController::renameTunnelChannel (NodeId id, juce::String newName)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindIsTunnel (desc->kind) || desc->ports.empty())
        return false;

    newName = newName.trim();
    if (newName.isEmpty())
        return false;

    if (newName == desc->tunnelChannel)
        return true;

    if (! tunnelsOnChannel (newName).empty())
        return false;

    // An unlinked tunnel just takes the name. A linked one brings its whole
    // channel along, so the same pairs stay linked and no cycle can appear.
    auto members = tunnelsOnChannel (desc->tunnelChannel);
    if (members.empty())
        members.push_back (id);

    applyTunnelChanges (members, newName, desc->ports.front().kind);
    return true;
}

bool ProjectController::setTunnelKind (NodeId id, PortKind kind)
{
    if (refuseFrozenEdit (id, "setTunnelKind"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindIsTunnel (desc->kind) || desc->ports.empty())
        return false;

    if (desc->ports.front().kind == kind)
        return true;

    auto members = tunnelsOnChannel (desc->tunnelChannel);
    if (members.empty())
        members.push_back (id);

    // Copied: applyTunnelChanges mutates the descriptor `desc` points at.
    const auto channel = desc->tunnelChannel;
    applyTunnelChanges (members, channel, kind);
    return true;
}

bool ProjectController::setNoteText (NodeId id, juce::String text)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Note)
        return false;

    graphModel.setNoteText (id, text);
    projectState.setNoteText (id, std::move (text));
    return true;
}

bool ProjectController::setNoteStyle (NodeId id, int fontSize, juce::String color)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Note)
        return false;

    graphModel.setNoteStyle (id, fontSize, color);

    // GraphModel::setNoteStyle clamps fontSize into [8, 48] - re-read the
    // descriptor rather than clamping a second time here, so ProjectState
    // never mirrors a pre-clamp value the live descriptor doesn't hold.
    projectState.setNoteStyle (id, graphModel.getNodeDescriptor (id)->noteFontSize, std::move (color));
    return true;
}

bool ProjectController::setNoteSize (NodeId id, float width, float height)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Note)
        return false;

    graphModel.setNoteSize (id, width, height);

    // Same "re-read the clamped descriptor rather than clamp twice" reasoning
    // as setNoteStyle above.
    const auto* updated = graphModel.getNodeDescriptor (id);
    projectState.setNoteSize (id, updated->noteWidth, updated->noteHeight);
    return true;
}

bool ProjectController::setMeterSize (NodeId id, float width, float height)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Meter)
        return false;

    graphModel.setMeterSize (id, width, height);

    const auto* updated = graphModel.getNodeDescriptor (id);
    projectState.setMeterSize (id, updated->meterWidth, updated->meterHeight);
    return true;
}

bool ProjectController::resetMeterLoudness (NodeId id)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Meter)
        return false;
    auto* meter = dynamic_cast<MeterProcessor*> (graphModel.getLiveProcessor (id));
    if (meter == nullptr)
        return false;
    meter->requestLoudnessReset();
    return true;
}

bool ProjectController::setPianoRollSize (NodeId id, float width, float height)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return false;

    graphModel.setPianoRollSize (id, width, height);

    const auto* updated = graphModel.getNodeDescriptor (id);
    projectState.setPianoRollSize (id, updated->pianoRollWidth, updated->pianoRollHeight);
    return true;
}

bool ProjectController::setPianoRollScroll (NodeId id, float x, float y)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoRoll)
        return false;

    graphModel.setPianoRollScroll (id, x, y);

    const auto* updated = graphModel.getNodeDescriptor (id);
    projectState.setPianoRollScroll (id, updated->pianoRollScrollX, updated->pianoRollScrollY);
    return true;
}

bool ProjectController::setEditorView (NodeId id, const juce::String& view)
{
    if (graphModel.getNodeDescriptor (id) == nullptr)
        return false;

    graphModel.setEditorView (id, view);
    projectState.setEditorView (id, view);
    return true;
}

bool ProjectController::addMixerInput (NodeId id)
{
    if (refuseFrozenEdit (id, "addMixerInput"))
        return false;

    const auto grown = graphModel.addMixerInput (id);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Deliberately the whole-list replace rather than appendPortAndParam/
    // appendParamNoTransaction (which connectEdge's own OLD auto-grow used
    // to use): those two open no transaction of their own, because their
    // only caller folded into the one connectEdge() already opened — adding
    // a Mixer input is a standalone user gesture instead (the "+" button),
    // so it needs its own undo step. Same fix addMacroKnob's own doc
    // comment already flags for the identical shape.
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    return true;
}

bool ProjectController::removeMixerInput (NodeId id, PortId portId)
{
    if (refuseFrozenEdit (id, "removeMixerInput"))
        return false;

    // Snapshot every edge currently wired into ANY input on this node
    // (audio, and a Level's own Control "mod" edge if any) BEFORE calling
    // GraphModel — its own toPort is about to shift for every surviving
    // input past the removed one, and this old toPort is the only way to
    // tell afterward whether a given survivor actually got re-pointed (vs.
    // one at/before the removed index, whose toPort never moves).
    struct OldEdge { NodeId fromNode; PortId fromPort; PortId oldToPort; float amount; bool unipolar; };
    std::unordered_map<EdgeId, OldEdge> oldEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id)
            oldEdges[edgeId] = { edge.fromNode, edge.fromPort, edge.toPort, edge.amount, edge.unipolar };

    // Input indices shift below, so no take may stay open across it. A
    // still-armed channel reopens a fresh take on the next play().
    finalizeMixerTakes (id);

    if (! graphModel.removeMixerInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction for this whole operation — the ports+params
    // renumber and every re-point/drop below all fold into it. Unlike
    // MidiSwitch's own removal (setNodePorts alone — ids never move), a
    // Mixer input's Level/Mute ids renumber right alongside its port, so
    // this needs setNodePortsAndParams, the same pairing removeMacroKnob
    // already uses for its own id-renumbering removal.
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);

    // GraphModel already dropped the removed input's own edge(s) outright
    // and re-pointed every surviving edge's toPort at its input's new id
    // (see GraphModel::removeMixerInput's own comment) — mirror exactly
    // that outcome into the tree. A survivor whose toPort actually shifted
    // is re-created at the SAME edge id (disconnect then reconnect, not a
    // fresh id) so React Flow doesn't remount its wire component, carrying
    // over amount/unipolar exactly as GraphModel::restoreEdge's own trailing
    // parameters already do for undo/redo/project-load. A survivor at/before
    // the removed index (toPort unchanged) needs no tree update at all.
    for (const auto& [edgeId, old] : oldEdges)
    {
        const auto* survivor = graphModel.getEdge (edgeId);
        if (survivor == nullptr)
        {
            projectState.disconnectNoTransaction (edgeId);
            continue;
        }

        if (survivor->toPort != old.oldToPort)
        {
            projectState.disconnectNoTransaction (edgeId);
            projectState.connectNoTransaction (edgeId, old.fromNode, old.fromPort, id, survivor->toPort,
                                               old.amount, old.unipolar);
        }
    }

    return true;
}

bool ProjectController::addAudioLoopTrack (NodeId id)
{
    if (refuseFrozenEdit (id, "addAudioLoopTrack"))
        return false;

    const auto grown = graphModel.addAudioLoopTrack (id);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Same "whole-list replace, own undo step" shape as addMixerInput just
    // above - the new port and the grown track/clip array both fold into
    // one transaction (setNodePortsAndParams opens it; the tracks call
    // below rides the same one).
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    projectState.setAudioLoopTracksNoTransaction (id, desc->audioLoopTracks, desc->audioLoopLengthBeats);
    return true;
}

bool ProjectController::removeAudioLoopTrack (NodeId id, PortId trackPortId)
{
    if (refuseFrozenEdit (id, "removeAudioLoopTrack"))
        return false;

    // Snapshot every edge currently wired OFF this node (track ports are
    // OUTPUTS, so fromNode/fromPort here, unlike removeMixerInput's own
    // toNode/toPort scan of its input ports) BEFORE calling GraphModel -
    // its own fromPort is about to shift for every surviving track past the
    // removed one, and this old fromPort is the only way to tell afterward
    // whether a given survivor actually got re-pointed.
    struct OldEdge { NodeId toNode; PortId toPort; PortId oldFromPort; float amount; bool unipolar; };
    std::unordered_map<EdgeId, OldEdge> oldEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == id)
            oldEdges[edgeId] = { edge.toNode, edge.toPort, edge.fromPort, edge.amount, edge.unipolar };

    if (! graphModel.removeAudioLoopTrack (id, trackPortId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction for this whole operation - the ports
    // renumber, the track/clip array shrink, and every re-point/drop below
    // all fold into it, same shape removeMixerInput uses.
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    projectState.setAudioLoopTracksNoTransaction (id, desc->audioLoopTracks, desc->audioLoopLengthBeats);

    for (const auto& [edgeId, old] : oldEdges)
    {
        const auto* survivor = graphModel.getEdge (edgeId);
        if (survivor == nullptr)
        {
            projectState.disconnectNoTransaction (edgeId);
            continue;
        }

        if (survivor->fromPort != old.oldFromPort)
        {
            projectState.disconnectNoTransaction (edgeId);
            projectState.connectNoTransaction (edgeId, id, survivor->fromPort, old.toNode, old.toPort,
                                               old.amount, old.unipolar);
        }
    }

    return true;
}

bool ProjectController::setAudioLoopTracks (NodeId id, const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats)
{
    if (refuseFrozenEdit (id, "setAudioLoopTracks"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::AudioLoop)
        return false;

    auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (id));
    if (audioLoop == nullptr)
        return false;

    audioLoop->setTracks (resolveAudioLoopTracks (tracks), loopLengthBeats);
    graphModel.setAudioLoopTracks (id, tracks, loopLengthBeats);
    projectState.setAudioLoopTracks (id, tracks, loopLengthBeats);

    return true;
}

bool ProjectController::renameMixerInput (NodeId id, PortId portId, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Mixer)
        return false;

    auto ports = desc->ports;
    bool found = false;
    for (auto& p : ports)
    {
        if (p.id == portId && p.kind == PortKind::Audio && p.direction == PortDirection::In)
        {
            p.name = name;
            found = true;
            break;
        }
    }

    if (! found)
        return false;

    graphModel.setNodePorts (id, ports, {});
    projectState.setNodePorts (id, ports, {});   // opens the ONE transaction for this whole operation
    return true;
}

bool ProjectController::addMathInput (NodeId nodeId)
{
    if (refuseFrozenEdit (nodeId, "addMathInput"))
        return false;

    if (! graphModel.addMathInput (nodeId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);
    return true;
}

bool ProjectController::removeMathInput (NodeId nodeId)
{
    if (refuseFrozenEdit (nodeId, "removeMathInput"))
        return false;

    // Same mirror-disconnect split as removeMacroKnob: note the edges
    // first, then mirror whichever ones GraphModel actually dropped.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == nodeId)
            affected.push_back (edgeId);

    if (! graphModel.removeMathInput (nodeId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    return true;
}

bool ProjectController::addMidiSplitterOutput (NodeId nodeId)
{
    if (refuseFrozenEdit (nodeId, "addMidiSplitterOutput"))
        return false;

    if (! graphModel.addMidiSplitterOutput (nodeId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);
    return true;
}

bool ProjectController::removeMidiSplitterOutput (NodeId nodeId, PortId portId)
{
    if (refuseFrozenEdit (nodeId, "removeMidiSplitterOutput"))
        return false;

    // Same mirror as removeAudioLoopTrack: survivors' fromPort shifts, the
    // removed output's cables (and any into its params' mod ports) vanish.
    struct OldEdge { NodeId fromNode; PortId fromPort; NodeId toNode; PortId toPort; float amount; bool unipolar; };
    std::unordered_map<EdgeId, OldEdge> oldEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == nodeId || edge.toNode == nodeId)
            oldEdges[edgeId] = { edge.fromNode, edge.fromPort, edge.toNode, edge.toPort, edge.amount, edge.unipolar };

    if (! graphModel.removeMidiSplitterOutput (nodeId, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction; the edge mirror below folds into it.
    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);

    for (const auto& [edgeId, old] : oldEdges)
    {
        const auto* survivor = graphModel.getEdge (edgeId);
        if (survivor == nullptr)
        {
            projectState.disconnectNoTransaction (edgeId);
            continue;
        }

        if (survivor->fromPort != old.fromPort)
        {
            projectState.disconnectNoTransaction (edgeId);
            projectState.connectNoTransaction (edgeId, old.fromNode, survivor->fromPort, old.toNode, old.toPort,
                                               old.amount, old.unipolar);
        }
    }

    return true;
}

bool ProjectController::addMacroKnob (NodeId nodeId)
{
    if (refuseFrozenEdit (nodeId, "addMacroKnob"))
        return false;

    const auto grown = graphModel.addMacroKnob (nodeId);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Deliberately the whole-list replace rather than appendPortAndParam
    // (which the Mixer's own grown input/Level pair uses): that helper
    // opens no transaction of its own, because its only caller folds into
    // the one connectEdge() already opened — adding a Macro knob is a
    // standalone user gesture instead, so it needs its own undo step. Using
    // the same setNodePortsAndParams call the other two knob mutators use
    // also keeps all three on one code path.
    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);
    return true;
}

bool ProjectController::removeMacroKnob (NodeId nodeId, int knobIndex)
{
    if (refuseFrozenEdit (nodeId, "removeMacroKnob"))
        return false;

    // Mirror-disconnect first, while the edges are still resolvable:
    // GraphModel::removeMacroKnob drops any edge wired out of the removed
    // (or renumbered) knob internally, but has no route back into
    // ProjectState (§3.1) — the same split ProjectController::
    // setControlTarget's own disable path already handles this way.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == nodeId)
            affected.push_back (edgeId);

    // Validate before touching anything: the un-expose below must not run
    // for a removal GraphModel is about to reject.
    const auto* before = graphModel.getNodeDescriptor (nodeId);
    if (before == nullptr || before->kind != NodeKind::Macro)
        return false;

    int knobCount = 0;
    bool removedKnobExposed = false;
    for (const auto& p : before->params)
    {
        if (p.id >= 1 && p.id <= (uint32_t) MacroProcessor::maxKnobs)
            ++knobCount;
        if (p.id == MacroProcessor::paramIdForKnob (knobIndex))
            removedKnobExposed = p.exposedToGroup;
    }
    if (knobIndex < 1 || knobIndex > knobCount || knobCount <= 1)
        return false;

    // ONE undo step for the whole operation: every mutator below is a
    // NoTransaction one.
    projectState.beginUndoStep();

    // A removed knob mirrored on its parent Group takes the mirror (and any
    // outer re-exposure of it) along, same cascade as a direct un-expose.
    if (removedKnobExposed)
        persistGroupUnexposes (unexposeGroupParamChain (nodeId, MacroProcessor::paramIdForKnob (knobIndex)), false);

    if (! graphModel.removeMacroKnob (nodeId, knobIndex))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    projectState.setNodePortsAndParamsNoTransaction (nodeId, desc->ports, desc->params);

    // Surviving knobs above the removed one were renumbered, and
    // GraphModel re-pointed their Group mirrors. Persist that; an unchanged
    // mirror writes the same value, which ValueTree ignores.
    if (const auto* groupDesc = graphModel.getNodeDescriptor (desc->parentGroupId))
        for (const auto& mirror : groupDesc->params)
            if (mirror.groupExposedFromNode == nodeId && mirror.groupExposedFromParam.has_value())
                projectState.setGroupMirrorSourceParamNoTransaction (groupDesc->id, mirror.id,
                                                                     *mirror.groupExposedFromParam);

    // GraphModel dropped every edge whose port id no longer resolves —
    // including ones that merely shifted index during the renumber — so
    // mirror exactly the set that actually disappeared rather than assuming
    // which ones those were.
    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    return true;
}

bool ProjectController::renameMacroKnob (NodeId nodeId, int knobIndex, juce::String name)
{
    if (! graphModel.renameMacroKnob (nodeId, knobIndex, std::move (name)))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Both lists in one step, since a knob's name lives on its port AND its
    // param — see ProjectState::setNodePortsAndParams's own comment.
    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);

    // GraphModel renamed every Group mirror of this knob too. Persist each
    // one in the same undo step, walking the same chain outward.
    NodeId sourceNode = nodeId;
    uint32_t sourceParam = MacroProcessor::paramIdForKnob (knobIndex);
    for (int depth = 0; depth < 32; ++depth)
    {
        const auto* sourceDesc = graphModel.getNodeDescriptor (sourceNode);
        const auto* groupDesc = sourceDesc != nullptr ? graphModel.getNodeDescriptor (sourceDesc->parentGroupId) : nullptr;
        if (groupDesc == nullptr)
            break;

        const ParamDescriptor* mirror = nullptr;
        for (const auto& p : groupDesc->params)
            if (p.groupExposedFromNode == sourceNode && p.groupExposedFromParam == sourceParam)
                mirror = &p;
        if (mirror == nullptr)
            break;

        projectState.setParamNameNoTransaction (groupDesc->id, mirror->id, mirror->name);
        sourceNode = groupDesc->id;
        sourceParam = mirror->id;
    }
    return true;
}

bool ProjectController::renameMacroNode (NodeId nodeId, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr || desc->kind != NodeKind::Macro)
        return false;

    graphModel.setMacroName (nodeId, name);

    // Macro reuses NodeDescriptor::name, and therefore the same tree
    // property, as a Group's own label — see GraphTypes.h's comment on that
    // field for why one shared field rather than two.
    projectState.setGroupName (nodeId, std::move (name));
    return true;
}

bool ProjectController::addButtonMacroButton (NodeId nodeId)
{
    if (refuseFrozenEdit (nodeId, "addButtonMacroButton"))
        return false;

    const auto grown = graphModel.addButtonMacroButton (nodeId);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // A standalone user gesture (the "+ Add Button" button), same "its own
    // undo step, not folded into a connect()" reasoning addMacroKnob's own
    // comment gives.
    projectState.setNodePortsAndButtonMacroButtons (nodeId, desc->ports, desc->buttonMacroButtons);
    return true;
}

bool ProjectController::removeButtonMacroButton (NodeId nodeId, uint32_t buttonId)
{
    if (refuseFrozenEdit (nodeId, "removeButtonMacroButton"))
        return false;

    // Mirror-disconnect first, while the edges are still resolvable —
    // GraphModel::removeButtonMacroButton drops any edge wired into either
    // of the removed button's two ports internally, but has no route back
    // into ProjectState (§3.1), same split ProjectController::
    // removeMacroKnob already handles this way.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == nodeId)
            affected.push_back (edgeId);

    if (! graphModel.removeButtonMacroButton (nodeId, buttonId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Opens the ONE transaction for this whole operation; the per-edge
    // mirror-disconnects below fold into it.
    projectState.setNodePortsAndButtonMacroButtons (nodeId, desc->ports, desc->buttonMacroButtons);

    // Unlike a Macro knob, a surviving button's id is never renumbered
    // (see GraphModel.h's ButtonMacroButtonGrowth comment) — only edges
    // that actually pointed at the removed button's own two ports vanish.
    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    return true;
}

bool ProjectController::renameButtonMacroButton (NodeId nodeId, uint32_t buttonId, juce::String name)
{
    if (! graphModel.renameButtonMacroButton (nodeId, buttonId, std::move (name)))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Both lists in one step, since a button's name lives on its own
    // ButtonMacroButton entry AND its Control Out port — same lockstep
    // reasoning renameMacroKnob's own comment gives.
    projectState.setNodePortsAndButtonMacroButtons (nodeId, desc->ports, desc->buttonMacroButtons);
    return true;
}

void ProjectController::pressButtonMacroButton (NodeId nodeId, uint32_t buttonId, bool down)
{
    if (refuseFrozenEdit (nodeId, "pressButtonMacroButton"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr || desc->kind != NodeKind::ButtonMacro)
        return;

    graphModel.pressButtonMacroButton (nodeId, buttonId, down);
}

} // namespace loom
