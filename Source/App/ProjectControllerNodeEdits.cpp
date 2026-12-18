// Kind-specific node edits: patterns, switches, curves.
// Dynamic inputs, tunnels, and display-only state.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/NodeTraitsSupport.h"
#include "MidiFileIO.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MeterProcessor.h"
#include "../Nodes/MixerProcessor.h"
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

    // Mirror-disconnect after GraphModel drops removed lanes' edges.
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

        // Recorded notes replace overlapped same-pitch notes.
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

int ProjectController::setSequencerSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats)
{
    if (refuseFrozenEdit (id, "setSequencerSteps"))
        return 0;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Sequencer)
        return 0;

    int clampedPitches = 0;
    for (auto& note : notes)
    {
        const auto pitch = clampSequencerStepPitch (note.pitch);
        clampedPitches += pitch != note.pitch ? 1 : 0;
        note.pitch = pitch;
        note.chance = std::isfinite (note.chance) ? juce::jlimit (0.0f, 1.0f, note.chance) : 1.0f;
        note.ratchet = juce::jlimit (1, SequencerProcessor::maxRatchet, note.ratchet);
        note.condition = juce::jlimit (0, SequencerProcessor::numConditions - 1, note.condition);
        note.link = juce::jlimit (0, SequencerProcessor::maxLink, note.link);
    }

    graphModel.setSequencerPattern (id, notes, patternLengthBeats);
    projectState.setMidiNotes (id, notes, patternLengthBeats);
    return clampedPitches;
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

    // Scale all beat values, preserving steps and Decay.
    const double oldStepBeats = SequencerProcessor::beatsPerDivision[(size_t) oldDivisionIndex];
    const double newStepBeats = SequencerProcessor::beatsPerDivision[(size_t) newDivisionIndex];
    const double ratio = newStepBeats / oldStepBeats;

    auto notes = desc->midiNotes;
    for (auto& note : notes)
    {
        note.pitch = clampSequencerStepPitch (note.pitch);   // as in setSequencerSteps.
        note.startBeat *= ratio;
        note.lengthBeats *= ratio;
    }
    const double newPatternLengthBeats = desc->patternLengthBeats * ratio;

    // One transaction, so param and pattern stay consistent.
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

    // Re-derive Grid from the param. Callers don't know it,
    // and setSwitchState rebuilds the whole schedule.
    // A placeholder once clobbered the user's Grid.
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

    // Re-derive the grid, as in setMidiSwitchState.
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

    // Sort and clamp: evaluateCurve assumes ascending x.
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

    // Same sort and clamp as setCurveLfoPoints.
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
    // Saturation persists curves via the CurveLfo writer.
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

    // A live pick detaches the lane before queueing.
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

    detachArrangementLaneForManualPick (id);   // see queueMidiSwitchInput.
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

    // Own undo step; no param, so ports-only mirror.
    projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);
    return true;
}

bool ProjectController::removeMidiSwitchInput (NodeId id, PortId portId)
{
    if (refuseFrozenEdit (id, "removeMidiSwitchInput"))
        return false;

    // Mirror-disconnect first, while edges still resolve, §3.1.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id && edge.toPort == portId)
            affected.push_back (edgeId);

    if (! graphModel.removeMidiSwitchInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the one transaction; everything below folds in.
    projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    // Mirror pruned rotation and names. Mode/grid args
    // are never read here, so placeholders are fine.
    projectState.setMidiSwitchStateNoTransaction (id, MidiSwitchMode::Manual, 0, 0,
                                                  desc->midiSwitchRotation, desc->midiSwitchWeights);

    // Segments on the removed port become Auto.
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

    // Own undo step. Mod Clips also grows a hidden param.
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

    // Mirror-disconnect first, as for MidiSwitch.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id && edge.toPort == portId)
            affected.push_back (edgeId);

    if (! graphModel.removeAudioSwitchInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Opens the one transaction for everything below.
    if (desc->kind == NodeKind::ModSwitch)
        projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    else
        projectState.setNodePorts (id, desc->ports, desc->pluginInputBuses);

    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);

    // Placeholders are harmless, as for MidiSwitch.
    projectState.setAudioSwitchStateNoTransaction (id, AudioSwitchMode::Manual, 0, 0,
                                                   desc->audioSwitchRotation, desc->audioSwitchWeights);

    pruneArrangementAfterGraphEdit();   // same as removeMidiSwitchInput.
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

    // Existing channels keep their kind, Tunnel Ins first.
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

    // Same kind keeps cables, so check for cycles.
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

    // Linked tunnels move their whole channel together.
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

    // Mirror the clamped value, not the input.
    projectState.setNoteStyle (id, graphModel.getNodeDescriptor (id)->noteFontSize, std::move (color));
    return true;
}

bool ProjectController::setNoteSize (NodeId id, float width, float height)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Note)
        return false;

    graphModel.setNoteSize (id, width, height);

    // Mirror the clamped value here too.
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

    std::unordered_map<EdgeId, PortId> oldToPorts;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id)
            oldToPorts[edgeId] = edge.toPort;

    const auto grown = graphModel.addMixerInput (id);
    if (! grown.has_value())
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Whole-list replace: needs its own undo step.
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);

    for (const auto& [edgeId, oldToPort] : oldToPorts)
        if (const auto* edge = graphModel.getEdge (edgeId); edge != nullptr && edge->toPort != oldToPort)
        {
            projectState.disconnectNoTransaction (edgeId);
            projectState.connectNoTransaction (edgeId, edge->fromNode, edge->fromPort, id, edge->toPort,
                                               edge->amount, edge->unipolar);
        }

    return true;
}

