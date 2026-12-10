// Arrangement timeline: lanes, automation, live mode and recording.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Midi/MidiControllerHub.h"

#include <algorithm>

namespace loom
{

namespace
{
    ProjectState::PersistedArrangement toPersistedArrangement (const ArrangementState& state)
    {
        ProjectState::PersistedArrangement p;
        p.songEnd = state.songEndBeats;
        p.loopEnabled = state.loopEnabled;
        p.loopStart = state.loopStartBeats;
        p.loopEnd = state.loopEndBeats;
        p.snap = state.snap;
        p.nextId = state.nextId;

        for (const auto& lane : state.lanes)
        {
            ProjectState::PersistedArrangement::Lane pl;
            pl.kind = static_cast<int> (lane.kind);
            pl.nodeId = lane.nodeId;
            pl.paramId = lane.paramId;
            pl.height = lane.heightPx;
            pl.collapsed = lane.collapsed;
            pl.colour = lane.colour;
            for (const auto& c : lane.clips)
            {
                ProjectState::PersistedArrangement::Clip pc { c.id, c.name, c.colour, c.startBeats, c.lengthBeats,
                                                              static_cast<int> (c.kind), c.inputPort, {} };
                for (const auto& point : c.points)
                    pc.points.push_back ({ point.offsetBeats, point.value, point.tension });
                pl.clips.push_back (std::move (pc));
            }
            p.lanes.push_back (std::move (pl));
        }

        for (const auto& m : state.markers)
            p.markers.push_back ({ m.id, m.name, m.colour, m.startBeats });
        for (const auto& t : state.tempoPoints)
            p.tempoPoints.push_back ({ t.id, t.startBeats, t.bpm, t.ramp });
        for (const auto& m : state.meterChanges)
            p.meters.push_back ({ m.id, m.bar, m.numerator, m.denominator });
        p.beatsPerBar = state.beatsPerBar;
        p.beatUnit = state.beatUnit;
        p.tempoLaneShown = state.tempoLaneShown;
        p.meterRowShown = state.meterRowShown;
        return p;
    }

    ArrangementState fromPersistedArrangement (const ProjectState::PersistedArrangement& p)
    {
        ArrangementState state;
        state.songEndBeats = p.songEnd;
        state.loopEnabled = p.loopEnabled;
        state.loopStartBeats = p.loopStart;
        state.loopEndBeats = p.loopEnd;
        state.snap = p.snap;
        state.nextId = p.nextId;

        for (const auto& pl : p.lanes)
        {
            ArrangementLane lane;
            lane.kind = pl.kind == 1   ? ArrangementLaneKind::Automation
                      : pl.kind == 2 ? ArrangementLaneKind::AudioLoop
                      : pl.kind == 3 ? ArrangementLaneKind::PianoRoll
                                     : ArrangementLaneKind::Switch;
            lane.nodeId = pl.nodeId;
            lane.paramId = pl.paramId;
            lane.heightPx = pl.height;
            lane.collapsed = pl.collapsed;
            lane.colour = pl.colour;
            for (const auto& pc : pl.clips)
            {
                ArrangementClip c;
                c.id = pc.id;
                c.name = pc.name;
                c.colour = pc.colour;
                c.startBeats = pc.start;
                c.lengthBeats = pc.length;
                c.kind = static_cast<ArrangementSegmentKind> (juce::jlimit (0, 2, pc.kind));
                c.inputPort = pc.port;
                for (const auto& point : pc.points)
                    c.points.push_back ({ point.offset, static_cast<float> (point.value), static_cast<float> (point.tension) });
                lane.clips.push_back (std::move (c));
            }
            state.lanes.push_back (std::move (lane));
        }

        for (const auto& pm : p.markers)
            state.markers.push_back ({ pm.id, pm.name, pm.colour, pm.start });
        for (const auto& pt : p.tempoPoints)
            state.tempoPoints.push_back ({ pt.id, pt.start, pt.bpm, pt.ramp });
        for (const auto& pm : p.meters)
            state.meterChanges.push_back ({ pm.id, pm.bar, pm.numerator, pm.denominator });
        state.beatsPerBar = p.beatsPerBar;
        state.beatUnit = p.beatUnit;
        // Old projects lack the flag; show rows with data.
        state.tempoLaneShown = p.tempoLaneShown || ! p.tempoPoints.empty();
        state.meterRowShown = p.meterRowShown || ! p.meters.empty();
        return state;
    }

