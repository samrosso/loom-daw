// Drum Kit and Drum Pattern: ProjectController's half. Kept out of
// ProjectController.cpp, which is large enough already. See the design spec
// 2026-11-25-drum-kit-design, DrumKitProcessor.h and DrumPatternProcessor.h.

#include "ProjectController.h"

#include "../Nodes/DrumKitLayout.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/DrumPatternProcessor.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace loom
{

namespace
{
    using DK = DrumKitProcessor;
    using DP = DrumPatternProcessor;

    const ParamDescriptor* findParam (const NodeDescriptor& d, uint32_t id)
    {
        const auto it = std::find_if (d.params.begin(), d.params.end(), [id] (const ParamDescriptor& p) { return p.id == id; });
        return it != d.params.end() ? &*it : nullptr;
    }

    bool padParamOn (const NodeDescriptor& d, int pad, uint32_t local)
    {
        const auto* p = findParam (d, DK::paramId (pad, local));
        return p != nullptr && p->defaultValue >= 0.5f;
    }

    int drumPatternRateIndex (const NodeDescriptor& d)
    {
        const auto* p = findParam (d, DP::rateParamId);
        return p != nullptr ? juce::jlimit (0, DP::numRateDivisions - 1, (int) std::round (p->defaultValue))
                            : DP::defaultRateDivisionIndex;
    }
}

//==============================================================================
// Drum Kit

void ProjectController::reloadLiveDrumKitNodes (const std::unordered_set<NodeId>* only)
{
    std::vector<NodeId> kits;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::DrumKit && (only == nullptr || only->count (id) != 0))
            kits.push_back (id);

    for (const auto id : kits)
        pushDrumKitLive (id);
}

void ProjectController::pushDrumKitLive (NodeId id)
{
    for (int pad = 0; pad < DK::numPads; ++pad)
        (void) pushDrumPadLive (id, pad);
}

bool ProjectController::pushDrumPadLive (NodeId id, int pad)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    auto* kit = dynamic_cast<DrumKitProcessor*> (graphModel.getLiveProcessor (id));
    if (desc == nullptr || kit == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    const auto& path = desc->drumPads[(size_t) pad].samplePath;
    if (path.isEmpty())
    {
        kit->setPadSample (pad, nullptr, 0.0);
        return true;
    }

    // Reverse resolves at the cache, AudioLoopClipDescriptor::reversed's
    // precedent: one forward decode, one reversed copy, shared by every pad
    // and node that uses the file.
    const juce::File file (path);
    const auto resolved = file.existsAsFile() ? resolveAudioLoopSample (file, padParamOn (*desc, pad, DK::reverseLocal))
                                              : std::nullopt;
    if (! resolved.has_value())
    {
        juce::Logger::writeToLog ("ProjectController::pushDrumPadLive: missing or unreadable file, leaving pad "
                                  + juce::String (pad + 1) + " of node " + juce::String (id) + " silent: " + path);
        kit->setPadSample (pad, nullptr, 0.0);
        return false;
    }

    kit->setPadSample (pad, resolved->buffer, resolved->sampleRate);
    return true;
}

void ProjectController::commitDrumKitEdit (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads)
{
    graphModel.setDrumKitPads (id, pads);

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    auto synced = *desc;
    syncDrumKitPadPorts (synced);

    // A pad taken off Port drops its port; GraphModel unwires those edges
    // itself but has no route into the tree, the removeMacroKnob split.
    std::vector<EdgeId> affected;
    for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        if (edge.fromNode == id)
            affected.push_back (edgeId);

    graphModel.setNodePorts (id, synced.ports, synced.pluginInputBuses);

    // One transaction: the node (pads, param names and values, ports), then
    // the dropped edges folded into it.
    projectState.replaceNode (*graphModel.getNodeDescriptor (id));
    for (const auto edgeId : affected)
        if (! graphModel.containsEdge (edgeId))
            projectState.disconnectNoTransaction (edgeId);
}

bool ProjectController::loadDrumPadSample (NodeId id, int pad, const juce::File& file)
{
    juce::Array<juce::File> files;
    files.add (file);
    const auto result = loadDrumPadSamples (id, pad, files);
    return result.ok && result.skipped == 0;
}

ProjectController::DrumPadLoadResult ProjectController::loadDrumPadSamples (NodeId id, int pad,
                                                                            const juce::Array<juce::File>& files)
{
    if (refuseFrozenEdit (id, "loadDrumPadSamples"))
        return {};

    lastSampleError.clear();

    DrumPadLoadResult result;
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
    {
        lastSampleError = "not a Drum Kit pad";
        return result;
    }

    auto pads = desc->drumPads;
    std::vector<int> loadedPads;
    int lastTarget = pad - 1;

    for (int i = 0; i < files.size(); ++i)
    {
        // The first file always lands on `pad`. Each later one takes the
        // next empty pad above the last target, no wrap.
        int target = -1;
        if (i == 0)
        {
            target = pad;
        }
        else
        {
            for (int p = lastTarget + 1; p < DK::numPads; ++p)
                if (pads[(size_t) p].samplePath.isEmpty())
                {
                    target = p;
                    break;
                }
        }

        if (target < 0)
        {
            ++result.skipped;
            continue;
        }

        const auto& file = files.getReference (i);
        if (! file.existsAsFile() || ! resolveAudioLoopSample (file, false).has_value())
        {
            lastSampleError = "unrecognized or unreadable audio file: " + file.getFullPathName();
            ++result.skipped;
            continue;
        }

        // A load drops the pad's custom name, so the name follows the file.
        pads[(size_t) target] = { file.getFullPathName(), {} };
        loadedPads.push_back (target);
        lastTarget = target;
        ++result.loaded;
    }

    if (result.loaded == 0)
        return result;

    commitDrumKitEdit (id, pads);
    for (const auto p : loadedPads)
        (void) pushDrumPadLive (id, p);

    result.ok = true;
    return result;
}

