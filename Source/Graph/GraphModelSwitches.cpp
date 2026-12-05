// MIDI Switch and Audio Switch inputs and schedules.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/ParameterizedNode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace loom
{
using namespace graphmodel_detail;


void GraphModel::republishMidiSwitchSchedule (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSwitch)
        return;

    auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (getLiveProcessor (id));
    if (midiSwitch == nullptr)
        return;

    // Same Mode/Grid derivation as addLiveNode's restore path.
    MidiSwitchMode mode = MidiSwitchMode::Manual;
    for (const auto& param : it->second.params)
        if (param.id == MidiSwitchOutputProcessor::modeParamId)
            mode = static_cast<MidiSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (param.defaultValue))));

    const auto [gridNumerator, gridDenominator] = midiSwitchGridFractionFromParams (it->second.params);

    std::vector<PortId> inputPorts;
    for (const auto& port : it->second.ports)
        if (isSwitchableMidiSwitchInputPort (port))
            inputPorts.push_back (port.id);

    midiSwitch->setSwitchState (mode, gridNumerator, gridDenominator,
                                it->second.midiSwitchRotation, it->second.midiSwitchWeights, inputPorts);
}

std::optional<PortDescriptor> GraphModel::addMidiSwitchInput (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSwitch)
        return std::nullopt;

    auto& desc = it->second;

    int inputCount = 0;
    std::array<bool, MidiSwitchState::maxInputs + 1> used {};   // 1-based, [0] unused.
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableMidiSwitchInputPort (p))
            continue;   // also excludes the fixed "Trigger In".

        ++inputCount;
        const auto idx = static_cast<int> (p.id);
        if (idx >= 1 && idx <= MidiSwitchState::maxInputs)
            used[(size_t) idx] = true;
    }

    if (inputCount >= MidiSwitchState::maxInputs)
    {
        juce::Logger::writeToLog ("GraphModel::addMidiSwitchInput: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (MidiSwitchState::maxInputs) + "-input cap");
        return std::nullopt;
    }

    // Lowest free id among Midi-In ports only.
    int newId = 0;
    for (int candidate = 1; candidate <= MidiSwitchState::maxInputs; ++candidate)
    {
        if (! used[(size_t) candidate])
        {
            newId = candidate;
            break;
        }
    }

    if (newId == 0)
        return std::nullopt;   // defensive: a free id is guaranteed.

    const PortDescriptor newPort { (PortId) newId, "MIDI In " + juce::String (inputCount + 1),
                                    PortKind::Midi, PortDirection::In, 0 };
    desc.ports.push_back (newPort);

    // MIDI inputs need a new live node.
    // Safe while processBlock() runs.
    // Reuse the output node's shared state.
    if (auto* outputNode = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (outputNode->getProcessor()))
        {
            const auto slotIndex = newId - 1;
            const auto inputGraphId = toMidiSwitchInputGraphNodeId (id, newPort.id);
            graph.addNode (std::make_unique<MidiSwitchInputProcessor> (midiSwitch->getSharedState(), slotIndex),
                           inputGraphId);

            // Required eventless ordering connection, see acceptsMidi().
            graph.addConnection ({ { inputGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                    { outputNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        }
    }

    // Republish, else the new input isn't selectable.
    republishMidiSwitchSchedule (id);

    return newPort;
}

bool GraphModel::removeMidiSwitchInput (NodeId id, PortId portId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSwitch)
        return false;

    auto& desc = it->second;

    int inputCount = 0;
    bool found = false;
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableMidiSwitchInputPort (p))
            continue;   // "Trigger In" is never removable.

        ++inputCount;
        if (p.id == portId)
            found = true;
    }

    if (! found)
    {
        juce::Logger::writeToLog ("GraphModel::removeMidiSwitchInput: rejected - node " + juce::String (id)
                                  + " has no Midi-In port " + juce::String (portId));
        return false;
    }

    if (inputCount <= MidiSwitchState::minInputs)
    {
        juce::Logger::writeToLog ("GraphModel::removeMidiSwitchInput: rejected - node " + juce::String (id)
                                  + " must keep at least " + juce::String (MidiSwitchState::minInputs) + " inputs");
        return false;
    }

    std::vector<PortDescriptor> newPorts;
    newPorts.reserve (desc.ports.size() - 1);
    for (const auto& p : desc.ports)
        if (! (p.kind == PortKind::Midi && p.direction == PortDirection::In && p.id == portId))
            newPorts.push_back (p);

    // Renumber default display names only, not ids.
    // User-given names are kept.
    int ordinal = 1;
    for (auto& p : newPorts)
    {
        if (! isSwitchableMidiSwitchInputPort (p))
            continue;
        if (isDefaultSwitchInputName (p.name, "MIDI In "))
            p.name = "MIDI In " + juce::String (ordinal);
        ++ordinal;
    }

    // Prune: resolveNextInput never checks inputs exist.
    auto& rotation = desc.midiSwitchRotation;
    rotation.erase (std::remove_if (rotation.begin(), rotation.end(),
                                    [portId] (const auto& step) { return step.inputPort == portId; }),
                    rotation.end());

    auto& weights = desc.midiSwitchWeights;
    weights.erase (std::remove_if (weights.begin(), weights.end(),
                                   [portId] (const auto& w) { return w.inputPort == portId; }),
                   weights.end());

    if (desc.midiSwitchQueuedInput.has_value() && *desc.midiSwitchQueuedInput == portId)
        desc.midiSwitchQueuedInput.reset();

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // drops edges on the removed port.

    // The hidden input node would otherwise leak.
    graph.removeNode (toMidiSwitchInputGraphNodeId (id, portId));

    republishMidiSwitchSchedule (id);

    return true;
}