    bool sameArrangement (const ArrangementState& a, const ArrangementState& b)
    {
        if (a.songEndBeats != b.songEndBeats || a.loopEnabled != b.loopEnabled || a.loopStartBeats != b.loopStartBeats
            || a.loopEndBeats != b.loopEndBeats || a.snap != b.snap || a.nextId != b.nextId
            || a.lanes.size() != b.lanes.size() || a.markers.size() != b.markers.size()
            || a.beatsPerBar != b.beatsPerBar || a.beatUnit != b.beatUnit || a.tempoLaneShown != b.tempoLaneShown
            || a.meterRowShown != b.meterRowShown || a.tempoPoints.size() != b.tempoPoints.size()
            || a.meterChanges.size() != b.meterChanges.size())
            return false;

        for (size_t i = 0; i < a.tempoPoints.size(); ++i)
        {
            const auto& pa = a.tempoPoints[i];
            const auto& pb = b.tempoPoints[i];
            if (pa.id != pb.id || pa.startBeats != pb.startBeats || pa.bpm != pb.bpm || pa.ramp != pb.ramp)
                return false;
        }

        for (size_t i = 0; i < a.meterChanges.size(); ++i)
        {
            const auto& ma = a.meterChanges[i];
            const auto& mb = b.meterChanges[i];
            if (ma.id != mb.id || ma.bar != mb.bar || ma.numerator != mb.numerator || ma.denominator != mb.denominator)
                return false;
        }

        for (size_t l = 0; l < a.lanes.size(); ++l)
        {
            const auto& la = a.lanes[l];
            const auto& lb = b.lanes[l];
            if (la.kind != lb.kind || la.nodeId != lb.nodeId || la.paramId != lb.paramId || la.heightPx != lb.heightPx
                || la.collapsed != lb.collapsed || la.colour != lb.colour || la.clips.size() != lb.clips.size())
                return false;
            for (size_t i = 0; i < la.clips.size(); ++i)
            {
                const auto& ca = la.clips[i];
                const auto& cb = lb.clips[i];
                if (ca.id != cb.id || ca.name != cb.name || ca.colour != cb.colour || ca.startBeats != cb.startBeats
                    || ca.lengthBeats != cb.lengthBeats || ca.kind != cb.kind || ca.inputPort != cb.inputPort
                    || ca.points.size() != cb.points.size())
                    return false;
                for (size_t k = 0; k < ca.points.size(); ++k)
                    if (ca.points[k].offsetBeats != cb.points[k].offsetBeats || ca.points[k].value != cb.points[k].value
                        || ca.points[k].tension != cb.points[k].tension)
                        return false;
            }
        }

        for (size_t i = 0; i < a.markers.size(); ++i)
        {
            const auto& ma = a.markers[i];
            const auto& mb = b.markers[i];
            if (ma.id != mb.id || ma.name != mb.name || ma.colour != mb.colour || ma.startBeats != mb.startBeats)
                return false;
        }
        return true;
    }
}

ArrangementTargets ProjectController::collectArrangementTargets() const
{
    ArrangementTargets targets;
    auto& switches = targets.switches;
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        // Group mirrors aren't real params; automate the source.
        if (desc.kind != NodeKind::Group)
            for (const auto& param : desc.params)
                if (! param.groupExposedFromNode.has_value() && ! nodeKindParamAffectsLatency (desc.kind, param.id))
                    targets.automatable.insert ({ id, param.id });

        if (desc.kind == NodeKind::AudioLoop)
            targets.audioLoops.insert (id);
        if (desc.kind == NodeKind::PianoRoll)
            targets.pianoRolls.insert (id);

        if (desc.kind == NodeKind::MidiSwitch)
        {
            auto& ports = switches[id];
            for (const auto& port : desc.ports)
                if (isSwitchableMidiSwitchInputPort (port))
                    ports.push_back (port.id);
        }
        else if (nodeKindUsesAudioSwitchEngine (desc.kind))
        {
            auto& ports = switches[id];
            for (const auto& port : desc.ports)
                if (isSwitchableAudioSwitchInputPort (port))
                    ports.push_back (port.id);
        }
    }
    return targets;
}

std::pair<NodeId, uint32_t> ProjectController::resolveMirroredParam (NodeId id, uint32_t paramId) const
{
    for (int guard = 0; guard < 64; ++guard)
    {
        const auto* desc = graphModel.getNodeDescriptor (id);
        if (desc == nullptr)
            break;

        const ParamDescriptor* param = nullptr;
        for (const auto& p : desc->params)
            if (p.id == paramId)
            {
                param = &p;
                break;
            }

        if (param == nullptr || ! param->groupExposedFromNode.has_value() || ! param->groupExposedFromParam.has_value())
            break;

        id = *param->groupExposedFromNode;
        paramId = *param->groupExposedFromParam;
    }
    return { id, paramId };
}

bool ProjectController::setArrangement (ArrangementState next)
{
    normalizeArrangement (next, collectArrangementTargets());

    if (! arrangementFitsFlatLimit (next))
    {
        juce::Logger::writeToLog ("ProjectController::setArrangement: refused, a lane would flatten past "
                                  + juce::String (arrangementLimits::maxFlatSegments) + " segments");
        return false;
    }

    if (sameArrangement (next, arrangement))
        return true;

    arrangement = std::move (next);
    projectState.setArrangement (toPersistedArrangement (arrangement));
    republishArrangement();
    return true;
}

bool ProjectController::setArrangementAndAudioLoops (ArrangementState next, const std::vector<AudioLoopTracksEdit>& edits)
{
    normalizeArrangement (next, collectArrangementTargets());

    if (! arrangementFitsFlatLimit (next))
    {
        juce::Logger::writeToLog ("ProjectController::setArrangementAndAudioLoops: refused, a lane would flatten past "
                                  + juce::String (arrangementLimits::maxFlatSegments) + " segments");
        return false;
    }

    // Check up front: refusals change nothing.
    std::vector<AudioLoopProcessor*> liveLoops;
    for (const auto& edit : edits)
    {
        const auto* desc = graphModel.getNodeDescriptor (edit.id);
        auto* live = desc != nullptr && desc->kind == NodeKind::AudioLoop
                         ? dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (edit.id))
                         : nullptr;
        if (live == nullptr)
            return false;
        liveLoops.push_back (live);
    }

    const bool arrangementChanged = ! sameArrangement (next, arrangement);
    if (! arrangementChanged && edits.empty())
        return true;

    projectState.beginUndoStep();

    for (size_t i = 0; i < edits.size(); ++i)
    {
        const auto& edit = edits[i];
        liveLoops[i]->setTracks (resolveAudioLoopTracks (edit.tracks), edit.loopLengthBeats);
        graphModel.setAudioLoopTracks (edit.id, edit.tracks, edit.loopLengthBeats);
        projectState.setAudioLoopTracksNoTransaction (edit.id, edit.tracks, edit.loopLengthBeats);
    }

    if (arrangementChanged)
    {
        arrangement = std::move (next);
        projectState.setArrangementNoTransaction (toPersistedArrangement (arrangement));
        republishArrangement();
    }

    return true;
}