bool ProjectController::removeMixerInput (NodeId id, PortId portId)
{
    if (refuseFrozenEdit (id, "removeMixerInput"))
        return false;

    // Snapshot input edges first. Old toPort shows
    // afterwards which survivors were re-pointed.
    struct OldEdge { NodeId fromNode; PortId fromPort; PortId oldToPort; float amount; bool unipolar; };
    std::unordered_map<EdgeId, OldEdge> oldEdges;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.toNode == id)
            oldEdges[edgeId] = { edge.fromNode, edge.fromPort, edge.toPort, edge.amount, edge.unipolar };

    // Validate first: don't unexpose for a rejected removal.
    const auto* before = graphModel.getNodeDescriptor (id);
    if (before == nullptr || before->kind != NodeKind::Mixer)
        return false;

    int inputCount = 0;
    int removedIndex = 0;
    for (const auto& p : before->ports)
    {
        if (p.kind != PortKind::Audio || p.direction != PortDirection::In)
            continue;

        ++inputCount;
        if (p.id == portId)
            removedIndex = inputCount;
    }

    if (removedIndex == 0 || inputCount <= MixerProcessor::minInputs)
        return false;

    const auto removedLevelId = (uint32_t) removedIndex;
    std::vector<uint32_t> exposedRemovedParams;
    for (const auto& p : before->params)
        if (p.exposedToGroup
            && (p.id == removedLevelId || p.id == MixerProcessor::muteParamBase + removedLevelId
                || p.id == MixerProcessor::recordArmParamBase + removedLevelId))
            exposedRemovedParams.push_back (p.id);

    ParamRenumbering renumbering;
    for (const auto base : { 0u, MixerProcessor::muteParamBase, MixerProcessor::recordArmParamBase })
    {
        renumbering[base + removedLevelId] = std::nullopt;
        for (auto i = removedLevelId + 1; i <= (uint32_t) inputCount; ++i)
            renumbering[base + i] = base + i - 1;
    }

    // Indices shift, so close open takes first.
    finalizeMixerTakes (id);
    closeAutomationTakesOn (id);

    // One undo step: all mutators below are NoTransaction.
    projectState.beginUndoStep();

    // Removed params take their Group mirrors along.
    std::vector<std::pair<NodeId, uint32_t>> droppedMirrors;
    for (const auto paramId : exposedRemovedParams)
    {
        const auto removals = unexposeGroupParamChain (id, paramId);
        persistGroupUnexposes (removals, false);
        for (const auto& r : removals)
            droppedMirrors.emplace_back (r.groupId, r.mirror.id);
    }

    if (! graphModel.removeMixerInput (id, portId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // Level/Mute ids renumber too.
    projectState.setNodePortsAndParamsNoTransaction (id, desc->ports, desc->params);

    // Persist mirrors re-pointed by the renumber.
    if (const auto* groupDesc = graphModel.getNodeDescriptor (desc->parentGroupId))
        for (const auto& mirror : groupDesc->params)
            if (mirror.groupExposedFromNode == id && mirror.groupExposedFromParam.has_value())
                projectState.setGroupMirrorSourceParamNoTransaction (groupDesc->id, mirror.id,
                                                                     *mirror.groupExposedFromParam);

    // Mirror dropped and re-pointed edges. Keep edge ids,
    // so React Flow doesn't remount wires.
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

    followRenumberedParams (id, renumbering, droppedMirrors);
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

    // One transaction for ports and tracks.
    projectState.setNodePortsAndParams (id, desc->ports, desc->params);
    projectState.setAudioLoopTracksNoTransaction (id, desc->audioLoopTracks, desc->audioLoopLengthBeats);
    return true;
}

bool ProjectController::removeAudioLoopTrack (NodeId id, PortId trackPortId)
{
    if (refuseFrozenEdit (id, "removeAudioLoopTrack"))
        return false;

    // Snapshot output edges before ports renumber.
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

    // Opens the one transaction for everything below.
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
    projectState.setNodePorts (id, ports, {});   // opens the ONE transaction for this operation.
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

    // Note edges first, then mirror what actually dropped.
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

    // Survivors' ports shift; removed output's cables vanish.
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

    // Opens the ONE transaction; the edge mirror joins.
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

    // Whole-list replace: needs its own undo step.
    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);
    return true;
}

