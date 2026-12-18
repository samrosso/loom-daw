// Nodes with runtime port counts: Mixer, Macro, Math,
// Button Macro, Audio Loop and MIDI Splitter.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MidiSplitterProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/MathProcessor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <optional>

namespace loom
{
using namespace graphmodel_detail;


std::optional<GraphModel::MixerInputGrowth> GraphModel::addMixerInput (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Mixer)
        return std::nullopt;

    auto& desc = it->second;

    int inputCount = 0;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Audio && p.direction == PortDirection::In)
            ++inputCount;

    if (inputCount >= MixerProcessor::maxInputs)
    {
        juce::Logger::writeToLog ("GraphModel::addMixerInput: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (MixerProcessor::maxInputs) + "-input cap");
        return std::nullopt;
    }

    // Dense positional ids: input N is port 2N-1.
    // removeMixerInput renumbers, so appending stays valid.
    const int newIndex = inputCount + 1;
    const PortDescriptor newPort { (PortId) (2 * newIndex - 1), "Audio In " + juce::String (newIndex),
                                    PortKind::Audio, PortDirection::In, 2 };
    // Matches buildDescriptor's initial inputs: 0 dB default.
    ParamDescriptor newParam { (uint32_t) newIndex, "Level " + juce::String (newIndex),
                               0.0f, { MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb }, true };
    newParam.resetValue = newParam.defaultValue;   // see ParamDescriptor::resetValue.
    // Same log setting as the initial inputs.
    newParam.logarithmic = isLogarithmicParamName (newParam.name, newParam.range.getStart());

    // Mute grows with Level. Not exposed:
    // MixerNode.tsx renders its own button.
    ParamDescriptor newMuteParam { MixerProcessor::muteParamBase + (uint32_t) newIndex,
                                   "Mute " + juce::String (newIndex), 0.0f, { 0.0f, 1.0f }, false };
    newMuteParam.stepped = true;

    // Record button grows the same way.
    ParamDescriptor newRecordParam { MixerProcessor::recordArmParamBase + (uint32_t) newIndex,
                                     "Rec " + juce::String (newIndex), 0.0f, { 0.0f, 1.0f }, false };
    newRecordParam.stepped = true;

    // Older projects may hold a mod port there.
    for (auto& port : desc.ports)
    {
        if (port.id != newPort.id || port.direction != PortDirection::In)
            continue;

        auto movedId = (PortId) (2 * MixerProcessor::maxInputs - 1);
        for (const auto& p : desc.ports)
            movedId = juce::jmax (movedId, p.id);
        ++movedId;

        for (auto& p : desc.params)
            if (p.mappedControlPort == newPort.id)
                p.mappedControlPort = movedId;
        for (auto& [edgeId, edge] : edges)
            if (edge.toNode == id && edge.toPort == newPort.id)
                edge.toPort = movedId;
        port.id = movedId;
    }

    desc.ports.push_back (newPort);
    desc.params.push_back (newParam);
    desc.params.push_back (newMuteParam);
    desc.params.push_back (newRecordParam);

    // Live bus is already max width; just sync defaults.
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* parameterized = dynamic_cast<ParameterizedNode*> (node->getProcessor()))
        {
            parameterized->setParamValue (newParam.id, newParam.defaultValue);
            parameterized->setParamValue (newMuteParam.id, newMuteParam.defaultValue);
            parameterized->setParamValue (newRecordParam.id, newRecordParam.defaultValue);
        }
    }

    return MixerInputGrowth { newPort, newParam, newMuteParam };
}