bool ProjectController::setNodeInArrangement (NodeId id, bool inArrangement)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr
        || (desc->kind != NodeKind::MidiSwitch && ! nodeKindUsesAudioSwitchEngine (desc->kind) && desc->kind != NodeKind::AudioLoop
            && desc->kind != NodeKind::PianoRoll))
        return false;

    const bool isAudioLoop = desc->kind == NodeKind::AudioLoop;
    const bool isPianoRoll = desc->kind == NodeKind::PianoRoll;
    const bool present = (isAudioLoop   ? findArrangementAudioLoopLane (arrangement, id)
                          : isPianoRoll ? findArrangementPianoRollLane (arrangement, id)
                                        : findArrangementLane (arrangement, id)) != nullptr;
    if (present == inArrangement)
        return false;

    if (inArrangement && (int) arrangement.lanes.size() >= arrangementLimits::maxLanes)
        return false;

    auto next = arrangement;
    if (inArrangement && (isAudioLoop || isPianoRoll))
    {
        // Lanes hold no clips. Without a song,
        // set whole bars covering everything.
        if (next.songEndBeats <= 0.0)
        {
            double contentEnd = 0.0;
            for (const auto& track : desc->audioLoopTracks)
                for (const auto& clip : track.clips)
                    contentEnd = juce::jmax (contentEnd, clip.startBeat + clip.lengthBeats);
            if (isPianoRoll)
                for (const auto& note : desc->midiNotes)
                    contentEnd = juce::jmax (contentEnd, note.startBeat + note.lengthBeats);
            next.songEndBeats = juce::jmax (arrangementBeatOfBar (next, defaultArrangementSongBars),
                                            arrangementBarCeilBeats (next, contentEnd));
        }

        ArrangementLane lane;
        lane.kind = isPianoRoll ? ArrangementLaneKind::PianoRoll : ArrangementLaneKind::AudioLoop;
        lane.nodeId = id;
        lane.colour = pickArrangementLaneColour (next, juce::Random::getSystemRandom());
        next.lanes.push_back (std::move (lane));
    }
    else if (inArrangement)
    {
        // Gaps are Off, so add a whole-song Auto clip.
        // Adding a switch lane then changes nothing.
        if (next.songEndBeats <= 0.0)
            next.songEndBeats = arrangementBeatOfBar (next, defaultArrangementSongBars);

        ArrangementLane lane;
        lane.nodeId = id;
        lane.colour = pickArrangementLaneColour (next, juce::Random::getSystemRandom());
        ArrangementClip clip;
        clip.id = next.nextId++;
        clip.colour = lane.colour;
        clip.startBeats = 0.0;
        clip.lengthBeats = next.songEndBeats;
        clip.kind = ArrangementSegmentKind::Auto;
        lane.clips.push_back (clip);
        next.lanes.push_back (std::move (lane));
    }
    else
    {
        next.lanes.erase (std::remove_if (next.lanes.begin(), next.lanes.end(),
                                          [id] (const ArrangementLane& l) { return ! l.isAutomation() && l.nodeId == id; }),
                          next.lanes.end());
    }

    detachedArrangementLanes.erase (id);
    return setArrangement (std::move (next));
}

void ProjectController::seekTransport (double ppq)
{
    // Ruler clicks close takes before the seek.
    if (isRecordRunActive() && (! openAutomationTakes.empty() || ! openSwitchTakes.empty()))
        closeRecordingTakes (recordPositionBeats());

    resumeBeats = -1.0;   // a ruler click wins over the Stop spot.
    graphModel.getTransportState().requestSeekBeats (juce::jmax (0.0, ppq));
}

void ProjectController::resumeArrangementLane (NodeId id)
{
    if (detachedArrangementLanes.erase (id) > 0)
        republishArrangement();
}

bool ProjectController::setParamInArrangement (NodeId nodeId, uint32_t paramId, bool inArrangement)
{
    const auto [id, pid] = resolveMirroredParam (nodeId, paramId);
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind == NodeKind::Group)
        return false;

    const ParamDescriptor* param = nullptr;
    for (const auto& p : desc->params)
        if (p.id == pid)
        {
            param = &p;
            break;
        }
    if (param == nullptr)
        return false;

    const bool present = findArrangementAutomationLane (arrangement, id, pid) != nullptr;
    if (present == inArrangement || (inArrangement && nodeKindParamAffectsLatency (desc->kind, pid)))
        return false;

    auto next = arrangement;
    if (inArrangement)
    {
        const auto automationLanes = std::count_if (next.lanes.begin(), next.lanes.end(),
                                                    [] (const ArrangementLane& l) { return l.isAutomation(); });
        if ((int) next.lanes.size() >= arrangementLimits::maxLanes || automationLanes >= arrangementLimits::maxAutomationLanes)
            return false;

        if (next.songEndBeats <= 0.0)
            next.songEndBeats = arrangementBeatOfBar (next, defaultArrangementSongBars);

        // Flat at the current value, so audibly neutral.
        const float fraction = paramValueToFraction (param->defaultValue, param->range, param->logarithmic);

        ArrangementLane lane;
        lane.kind = ArrangementLaneKind::Automation;
        lane.nodeId = id;
        lane.paramId = pid;
        lane.colour = pickArrangementLaneColour (next, juce::Random::getSystemRandom());
        ArrangementClip clip;
        clip.id = next.nextId++;
        clip.colour = lane.colour;
        clip.startBeats = 0.0;
        clip.lengthBeats = next.songEndBeats;
        clip.points.push_back ({ 0.0, fraction, 0.0f });
        clip.points.push_back ({ next.songEndBeats, fraction, 0.0f });
        lane.clips.push_back (std::move (clip));
        next.lanes.push_back (std::move (lane));
    }
    else
    {
        const auto targetId = id;
        const auto targetParam = pid;
        next.lanes.erase (std::remove_if (next.lanes.begin(), next.lanes.end(),
                                          [targetId, targetParam] (const ArrangementLane& l)
                                          { return l.isAutomation() && l.nodeId == targetId && l.paramId == targetParam; }),
                          next.lanes.end());
    }

    detachedAutomationLanes.erase ({ id, pid });
    return setArrangement (std::move (next));
}