void GraphModel::republishAudioSwitchSchedule (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindUsesAudioSwitchEngine (it->second.kind))
        return;

    auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (getLiveProcessor (id));
    if (audioSwitch == nullptr)
        return;

    AudioSwitchMode mode = AudioSwitchMode::Manual;
    for (const auto& param : it->second.params)
        if (param.id == AudioSwitchProcessor::modeParamId)
            mode = static_cast<AudioSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (param.defaultValue))));

    const auto [gridNumerator, gridDenominator] = audioSwitchGridFractionFromParams (it->second.params);

    std::vector<PortId> inputPorts;
    for (const auto& port : it->second.ports)
        if (isSwitchableAudioSwitchInputPort (port))
            inputPorts.push_back (port.id);

    audioSwitch->setSwitchState (mode, gridNumerator, gridDenominator,
                                 it->second.audioSwitchRotation, it->second.audioSwitchWeights, inputPorts);
}

std::optional<PortDescriptor> GraphModel::addAudioSwitchInput (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindUsesAudioSwitchEngine (it->second.kind))
        return std::nullopt;

    auto& desc = it->second;

    int inputCount = 0;
    std::array<bool, AudioSwitchProcessor::maxInputs + 1> used {};   // 1-based, [0] unused.
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableAudioSwitchInputPort (p))
            continue;   // excludes fixed "Audio Out"/"Trigger In" too.

        ++inputCount;
        const auto idx = static_cast<int> (p.id);
        if (idx >= 1 && idx <= AudioSwitchProcessor::maxInputs)
            used[(size_t) idx] = true;
    }

    if (inputCount >= AudioSwitchProcessor::maxInputs)
    {
        juce::Logger::writeToLog ("GraphModel::addAudioSwitchInput: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (AudioSwitchProcessor::maxInputs) + "-input cap");
        return std::nullopt;
    }

    // Lowest free id among Audio-In ports only.
    int newId = 0;
    for (int candidate = 1; candidate <= AudioSwitchProcessor::maxInputs; ++candidate)
    {
        if (! used[(size_t) candidate])
        {
            newId = candidate;
            break;
        }
    }

    if (newId == 0)
        return std::nullopt;   // defensive: a free id is guaranteed.

    if (desc.kind == NodeKind::ModSwitch)
    {
        // Control In plus hidden param, seeded to 0.
        // So reused ids never replay old values.
        const auto name = "Mod In " + juce::String (inputCount + 1);
        const auto newPort = AudioSwitchProcessor::makeControlInputPort ((PortId) newId, name);
        auto newParam = AudioSwitchProcessor::makeControlInputParam ((PortId) newId, name);
        newParam.resetValue = newParam.defaultValue;
        desc.ports.push_back (newPort);
        desc.params.push_back (newParam);

        router.getOrCreateBaseValueCell (id, newParam.id)->store (newParam.defaultValue, std::memory_order_release);
        if (auto* modSwitch = dynamic_cast<AudioSwitchProcessor*> (getLiveProcessor (id)))
            modSwitch->setParamValue (newParam.id, newParam.defaultValue);

        republishAudioSwitchSchedule (id);
        return newPort;
    }

    const PortDescriptor newPort { (PortId) newId, "Audio In " + juce::String (inputCount + 1),
                                   PortKind::Audio, PortDirection::In, 2 };
    desc.ports.push_back (newPort);

    // No live node needed: the bus is max width.
    // Channel slots derive from the id.
    republishAudioSwitchSchedule (id);

    return newPort;
}