bool GraphModel::removeMixerInput (NodeId id, PortId portId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Mixer)
        return false;

    auto& desc = it->second;

    // Inputs in array order; live channels depend on it.
    std::vector<PortDescriptor> oldInputs;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Audio && p.direction == PortDirection::In)
            oldInputs.push_back (p);

    int removedIndex = -1;
    for (size_t i = 0; i < oldInputs.size(); ++i)
        if (oldInputs[i].id == portId)
            removedIndex = (int) i;

    if (removedIndex < 0)
    {
        juce::Logger::writeToLog ("GraphModel::removeMixerInput: rejected - node " + juce::String (id)
                                  + " has no Audio In port " + juce::String (portId));
        return false;
    }

    if ((int) oldInputs.size() <= MixerProcessor::minInputs)
    {
        juce::Logger::writeToLog ("GraphModel::removeMixerInput: rejected - node " + juce::String (id)
                                  + " must keep at least " + juce::String (MixerProcessor::minInputs) + " inputs");
        return false;
    }

    // Drop the removed pair's Group mirrors, as removeMacroKnob does.
    const auto removedLevelId = (uint32_t) (removedIndex + 1);
    for (const auto paramId : { removedLevelId, MixerProcessor::muteParamBase + removedLevelId,
                                MixerProcessor::recordArmParamBase + removedLevelId })
        for (const auto& p : desc.params)
            if (p.id == paramId && p.exposedToGroup)
            {
                (void) setGroupParamExposed (id, paramId, false);
                break;
            }

    // Mixer ids and channels are positional, so renumber.
    // Unwire all input edges, including Level mod edges.
    // Rewire survivors under new ids; drop removed ones.
    struct AffectedEdge { EdgeId edgeId; int oldIndex; bool isControlEdge; };
    std::vector<AffectedEdge> affected;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.toNode != id)
            continue;

        for (size_t i = 0; i < oldInputs.size(); ++i)
        {
            if (oldInputs[i].id == edge.toPort)
            {
                affected.push_back ({ edgeId, (int) i, false });
                break;
            }
        }

        // Level mod ports map back via mappedControlPort.
        for (const auto& p : desc.params)
        {
            if (p.mappedControlPort.has_value() && *p.mappedControlPort == edge.toPort
                && p.id >= 1 && p.id <= oldInputs.size())
            {
                affected.push_back ({ edgeId, (int) p.id - 1, true });
                break;
            }
        }
    }

    for (const auto& a : affected)
        unwireLiveConnection (edges.at (a.edgeId));

    // Rebuild with the removed index dropped.
    // oldIndexToNewPortId serves the edge remap below.
    std::vector<PortDescriptor> newPorts;
    std::vector<ParamDescriptor> newParams;
    std::unordered_map<int, PortId> oldIndexToNewPortId;

    // Non-input ports and params pass through.
    // Control In ports are appended below.
    for (const auto& p : desc.ports)
        if (p.direction != PortDirection::In)
            newPorts.push_back (p);

    for (const auto& p : desc.params)
    {
        const bool isLevel = p.id >= 1 && p.id <= oldInputs.size();
        const bool isMute = p.id >= MixerProcessor::muteParamBase + 1
                            && p.id <= MixerProcessor::muteParamBase + oldInputs.size();
        const bool isRecord = p.id >= MixerProcessor::recordArmParamBase + 1
                              && p.id <= MixerProcessor::recordArmParamBase + oldInputs.size();
        if (! isLevel && ! isMute && ! isRecord)
            newParams.push_back (p);
    }

    std::unordered_map<uint32_t, uint32_t> newParamIdFor;

    int newIndex = 1;
    for (int oldIndex = 0; oldIndex < (int) oldInputs.size(); ++oldIndex)
    {
        if (oldIndex == removedIndex)
            continue;

        const auto& oldPort = oldInputs[(size_t) oldIndex];
        const auto oldLevelId = (uint32_t) (oldIndex + 1);

        PortDescriptor renumberedPort = oldPort;
        renumberedPort.id = (PortId) (2 * newIndex - 1);
        renumberedPort.name = "Audio In " + juce::String (newIndex);
        newPorts.push_back (renumberedPort);

        oldIndexToNewPortId[oldIndex] = renumberedPort.id;

        // Keep user settings; only id and name shift.
        for (const auto& p : desc.params)
        {
            ParamDescriptor renumbered = p;
            if (p.id == oldLevelId)
            {
                renumbered.id = (uint32_t) newIndex;
                renumbered.name = "Level " + juce::String (newIndex);
            }
            else if (p.id == MixerProcessor::muteParamBase + oldLevelId)
            {
                renumbered.id = MixerProcessor::muteParamBase + (uint32_t) newIndex;
                renumbered.name = "Mute " + juce::String (newIndex);
            }
            else if (p.id == MixerProcessor::recordArmParamBase + oldLevelId)
            {
                renumbered.id = MixerProcessor::recordArmParamBase + (uint32_t) newIndex;
                renumbered.name = "Rec " + juce::String (newIndex);
            }
            else
            {
                continue;
            }

            newParamIdFor[p.id] = renumbered.id;
            newParams.push_back (renumbered);
        }

        ++newIndex;
    }

    // Level mod ports keep their ids. The removed Level's goes.
    std::optional<PortId> removedLevelModPort;
    for (const auto& p : desc.params)
        if (p.id == (uint32_t) (removedIndex + 1))
            removedLevelModPort = p.mappedControlPort;

    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Control && p.direction == PortDirection::In && p.id != removedLevelModPort)
            newPorts.push_back (p);

    desc.ports = std::move (newPorts);
    desc.params = std::move (newParams);

    // Group mirrors follow their param to its new id.
    if (const auto groupIt = descriptors.find (desc.parentGroupId); groupIt != descriptors.end())
        for (auto& mirror : groupIt->second.params)
            if (mirror.groupExposedFromNode == id && mirror.groupExposedFromParam.has_value())
                if (const auto moved = newParamIdFor.find (*mirror.groupExposedFromParam); moved != newParamIdFor.end())
                    mirror.groupExposedFromParam = moved->second;

    // Re-point survivors and rewire, which re-resolves channels.
    for (const auto& a : affected)
    {
        if (a.oldIndex == removedIndex)
            continue;   // removed input's edge, not re-wired.

        auto edgeIt = edges.find (a.edgeId);
        if (edgeIt == edges.end())
            continue;

        if (! a.isControlEdge)
            edgeIt->second.toPort = oldIndexToNewPortId.at (a.oldIndex);

        wireLiveConnection (edgeIt->second);
    }

    // Erase the removed input's dangling edges.
    for (const auto& a : affected)
        if (a.oldIndex == removedIndex)
            edges.erase (a.edgeId);

    // Re-push survivors' values at their new ids.
    // The processor indexes its state by param id.
    const auto newInputCount = (uint32_t) (newIndex - 1);
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* parameterized = dynamic_cast<ParameterizedNode*> (node->getProcessor()))
        {
            for (const auto& p : desc.params)
                if ((p.id >= 1 && p.id <= newInputCount)
                    || (p.id > MixerProcessor::muteParamBase && p.id <= MixerProcessor::muteParamBase + newInputCount)
                    || (p.id > MixerProcessor::recordArmParamBase && p.id <= MixerProcessor::recordArmParamBase + newInputCount))
                    parameterized->setParamValue (p.id, p.defaultValue);

            // Clear the dropped pair's stale record arm.
            parameterized->setParamValue (MixerProcessor::recordArmParamBase + newInputCount + 1, 0.0f);
        }
    }

    republishModulationRoutes();

    return true;
}