void ProjectController::resumeAutomationLane (NodeId id, uint32_t paramId)
{
    if (detachedAutomationLanes.erase ({ id, paramId }) > 0)
        publishAutomationLanes();
}

void ProjectController::setArrangementLive (bool live)
{
    if (live == isArrangementLive())
        return;

    // Live and Record exclude each other: punch out before letting go.
    if (live && recordArmed)
        setArrangementRecord (false);

    projectState.setArrangementLive (live);

    // Either way all lanes reattach, like Stop.
    detachedArrangementLanes.clear();
    detachedAutomationLanes.clear();
    republishArrangement();
}

bool ProjectController::isArrangementLive() const
{
    return projectState.getArrangementLive();
}

bool ProjectController::arrangementPlaysLive() const
{
    return isArrangementLive() && ! songExportOverridesLive;
}

void ProjectController::beginSongExportArrangement()
{
    songExportOverridesLive = true;
    detachedArrangementLanes.clear();
    detachedAutomationLanes.clear();
    republishArrangement();
}

void ProjectController::restoreTransportSongRegion()
{
    songExportOverridesLive = false;
    republishArrangement();
}

std::map<juce::String, uint32_t> ProjectController::getCurrentArrangementSegments() const
{
    std::map<juce::String, uint32_t> current;
    if (! isPlaying() || arrangement.songEndBeats <= 0.0 || arrangementPlaysLive())
        return current;

    const auto position = graphModel.getTransportState().getPosition();
    const auto ppq = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    if (! ppq.hasValue())
        return current;

    for (const auto& lane : arrangement.lanes)
        if (const auto clip = findArrangementClipAt (arrangement, lane, *ppq))
            current[lane.isAutomation() ? juce::String (lane.nodeId) + ":" + juce::String (lane.paramId)
                                        : juce::String (lane.nodeId)] = *clip;
    return current;
}

void ProjectController::pruneDetachedArrangementLanes()
{
    for (auto it = detachedArrangementLanes.begin(); it != detachedArrangementLanes.end();)
        it = findArrangementLane (arrangement, *it) == nullptr ? detachedArrangementLanes.erase (it) : std::next (it);
    for (auto it = detachedAutomationLanes.begin(); it != detachedAutomationLanes.end();)
        it = findArrangementAutomationLane (arrangement, it->first, it->second) == nullptr ? detachedAutomationLanes.erase (it)
                                                                                          : std::next (it);
}

void ProjectController::publishAutomationLanes()
{
    std::vector<GraphModel::AutomationRouteSpec> specs;
    const bool live = arrangementPlaysLive();
    for (const auto& lane : arrangement.lanes)
    {
        if (! lane.isAutomation())
            continue;

        // No song: empty curve, lane never plays.
        GraphModel::AutomationRouteSpec spec;
        spec.targetNodeId = lane.nodeId;
        spec.targetParamId = lane.paramId;
        // Latched lanes are off their curve while writing.
        // Live detaches every lane the same way.
        spec.attached = ! live
                        && detachedAutomationLanes.count ({ lane.nodeId, lane.paramId }) == 0
                        && openAutomationTakes.count ({ lane.nodeId, lane.paramId }) == 0;
        spec.curve = std::make_shared<const AutomationCurve> (flattenAutomationLane (arrangement, lane));
        specs.push_back (std::move (spec));
    }
    graphModel.setAutomationRoutes (std::move (specs));
}

void ProjectController::detachAutomationLaneForManualEdit (NodeId nodeId, uint32_t paramId)
{
    if (! isPlaying() || arrangement.songEndBeats <= 0.0 || arrangementPlaysLive())
        return;
    const auto key = resolveMirroredParam (nodeId, paramId);
    if (findArrangementAutomationLane (arrangement, key.first, key.second) == nullptr)
        return;
    if (detachedAutomationLanes.insert (key).second)
        publishAutomationLanes();
}

void ProjectController::rebuildArrangementFromProjectState()
{
    auto next = fromPersistedArrangement (projectState.getArrangement());
    normalizeArrangement (next, collectArrangementTargets());
    arrangement = std::move (next);

    // A lane that no longer exists can't stay detached.
    pruneDetachedArrangementLanes();

    republishArrangement();
}

void ProjectController::pruneArrangementAfterGraphEdit()
{
    pruneRecordingTakes();   // deleted nodes drop open takes.

    auto next = arrangement;
    normalizeArrangement (next, collectArrangementTargets());
    if (sameArrangement (next, arrangement))
        return;

    arrangement = std::move (next);
    projectState.setArrangementNoTransaction (toPersistedArrangement (arrangement));
    pruneDetachedArrangementLanes();

    republishArrangement();
}