bool ProjectController::clearDrumPad (NodeId id, int pad)
{
    if (refuseFrozenEdit (id, "clearDrumPad"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    auto pads = desc->drumPads;
    pads[(size_t) pad] = {};

    if (padParamOn (*desc, pad, DK::outputLocal))
        graphModel.setParam (id, DK::paramId (pad, DK::outputLocal), 0.0f);

    commitDrumKitEdit (id, pads);
    (void) pushDrumPadLive (id, pad);
    return true;
}

bool ProjectController::renameDrumPad (NodeId id, int pad, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    auto pads = desc->drumPads;
    pads[(size_t) pad].name = name.trim();
    if (pads == desc->drumPads)
        return true;

    commitDrumKitEdit (id, pads);
    return true;
}

bool ProjectController::setDrumPadReverse (NodeId id, int pad, bool reversed)
{
    if (refuseFrozenEdit (id, "setDrumPadReverse"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    if (padParamOn (*desc, pad, DK::reverseLocal) == reversed)
        return true;

    graphModel.setParam (id, DK::paramId (pad, DK::reverseLocal), reversed ? 1.0f : 0.0f);
    commitDrumKitEdit (id, graphModel.getNodeDescriptor (id)->drumPads);
    (void) pushDrumPadLive (id, pad);
    return true;
}

bool ProjectController::setDrumPadOutput (NodeId id, int pad, bool toPort)
{
    if (refuseFrozenEdit (id, "setDrumPadOutput"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    if (padParamOn (*desc, pad, DK::outputLocal) == toPort)
        return true;

    graphModel.setParam (id, DK::paramId (pad, DK::outputLocal), toPort ? 1.0f : 0.0f);
    commitDrumKitEdit (id, graphModel.getNodeDescriptor (id)->drumPads);
    return true;
}

bool ProjectController::auditionDrumPad (NodeId id, int pad, float velocity, bool noteOn)
{
    if (refuseFrozenEdit (id, "auditionDrumPad"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    auto* kit = dynamic_cast<DrumKitProcessor*> (graphModel.getLiveProcessor (id));
    if (desc == nullptr || kit == nullptr || desc->kind != NodeKind::DrumKit || pad < 0 || pad >= DK::numPads)
        return false;

    kit->pushAudition (pad, velocity, noteOn);
    return true;
}

//==============================================================================
// Drum Pattern

bool ProjectController::setDrumPatternSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats)
{
    if (refuseFrozenEdit (id, "setDrumPatternSteps"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumPattern)
        return false;

    constexpr double tolerance = 1.0e-6;
    const double stepBeats = DP::stepBeatsForRate (drumPatternRateIndex (*desc));

    const auto numSteps = (int) std::llround (patternLengthBeats / stepBeats);
    if (numSteps < 1 || numSteps > DP::maxSteps || std::abs (numSteps * stepBeats - patternLengthBeats) > tolerance)
    {
        juce::Logger::writeToLog ("ProjectController::setDrumPatternSteps: length off the step grid, refused");
        return false;
    }

    std::set<std::pair<int, int>> seen;
    for (auto& note : notes)
    {
        if (note.pitch < DP::firstNote || note.pitch >= DP::firstNote + DP::numLanes)
        {
            juce::Logger::writeToLog ("ProjectController::setDrumPatternSteps: pitch outside 36..51, refused");
            return false;
        }

        const auto step = (int) std::llround (note.startBeat / stepBeats);
        if (step < 0 || step >= numSteps || std::abs (step * stepBeats - note.startBeat) > tolerance)
        {
            juce::Logger::writeToLog ("ProjectController::setDrumPatternSteps: hit off the step grid, refused");
            return false;
        }

        if (! seen.insert ({ note.pitch, step }).second)
        {
            juce::Logger::writeToLog ("ProjectController::setDrumPatternSteps: two hits on one lane and step, refused");
            return false;
        }

        note.startBeat = step * stepBeats;
        note.lengthBeats = stepBeats;
        note.velocity = juce::jlimit (0.0f, 1.0f, note.velocity);
    }

    const double length = numSteps * stepBeats;
    graphModel.setDrumPattern (id, notes, length);
    projectState.setMidiNotes (id, notes, length);
    return true;
}

bool ProjectController::setDrumPatternRate (NodeId id, int newDivisionIndex)
{
    if (refuseFrozenEdit (id, "setDrumPatternRate"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumPattern)
        return false;

    newDivisionIndex = juce::jlimit (0, DP::numRateDivisions - 1, newDivisionIndex);
    const int oldDivisionIndex = drumPatternRateIndex (*desc);
    if (oldDivisionIndex == newDivisionIndex)
        return false;

    // Rescale, not reinterpret, setSequencerRate's reasoning: the same hits
    // stay on the same steps, only the loop's real-time length changes.
    const double ratio = DP::stepBeatsForRate (newDivisionIndex) / DP::stepBeatsForRate (oldDivisionIndex);

    auto notes = desc->midiNotes;
    for (auto& note : notes)
    {
        note.startBeat *= ratio;
        note.lengthBeats *= ratio;
    }
    const double newLength = desc->patternLengthBeats * ratio;

    graphModel.setParam (id, DP::rateParamId, (float) newDivisionIndex);
    graphModel.setDrumPattern (id, notes, newLength);
    projectState.setParam (id, DP::rateParamId, (float) newDivisionIndex);
    projectState.setMidiNotesNoTransaction (id, notes, newLength);
    return true;
}

} // namespace loom
