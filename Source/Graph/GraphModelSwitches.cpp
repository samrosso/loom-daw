// MIDI Switch and Audio Switch nodes: their inputs, schedules and
// queued picks.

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

    // Same Mode/Grid re-derivation addLiveNode's own MidiSwitch restore path
    // uses — see midiSwitchGridFractionFromParams's own comment for the
    // grid-fraction contract.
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
    std::array<bool, MidiSwitchState::maxInputs + 1> used {};   // 1-based, [0] unused
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableMidiSwitchInputPort (p))
            continue;   // excludes the fixed "Trigger In" port too, not just direction/kind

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

    // Lowest free id, scanning only the node's OTHER Midi-In ports (not its
    // fixed "MIDI Out" port, which lives in the same node-wide id space but
    // a different direction — see this method's own doc comment in
    // GraphModel.h for why that's safe and deliberate).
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
        return std::nullopt;   // defensive only - inputCount < maxInputs above already guarantees a free id exists

    const PortDescriptor newPort { (PortId) newId, "MIDI In " + juce::String (inputCount + 1),
                                    PortKind::Midi, PortDirection::In, 0 };
    desc.ports.push_back (newPort);

    // Unlike Mixer's audio channels (pre-allocated at max width from
    // construction — MixerProcessor's own class comment), MIDI has no
    // "always-there but unconnected" concept: a genuinely new live node
    // must be constructed and registered here, while the graph may already
    // be running — the same "mutate the live graph safely while
    // processBlock() may be running on another thread" contract every
    // other connect()/disconnect() call already relies on. The output
    // processor's own shared_ptr is reused (not a fresh MidiSwitchState) so
    // the new input joins the same shared coordination state every other
    // input on this node already uses.
    if (auto* outputNode = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (outputNode->getProcessor()))
        {
            const auto slotIndex = newId - 1;
            const auto inputGraphId = toMidiSwitchInputGraphNodeId (id, newPort.id);
            graph.addNode (std::make_unique<MidiSwitchInputProcessor> (midiSwitch->getSharedState(), slotIndex),
                           inputGraphId);

            // Same eventless ordering connection addLiveMidiSwitchNode
            // wires for every input added at construction time — see
            // MidiSwitchOutputProcessor::acceptsMidi()'s own comment for
            // why this is required, not optional, even though no real
            // MIDI event ever actually flows across it.
            graph.addConnection ({ { inputGraphId, juce::AudioProcessorGraph::midiChannelIndex },
                                    { outputNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        }
    }

    // The live schedule's own inputPorts list is what resolveNextInput/
    // queueMidiSwitchInput actually check against — without this, the new
    // input would sit in the descriptor but never be selectable until some
    // unrelated edit (e.g. a Mode change) happened to republish it.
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
            continue;   // excludes the fixed "Trigger In" port too - it's never removable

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

    // Display names only ("MIDI In 1".."MIDI In N", in port-list order) —
    // ids themselves are untouched, so no live node needs rebuilding for a
    // survivor. See this method's own doc comment in GraphModel.h. The fixed
    // "Trigger In" port keeps its own name, it's not part of this numbering.
    // A name the user gave (renameSwitchInput) is kept; only default
    // "MIDI In N" names follow the new position.
    int ordinal = 1;
    for (auto& p : newPorts)
    {
        if (! isSwitchableMidiSwitchInputPort (p))
            continue;
        if (isDefaultSwitchInputName (p.name, "MIDI In "))
            p.name = "MIDI In " + juce::String (ordinal);
        ++ordinal;
    }

    // Not just cosmetic cleanup - MidiSwitchOutputProcessor::resolveNextInput
    // picks directly off these arrays with no cross-check against which
    // inputs still exist, so a stale entry could resolve to a port whose
    // live node is about to be torn down below.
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

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // unwires/drops any edge on the removed port

    // The hidden per-input live node is its own separate graph node
    // (toMidiSwitchInputGraphNodeId), not touched by setNodePorts above —
    // same "would otherwise leak as an orphaned node" hazard removeNode()'s
    // own MidiSwitch cleanup already guards against, just for one input
    // rather than the whole node.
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
    std::array<bool, AudioSwitchProcessor::maxInputs + 1> used {};   // 1-based, [0] unused
    for (const auto& p : desc.ports)
    {
        if (! isSwitchableAudioSwitchInputPort (p))
            continue;   // excludes the fixed "Audio Out"/"Trigger In" ports too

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

    // Lowest free id, scanning only the node's OTHER Audio-In ports (not
    // its fixed "Audio Out"/"Trigger In" ports, which live in the same
    // node-wide id space but a different (kind, direction) — see
    // addMidiSwitchInput's own doc comment in GraphModel.h for why that's
    // safe and deliberate, applying identically here).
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
        return std::nullopt;   // defensive only - inputCount < maxInputs above already guarantees a free id exists

    if (desc.kind == NodeKind::ModSwitch)
    {
        // A Control In plus its hidden param, see AudioSwitchProcessor.h.
        // The param starts at 0 on the router's base cell and the live
        // processor, so a re-grown id never replays an old input's value.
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

    // Unlike MidiSwitch's own growable inputs, no live graph node needs
    // constructing here at all — this node's live bus is already
    // pre-allocated at maximum width (AudioSwitchProcessor's constructor,
    // MixerProcessor's own "always-there but unconnected" precedent) and
    // audioChannelRangeForPort's own NodeKind::AudioSwitch branch derives
    // the new id's channel slot purely from the id itself, needing no
    // per-call setup. This is purely descriptor bookkeeping plus a
    // schedule republish.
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
            continue;   // excludes the fixed "Audio Out"/"Trigger In" ports - neither is ever removable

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

    // Display names only ("Audio In 1".."Audio In N", in port-list order)
    // — ids themselves are untouched, matching MidiSwitch's own
    // removeMidiSwitchInput contract (no live node to rebuild for a
    // survivor here either — see addAudioSwitchInput's own comment).
    // A name the user gave (renameSwitchInput) is kept; only default
    // "Audio In N" names follow the new position.
    int ordinal = 1;
    for (auto& p : newPorts)
    {
        if (! isSwitchableAudioSwitchInputPort (p))
            continue;
        if (isDefaultSwitchInputName (p.name, prefix))
            p.name = prefix + juce::String (ordinal);
        ++ordinal;
    }

    // ModSwitch: the hidden input params follow their ports' names, and
    // the removed input's param goes. Its route goes with the edge
    // setNodePorts drops below.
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

    // Not just cosmetic cleanup - AudioSwitchProcessor::resolveNextInput
    // picks directly off these arrays with no cross-check against which
    // inputs still exist.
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

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // unwires/drops any edge on the removed port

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

    // A Stop or Resume pick is live-only: never kept on the descriptor, so a
    // live-node rebuild can't replay it later.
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

    if (inputPort == switchStopPortId || inputPort == switchResumeSequencePortId)   // live-only, see queueMidiSwitchInput
        it->second.audioSwitchQueuedInput.reset();
    else
        it->second.audioSwitchQueuedInput = inputPort;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (node->getProcessor()))
            audioSwitch->queueInput (inputPort);
}

} // namespace loom