bool ProjectController::removeMacroKnob (NodeId nodeId, int knobIndex)
{
    if (refuseFrozenEdit (nodeId, "removeMacroKnob"))
        return false;

    // Note edges first, while still resolvable, §3.1.
    // Incoming too: the knob's mod port may go.
    std::unordered_map<EdgeId, PortId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == nodeId || edge.toNode == nodeId)
            affected[edgeId] = edge.fromPort;

    // Validate first: don't unexpose for a rejected removal.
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

    ParamRenumbering renumbering;
    renumbering[MacroProcessor::paramIdForKnob (knobIndex)] = std::nullopt;
    for (int k = knobIndex + 1; k <= knobCount; ++k)
        renumbering[MacroProcessor::paramIdForKnob (k)] = MacroProcessor::paramIdForKnob (k - 1);

    closeAutomationTakesOn (nodeId);

    // One undo step: all mutators below are NoTransaction.
    projectState.beginUndoStep();

    // Removed knobs take their Group mirrors along.
    std::vector<std::pair<NodeId, uint32_t>> droppedMirrors;
    if (removedKnobExposed)
    {
        const auto removals = unexposeGroupParamChain (nodeId, MacroProcessor::paramIdForKnob (knobIndex));
        persistGroupUnexposes (removals, false);
        for (const auto& r : removals)
            droppedMirrors.emplace_back (r.groupId, r.mirror.id);
    }

    if (! graphModel.removeMacroKnob (nodeId, knobIndex))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    projectState.setNodePortsAndParamsNoTransaction (nodeId, desc->ports, desc->params);

    // Persist mirrors re-pointed by the renumber.
    if (const auto* groupDesc = graphModel.getNodeDescriptor (desc->parentGroupId))
        for (const auto& mirror : groupDesc->params)
            if (mirror.groupExposedFromNode == nodeId && mirror.groupExposedFromParam.has_value())
                projectState.setGroupMirrorSourceParamNoTransaction (groupDesc->id, mirror.id,
                                                                     *mirror.groupExposedFromParam);

    // Mirror dropped and re-pointed edges. Ids stay,
    // so React Flow doesn't remount wires.
    for (const auto& [edgeId, oldFromPort] : affected)
    {
        const auto* survivor = graphModel.getEdge (edgeId);
        if (survivor == nullptr)
        {
            projectState.disconnectNoTransaction (edgeId);
            continue;
        }

        if (survivor->fromPort != oldFromPort)
        {
            projectState.disconnectNoTransaction (edgeId);
            projectState.connectNoTransaction (edgeId, survivor->fromNode, survivor->fromPort, survivor->toNode,
                                               survivor->toPort, survivor->amount, survivor->unipolar);
        }
    }

    followRenumberedParams (nodeId, renumbering, droppedMirrors);
    return true;
}

bool ProjectController::renameMacroKnob (NodeId nodeId, int knobIndex, juce::String name)
{
    if (! graphModel.renameMacroKnob (nodeId, knobIndex, std::move (name)))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Name lives on both port and param.
    projectState.setNodePortsAndParams (nodeId, desc->ports, desc->params);

    // Persist renamed Group mirrors in the same step.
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

    // Macro shares NodeDescriptor::name with Group labels.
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

    // Own undo step.
    projectState.setNodePortsAndButtonMacroButtons (nodeId, desc->ports, desc->buttonMacroButtons);
    return true;
}

bool ProjectController::removeButtonMacroButton (NodeId nodeId, uint32_t buttonId)
{
    if (refuseFrozenEdit (nodeId, "removeButtonMacroButton"))
        return false;

    // Note edges first, while still resolvable, §3.1.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == nodeId)
            affected.push_back (edgeId);

    if (! graphModel.removeButtonMacroButton (nodeId, buttonId))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return false;

    // Opens the one transaction for everything below.
    projectState.setNodePortsAndButtonMacroButtons (nodeId, desc->ports, desc->buttonMacroButtons);

    // Surviving ids are never renumbered.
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

    // Name lives on the button and its port.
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