std::optional<GraphModel::MacroKnobGrowth> GraphModel::addMacroKnob (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Macro)
        return std::nullopt;

    auto& desc = it->second;

    // Knob ids are dense, so count decides the index.
    int knobCount = 0;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Control && p.direction == PortDirection::Out)
            ++knobCount;

    if (knobCount >= MacroProcessor::maxKnobs)
        return std::nullopt;

    const int newIndex = knobCount + 1;
    const auto knobRange = controlSourceRange (NodeKind::Macro);
    // false is sumsWiderSources, meaningless for Control.
    const PortDescriptor newPort { MacroProcessor::portIdForKnob (newIndex),
                                    "Macro " + juce::String (newIndex),
                                    PortKind::Control, PortDirection::Out, 0,
                                    false, knobRange.getStart(), knobRange.getEnd() };

    ParamDescriptor newParam { MacroProcessor::paramIdForKnob (newIndex),
                               "Macro " + juce::String (newIndex),
                               0.0f, knobRange, true };
    newParam.resetValue = newParam.defaultValue;   // see ParamDescriptor::resetValue.

    desc.ports.push_back (newPort);
    desc.params.push_back (newParam);

    // Give the new knob its output cell and value.
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* macro = dynamic_cast<MacroProcessor*> (node->getProcessor()))
        {
            macro->setOutputCell (newIndex, router.getOrCreateSourceValueCell (id, newPort.id));
            macro->setParamValue (newParam.id, newParam.defaultValue);
        }
    }

    return MacroKnobGrowth { newPort, newParam };
}

bool GraphModel::removeMacroKnob (NodeId id, int knobIndex)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Macro)
        return false;

    auto& desc = it->second;

    int knobCount = 0;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Control && p.direction == PortDirection::Out)
            ++knobCount;

    if (knobIndex < 1 || knobIndex > knobCount)
    {
        juce::Logger::writeToLog ("GraphModel::removeMacroKnob: rejected - node " + juce::String (id)
                                  + " has no knob " + juce::String (knobIndex));
        return false;
    }

    if (knobCount <= 1)
    {
        juce::Logger::writeToLog ("GraphModel::removeMacroKnob: rejected - node " + juce::String (id)
                                  + " must keep at least one knob");
        return false;
    }

    // The knob may also be a modulation target.
    // Find its mod port, so it's dropped too.
    std::optional<PortId> removedKnobModPort;
    bool removedKnobExposedToGroup = false;
    for (const auto& param : desc.params)
    {
        if (param.id == MacroProcessor::paramIdForKnob (knobIndex))
        {
            removedKnobModPort = param.mappedControlPort;
            removedKnobExposedToGroup = param.exposedToGroup;
            break;
        }
    }

    // Drop any Group mirror. Catches direct GraphModel callers.
    if (removedKnobExposedToGroup)
        (void) setGroupParamExposed (id, MacroProcessor::paramIdForKnob (knobIndex), false);

    // Knob ids are dense, so later knobs renumber.
    // Else addMacroKnob would collide. Names travel along.
    std::vector<PortDescriptor> newPorts;
    std::vector<ParamDescriptor> newParams;
    int nextIndex = 1;

    for (const auto& p : desc.ports)
    {
        if (p.kind != PortKind::Control || p.direction != PortDirection::Out)
        {
            // Drop the removed knob's mod port too.
            if (removedKnobModPort.has_value() && p.id == *removedKnobModPort)
                continue;

            newPorts.push_back (p);   // don't assume Macro never gains other ports.
            continue;
        }

        const auto oldIndex = (int) p.id;
        if (oldIndex == knobIndex)
            continue;

        auto moved = p;
        moved.id = MacroProcessor::portIdForKnob (nextIndex);
        newPorts.push_back (moved);

        // Params renumber in lockstep with ports.
        for (const auto& param : desc.params)
        {
            if (param.id != MacroProcessor::paramIdForKnob (oldIndex))
                continue;

            auto movedParam = param;
            movedParam.id = MacroProcessor::paramIdForKnob (nextIndex);
            newParams.push_back (movedParam);
            break;
        }

        ++nextIndex;
    }

    // Capture values before setNodePorts; ids shift after.
    std::vector<float> survivingValues;
    survivingValues.reserve (newParams.size());
    for (const auto& param : newParams)
        survivingValues.push_back (param.defaultValue);

    // Drop the removed knob's cables and its mod port's.
    // Ids overlap after renumbering, so orphan cleanup misses.
    const auto removedPort = MacroProcessor::portIdForKnob (knobIndex);
    std::vector<EdgeId> dropped;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode == id && edge.fromPort == removedPort)
            dropped.push_back (edgeId);
        else if (removedKnobModPort.has_value() && edge.toNode == id && edge.toPort == *removedKnobModPort)
            dropped.push_back (edgeId);
    }

    for (const auto edgeId : dropped)
        disconnect (edgeId);

    // Later knobs' cables follow their knob down one id.
    for (auto& [edgeId, edge] : edges)
        if (edge.fromNode == id && edge.fromPort > removedPort && edge.fromPort <= (PortId) knobCount)
            edge.fromPort = MacroProcessor::portIdForKnob ((int) edge.fromPort - 1);

    setNodePorts (id, newPorts, desc.pluginInputBuses);
    it->second.params = std::move (newParams);

    // Group mirrors must follow the renumbering.
    if (const auto groupIt = descriptors.find (it->second.parentGroupId); groupIt != descriptors.end())
        for (auto& mirror : groupIt->second.params)
            if (mirror.groupExposedFromNode == id && mirror.groupExposedFromParam.has_value()
                && *mirror.groupExposedFromParam > MacroProcessor::paramIdForKnob (knobIndex))
                mirror.groupExposedFromParam = *mirror.groupExposedFromParam - 1;

    // Cells are keyed by port, so rewire every knob.
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* macro = dynamic_cast<MacroProcessor*> (node->getProcessor()))
        {
            // Clear all slots; the top one is stale.
            for (int knob = 1; knob <= MacroProcessor::maxKnobs; ++knob)
                macro->setOutputCell (knob, nullptr);

            for (size_t i = 0; i < it->second.params.size(); ++i)
            {
                const auto& param = it->second.params[i];
                macro->setOutputCell ((int) param.id, router.getOrCreateSourceValueCell (id, (PortId) param.id));
                macro->setParamValue (param.id, survivingValues[i]);
            }
        }
    }

    // Ports changed, so routes are stale.
    republishModulationRoutes();
    return true;
}