void ProjectController::closeAutomationTakesOn (NodeId id)
{
    if (std::any_of (openAutomationTakes.begin(), openAutomationTakes.end(),
                     [id] (const auto& take) { return take.first.first == id; }))
        closeRecordingTakes (recordPositionBeats());
}

void ProjectController::followRenumberedParams (NodeId id, const ParamRenumbering& moved,
                                                const std::vector<std::pair<NodeId, uint32_t>>& droppedMirrors)
{
    const auto removed = [&] (NodeId nodeId, uint32_t paramId)
    {
        const auto it = nodeId == id ? moved.find (paramId) : moved.end();
        return it != moved.end() && ! it->second.has_value();
    };
    const auto renumbered = [&] (NodeId nodeId, uint32_t paramId)
    {
        const auto it = nodeId == id ? moved.find (paramId) : moved.end();
        return it != moved.end() ? it->second.value_or (paramId) : paramId;
    };

    std::set<std::pair<NodeId, uint32_t>> detached;
    for (const auto& [nodeId, paramId] : detachedAutomationLanes)
        if (! removed (nodeId, paramId))
            detached.insert ({ nodeId, renumbered (nodeId, paramId) });
    detachedAutomationLanes = std::move (detached);

    auto next = arrangement;
    next.lanes.erase (std::remove_if (next.lanes.begin(), next.lanes.end(),
                                      [&] (const ArrangementLane& l) { return l.isAutomation() && removed (l.nodeId, l.paramId); }),
                      next.lanes.end());
    for (auto& lane : next.lanes)
        if (lane.isAutomation())
            lane.paramId = renumbered (lane.nodeId, lane.paramId);
    normalizeArrangement (next, collectArrangementTargets());

    if (! sameArrangement (next, arrangement))
    {
        arrangement = std::move (next);
        projectState.setArrangementNoTransaction (toPersistedArrangement (arrangement));
        republishArrangement();
    }

    auto mappings = loadPersistedMidiMappings();
    const auto countBefore = mappings.size();
    mappings.erase (std::remove_if (mappings.begin(), mappings.end(), [&] (const MidiMapping& m)
                    {
                        const std::pair<NodeId, uint32_t> target { m.targetNodeId, m.targetParamId };
                        return m.targetKind == MidiMappingTargetKind::param
                               && (removed (m.targetNodeId, m.targetParamId)
                                   || std::find (droppedMirrors.begin(), droppedMirrors.end(), target) != droppedMirrors.end());
                    }),
                    mappings.end());

    bool changed = mappings.size() != countBefore;
    for (auto& m : mappings)
        if (m.targetKind == MidiMappingTargetKind::param)
            if (const auto to = renumbered (m.targetNodeId, m.targetParamId); to != m.targetParamId)
            {
                m.targetParamId = to;
                changed = true;
            }

    if (changed)
        persistMidiMappings (mappings, false);

    // Always: Group mirrors may resolve to new ids.
    syncMidiModulationRoutes (mappings);

    // Stale routes may have written reused ids.
    if (const auto* desc = graphModel.getNodeDescriptor (id))
        for (const auto& param : desc->params)
            if (moved.count (param.id) != 0)
                graphModel.setParam (id, param.id, param.defaultValue);

    if (changed && midiMappingsRewritten)
        midiMappingsRewritten();
}

void ProjectController::republishArrangement()
{
    // Live: transport runs free, like songless projects.
    const bool hasSong = arrangement.songEndBeats > 0.0 && ! arrangementPlaysLive();
    const auto [loopStart, loopEnd] = arrangementLoopRegion (arrangement);
    graphModel.getTransportState().setSongRegion (hasSong, arrangementSongLengthBeats (arrangement),
                                                  hasSong && arrangement.loopEnabled, loopStart, loopEnd);

    // Meter always holds; tempo plays only with song.
    std::vector<TempoPoint> tempoPoints;
    if (hasSong)
        for (const auto& p : arrangement.tempoPoints)
            tempoPoints.push_back ({ p.startBeats, p.bpm, p.ramp });
    std::vector<MeterChange> meters;
    for (const auto& m : arrangement.meterChanges)
        meters.push_back ({ m.bar, m.numerator, m.denominator });
    graphModel.getTransportState().setTempoMap (std::move (tempoPoints), arrangement.beatsPerBar, arrangement.beatUnit, std::move (meters));

    publishArrangementLanes();
    publishAutomationLanes();
}

void ProjectController::publishArrangementLanes()
{
    // One snapshot per switch, even disabled ones.
    // It's large, so build once on the heap.
    auto snapshot = std::make_unique<ArrangementLaneSnapshot>();
    const double songLength = arrangementSongLengthBeats (arrangement);
    const bool live = arrangementPlaysLive();

    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::MidiSwitch && ! nodeKindUsesAudioSwitchEngine (desc.kind))
            continue;

        snapshot->enabled = false;
        snapshot->attached = detachedArrangementLanes.count (id) == 0 && openSwitchTakes.count (id) == 0;
        snapshot->songLengthBeats = songLength;
        snapshot->count = 0;

        if (! live)   // Live: every switch runs its own Mode
        {
            const auto flat = flattenArrangementLane (arrangement, id);
            if (! flat.empty())
            {
                snapshot->enabled = true;
                snapshot->count = juce::jmin ((int) flat.size(), ArrangementLaneSnapshot::maxSegments);
                for (int i = 0; i < snapshot->count; ++i)
                    snapshot->segments[(size_t) i] = { flat[(size_t) i].startPpq,
                                                       static_cast<LaneSegmentKind> (static_cast<int> (flat[(size_t) i].kind)),
                                                       flat[(size_t) i].inputPort };
            }
        }

        auto* live = graphModel.getLiveProcessor (id);
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (live))
            midiSwitch->setArrangementLane (*snapshot);
        else if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (live))
            audioSwitch->setArrangementLane (*snapshot);
    }

    publishNodeArrangementModes();
}

