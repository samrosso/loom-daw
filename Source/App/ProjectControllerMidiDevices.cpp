// Piano Input and MIDI Output nodes: device selection, hot-plug
// refresh and reopening devices after undo or project load.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/PianoInputProcessor.h"
#include "../Nodes/MidiOutputProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Midi/MidiControllerHub.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <unordered_set>

namespace loom
{

ProjectController::PianoInputDeviceResult ProjectController::setPianoInputDevice (NodeId id, const juce::String& identifier)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::PianoInput)
        return { false, "not a Piano Input node" };

    auto* p = dynamic_cast<PianoInputProcessor*> (graphModel.getLiveProcessor (id));
    if (p == nullptr)
        return { false, "Piano Input node has no live processor" };

    // A failed OPEN must not mirror the broken id — leave the descriptor as
    // it was (same "don't persist what didn't work" contract loadSample's
    // own file-decode failure follows). An empty identifier is the explicit
    // "None" choice and always succeeds.
    if (! p->setDevice (identifier))
        return { false, "Could not open the selected MIDI input device." };

    // Resolve a friendly display name from the same catalogue the frontend's
    // dropdown lists from (juce::MidiInput's own static list, via
    // MidiControllerHub) — empty for "None" or a since-vanished id.
    juce::String deviceName;
    for (const auto& info : MidiControllerHub::getAvailableDevices())
    {
        if (info.identifier == identifier)
        {
            deviceName = info.name;
            break;
        }
    }

    graphModel.setPianoInputDevice (id, identifier, deviceName);
    projectState.setPianoInputDevice (id, identifier, deviceName);
    return { true, {} };
}

void ProjectController::refreshPianoInputDevices()
{
    // Snapshot first, same rationale as reloadLivePianoInputNodes() /
    // reloadLivePluginNodes() — this loop only reads graphModel, but keeping
    // the shape parallel to those makes the three obviously alike.
    std::vector<NodeId> pianoInputIds;
    for (const auto& [nodeId, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::PianoInput)
            pianoInputIds.push_back (nodeId);

    for (const auto nodeId : pianoInputIds)
    {
        const auto* desc = graphModel.getNodeDescriptor (nodeId);
        if (desc == nullptr)
            continue;

        if (auto* p = dynamic_cast<PianoInputProcessor*> (graphModel.getLiveProcessor (nodeId)))
        {
            // Idempotent when desc->midiInputDeviceId is already open; closes
            // the live input (keeping it desired) when that id is no longer
            // listed and reopens it when it returns — one call covers unplug
            // and replug alike. No descriptor/ProjectState mutation: a
            // hot-plug is not a user edit.
            p->setDevice (desc->midiInputDeviceId);
        }
    }
}

void ProjectController::setMidiOutputDevice (NodeId id, const juce::String& identifier,
                                             std::function<void (MidiOutputDeviceResult)> done)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiOutput)
        return done ({ false, "not a MIDI Output node" });

    auto* p = dynamic_cast<MidiOutputProcessor*> (graphModel.getLiveProcessor (id));
    if (p == nullptr)
        return done ({ false, "MIDI Output node has no live processor" });

    // Same "don't persist what didn't open" contract as setPianoInputDevice.
    // setDevice already closed the previous device, so a failed open puts it
    // back: the descriptor still names it and the UI still shows it.
    const auto previous = desc->midiOutputDeviceId;
    p->setDevice (identifier, [this, id, identifier, previous, done] (MidiOutputProcessor::OpenOutcome outcome)
    {
        using Outcome = MidiOutputProcessor::OpenOutcome;
        if (outcome == Outcome::superseded)
            return done ({ false, {}, true });

        // Message thread, possibly much later: the node may be gone.
        const auto* d = graphModel.getNodeDescriptor (id);
        auto* proc = dynamic_cast<MidiOutputProcessor*> (graphModel.getLiveProcessor (id));
        if (d == nullptr || d->kind != NodeKind::MidiOutput || proc == nullptr)
            return done ({ false, {}, true });

        if (outcome == Outcome::failed)
        {
            proc->setDevice (previous);
            return done ({ false, "Could not open the selected MIDI output device." });
        }

        juce::String deviceName;
        for (const auto& info : juce::MidiOutput::getAvailableDevices())
        {
            if (info.identifier == identifier)
            {
                deviceName = info.name;
                break;
            }
        }

        graphModel.setMidiOutputDevice (id, identifier, deviceName);
        projectState.setMidiOutputDevice (id, identifier, deviceName);
        done ({ true, {} });
    });
}

void ProjectController::refreshMidiOutputDevices()
{
    const auto available = juce::MidiOutput::getAvailableDevices();
    for (const auto& [nodeId, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::MidiOutput)
            if (auto* p = dynamic_cast<MidiOutputProcessor*> (graphModel.getLiveProcessor (nodeId)))
                p->refreshDevice (available);
}

void ProjectController::reloadLivePianoInputNodes (const std::unordered_set<NodeId>* only)
{
    // Snapshot first, same rationale as reloadLiveSamplerNodes() just above.
    std::vector<NodeDescriptor> pianoInputDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::PianoInput && desc.midiInputDeviceId.isNotEmpty() && (only == nullptr || only->count (id) != 0))
            pianoInputDescriptors.push_back (desc);

    for (const auto& desc : pianoInputDescriptors)
    {
        auto* p = dynamic_cast<PianoInputProcessor*> (graphModel.getLiveProcessor (desc.id));
        if (p == nullptr)
            continue;

        // A vanished device leaves setDevice() returning false — the input
        // stays closed but still desired, so it auto-reopens via
        // refreshPianoInputDevices() if the hardware comes back. Same
        // "unusable, not fatal" precedent reloadLiveSamplerNodes() uses.
        p->setDevice (desc.midiInputDeviceId);
    }
}

void ProjectController::reloadLiveMidiOutputNodes (const std::unordered_set<NodeId>* only)
{
    // Same shape as reloadLivePianoInputNodes() just above. A missing device
    // stays desired and reopens via refreshMidiOutputDevices().
    std::vector<std::pair<NodeId, juce::String>> wanted;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::MidiOutput && desc.midiOutputDeviceId.isNotEmpty() && (only == nullptr || only->count (id) != 0))
            wanted.emplace_back (id, desc.midiOutputDeviceId);

    for (const auto& [id, identifier] : wanted)
        if (auto* p = dynamic_cast<MidiOutputProcessor*> (graphModel.getLiveProcessor (id)))
            p->setDevice (identifier);
}

} // namespace loom