bool GraphModel::renameMacroKnob (NodeId id, int knobIndex, juce::String name)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Macro)
        return false;

    auto& desc = it->second;
    const auto portId = MacroProcessor::portIdForKnob (knobIndex);
    const auto paramId = MacroProcessor::paramIdForKnob (knobIndex);

    bool found = false;

    for (auto& p : desc.ports)
    {
        if (p.kind == PortKind::Control && p.direction == PortDirection::Out && p.id == portId)
        {
            p.name = name;
            found = true;
            break;
        }
    }

    if (! found)
        return false;

    // Port and param names stay in lockstep.
    for (auto& param : desc.params)
    {
        if (param.id == paramId)
        {
            param.name = name;
            break;
        }
    }

    // Group mirrors follow the rename, however deep.
    NodeId sourceNode = id;
    uint32_t sourceParam = paramId;
    for (int depth = 0; depth < 32; ++depth)
    {
        const auto srcIt = descriptors.find (sourceNode);
        if (srcIt == descriptors.end())
            break;
        const auto groupIt = descriptors.find (srcIt->second.parentGroupId);
        if (groupIt == descriptors.end())
            break;

        ParamDescriptor* mirror = nullptr;
        for (auto& p : groupIt->second.params)
            if (p.groupExposedFromNode == sourceNode && p.groupExposedFromParam == sourceParam)
                mirror = &p;
        if (mirror == nullptr)
            break;

        mirror->name = name;
        sourceNode = groupIt->first;
        sourceParam = mirror->id;
    }

    return true;
}

void GraphModel::setMacroName (NodeId id, juce::String name)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Macro)
        return;

    it->second.name = std::move (name);
}

int GraphModel::mathInputCount (const NodeDescriptor& desc) noexcept
{
    int count = 0;
    for (const auto& p : desc.params)
        if (MathProcessor::isInputParamId (p.id))
            ++count;
    return count;
}

bool GraphModel::addMathInput (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Math)
        return false;

    auto& desc = it->second;
    const int count = mathInputCount (desc);
    if (count >= MathProcessor::maxInputs)
    {
        juce::Logger::writeToLog ("GraphModel::addMathInput: rejected - node " + juce::String (id)
                                  + " already has " + juce::String (MathProcessor::maxInputs) + " inputs");
        return false;
    }

    const int newIndex = count + 1;
    const auto name = "In " + juce::String (newIndex);
    const PortDescriptor newPort { MathProcessor::portIdForInput (newIndex), name, PortKind::Control, PortDirection::In, 0 };

    ParamDescriptor newParam { MathProcessor::paramIdForInput (newIndex), name, 0.0f, { -1.0f, 1.0f }, true };
    newParam.mappedControlPort = newPort.id;
    newParam.resetValue = newParam.defaultValue;

    desc.ports.push_back (newPort);
    desc.params.push_back (newParam);

    router.getOrCreateBaseValueCell (id, newParam.id)->store (newParam.defaultValue, std::memory_order_release);

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* math = dynamic_cast<MathProcessor*> (node->getProcessor()))
        {
            math->setParamValue (newParam.id, newParam.defaultValue);
            math->setInputCount (newIndex);
        }
    }

    return true;
}

bool GraphModel::removeMathInput (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Math)
        return false;

    auto& desc = it->second;
    const int count = mathInputCount (desc);
    if (count <= MathProcessor::minInputs)
    {
        juce::Logger::writeToLog ("GraphModel::removeMathInput: rejected - node " + juce::String (id)
                                  + " must keep " + juce::String (MathProcessor::minInputs) + " inputs");
        return false;
    }

    const auto paramId = MathProcessor::paramIdForInput (count);
    const auto portId = MathProcessor::portIdForInput (count);

    // Stop the audio thread reading the input first.
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* math = dynamic_cast<MathProcessor*> (node->getProcessor()))
            math->setInputCount (count - 1);

    std::vector<EdgeId> toDisconnect;
    for (const auto& [edgeId, edge] : edges)
        if (edge.toNode == id && edge.toPort == portId)
            toDisconnect.push_back (edgeId);

    for (const auto edgeId : toDisconnect)
        disconnect (edgeId);

    std::vector<PortDescriptor> newPorts;
    for (const auto& p : desc.ports)
        if (! (p.id == portId && p.direction == PortDirection::In))
            newPorts.push_back (p);

    setNodePorts (id, std::move (newPorts), desc.pluginInputBuses);

    auto& params = it->second.params;
    params.erase (std::remove_if (params.begin(), params.end(),
                                  [paramId] (const ParamDescriptor& p) { return p.id == paramId; }),
                  params.end());

    republishModulationRoutes();
    return true;
}