void ProjectController::publishNodeArrangementModes()
{
    // Every one, every time, so removed lanes leave arrangement mode.
    const bool live = arrangementPlaysLive();
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind == NodeKind::AudioLoop)
        {
            if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (id)))
                audioLoop->setArrangementMode (! live && findArrangementAudioLoopLane (arrangement, id) != nullptr);
        }
        else if (desc.kind == NodeKind::PianoRoll)
        {
            if (auto* pianoRoll = dynamic_cast<PianoRollProcessor*> (graphModel.getLiveProcessor (id)))
                pianoRoll->setArrangementMode (! live && findArrangementPianoRollLane (arrangement, id) != nullptr);
        }
    }
}

void ProjectController::detachArrangementLaneForManualPick (NodeId id)
{
    // In a run, a pick latches the switch lane.
    if (isRecordRunActive())
    {
        const double beats = recordPositionBeats();
        if (isRecordRunActive() && openSwitchTakes.count (id) == 0)
        {
            int provisional = 0;
            for (const auto& [k, take] : openAutomationTakes)
                provisional += findArrangementAutomationLane (arrangement, k.first, k.second) == nullptr ? 1 : 0;
            for (const auto& [nodeId, take] : openSwitchTakes)
                provisional += findArrangementLane (arrangement, nodeId) == nullptr ? 1 : 0;

            const bool hasLane = findArrangementLane (arrangement, id) != nullptr;
            if (! hasLane && (int) arrangement.lanes.size() + provisional >= arrangementLimits::maxLanes)
            {
                if (! recordLimitNoticed)
                {
                    recordLimitNoticed = true;
                    recordNotices.add ("Arrangement lane limit reached");
                }
                return;
            }

            PortId active = 0;
            auto* live = graphModel.getLiveProcessor (id);
            if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (live))
                active = midiSwitch->getActiveInput();
            else if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (live))
                active = audioSwitch->getActiveInput();

            SwitchTake take;
            take.takeId = nextRecordTakeId++;
            take.nodeId = id;
            take.startBeats = beats;
            take.changes.push_back ({ beats, active });
            openSwitchTakes.emplace (id, std::move (take));
            setSwitchChangeReporting (id, true);
            publishArrangementLanes();
        }
        return;
    }

    if (! isPlaying() || arrangement.songEndBeats <= 0.0 || arrangementPlaysLive())
        return;
    if (findArrangementLane (arrangement, id) == nullptr)
        return;
    if (detachedArrangementLanes.insert (id).second)
        republishArrangement();
}

// --- Automation record ------------------------------------------------------

bool ProjectController::isRecordRunActive() const
{
    return recordArmed && isPlaying();
}

void ProjectController::setArrangementRecord (bool armed)
{
    if (armed == recordArmed)
        return;

    if (! armed)
    {
        // Punch out here, or where audio stopped or wrapped.
        syncRecordingJumps();
        if (! openAutomationTakes.empty() || ! openSwitchTakes.empty())
            closeRecordingTakes (recordPositionBeats());
        recordArmed = false;
        return;
    }

    // Takes write the arrangement, so it must be playing: leave Live.
    setArrangementLive (false);

    recordArmed = true;
    recordLimitNoticed = false;
    recordJumpCount = graphModel.getTransportState().getJumpCount();
}

void ProjectController::pollArrangementRecording()
{
    syncRecordingJumps();
    drainSwitchTakeQueues();
}

std::vector<ProjectController::RecordingTakeView> ProjectController::collectRecordingTakes()
{
    std::vector<RecordingTakeView> views;

    for (auto& [key, take] : openAutomationTakes)
    {
        RecordingTakeView v;
        v.id = take.takeId;
        v.laneKey = juce::String (key.first) + ":" + juce::String (key.second);
        v.automation = true;
        v.startBeats = take.startBeats;
        v.provisional = findArrangementAutomationLane (arrangement, key.first, key.second) == nullptr;
        for (size_t i = take.pushedPoints; i < take.points.size(); ++i)
            v.points.push_back (take.points[i]);
        take.pushedPoints = take.points.size();
        views.push_back (std::move (v));
    }

    for (auto& [nodeId, take] : openSwitchTakes)
    {
        RecordingTakeView v;
        v.id = take.takeId;
        v.laneKey = juce::String (nodeId);
        v.automation = false;
        v.startBeats = take.startBeats;
        v.provisional = findArrangementLane (arrangement, nodeId) == nullptr;
        for (size_t i = take.pushedChanges; i < take.changes.size(); ++i)
            v.changes.push_back (take.changes[i]);
        take.pushedChanges = take.changes.size();
        views.push_back (std::move (v));
    }

    return views;
}

juce::StringArray ProjectController::consumeRecordingNotices()
{
    juce::StringArray out;
    out.swapWith (recordNotices);
    return out;
}

bool ProjectController::isAutomatableParam (NodeId nodeId, uint32_t paramId) const
{
    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr || desc->kind == NodeKind::Group)
        return false;
    for (const auto& p : desc->params)
        if (p.id == paramId)
            return ! p.groupExposedFromNode.has_value() && ! nodeKindParamAffectsLatency (desc->kind, paramId);
    return false;
}