bool GraphModel::removeAudioSwitchInput (NodeId id, PortId portId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindUsesAudioSwitchEngine (it->second.kind))
        return false;

    auto& desc = it->second;

    int inputCount = 0;
    bool found = false;
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableAudioSwitchInputPort (p))
            continue;   // fixed "Audio Out"/"Trigger In" are never removable.

        ++inputCount;
        if (p.id == portId)
            found = true;
    }

    if (! found)
    {
        juce::Logger::writeToLog ("GraphModel::removeAudioSwitchInput: rejected - node " + juce::String (id)
                                  + " has no Audio-In port " + juce::String (portId));
        return false;
    }

    if (inputCount <= AudioSwitchProcessor::minInputs)
    {
        juce::Logger::writeToLog ("GraphModel::removeAudioSwitchInput: rejected - node " + juce::String (id)
                                  + " must keep at least " + juce::String (AudioSwitchProcessor::minInputs) + " inputs");
        return false;
    }

    const bool isMod = desc.kind == NodeKind::ModSwitch;
    const juce::String prefix = isMod ? "Mod In " : "Audio In ";

    std::vector<PortDescriptor> newPorts;
    newPorts.reserve (desc.ports.size() - 1);
    for (const auto& p : desc.ports)
        if (! (isSwitchableAudioSwitchInputPort (p) && p.id == portId))
            newPorts.push_back (p);

    // Renumber default display names only, not ids.
    int ordinal = 1;
    for (auto& p : newPorts)
    {
        if (! isSwitchableAudioSwitchInputPort (p))
            continue;
        if (isDefaultSwitchInputName (p.name, prefix))
            p.name = prefix + juce::String (ordinal);
        ++ordinal;
    }

    // ModSwitch hidden params follow port names.
    // The removed input's param goes.
    if (isMod)
    {
        auto& params = desc.params;
        params.erase (std::remove_if (params.begin(), params.end(),
                                      [portId] (const ParamDescriptor& p)
                                      { return p.id == AudioSwitchProcessor::inputParamId (portId); }),
                      params.end());
        for (auto& param : params)
            if (AudioSwitchProcessor::isInputParamId (param.id))
                for (const auto& p : newPorts)
                    if (isSwitchableAudioSwitchInputPort (p) && AudioSwitchProcessor::inputParamId (p.id) == param.id)
                        param.name = p.name;
    }

    // Prune: resolveNextInput never checks inputs exist.
    auto& rotation = desc.audioSwitchRotation;
    rotation.erase (std::remove_if (rotation.begin(), rotation.end(),
                                    [portId] (const auto& step) { return step.inputPort == portId; }),
                    rotation.end());

    auto& weights = desc.audioSwitchWeights;
    weights.erase (std::remove_if (weights.begin(), weights.end(),
                                   [portId] (const auto& w) { return w.inputPort == portId; }),
                   weights.end());

    if (desc.audioSwitchQueuedInput.has_value() && *desc.audioSwitchQueuedInput == portId)
        desc.audioSwitchQueuedInput.reset();

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // drops edges on the removed port.

    if (isMod)
        republishModulationRoutes();

    republishAudioSwitchSchedule (id);

    return true;
}

void GraphModel::setMidiSwitchState (NodeId id, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                                     std::vector<MidiSwitchRotationStep> rotation,
                                     std::vector<MidiSwitchInputWeight> weights)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSwitch)
        return;

    it->second.midiSwitchRotation = rotation;
    it->second.midiSwitchWeights = weights;

    std::vector<PortId> inputPorts;
    for (const auto& port : it->second.ports)
        if (isSwitchableMidiSwitchInputPort (port))
            inputPorts.push_back (port.id);

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (node->getProcessor()))
            midiSwitch->setSwitchState (mode, gridNumerator, gridDenominator, rotation, weights, inputPorts);
}

void GraphModel::queueMidiSwitchInput (NodeId id, PortId inputPort)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSwitch)
        return;

    // Stop/Resume picks are live-only, never saved.
    if (inputPort == switchStopPortId || inputPort == switchResumeSequencePortId)
        it->second.midiSwitchQueuedInput.reset();
    else
        it->second.midiSwitchQueuedInput = inputPort;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (node->getProcessor()))
            midiSwitch->queueInput (inputPort);
}

void GraphModel::setAudioSwitchState (NodeId id, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                                      std::vector<AudioSwitchRotationStep> rotation,
                                      std::vector<AudioSwitchInputWeight> weights)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindUsesAudioSwitchEngine (it->second.kind))
        return;

    it->second.audioSwitchRotation = rotation;
    it->second.audioSwitchWeights = weights;

    std::vector<PortId> inputPorts;
    for (const auto& port : it->second.ports)
        if (isSwitchableAudioSwitchInputPort (port))
            inputPorts.push_back (port.id);

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (node->getProcessor()))
            audioSwitch->setSwitchState (mode, gridNumerator, gridDenominator, rotation, weights, inputPorts);
}

void GraphModel::queueAudioSwitchInput (NodeId id, PortId inputPort)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindUsesAudioSwitchEngine (it->second.kind))
        return;

    if (inputPort == switchStopPortId || inputPort == switchResumeSequencePortId)   // live-only, see queueMidiSwitchInput.
        it->second.audioSwitchQueuedInput.reset();
    else
        it->second.audioSwitchQueuedInput = inputPort;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (node->getProcessor()))
            audioSwitch->queueInput (inputPort);
}

} // namespace loom