std::optional<GraphModel::ButtonMacroButtonGrowth> GraphModel::addButtonMacroButton (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::ButtonMacro)
        return std::nullopt;

    auto& desc = it->second;

    if ((int) desc.buttonMacroButtons.size() >= ButtonMacroButtonProcessor::maxButtons)
    {
        juce::Logger::writeToLog ("GraphModel::addButtonMacroButton: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (ButtonMacroButtonProcessor::maxButtons)
                                  + "-button cap");
        return std::nullopt;
    }

    // Lowest free id; button ids are permanent.
    std::array<bool, ButtonMacroButtonProcessor::maxButtons + 1> used {};   // 1-based, [0] unused.
    for (const auto& b : desc.buttonMacroButtons)
        if (b.id >= 1 && b.id <= (uint32_t) ButtonMacroButtonProcessor::maxButtons)
            used[(size_t) b.id] = true;

    uint32_t newId = 0;
    for (uint32_t candidate = 1; candidate <= (uint32_t) ButtonMacroButtonProcessor::maxButtons; ++candidate)
    {
        if (! used[(size_t) candidate])
        {
            newId = candidate;
            break;
        }
    }

    if (newId == 0)
        return std::nullopt;   // defensive: the cap check guarantees a free id.

    const ButtonMacroButton newButton { newId, "Button " + juce::String (newId) };
    desc.buttonMacroButtons.push_back (newButton);

    const auto controlRange = controlSourceRange (NodeKind::ButtonMacro);
    // false is sumsWiderSources, as in addMacroKnob.
    const PortDescriptor controlPort { ButtonMacroButtonProcessor::controlOutPortId (newId), newButton.name,
                                        PortKind::Control, PortDirection::Out, 0,
                                        false, controlRange.getStart(), controlRange.getEnd() };
    // "(MIDI)" suffix tells the two ports apart.
    const PortDescriptor midiPort { ButtonMacroButtonProcessor::midiOutPortId (newId), newButton.name + " (MIDI)",
                                    PortKind::Midi, PortDirection::Out, 0 };

    desc.ports.push_back (controlPort);
    desc.ports.push_back (midiPort);

    auto processor = std::make_unique<ButtonMacroButtonProcessor>();
    processor->setOutputCell (router.getOrCreateSourceValueCell (id, controlPort.id));
    graph.addNode (std::move (processor), toButtonMacroButtonGraphNodeId (id, newId));

    return ButtonMacroButtonGrowth { newButton, controlPort, midiPort };
}

bool GraphModel::removeButtonMacroButton (NodeId id, uint32_t buttonId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::ButtonMacro)
        return false;

    auto& desc = it->second;

    const auto buttonIt = std::find_if (desc.buttonMacroButtons.begin(), desc.buttonMacroButtons.end(),
                                        [buttonId] (const ButtonMacroButton& b) { return b.id == buttonId; });
    if (buttonIt == desc.buttonMacroButtons.end())
    {
        juce::Logger::writeToLog ("GraphModel::removeButtonMacroButton: rejected - node " + juce::String (id)
                                  + " has no button " + juce::String (buttonId));
        return false;
    }

    if (desc.buttonMacroButtons.size() <= 1)
    {
        juce::Logger::writeToLog ("GraphModel::removeButtonMacroButton: rejected - node " + juce::String (id)
                                  + " must keep at least one button");
        return false;
    }

    desc.buttonMacroButtons.erase (buttonIt);

    const auto controlPortId = ButtonMacroButtonProcessor::controlOutPortId (buttonId);
    const auto midiPortId = ButtonMacroButtonProcessor::midiOutPortId (buttonId);

    std::vector<PortDescriptor> newPorts;
    newPorts.reserve (desc.ports.size());
    for (const auto& p : desc.ports)
        if (p.id != controlPortId && p.id != midiPortId)
            newPorts.push_back (p);

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // drops edges on removed ports.

    // The hidden button node would otherwise leak.
    graph.removeNode (toButtonMacroButtonGraphNodeId (id, buttonId));

    // A Control Out vanished, so routes are stale.
    republishModulationRoutes();
    return true;
}

bool GraphModel::renameButtonMacroButton (NodeId id, uint32_t buttonId, juce::String name)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::ButtonMacro)
        return false;

    auto& desc = it->second;

    bool found = false;
    for (auto& b : desc.buttonMacroButtons)
    {
        if (b.id == buttonId)
        {
            b.name = name;
            found = true;
            break;
        }
    }

    if (! found)
        return false;

    // Port names follow; Midi Out keeps its suffix.
    const auto controlPortId = ButtonMacroButtonProcessor::controlOutPortId (buttonId);
    const auto midiPortId = ButtonMacroButtonProcessor::midiOutPortId (buttonId);

    for (auto& p : desc.ports)
    {
        if (p.id == controlPortId && p.kind == PortKind::Control)
            p.name = name;
        else if (p.id == midiPortId && p.kind == PortKind::Midi)
            p.name = name + " (MIDI)";
    }

    return true;
}

void GraphModel::pressButtonMacroButton (NodeId id, uint32_t buttonId, bool down)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::ButtonMacro)
        return;

    if (auto* node = graph.getNodeForId (toButtonMacroButtonGraphNodeId (id, buttonId)))
        if (auto* button = dynamic_cast<ButtonMacroButtonProcessor*> (node->getProcessor()))
            button->setDown (down);
}

void GraphModel::reconcileAudioLoopTrackBuses (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::AudioLoop)
        return;

    auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (getLiveProcessor (id));
    if (audioLoop == nullptr)
        return;

    const int targetTracks = (int) it->second.audioLoopTracks.size();
    if (audioLoop->getBusCount (false) - 1 >= targetTracks)
        return;

    audioLoop->suspendProcessing (true);
    audioLoop->releaseResources();

    while (audioLoop->getBusCount (false) - 1 < targetTracks)
    {
        if (! audioLoop->addBus (false))
            break;
        audioLoop->addTrackSlot();
    }

    audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen.
}