float ProjectController::effectiveParamFraction (NodeId nodeId, uint32_t paramId)
{
    const auto* desc = graphModel.getNodeDescriptor (nodeId);
    if (desc == nullptr)
        return 0.0f;

    for (const auto& p : desc->params)
    {
        if (p.id != paramId)
            continue;

        // Same depth math as deliverBlock: records what's heard.
        float sum = 0.0f;
        auto& router = graphModel.getModulationRouter();
        for (const auto& route : midiDepthRoutes)
            if (route.nodeId == nodeId && route.paramId == paramId)
                sum += modulationContribution (router.getOrCreateMidiHeldValueCell (route.mappingId)->load (std::memory_order_acquire),
                                               route.amount, route.unipolar, { -1.0f, 1.0f }, p.range, p.logarithmic);

        const float value = applyModulationSum (p.defaultValue, sum, p.range, p.logarithmic);
        return paramValueToFraction (value, p.range, p.logarithmic);
    }
    return 0.0f;
}

std::optional<float> ProjectController::recordableFractionBefore (NodeId id, uint32_t paramId)
{
    if (recordHookSuspended || ! isRecordRunActive())
        return std::nullopt;

    const auto key = resolveMirroredParam (id, paramId);
    if (openAutomationTakes.count (key) != 0 || ! isAutomatableParam (key.first, key.second))
        return std::nullopt;
    return effectiveParamFraction (key.first, key.second);
}

void ProjectController::onManualParamEdit (NodeId id, uint32_t paramId, std::optional<float> fractionBefore)
{
    if (recordHookSuspended)
        return;

    const auto key = resolveMirroredParam (id, paramId);
    if (! isRecordRunActive() || ! isAutomatableParam (key.first, key.second))
    {
        detachAutomationLaneForManualEdit (id, paramId);
        return;
    }

    const double beats = recordPositionBeats();
    if (! isRecordRunActive())
        return;   // the song end stopped playback meanwhile.

    const float fraction = effectiveParamFraction (key.first, key.second);

    if (auto it = openAutomationTakes.find (key); it != openAutomationTakes.end())
    {
        auto& points = it->second.points;
        if (! points.empty() && beats <= points.back().first + 1.0e-9)
            points.back().second = fraction;   // same position: latest value wins.
        else
            points.push_back ({ beats, fraction });
        return;
    }

    // Latch. New lanes need room; else toast once.
    if (findArrangementAutomationLane (arrangement, key.first, key.second) == nullptr)
    {
        int automationLanes = 0;
        for (const auto& lane : arrangement.lanes)
            automationLanes += lane.isAutomation() ? 1 : 0;

        int provisional = 0;
        for (const auto& [k, take] : openAutomationTakes)
            provisional += findArrangementAutomationLane (arrangement, k.first, k.second) == nullptr ? 1 : 0;
        int provisionalSwitches = 0;
        for (const auto& [nodeId, take] : openSwitchTakes)
            provisionalSwitches += findArrangementLane (arrangement, nodeId) == nullptr ? 1 : 0;

        if (automationLanes + provisional >= arrangementLimits::maxAutomationLanes
            || (int) arrangement.lanes.size() + provisional + provisionalSwitches >= arrangementLimits::maxLanes)
        {
            if (! recordLimitNoticed)
            {
                recordLimitNoticed = true;
                recordNotices.add ("Automation lane limit reached");
            }
            return;
        }
    }

    AutomationTake take;
    take.takeId = nextRecordTakeId++;
    take.nodeId = key.first;
    take.paramId = key.second;
    take.startBeats = beats;
    take.points.push_back ({ beats, fraction });
    take.valueBeforeTake = fractionBefore.value_or (fraction);
    openAutomationTakes.emplace (key, std::move (take));
    publishAutomationLanes();
}

double ProjectController::recordPositionBeats()
{
    auto& transport = graphModel.getTransportState();
    const auto toBeats = [&transport] (int64_t samples) { return transport.ppqAtSample (samples); };

    // Retry if a wrap lands between the two reads.
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        syncRecordingJumps();
        const auto before = transport.getJumpCount();
        const auto samples = transport.getSamplePosition();
        if (transport.getJumpCount() == before && before == recordJumpCount)
            return toBeats (samples);
    }
    return toBeats (transport.getSamplePosition());
}

void ProjectController::syncRecordingJumps()
{
    const auto& transport = graphModel.getTransportState();
    const auto count = transport.getJumpCount();
    if (count == recordJumpCount)
        return;
    recordJumpCount = count;

    if (openAutomationTakes.empty() && openSwitchTakes.empty())
        return;

    double at = 0.0;
    for (const auto& [key, take] : openAutomationTakes)
        at = juce::jmax (at, take.points.empty() ? take.startBeats : take.points.back().first);
    for (const auto& [nodeId, take] : openSwitchTakes)
        at = juce::jmax (at, take.changes.empty() ? take.startBeats : take.changes.back().first);

    const double songEnd = arrangementSongLengthBeats (arrangement);
    if (! transport.isPlaying() && songEnd > 0.0)
        at = songEnd;                                   // song end auto-stop.
    else if (transport.isPlaying() && arrangement.loopEnabled && songEnd > 0.0)
        at = arrangementLoopRegion (arrangement).second; // loop wrap.

    closeRecordingTakes (at);
}

namespace
{
    SwitchChangeReporter* switchChangeReporter (juce::AudioProcessor* live)
    {
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (live))
            return &midiSwitch->getChangeReporter();
        if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (live))
            return &audioSwitch->getChangeReporter();
        return nullptr;
    }
}

void ProjectController::drainSwitchTakeQueues()
{
    std::vector<SwitchInputChange> changes;
    for (auto& [nodeId, take] : openSwitchTakes)
    {
        auto* reporter = switchChangeReporter (graphModel.getLiveProcessor (nodeId));
        if (reporter == nullptr)
            continue;

        changes.clear();
        reporter->drain (changes);
        for (const auto& change : changes)
            take.changes.push_back ({ juce::jmax (take.startBeats, change.ppq), change.port });
    }
}