std::optional<PortDescriptor> GraphModel::addAudioLoopTrack (NodeId id)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::AudioLoop)
        return std::nullopt;

    auto& desc = it->second;
    const int trackCount = (int) desc.audioLoopTracks.size();

    if (trackCount >= AudioLoopProcessor::maxTracks)
    {
        juce::Logger::writeToLog ("GraphModel::addAudioLoopTrack: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (AudioLoopProcessor::maxTracks) + "-track cap");
        return std::nullopt;
    }

    auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (getLiveProcessor (id));
    if (audioLoop == nullptr)
        return std::nullopt;

    // Same suspend and rebuild dance as setPluginBusEnabled.
    audioLoop->suspendProcessing (true);
    audioLoop->releaseResources();
    const bool ok = audioLoop->addBus (false);
    if (ok)
    {
        audioLoop->addTrackSlot();
        audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
    }
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen.

    if (! ok)
    {
        juce::Logger::writeToLog ("GraphModel::addAudioLoopTrack: rejected - node " + juce::String (id)
                                  + " addBus() refused");
        return std::nullopt;
    }

    const PortDescriptor newPort { (PortId) (100 + trackCount), "Track " + juce::String (trackCount + 1) + " Out",
                                    PortKind::Audio, PortDirection::Out, 2 };
    desc.ports.push_back (newPort);
    desc.audioLoopTracks.push_back ({});

    return newPort;
}

bool GraphModel::removeAudioLoopTrack (NodeId id, PortId trackPortId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::AudioLoop)
        return false;

    auto& desc = it->second;

    // Track ports in array order. Ids start at 100.
    // Bus index is trackIndex + 1; bus 0 is master.
    std::vector<PortDescriptor> oldTracks;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Audio && p.direction == PortDirection::Out && p.id >= 100)
            oldTracks.push_back (p);

    int removedIndex = -1;
    for (size_t i = 0; i < oldTracks.size(); ++i)
        if (oldTracks[i].id == trackPortId)
            removedIndex = (int) i;

    if (removedIndex < 0)
    {
        juce::Logger::writeToLog ("GraphModel::removeAudioLoopTrack: rejected - node " + juce::String (id)
                                  + " has no track port " + juce::String (trackPortId));
        return false;
    }

    if (oldTracks.size() <= 1)
    {
        juce::Logger::writeToLog ("GraphModel::removeAudioLoopTrack: rejected - node " + juce::String (id)
                                  + " must keep at least one track");
        return false;
    }

    auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (getLiveProcessor (id));
    if (audioLoop == nullptr)
        return false;

    // Unwire edges off removed or renumbered track outputs.
    // Survivors are rewired under new ids.
    struct AffectedEdge { EdgeId edgeId; int oldIndex; };
    std::vector<AffectedEdge> affected;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode != id)
            continue;

        for (size_t i = 0; i < oldTracks.size(); ++i)
        {
            if (oldTracks[i].id == edge.fromPort)
            {
                affected.push_back ({ edgeId, (int) i });
                break;
            }
        }
    }

    for (const auto& a : affected)
        unwireLiveConnection (edges.at (a.edgeId));

    // Rebuild ports with contiguous ids.
    std::vector<PortDescriptor> newPorts;
    std::unordered_map<int, PortId> oldIndexToNewPortId;

    for (const auto& p : desc.ports)
        if (! (p.kind == PortKind::Audio && p.direction == PortDirection::Out && p.id >= 100))
            newPorts.push_back (p);

    int newIndex = 0;
    for (int oldIndex = 0; oldIndex < (int) oldTracks.size(); ++oldIndex)
    {
        if (oldIndex == removedIndex)
            continue;

        PortDescriptor renumbered = oldTracks[(size_t) oldIndex];
        renumbered.id = (PortId) (100 + newIndex);
        renumbered.name = "Track " + juce::String (newIndex + 1) + " Out";
        newPorts.push_back (renumbered);
        oldIndexToNewPortId[oldIndex] = renumbered.id;
        ++newIndex;
    }

    desc.ports = std::move (newPorts);

    // Clip data is in array order, shift likewise.
    desc.audioLoopTracks.erase (desc.audioLoopTracks.begin() + removedIndex);

    // Re-point survivors and rewire.
    for (const auto& a : affected)
    {
        if (a.oldIndex == removedIndex)
        {
            edges.erase (a.edgeId);
            continue;
        }

        auto edgeIt = edges.find (a.edgeId);
        if (edgeIt == edges.end())
            continue;

        edgeIt->second.fromPort = oldIndexToNewPortId.at (a.oldIndex);
        wireLiveConnection (edgeIt->second);
    }

    // removeBus() always drops the trailing bus.
    // The snapshot removes the actual logical index.
    audioLoop->suspendProcessing (true);
    audioLoop->releaseResources();
    audioLoop->removeTrackSlot (removedIndex);
    if (audioLoop->removeBus (false))
        audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen.

    return true;
}

namespace
{
// Output ports in array order, which is output order.
std::vector<PortDescriptor> midiSplitterOutputPorts (const NodeDescriptor& desc)
{
    std::vector<PortDescriptor> out;
    for (const auto& p : desc.ports)
        if (MidiSplitterProcessor::isOutputPort (p))
            out.push_back (p);
    return out;
}

float paramValueOr (const NodeDescriptor& desc, uint32_t paramId, float fallback)
{
    for (const auto& p : desc.params)
        if (p.id == paramId)
            return p.defaultValue;
    return fallback;
}
} // namespace

bool GraphModel::addMidiSplitterOutput (NodeId id)
{
    using P = MidiSplitterProcessor;

    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSplitter)
        return false;

    auto& desc = it->second;
    const int count = (int) midiSplitterOutputPorts (desc).size();
    if (count >= P::maxOutputs)
    {
        juce::Logger::writeToLog ("GraphModel::addMidiSplitterOutput: rejected - node " + juce::String (id)
                                  + " already at the " + juce::String (P::maxOutputs) + "-output cap");
        return false;
    }

    // Split continues upward: octave above, velocity halfway up.
    // Channel equals the output number.
    const int newNumber = count + 1;
    const int lastKey = (int) std::lround (paramValueOr (desc, P::keyParamBase + (uint32_t) count, 0.0f));
    const int lastVelocity = (int) std::lround (paramValueOr (desc, P::velocityParamBase + (uint32_t) count, 1.0f));
    const int key = std::min (127, lastKey + 12);
    const int velocity = std::min (127, lastVelocity + std::max (1, (128 - lastVelocity) / 2));

    const auto newParams = P::makeOutputParams (newNumber, key, velocity, std::min (16, newNumber));
    desc.ports.push_back (P::makeOutputPort (newNumber));
    for (const auto& p : newParams)
        desc.params.push_back (p);

    if (auto* splitter = dynamic_cast<P*> (getLiveProcessor (id)))
    {
        for (const auto& p : newParams)
            splitter->setParamValue (p.id, p.defaultValue);

        const auto renderBatch = batchLiveGraphChanges();
        addLiveMidiSplitterOutput (id, (PortId) newNumber, *splitter);
    }

    return true;
}

bool GraphModel::removeMidiSplitterOutput (NodeId id, PortId portId)
{
    using P = MidiSplitterProcessor;

    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiSplitter)
        return false;

    auto& desc = it->second;
    const auto oldOutputs = midiSplitterOutputPorts (desc);

    int removedIndex = -1;
    for (size_t i = 0; i < oldOutputs.size(); ++i)
        if (oldOutputs[i].id == portId)
            removedIndex = (int) i;

    if (removedIndex < 0)
    {
        juce::Logger::writeToLog ("GraphModel::removeMidiSplitterOutput: rejected - node " + juce::String (id)
                                  + " has no MIDI Out port " + juce::String (portId));
        return false;
    }

    if ((int) oldOutputs.size() <= P::minOutputs)
    {
        juce::Logger::writeToLog ("GraphModel::removeMidiSplitterOutput: rejected - node " + juce::String (id)
                                  + " must keep at least " + juce::String (P::minOutputs) + " outputs");
        return false;
    }

    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for all calls below.

    // Unwire every output, not just shifted ones.
    // The splitter forgets note owners on shrink.
    // So all downstream notes must be released.
    struct AffectedEdge { EdgeId edgeId; int oldIndex; };
    std::vector<AffectedEdge> affected;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode != id)
            continue;

        for (size_t i = 0; i < oldOutputs.size(); ++i)
            if (oldOutputs[i].id == edge.fromPort)
            {
                affected.push_back ({ edgeId, (int) i });
                break;
            }
    }

    // The removed output's mod ports and cables go too.
    std::unordered_set<PortId> droppedModPorts;
    for (const auto& p : desc.params)
        if (const auto decoded = P::decodeOutputParam (p.id);
            decoded.has_value() && decoded->index == removedIndex && p.mappedControlPort.has_value())
            droppedModPorts.insert (*p.mappedControlPort);

    std::vector<EdgeId> droppedModEdges;
    for (const auto& [edgeId, edge] : edges)
        if (edge.toNode == id && droppedModPorts.count (edge.toPort) > 0)
            droppedModEdges.push_back (edgeId);

    for (const auto& a : affected)
        unwireLiveConnection (edges.at (a.edgeId));

    for (const auto edgeId : droppedModEdges)
    {
        unwireLiveConnection (edges.at (edgeId));
        edges.erase (edgeId);
    }

    // Later outputs shift down; only ids and names move.
    std::vector<PortDescriptor> newPorts;
    for (const auto& p : desc.ports)
        if (! P::isOutputPort (p)
            && ! (p.direction == PortDirection::In && droppedModPorts.count (p.id) > 0))
            newPorts.push_back (p);

    std::vector<ParamDescriptor> newParams;
    for (const auto& p : desc.params)
        if (! P::decodeOutputParam (p.id).has_value())
            newParams.push_back (p);

    std::unordered_map<int, PortId> oldIndexToNewPortId;
    int newNumber = 1;
    for (int oldIndex = 0; oldIndex < (int) oldOutputs.size(); ++oldIndex)
    {
        if (oldIndex == removedIndex)
            continue;

        auto port = oldOutputs[(size_t) oldIndex];
        const auto fresh = P::makeOutputPort (newNumber);
        port.id = fresh.id;
        port.name = fresh.name;
        newPorts.push_back (port);
        oldIndexToNewPortId[oldIndex] = port.id;

        for (const auto& p : desc.params)
        {
            const auto decoded = P::decodeOutputParam (p.id);
            if (! decoded.has_value() || decoded->index != oldIndex)
                continue;

            const auto freshParams = P::makeOutputParams (newNumber, 0, 1, 0);
            const auto& template_ = freshParams[(size_t) decoded->param];
            auto renumbered = p;
            renumbered.id = template_.id;
            renumbered.name = template_.name;
            newParams.push_back (renumbered);
        }

        ++newNumber;
    }

    // Mod port names follow their param's new name.
    for (const auto& param : newParams)
        if (param.mappedControlPort.has_value() && P::decodeOutputParam (param.id).has_value())
            for (auto& port : newPorts)
                if (port.id == *param.mappedControlPort && port.direction == PortDirection::In)
                    port.name = param.name + " Mod";

    const int newCount = newNumber - 1;
    desc.ports = std::move (newPorts);
    desc.params = std::move (newParams);

    // Drop the trailing node; port N reads buffer N-1.
    graph.removeNode (toMidiSplitterOutputGraphNodeId (id, (PortId) oldOutputs.size()));

    if (auto* splitter = dynamic_cast<P*> (getLiveProcessor (id)))
    {
        splitter->setOutputCount (newCount);
        for (const auto& p : desc.params)
            if (P::decodeOutputParam (p.id).has_value())
                splitter->setParamValue (p.id, p.defaultValue);
    }

    for (const auto& a : affected)
    {
        if (a.oldIndex == removedIndex)
        {
            edges.erase (a.edgeId);
            continue;
        }

        auto edgeIt = edges.find (a.edgeId);
        if (edgeIt == edges.end())
            continue;

        edgeIt->second.fromPort = oldIndexToNewPortId.at (a.oldIndex);
        wireLiveConnection (edgeIt->second);
    }

    republishModulationRoutes();
    return true;
}