void ProjectController::setSwitchChangeReporting (NodeId id, bool on)
{
    auto* reporter = switchChangeReporter (graphModel.getLiveProcessor (id));
    if (reporter == nullptr)
        return;

    // Discard stale entries so the latch starts clean.
    std::vector<SwitchInputChange> stale;
    reporter->drain (stale);
    reporter->setEnabled (on);
}

void ProjectController::closeRecordingTakes (double atBeats)
{
    drainSwitchTakeQueues();
    if (openAutomationTakes.empty() && openSwitchTakes.empty())
        return;

    auto next = arrangement;
    bool wrote = false;

    // No song yet: first commit sets the song end.
    if (next.songEndBeats <= 0.0)
    {
        const int bars = arrangementBarAt (next, atBeats).bar + 1;
        next.songEndBeats = arrangementBeatOfBar (next, juce::jlimit (defaultArrangementSongBars, arrangementLimits::maxSongBars, bars));
    }

    auto& random = juce::Random::getSystemRandom();
    bool clipLimitHit = false;

    for (const auto& [key, take] : openAutomationTakes)
    {
        auto attempt = next;
        if (findArrangementAutomationLane (attempt, key.first, key.second) == nullptr)
        {
            // Like setParamInArrangement's lane, with the take on top.
            ArrangementLane lane;
            lane.kind = ArrangementLaneKind::Automation;
            lane.nodeId = key.first;
            lane.paramId = key.second;
            lane.colour = pickArrangementLaneColour (attempt, random);
            ArrangementClip clip;
            clip.id = attempt.nextId++;
            clip.colour = lane.colour;
            clip.lengthBeats = attempt.songEndBeats;
            clip.points.push_back ({ 0.0, take.valueBeforeTake, 0.0f });
            clip.points.push_back ({ attempt.songEndBeats, take.valueBeforeTake, 0.0f });
            lane.clips.push_back (std::move (clip));
            attempt.lanes.push_back (std::move (lane));
        }

        const auto result = applyAutomationTake (attempt, key.first, key.second, take.startBeats,
                                                 juce::jmax (take.startBeats, atBeats), take.points);
        if (result == ArrangementTakeResult::written)
        {
            next = std::move (attempt);
            wrote = true;
        }
        else if (result == ArrangementTakeResult::tooManyClips)
        {
            clipLimitHit = true;
        }
    }

    for (const auto& [nodeId, take] : openSwitchTakes)
    {
        auto attempt = next;
        if (findArrangementLane (attempt, nodeId) == nullptr)
        {
            // Like setNodeInArrangement's lane, with the take on top.
            ArrangementLane lane;
            lane.nodeId = nodeId;
            lane.colour = pickArrangementLaneColour (attempt, random);
            ArrangementClip clip;
            clip.id = attempt.nextId++;
            clip.colour = lane.colour;
            clip.lengthBeats = attempt.songEndBeats;
            clip.kind = ArrangementSegmentKind::Auto;
            lane.clips.push_back (clip);
            attempt.lanes.push_back (std::move (lane));
        }

        const auto result = applySwitchTake (attempt, nodeId, take.startBeats, juce::jmax (take.startBeats, atBeats), take.changes);
        if (result == ArrangementTakeResult::written)
        {
            next = std::move (attempt);
            wrote = true;
        }
        else if (result == ArrangementTakeResult::tooManyClips)
        {
            clipLimitHit = true;
        }
    }

    if (clipLimitHit)
        recordNotices.add ("Take dropped: the lane has too many clips");

    // Latching cleared LIVE state; reattach written lanes.
    for (const auto& [key, take] : openAutomationTakes)
        detachedAutomationLanes.erase (key);
    for (const auto& [nodeId, take] : openSwitchTakes)
    {
        detachedArrangementLanes.erase (nodeId);
        setSwitchChangeReporting (nodeId, false);
    }
    openAutomationTakes.clear();
    openSwitchTakes.clear();

    if (wrote)
    {
        normalizeArrangement (next, collectArrangementTargets());
        if (arrangementFitsFlatLimit (next) && ! sameArrangement (next, arrangement))
        {
            // One undo step for every take this close commits.
            arrangement = std::move (next);
            projectState.setArrangement (toPersistedArrangement (arrangement));
        }
        ++recordCommitCount;
    }

    republishArrangement();
}

void ProjectController::dropRecordingTakes()
{
    if (openAutomationTakes.empty() && openSwitchTakes.empty())
        return;

    for (const auto& [nodeId, take] : openSwitchTakes)
        setSwitchChangeReporting (nodeId, false);
    openAutomationTakes.clear();
    openSwitchTakes.clear();
    republishArrangement();
}

void ProjectController::pruneRecordingTakes()
{
    bool dropped = false;
    for (auto it = openAutomationTakes.begin(); it != openAutomationTakes.end();)
    {
        if (graphModel.getNodeDescriptor (it->first.first) == nullptr)
        {
            it = openAutomationTakes.erase (it);
            dropped = true;
        }
        else
        {
            ++it;
        }
    }
    for (auto it = openSwitchTakes.begin(); it != openSwitchTakes.end();)
    {
        if (graphModel.getNodeDescriptor (it->first) == nullptr)
        {
            it = openSwitchTakes.erase (it);
            dropped = true;
        }
        else
        {
            ++it;
        }
    }
    if (dropped)
        republishArrangement();
}

} // namespace loom