bool GraphModel::reshapeNode (NodeId id, const NodeDescriptor& target)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != target.kind)
        return false;

    const auto renderBatch = batchLiveGraphChanges();
    const auto kind = target.kind;
    auto* processor = getLiveProcessor (id);

    const auto countPorts = [] (const NodeDescriptor& d, auto&& match)
    {
        return (int) std::count_if (d.ports.begin(), d.ports.end(), match);
    };
    const auto isMixerInput = [] (const PortDescriptor& p)
    { return p.kind == PortKind::Audio && p.direction == PortDirection::In; };

    const int oldMixerInputs = countPorts (it->second, isMixerInput);
    const int oldSplitterOutputs = countPorts (it->second, MidiSplitterProcessor::isOutputPort);
    const auto oldButtons = it->second.buttonMacroButtons;

    // Shrink what the audio thread reads before ports go.
    if (auto* math = dynamic_cast<MathProcessor*> (processor))
        math->setInputCount (juce::jmin (mathInputCount (it->second), mathInputCount (target)));
    if (auto* splitter = dynamic_cast<MidiSplitterProcessor*> (processor))
        splitter->setOutputCount (juce::jmin (oldSplitterOutputs, countPorts (target, MidiSplitterProcessor::isOutputPort)));

    setNodePorts (id, target.ports, it->second.pluginInputBuses);
    auto& desc = descriptors.at (id);
    desc.params = target.params;
    desc.buttonMacroButtons = target.buttonMacroButtons;

    for (const auto& p : desc.params)
        if (p.mappedControlPort.has_value())
            router.getOrCreateBaseValueCell (id, p.id)->store (p.defaultValue, std::memory_order_release);

    if (kind == NodeKind::Mixer)
    {
        if (auto* mixer = dynamic_cast<ParameterizedNode*> (processor))
            for (int n = countPorts (desc, isMixerInput) + 1; n <= oldMixerInputs; ++n)
                mixer->setParamValue (MixerProcessor::recordArmParamBase + (uint32_t) n, 0.0f);
    }
    else if (auto* macro = dynamic_cast<MacroProcessor*> (processor))
    {
        for (int knob = 1; knob <= MacroProcessor::maxKnobs; ++knob)
            macro->setOutputCell (knob, nullptr);
        for (const auto& p : desc.ports)
            if (p.kind == PortKind::Control && p.direction == PortDirection::Out)
                macro->setOutputCell ((int) p.id, router.getOrCreateSourceValueCell (id, p.id));
    }
    else if (auto* math = dynamic_cast<MathProcessor*> (processor))
    {
        math->setInputCount (mathInputCount (desc));
    }
    else if (auto* splitter = dynamic_cast<MidiSplitterProcessor*> (processor))
    {
        const int newOutputs = countPorts (desc, MidiSplitterProcessor::isOutputPort);
        for (int n = newOutputs + 1; n <= oldSplitterOutputs; ++n)
            graph.removeNode (toMidiSplitterOutputGraphNodeId (id, (PortId) n));
        for (int n = oldSplitterOutputs + 1; n <= newOutputs; ++n)
            addLiveMidiSplitterOutput (id, (PortId) n, *splitter);
    }
    else if (kind == NodeKind::ButtonMacro)
    {
        const auto has = [] (const std::vector<ButtonMacroButton>& buttons, uint32_t buttonId)
        { return std::any_of (buttons.begin(), buttons.end(), [buttonId] (const auto& b) { return b.id == buttonId; }); };

        for (const auto& b : oldButtons)
            if (! has (desc.buttonMacroButtons, b.id))
                graph.removeNode (toButtonMacroButtonGraphNodeId (id, b.id));

        for (const auto& b : desc.buttonMacroButtons)
        {
            if (has (oldButtons, b.id))
                continue;
            auto button = std::make_unique<ButtonMacroButtonProcessor>();
            button->setOutputCell (router.getOrCreateSourceValueCell (id, ButtonMacroButtonProcessor::controlOutPortId (b.id)));
            graph.addNode (std::move (button), toButtonMacroButtonGraphNodeId (id, b.id));
        }
    }
    else if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (processor))
    {
        // Slot contents come from setTracks afterwards.
        const int targetTracks = (int) target.audioLoopTracks.size();
        if (audioLoop->getBusCount (false) - 1 != targetTracks)
        {
            audioLoop->suspendProcessing (true);
            audioLoop->releaseResources();
            while (audioLoop->getBusCount (false) - 1 > targetTracks && audioLoop->removeBus (false))
                audioLoop->removeTrackSlot (audioLoop->getBusCount (false) - 1);
            while (audioLoop->getBusCount (false) - 1 < targetTracks && audioLoop->addBus (false))
                audioLoop->addTrackSlot();
            audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
            graph.rebuild();
            applyFrozenSuspension (id);
        }
    }

    republishModulationRoutes();
    return true;
}

} // namespace loom
