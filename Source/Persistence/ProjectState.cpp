#include "ProjectState.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "ProjectStateIds.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/NodeTraitsSupport.h"

#include "../Arrangement/ArrangementTypes.h"

#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/ChorusProcessor.h"
#include "../Nodes/CompressorProcessor.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/DelayProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/GainProcessor.h"
#include "../Nodes/LfoProcessor.h"
#include "../Nodes/DrumSynthProcessor.h"
#include "../Nodes/GranularProcessor.h"
#include "../Nodes/LooperProcessor.h"
#include "../Nodes/MathProcessor.h"
#include "../Nodes/MidiClockProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/MidiOutputProcessor.h"
#include "../Nodes/PianoInputProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/ParametricEqProcessor.h"
#include "../Nodes/RecorderProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/ReverbProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/SequencerProcessor.h"
#include "../Nodes/StereoUtilityProcessor.h"

#include <set>
#include <unordered_set>
#include <utility>

namespace loom
{


namespace
{
    // Also used by the mixer growth path. No undo off-tree.
    juce::ValueTree portDescriptorToVT (const PortDescriptor& port)
    {
        juce::ValueTree pvt { VT::Port };
        pvt.setProperty (VT::portId, static_cast<int> (port.id), nullptr);
        pvt.setProperty (VT::portName, port.name, nullptr);
        pvt.setProperty (VT::portKind, static_cast<int> (port.kind), nullptr);
        pvt.setProperty (VT::portDirection, static_cast<int> (port.direction), nullptr);
        pvt.setProperty (VT::portChannels, port.channels, nullptr);
        return pvt;
    }

    juce::ValueTree pluginBusDescriptorToVT (const PluginBusDescriptor& bus)
    {
        juce::ValueTree bvt { VT::Bus };
        bvt.setProperty (VT::busIndex, bus.busIndex, nullptr);
        bvt.setProperty (VT::busName, bus.name, nullptr);
        bvt.setProperty (VT::busDefaultChannels, bus.defaultChannels, nullptr);
        bvt.setProperty (VT::busEnabled, bus.enabled, nullptr);
        return bvt;
    }

    juce::ValueTree paramDescriptorToVT (const ParamDescriptor& param)
    {
        juce::ValueTree pvt { VT::Param };
        pvt.setProperty (VT::paramId, static_cast<int> (param.id), nullptr);
        pvt.setProperty (VT::paramName, param.name, nullptr);
        pvt.setProperty (VT::paramDefault, static_cast<double> (param.defaultValue), nullptr);
        pvt.setProperty (VT::paramReset, static_cast<double> (param.resetValue), nullptr);
        pvt.setProperty (VT::paramRangeStart, static_cast<double> (param.range.getStart()), nullptr);
        pvt.setProperty (VT::paramRangeEnd, static_cast<double> (param.range.getEnd()), nullptr);
        pvt.setProperty (VT::paramExposed, param.exposed, nullptr);
        pvt.setProperty (VT::paramStepped, param.stepped, nullptr);
        if (param.quantized)
            pvt.setProperty (VT::paramQuantized, true, nullptr);

        if (param.mappedControlPort.has_value())
            pvt.setProperty (VT::paramMappedControlPort, static_cast<int> (*param.mappedControlPort), nullptr);

        // Node grouping
        pvt.setProperty (VT::paramExposedToGroup, param.exposedToGroup, nullptr);
        if (param.groupExposedFromNode.has_value())
        {
            pvt.setProperty (VT::paramGroupExposedFromNode, static_cast<int64_t> (*param.groupExposedFromNode), nullptr);
            pvt.setProperty (VT::paramGroupExposedFromParam, static_cast<int> (*param.groupExposedFromParam), nullptr);
        }

        return pvt;
    }

    // Replaces the Port and ButtonMacroButton lists together.
    void setNodePortsAndButtonMacroButtonsImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId nodeId,
                                                const std::vector<PortDescriptor>& ports,
                                                const std::vector<ButtonMacroButton>& buttons)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
                continue;

            for (int c = child.getNumChildren(); --c >= 0;)
            {
                const auto childType = child.getChild (c).getType();
                if (childType == VT::Port || childType == VT::ButtonMacroButtonVT)
                    child.removeChild (c, &undoManager);
            }

            for (const auto& port : ports)
                child.appendChild (portDescriptorToVT (port), &undoManager);

            for (const auto& button : buttons)
            {
                juce::ValueTree bvt { VT::ButtonMacroButtonVT };
                bvt.setProperty (VT::buttonMacroButtonId, static_cast<int> (button.id), &undoManager);
                bvt.setProperty (VT::buttonMacroButtonName, button.name, &undoManager);
                child.appendChild (bvt, &undoManager);
            }

            return;
        }
    }

    // Built off-tree without undo. Only appendChild() is undoable.
    juce::ValueTree nodeDescriptorToVT (const NodeDescriptor& d)
    {
        juce::ValueTree vt { VT::Node };
        vt.setProperty (VT::id, static_cast<int64_t> (d.id), nullptr);
        vt.setProperty (VT::kind, static_cast<int> (d.kind), nullptr);
        vt.setProperty (VT::x, static_cast<double> (d.canvasPosition.x), nullptr);
        vt.setProperty (VT::y, static_cast<double> (d.canvasPosition.y), nullptr);

        // Properties below are written only when set.
        if (d.parentGroupId != invalidNodeId)
            vt.setProperty (VT::parentGroupId, static_cast<int64_t> (d.parentGroupId), nullptr);

        if (d.name.isNotEmpty())
            vt.setProperty (VT::groupName, d.name, nullptr);

        if (d.nodeColor.isNotEmpty())
            vt.setProperty (VT::nodeColor, d.nodeColor, nullptr);

        // Editor view state is opaque to the backend.
        if (d.editorView.isNotEmpty())
            vt.setProperty (VT::editorView, d.editorView, nullptr);

        if (d.inOverview)
        {
            vt.setProperty (VT::inOverview, true, nullptr);
            vt.setProperty (VT::overviewX, static_cast<double> (d.overviewPosition.x), nullptr);
            vt.setProperty (VT::overviewY, static_cast<double> (d.overviewPosition.y), nullptr);
        }

        if (d.pluginIdentifier.isNotEmpty())
        {
            vt.setProperty (VT::pluginId, d.pluginIdentifier, nullptr);
            vt.setProperty (VT::pluginFormat, static_cast<int> (d.pluginFormat), nullptr);
            vt.setProperty (VT::pluginName, d.pluginName, nullptr);
            vt.setProperty (VT::pluginVendor, d.pluginVendor, nullptr);
            vt.setProperty (VT::pluginSandboxed, d.sandboxed, nullptr);
            if (d.audioThreadOnly)
                vt.setProperty (VT::audioThreadOnly, true, nullptr);

            // ValueTree's XML writer base64-encodes this itself.
            if (d.pluginState.getSize() > 0)
                vt.setProperty (VT::pluginState, d.pluginState, nullptr);
        }

        // Subgraph freeze: any kind, only when frozen.
        if (d.frozenBy != invalidNodeId)
        {
            vt.setProperty (VT::frozenBy, static_cast<int64_t> (d.frozenBy), nullptr);
            if (d.freezeLengthBeats > 0.0)
            {
                vt.setProperty (VT::freezeFile, d.freezeFile, nullptr);
                vt.setProperty (VT::freezeStartBeats, d.freezeStartBeats, nullptr);
                vt.setProperty (VT::freezeLengthBeats, d.freezeLengthBeats, nullptr);
                vt.setProperty (VT::freezeStartBar, d.freezeStartBar, nullptr);
                vt.setProperty (VT::freezeBars, d.freezeBars, nullptr);
            }
        }

        for (const auto& port : d.ports)
            vt.appendChild (portDescriptorToVT (port), nullptr);

        for (const auto& param : d.params)
            vt.appendChild (paramDescriptorToVT (param), nullptr);

        for (const auto& bus : d.pluginInputBuses)
            vt.appendChild (pluginBusDescriptorToVT (bus), nullptr);

        // Kind-specific state: the kind's saveState hook.
        if (const auto save = nodeKindTraits (d.kind).saveState)
            save (d, vt);

        return vt;
    }

    NodeDescriptor nodeDescriptorFromVT (const juce::ValueTree& vt)
    {
        NodeDescriptor d;
        d.id = static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (VT::id)));
        d.kind = static_cast<NodeKind> (static_cast<int> (vt.getProperty (VT::kind)));
        d.canvasPosition.x = static_cast<float> (static_cast<double> (vt.getProperty (VT::x)));
        d.canvasPosition.y = static_cast<float> (static_cast<double> (vt.getProperty (VT::y)));

        d.parentGroupId = static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (VT::parentGroupId, 0)));

        if (vt.hasProperty (VT::groupName))
            d.name = vt.getProperty (VT::groupName).toString();

        if (vt.hasProperty (VT::nodeColor))
            d.nodeColor = vt.getProperty (VT::nodeColor).toString();

        if (vt.hasProperty (VT::editorView))
            d.editorView = vt.getProperty (VT::editorView).toString();

        d.inOverview = static_cast<bool> (vt.getProperty (VT::inOverview, false));
        if (d.inOverview)
        {
            d.overviewPosition.x = static_cast<float> (static_cast<double> (vt.getProperty (VT::overviewX)));
            d.overviewPosition.y = static_cast<float> (static_cast<double> (vt.getProperty (VT::overviewY)));
        }

        if (vt.hasProperty (VT::pluginId))
        {
            d.pluginIdentifier = vt.getProperty (VT::pluginId).toString();
            d.pluginFormat = static_cast<NodeDescriptor::Format> (static_cast<int> (vt.getProperty (VT::pluginFormat, 0)));
            d.pluginName = vt.getProperty (VT::pluginName).toString();
            d.pluginVendor = vt.getProperty (VT::pluginVendor).toString();
            d.sandboxed = static_cast<bool> (vt.getProperty (VT::pluginSandboxed, false));
            d.audioThreadOnly = static_cast<bool> (vt.getProperty (VT::audioThreadOnly, false));

            // Named: getBinaryData() points into this var's storage.
            const auto stateVar = vt.getProperty (VT::pluginState);
            if (auto* mb = stateVar.getBinaryData())
                d.pluginState = *mb;
        }

        d.frozenBy = static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (VT::frozenBy, 0)));
        if (d.frozenBy != invalidNodeId && vt.hasProperty (VT::freezeLengthBeats))
        {
            d.freezeFile = vt.getProperty (VT::freezeFile).toString();
            d.freezeStartBeats = static_cast<double> (vt.getProperty (VT::freezeStartBeats, 0.0));
            d.freezeLengthBeats = static_cast<double> (vt.getProperty (VT::freezeLengthBeats, 0.0));
            d.freezeStartBar = static_cast<int> (vt.getProperty (VT::freezeStartBar, 0));
            d.freezeBars = static_cast<int> (vt.getProperty (VT::freezeBars, 0));
        }

        for (const auto& child : vt)
        {
            if (child.getType() == VT::Port)
            {
                PortDescriptor port;
                port.id = static_cast<PortId> (static_cast<int> (child.getProperty (VT::portId)));
                port.name = child.getProperty (VT::portName).toString();
                port.kind = static_cast<PortKind> (static_cast<int> (child.getProperty (VT::portKind)));
                port.direction = static_cast<PortDirection> (static_cast<int> (child.getProperty (VT::portDirection)));
                port.channels = static_cast<int> (child.getProperty (VT::portChannels, 2));

                // Derived, not persisted. loadInto() also serves undo and redo.
                // Without it a reload truncates to channel 0.
                port.sumsWiderSources = portSumsWiderSources (d.kind, port.id);

                // Derived from the node kind, not persisted.
                const auto controlRange = controlSourceRange (d.kind, port.id);
                port.controlRangeMin = controlRange.getStart();
                port.controlRangeMax = controlRange.getEnd();

                d.ports.push_back (port);
            }
            else if (child.getType() == VT::Param)
            {
                ParamDescriptor param;
                param.id = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId)));
                param.name = child.getProperty (VT::paramName).toString();

                param.defaultValue = static_cast<float> (static_cast<double> (child.getProperty (VT::paramDefault, 0.0)));
                // Old saves lack paramReset: use the saved value.
                param.resetValue = static_cast<float> (static_cast<double> (child.getProperty (VT::paramReset, child.getProperty (VT::paramDefault, 0.0))));
                const auto rangeStart = static_cast<float> (static_cast<double> (child.getProperty (VT::paramRangeStart, 0.0)));
                const auto rangeEnd = static_cast<float> (static_cast<double> (child.getProperty (VT::paramRangeEnd, 1.0)));
                param.range = { rangeStart, rangeEnd };
                param.exposed = static_cast<bool> (child.getProperty (VT::paramExposed, false));
                param.stepped = static_cast<bool> (child.getProperty (VT::paramStepped, false));
                param.quantized = static_cast<bool> (child.getProperty (VT::paramQuantized, false));

                if (child.hasProperty (VT::paramMappedControlPort))
                    param.mappedControlPort = static_cast<PortId> (static_cast<int> (child.getProperty (VT::paramMappedControlPort)));

                // Node grouping
                param.exposedToGroup = static_cast<bool> (child.getProperty (VT::paramExposedToGroup, false));
                if (child.hasProperty (VT::paramGroupExposedFromNode))
                {
                    param.groupExposedFromNode = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::paramGroupExposedFromNode)));
                    param.groupExposedFromParam = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramGroupExposedFromParam)));
                }

                d.params.push_back (param);
            }
            else if (child.getType() == VT::Bus)
            {
                PluginBusDescriptor bus;
                bus.busIndex = static_cast<int> (child.getProperty (VT::busIndex, 0));
                bus.name = child.getProperty (VT::busName).toString();
                bus.defaultChannels = static_cast<int> (child.getProperty (VT::busDefaultChannels, 2));
                bus.enabled = static_cast<bool> (child.getProperty (VT::busEnabled, false));
                d.pluginInputBuses.push_back (bus);
            }
        }

        // Kind-specific state and migrations: the loadState hook.
        if (const auto load = nodeKindTraits (d.kind).loadState)
            load (d, vt);

        // ParamDescriptor::logarithmic is derived, not persisted.
        applyDerivedParamFlags (d);

        return d;
    }

    juce::ValueTree edgeToVT (const Edge& e)
    {
        juce::ValueTree vt { VT::Edge };
        vt.setProperty (VT::edgeId, static_cast<int64_t> (e.id), nullptr);
        vt.setProperty (VT::fromNode, static_cast<int64_t> (e.fromNode), nullptr);
        vt.setProperty (VT::fromPort, static_cast<int> (e.fromPort), nullptr);
        vt.setProperty (VT::toNode, static_cast<int64_t> (e.toNode), nullptr);
        vt.setProperty (VT::toPort, static_cast<int> (e.toPort), nullptr);
        vt.setProperty (VT::edgeAmount, static_cast<double> (e.amount), nullptr);
        vt.setProperty (VT::edgeUnipolar, e.unipolar, nullptr);
        return vt;
    }

    Edge edgeFromVT (const juce::ValueTree& vt)
    {
        Edge e;
        e.id = static_cast<EdgeId> (static_cast<int64_t> (vt.getProperty (VT::edgeId, 0)));
        e.fromNode = static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (VT::fromNode, 0)));
        e.fromPort = static_cast<PortId> (static_cast<int> (vt.getProperty (VT::fromPort, 0)));
        e.toNode = static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (VT::toNode, 0)));
        e.toPort = static_cast<PortId> (static_cast<int> (vt.getProperty (VT::toPort, 0)));
        e.amount = static_cast<float> (static_cast<double> (vt.getProperty (VT::edgeAmount, 0.0)));
        e.unipolar = static_cast<bool> (vt.getProperty (VT::edgeUnipolar, false));
        return e;
    }

    // Drops the mirror and clears the source's exposed flag.
    void removeGroupExposedParamImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId groupNodeId,
                                      uint32_t mirrorParamId, NodeId sourceNodeId, uint32_t sourceParamId)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != groupNodeId)
                continue;

            for (int c = child.getNumChildren() - 1; c >= 0; --c)
            {
                if (auto grandchild = child.getChild (c);
                    grandchild.getType() == VT::Param
                    && static_cast<uint32_t> (static_cast<int> (grandchild.getProperty (VT::paramId))) == mirrorParamId)
                {
                    child.removeChild (c, &undoManager);
                    break;
                }
            }

            break;
        }

        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != sourceNodeId)
                continue;

            for (auto paramChild : child)
            {
                if (paramChild.getType() == VT::Param
                    && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == sourceParamId)
                {
                    paramChild.removeProperty (VT::paramExposedToGroup, &undoManager);
                    break;
                }
            }

            break;
        }
    }

    // Replaces Rotation and Weights. Mode and grid are Params.
    void setMidiSwitchStateImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId nodeId,
                                 const std::vector<MidiSwitchRotationStep>& rotation,
                                 const std::vector<MidiSwitchInputWeight>& weights)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
                continue;

            for (int c = child.getNumChildren() - 1; c >= 0; --c)
            {
                const auto childType = child.getChild (c).getType();
                if (childType == VT::MidiSwitchRotationStepVT || childType == VT::MidiSwitchInputWeightVT)
                    child.removeChild (c, &undoManager);
            }

            for (const auto& step : rotation)
            {
                juce::ValueTree svt { VT::MidiSwitchRotationStepVT };
                svt.setProperty (VT::rotationStepInputPort, static_cast<int> (step.inputPort), nullptr);
                svt.setProperty (VT::rotationStepLengthBeats, step.lengthBeats, nullptr);
                child.appendChild (svt, &undoManager);
            }

            for (const auto& weight : weights)
            {
                juce::ValueTree wvt { VT::MidiSwitchInputWeightVT };
                wvt.setProperty (VT::weightInputPort, static_cast<int> (weight.inputPort), nullptr);
                wvt.setProperty (VT::weightValue, static_cast<double> (weight.weight), nullptr);
                child.appendChild (wvt, &undoManager);
            }

            return;
        }
    }

    void setAudioSwitchStateImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId nodeId,
                                  const std::vector<AudioSwitchRotationStep>& rotation,
                                  const std::vector<AudioSwitchInputWeight>& weights)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
                continue;

            for (int c = child.getNumChildren() - 1; c >= 0; --c)
            {
                const auto childType = child.getChild (c).getType();
                if (childType == VT::AudioSwitchRotationStepVT || childType == VT::AudioSwitchInputWeightVT)
                    child.removeChild (c, &undoManager);
            }

            for (const auto& step : rotation)
            {
                juce::ValueTree svt { VT::AudioSwitchRotationStepVT };
                svt.setProperty (VT::rotationStepInputPort, static_cast<int> (step.inputPort), nullptr);
                svt.setProperty (VT::rotationStepLengthBeats, step.lengthBeats, nullptr);
                child.appendChild (svt, &undoManager);
            }

            for (const auto& weight : weights)
            {
                juce::ValueTree wvt { VT::AudioSwitchInputWeightVT };
                wvt.setProperty (VT::weightInputPort, static_cast<int> (weight.inputPort), nullptr);
                wvt.setProperty (VT::weightValue, static_cast<double> (weight.weight), nullptr);
                child.appendChild (wvt, &undoManager);
            }

            return;
        }
    }

    // Rebuilds the whole track and clip list. No diffing.
    void setAudioLoopTracksImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId nodeId,
                                 const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
                continue;

            for (int c = child.getNumChildren() - 1; c >= 0; --c)
                if (child.getChild (c).getType() == VT::AudioLoopTrack)
                    child.removeChild (c, &undoManager);

            child.setProperty (VT::audioLoopLength, loopLengthBeats, &undoManager);

            for (const auto& track : tracks)
                child.appendChild (audioLoopTrackToVT (track), &undoManager);

            return;
        }
    }

    void setResamplerSectionsImpl (juce::ValueTree& tree, juce::UndoManager& undoManager, NodeId nodeId,
                                   const std::vector<ResamplerSection>& sections, int selectedSection)
    {
        for (int i = 0; i < tree.getNumChildren(); ++i)
        {
            auto child = tree.getChild (i);
            if (child.getType() != VT::Node
                || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
                continue;

            for (int c = child.getNumChildren() - 1; c >= 0; --c)
                if (child.getChild (c).getType() == VT::ResamplerSectionVT)
                    child.removeChild (c, &undoManager);

            child.setProperty (VT::resamplerSelectedSection, selectedSection, &undoManager);

            for (const auto& section : sections)
            {
                juce::ValueTree sectionVt { VT::ResamplerSectionVT };
                sectionVt.setProperty (VT::resamplerSectionName, section.name, nullptr);
                sectionVt.setProperty (VT::resamplerSectionSamplePath, section.samplePath, nullptr);
                sectionVt.setProperty (VT::resamplerSectionStartSeconds, section.startSeconds, nullptr);
                sectionVt.setProperty (VT::resamplerSectionLengthBeats, section.lengthBeats, nullptr);
                sectionVt.setProperty (VT::resamplerSectionNominalLengthBeats, section.nominalLengthBeats, nullptr);
                sectionVt.setProperty (VT::resamplerSectionSourceBpm, section.sourceBpm, nullptr);
                sectionVt.setProperty (VT::resamplerSectionDurationSeconds, section.durationSeconds, nullptr);
                sectionVt.setProperty (VT::resamplerSectionPreRollSeconds, section.preRollSeconds, nullptr);
                child.appendChild (sectionVt, &undoManager);
            }

            return;
        }
    }
}

void ProjectState::setResamplerSections (NodeId nodeId, const std::vector<ResamplerSection>& sections, int selectedSection)
{
    beginStep();
    setResamplerSectionsImpl (tree, undoManager, nodeId, sections, selectedSection);
}

juce::ValueTree ProjectState::nodeDescriptorToValueTree (const NodeDescriptor& d)
{
    return nodeDescriptorToVT (d);
}

NodeDescriptor ProjectState::nodeDescriptorFromValueTree (const juce::ValueTree& vt)
{
    return nodeDescriptorFromVT (vt);
}

juce::ValueTree ProjectState::edgeToValueTree (const Edge& e)
{
    return edgeToVT (e);
}

Edge ProjectState::edgeFromValueTree (const juce::ValueTree& vt)
{
    return edgeFromVT (vt);
}

ProjectState::ProjectState() = default;
ProjectState::~ProjectState() = default;

void ProjectState::clearTree()
{
    tree.removeAllChildren (&undoManager);
    rebuildIndices();
}

void ProjectState::rebuildIndices()
{
    nodeIndex.clear();
    edgeIndex.clear();

    for (const auto& child : tree)
    {
        if (child.getType() == VT::Node)
            nodeIndex[static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id)))] = child;
        else if (child.getType() == VT::Edge)
            edgeIndex[static_cast<EdgeId> (static_cast<int64_t> (child.getProperty (VT::edgeId)))] = child;
    }
}

void ProjectState::setParamImpl (NodeId nodeId, uint32_t paramId, float value)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;
    // View state is saved but never undo-tracked.
    const auto kind = static_cast<NodeKind> (static_cast<int> (child.getProperty (VT::kind)));
    auto* undo = isViewStateParam (kind, paramId) || isRecordArmParam (kind, paramId) ? nullptr : &undoManager;
    for (auto paramChild : child)
    {
        if (paramChild.getType() == VT::Param
            && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == paramId)
        {
            paramChild.setProperty (VT::paramDefault, static_cast<double> (value), undo);
            return;
        }
    }
}

bool ProjectState::isViewStateParamOf (NodeId nodeId, uint32_t paramId) const
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return false;
    const auto kind = static_cast<NodeKind> (static_cast<int> (it->second.getProperty (VT::kind)));
    return isViewStateParam (kind, paramId) || isRecordArmParam (kind, paramId);
}

bool ProjectState::isRecordArmParam (NodeKind kind, uint32_t paramId) noexcept
{
    switch (kind)
    {
        case NodeKind::Recorder:    return paramId == RecorderProcessor::armParamId;
        case NodeKind::MidiRecorder: return paramId == MidiRecorderProcessor::armParamId;
        case NodeKind::PianoRoll:   return paramId == PianoRollProcessor::armParamId;
        case NodeKind::Mixer:
            return paramId > MixerProcessor::recordArmParamBase
                   && paramId <= MixerProcessor::recordArmParamBase + (uint32_t) MixerProcessor::maxInputs;
        default:                    return false;
    }
}

void ProjectState::disconnectImpl (EdgeId edgeId)
{
    const auto it = edgeIndex.find (edgeId);
    if (it == edgeIndex.end())
        return;

    tree.removeChild (it->second, &undoManager);
    edgeIndex.erase (it);
}

void ProjectState::removeNodeImpl (NodeId id)
{
    const auto it = nodeIndex.find (id);
    if (it != nodeIndex.end())
    {
        tree.removeChild (it->second, &undoManager);
        nodeIndex.erase (it);
    }

    // Drop edges too, or restoreEdge() fails on next load.
    // Full scan: there is no node-to-edges index.
    for (int i = tree.getNumChildren() - 1; i >= 0; --i)
    {
        if (auto child = tree.getChild (i); child.getType() == VT::Edge)
        {
            const auto from = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::fromNode)));
            const auto to = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::toNode)));

            if (from == id || to == id)
            {
                const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (child.getProperty (VT::edgeId)));
                edgeIndex.erase (edgeId);
                tree.removeChild (i, &undoManager);
            }
        }
    }
}

void ProjectState::setNodePortsImpl (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                     const std::vector<PluginBusDescriptor>& buses)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;

    // Replaces the Port and Bus lists wholesale.
    for (int c = child.getNumChildren(); --c >= 0;)
    {
        const auto childType = child.getChild (c).getType();
        if (childType == VT::Port || childType == VT::Bus)
            child.removeChild (c, &undoManager);
    }

    for (const auto& port : ports)
        child.appendChild (portDescriptorToVT (port), &undoManager);

    for (const auto& bus : buses)
        child.appendChild (pluginBusDescriptorToVT (bus), &undoManager);
}

void ProjectState::setNodePortsAndParamsImpl (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                              const std::vector<ParamDescriptor>& params)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;

    for (int c = child.getNumChildren(); --c >= 0;)
    {
        const auto childType = child.getChild (c).getType();
        if (childType == VT::Port || childType == VT::Param)
            child.removeChild (c, &undoManager);
    }

    for (const auto& port : ports)
        child.appendChild (portDescriptorToVT (port), &undoManager);

    for (const auto& param : params)
        child.appendChild (paramDescriptorToVT (param), &undoManager);
}

void ProjectState::connectImpl (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount,
                                bool unipolar)
{
    auto vt = edgeToVT ({ edgeId, from, fromPort, to, toPort, amount, unipolar });
    edgeIndex[edgeId] = vt;
    tree.appendChild (vt, &undoManager);
}

void ProjectState::detachNodeChildren (NodeId id)
{
    for (int i = tree.getNumChildren() - 1; i >= 0; --i)
    {
        const auto child = tree.getChild (i);
        if (child.getType() == VT::Node
            && static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) == id)
            tree.removeChild (i, &undoManager);
    }

    nodeIndex.erase (id);
}

int ProjectState::dropDuplicateNodeChildren()
{
    std::unordered_set<NodeId> seen;
    int dropped = 0;

    // Back to front, so the last duplicate survives.
    for (int i = tree.getNumChildren() - 1; i >= 0; --i)
    {
        const auto child = tree.getChild (i);
        if (child.getType() != VT::Node)
            continue;

        const auto id = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id)));
        if (! seen.insert (id).second)
        {
            // No undo: it would restore a state that crashes.
            tree.removeChild (i, nullptr);
            ++dropped;
        }
    }

    return dropped;
}

namespace
{
    // The undo step's name is how beginUndoStepOrJoinNodeAdd() recognizes it.
    juce::String addNodeStepName (NodeId id)
    {
        return "addNode " + juce::String (static_cast<juce::int64> (id));
    }
}

void ProjectState::beginUndoStepOrJoinNodeAdd (NodeId id)
{
    if (undoManager.getCurrentTransactionName() != addNodeStepName (id))
        beginStep();
}

void ProjectState::addNode (const NodeDescriptor& d)
{
    beginStep (addNodeStepName (d.id));
    // The id may already exist: loadSample() can add it first.
    // Detach so only one child remains.
    detachNodeChildren (d.id);
    auto vt = nodeDescriptorToVT (d);
    nodeIndex[d.id] = vt;
    tree.appendChild (vt, &undoManager);
}

void ProjectState::appendNode (const NodeDescriptor& d)
{
    detachNodeChildren (d.id);
    auto vt = nodeDescriptorToVT (d);
    nodeIndex[d.id] = vt;
    tree.appendChild (vt, &undoManager);
}

void ProjectState::replaceNode (const NodeDescriptor& d, bool joinNodeAdd)
{
    if (joinNodeAdd)
        beginUndoStepOrJoinNodeAdd (d.id);
    else
        beginStep();

    detachNodeChildren (d.id);

    auto vt = nodeDescriptorToVT (d);
    nodeIndex[d.id] = vt;
    tree.appendChild (vt, &undoManager);
}

void ProjectState::removeNode (NodeId id)
{
    beginStep();
    removeNodeImpl (id);
}

void ProjectState::removeNodeNoTransaction (NodeId id)
{
    removeNodeImpl (id);
}

void ProjectState::connect (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount,
                             bool unipolar)
{
    beginStep();
    connectImpl (edgeId, from, fromPort, to, toPort, amount, unipolar);
}

void ProjectState::connectNoTransaction (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort,
                                          float amount, bool unipolar)
{
    connectImpl (edgeId, from, fromPort, to, toPort, amount, unipolar);
}

void ProjectState::disconnect (EdgeId edgeId)
{
    beginStep();
    disconnectImpl (edgeId);
}

void ProjectState::disconnectNoTransaction (EdgeId edgeId)
{
    disconnectImpl (edgeId);
}

void ProjectState::setParam (NodeId nodeId, uint32_t paramId, float value)
{
    // A transaction here would only cut the current one short.
    if (! isViewStateParamOf (nodeId, paramId))
        beginStep();
    setParamImpl (nodeId, paramId, value);
}

void ProjectState::setParamNoTransaction (NodeId nodeId, uint32_t paramId, float value)
{
    setParamImpl (nodeId, paramId, value);
}

void ProjectState::setParamExposed (NodeId nodeId, uint32_t paramId, bool exposed)
{
    beginStep();

    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() != VT::Node
            || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
            continue;

        for (auto paramChild : child)
        {
            if (paramChild.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == paramId)
            {
                paramChild.setProperty (VT::paramExposed, exposed, &undoManager);
                return;
            }
        }
    }
}

void ProjectState::setEdgeAmount (EdgeId edgeId, float amount)
{
    beginStep();

    const auto it = edgeIndex.find (edgeId);
    if (it == edgeIndex.end())
        return;

    it->second.setProperty (VT::edgeAmount, static_cast<double> (amount), &undoManager);
}

void ProjectState::setEdgeUnipolar (EdgeId edgeId, bool unipolar)
{
    beginStep();

    const auto it = edgeIndex.find (edgeId);
    if (it == edgeIndex.end())
        return;

    it->second.setProperty (VT::edgeUnipolar, unipolar, &undoManager);
}

void ProjectState::addControlPort (NodeId nodeId, const PortDescriptor& port, uint32_t paramId)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;
    child.appendChild (portDescriptorToVT (port), &undoManager);

    for (auto paramChild : child)
    {
        if (paramChild.getType() == VT::Param
            && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == paramId)
        {
            paramChild.setProperty (VT::paramMappedControlPort, static_cast<int> (port.id), &undoManager);
            break;
        }
    }
}

void ProjectState::removeControlPort (NodeId nodeId, PortId portId, uint32_t paramId)
{
    beginStep();
    removeControlPortNoTransaction (nodeId, portId, paramId);
}

void ProjectState::removeControlPortNoTransaction (NodeId nodeId, PortId portId, uint32_t paramId)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;

    for (int c = child.getNumChildren() - 1; c >= 0; --c)
    {
        if (auto grandchild = child.getChild (c);
            grandchild.getType() == VT::Port
            && static_cast<PortId> (static_cast<int> (grandchild.getProperty (VT::portId))) == portId)
        {
            child.removeChild (c, &undoManager);
            break;
        }
    }

    for (auto paramChild : child)
    {
        if (paramChild.getType() == VT::Param
            && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == paramId)
        {
            paramChild.removeProperty (VT::paramMappedControlPort, &undoManager);
            break;
        }
    }
}

void ProjectState::addGroupExposedParam (NodeId groupNodeId, const ParamDescriptor& mirrorParam,
                                         NodeId sourceNodeId, uint32_t sourceParamId)
{
    beginStep();

    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() == VT::Node
            && static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) == groupNodeId)
        {
            child.appendChild (paramDescriptorToVT (mirrorParam), &undoManager);
            break;
        }
    }

    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() != VT::Node
            || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != sourceNodeId)
            continue;

        for (auto paramChild : child)
        {
            if (paramChild.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == sourceParamId)
            {
                paramChild.setProperty (VT::paramExposedToGroup, true, &undoManager);
                break;
            }
        }

        break;
    }
}

void ProjectState::removeGroupExposedParam (NodeId groupNodeId, uint32_t mirrorParamId,
                                            NodeId sourceNodeId, uint32_t sourceParamId)
{
    beginStep();
    removeGroupExposedParamImpl (tree, undoManager, groupNodeId, mirrorParamId, sourceNodeId, sourceParamId);
}

void ProjectState::removeGroupExposedParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId,
                                                          NodeId sourceNodeId, uint32_t sourceParamId)
{
    removeGroupExposedParamImpl (tree, undoManager, groupNodeId, mirrorParamId, sourceNodeId, sourceParamId);
}

void ProjectState::setNodePorts (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                 const std::vector<PluginBusDescriptor>& buses)
{
    beginStep();
    setNodePortsImpl (nodeId, ports, buses);
}

void ProjectState::setNodePortsAndParams (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                          const std::vector<ParamDescriptor>& params)
{
    beginStep();
    setNodePortsAndParamsImpl (nodeId, ports, params);
}

void ProjectState::setNodePortsAndParamsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                                       const std::vector<ParamDescriptor>& params)
{
    setNodePortsAndParamsImpl (nodeId, ports, params);
}

void ProjectState::setGroupMirrorSourceParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId,
                                                           uint32_t sourceParamId)
{
    const auto it = nodeIndex.find (groupNodeId);
    if (it == nodeIndex.end())
        return;

    for (auto paramChild : it->second)
    {
        if (paramChild.getType() == VT::Param
            && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == mirrorParamId)
        {
            paramChild.setProperty (VT::paramGroupExposedFromParam, static_cast<int> (sourceParamId), &undoManager);
            return;
        }
    }
}

void ProjectState::setParamNameNoTransaction (NodeId nodeId, uint32_t paramId, const juce::String& name)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    for (auto paramChild : it->second)
    {
        if (paramChild.getType() == VT::Param
            && static_cast<uint32_t> (static_cast<int> (paramChild.getProperty (VT::paramId))) == paramId)
        {
            paramChild.setProperty (VT::paramName, name, &undoManager);
            return;
        }
    }
}

void ProjectState::setNodePortsAndButtonMacroButtons (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                                       const std::vector<ButtonMacroButton>& buttons)
{
    beginStep();
    setNodePortsAndButtonMacroButtonsImpl (tree, undoManager, nodeId, ports, buttons);
}

void ProjectState::setNodePortsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                              const std::vector<PluginBusDescriptor>& buses)
{
    setNodePortsImpl (nodeId, ports, buses);
}

void ProjectState::setPluginState (NodeId nodeId, const juce::MemoryBlock& state)
{
    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        if (auto child = tree.getChild (i);
            child.getType() == VT::Node
            && static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) == nodeId)
        {
            child.setProperty (VT::pluginState, state, nullptr);
            return;
        }
    }
}

void ProjectState::setMidiNotes (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats)
{
    beginStep();
    setMidiNotesImpl (nodeId, notes, patternLengthBeats);
}

void ProjectState::setMidiNotesNoTransaction (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats)
{
    setMidiNotesImpl (nodeId, notes, patternLengthBeats);
}

void ProjectState::setPianoRollLanesNoTransaction (NodeId nodeId, const std::vector<PianoRollLane>& lanes)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto node = it->second;
    for (int c = node.getNumChildren() - 1; c >= 0; --c)
        if (node.getChild (c).getType() == VT::PianoRollLaneVT)
            node.removeChild (c, &undoManager);
    for (const auto& lane : lanes)
        node.appendChild (pianoRollLaneToVT (lane), &undoManager);
}

void ProjectState::setMidiNotesImpl (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats)
{
    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() != VT::Node
            || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
            continue;

        for (int c = child.getNumChildren() - 1; c >= 0; --c)
            if (child.getChild (c).getType() == VT::MidiNote)
                child.removeChild (c, &undoManager);

        child.setProperty (VT::patternLength, patternLengthBeats, &undoManager);

        for (const auto& note : notes)
        {
            juce::ValueTree nvt { VT::MidiNote };
            nvt.setProperty (VT::notePitch, note.pitch, nullptr);
            nvt.setProperty (VT::noteStart, note.startBeat, nullptr);
            nvt.setProperty (VT::noteLength, note.lengthBeats, nullptr);
            nvt.setProperty (VT::noteVelocity, static_cast<double> (note.velocity), nullptr);
            if (note.chance < 1.0f)
                nvt.setProperty (VT::noteChance, static_cast<double> (note.chance), nullptr);
            if (note.ratchet != 1)
                nvt.setProperty (VT::noteRatchet, note.ratchet, nullptr);
            if (note.condition != 0)
                nvt.setProperty (VT::noteCondition, note.condition, nullptr);
            if (note.link != 0)
                nvt.setProperty (VT::noteLink, note.link, nullptr);
            if (note.id != 0)
                nvt.setProperty (VT::noteId, note.id, nullptr);
            child.appendChild (nvt, &undoManager);
        }

        return;
    }
}

void ProjectState::setCurveLfoPoints (NodeId nodeId, const std::vector<CurveLfoPoint>& points)
{
    beginStep();

    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() != VT::Node
            || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
            continue;

        for (int c = child.getNumChildren() - 1; c >= 0; --c)
            if (child.getChild (c).getType() == VT::CurvePoint)
                child.removeChild (c, &undoManager);

        for (const auto& point : points)
        {
            juce::ValueTree pvt { VT::CurvePoint };
            pvt.setProperty (VT::curvePointX, static_cast<double> (point.x), nullptr);
            pvt.setProperty (VT::curvePointY, static_cast<double> (point.y), nullptr);
            pvt.setProperty (VT::curvePointTension, static_cast<double> (point.curve), nullptr);
            child.appendChild (pvt, &undoManager);
        }

        return;
    }
}

void ProjectState::setOscillatorWaveform (NodeId nodeId, const std::vector<CurveLfoPoint>& points)
{
    beginStep();

    for (int i = 0; i < tree.getNumChildren(); ++i)
    {
        auto child = tree.getChild (i);
        if (child.getType() != VT::Node
            || static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) != nodeId)
            continue;

        for (int c = child.getNumChildren() - 1; c >= 0; --c)
            if (child.getChild (c).getType() == VT::OscWavePoint)
                child.removeChild (c, &undoManager);

        for (const auto& point : points)
        {
            juce::ValueTree pvt { VT::OscWavePoint };
            pvt.setProperty (VT::curvePointX, static_cast<double> (point.x), nullptr);
            pvt.setProperty (VT::curvePointY, static_cast<double> (point.y), nullptr);
            pvt.setProperty (VT::curvePointTension, static_cast<double> (point.curve), nullptr);
            child.appendChild (pvt, &undoManager);
        }

        return;
    }
}

void ProjectState::setMidiSwitchState (NodeId nodeId, MidiSwitchMode, int, int,
                                       const std::vector<MidiSwitchRotationStep>& rotation,
                                       const std::vector<MidiSwitchInputWeight>& weights)
{
    beginStep();
    setMidiSwitchStateImpl (tree, undoManager, nodeId, rotation, weights);
}

void ProjectState::setMidiSwitchStateNoTransaction (NodeId nodeId, MidiSwitchMode, int, int,
                                                    const std::vector<MidiSwitchRotationStep>& rotation,
                                                    const std::vector<MidiSwitchInputWeight>& weights)
{
    setMidiSwitchStateImpl (tree, undoManager, nodeId, rotation, weights);
}

void ProjectState::setAudioSwitchState (NodeId nodeId, AudioSwitchMode, int, int,
                                        const std::vector<AudioSwitchRotationStep>& rotation,
                                        const std::vector<AudioSwitchInputWeight>& weights)
{
    beginStep();
    setAudioSwitchStateImpl (tree, undoManager, nodeId, rotation, weights);
}

void ProjectState::setAudioSwitchStateNoTransaction (NodeId nodeId, AudioSwitchMode, int, int,
                                                     const std::vector<AudioSwitchRotationStep>& rotation,
                                                     const std::vector<AudioSwitchInputWeight>& weights)
{
    setAudioSwitchStateImpl (tree, undoManager, nodeId, rotation, weights);
}

void ProjectState::setAudioLoopTracks (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats)
{
    beginStep();
    setAudioLoopTracksImpl (tree, undoManager, nodeId, tracks, loopLengthBeats);
}

void ProjectState::setAudioLoopTracksNoTransaction (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats)
{
    setAudioLoopTracksImpl (tree, undoManager, nodeId, tracks, loopLengthBeats);
}

void ProjectState::setTempo (double bpm)
{
    beginStep();
    tree.setProperty (VT::tempo, bpm, &undoManager);
}

double ProjectState::getTempo() const
{
    return static_cast<double> (tree.getProperty (VT::tempo, 120.0));
}

void ProjectState::setMidiMappings (const std::vector<PersistedMidiMapping>& mappings, bool openUndoStep)
{
    if (openUndoStep)
        beginStep();

    for (int i = tree.getNumChildren() - 1; i >= 0; --i)
        if (tree.getChild (i).getType() == VT::MidiMapping)
            tree.removeChild (i, &undoManager);

    for (const auto& m : mappings)
    {
        juce::ValueTree vt { VT::MidiMapping };
        vt.setProperty (VT::midiMappingId, static_cast<int64_t> (m.id), nullptr);
        vt.setProperty (VT::midiMappingDevice, m.deviceIdentifier, nullptr);
        vt.setProperty (VT::midiMappingChannel, m.channel, nullptr);
        vt.setProperty (VT::midiMappingMessageType, m.messageType, nullptr);
        vt.setProperty (VT::midiMappingNumber, m.number, nullptr);
        vt.setProperty (VT::midiMappingTargetNode, static_cast<int64_t> (m.targetNodeId), nullptr);
        vt.setProperty (VT::midiMappingTargetParam, static_cast<int> (m.targetParamId), nullptr);
        vt.setProperty (VT::midiMappingTargetKind, m.targetKind, nullptr);
        vt.setProperty (VT::midiMappingTargetPort, static_cast<int> (m.targetPortId), nullptr);
        vt.setProperty (VT::midiMappingAmount, static_cast<double> (m.amount), nullptr);
        vt.setProperty (VT::midiMappingUnipolar, m.unipolar, nullptr);
        vt.setProperty (VT::midiMappingTakeoverMode, m.takeoverMode, nullptr);
        vt.setProperty (VT::midiMappingRelative, m.relative, nullptr);
        vt.setProperty (VT::midiMappingMomentary, m.momentary, nullptr);
        tree.appendChild (vt, &undoManager);
    }
}

std::vector<ProjectState::PersistedMidiMapping> ProjectState::getMidiMappings() const
{
    std::vector<PersistedMidiMapping> mappings;

    for (const auto& child : tree)
    {
        if (child.getType() != VT::MidiMapping)
            continue;

        PersistedMidiMapping m;
        m.id = static_cast<uint32_t> (static_cast<int64_t> (child.getProperty (VT::midiMappingId)));
        m.deviceIdentifier = child.getProperty (VT::midiMappingDevice).toString();
        m.channel = static_cast<int> (child.getProperty (VT::midiMappingChannel, 0));
        m.messageType = static_cast<int> (child.getProperty (VT::midiMappingMessageType, 0));
        m.number = static_cast<int> (child.getProperty (VT::midiMappingNumber, 0));
        m.targetNodeId = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::midiMappingTargetNode)));
        m.targetParamId = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::midiMappingTargetParam)));
        m.targetKind = static_cast<int> (child.getProperty (VT::midiMappingTargetKind, 0));
        m.targetPortId = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::midiMappingTargetPort, 0)));
        m.amount = static_cast<float> (static_cast<double> (child.getProperty (VT::midiMappingAmount, 0.0)));
        m.unipolar = static_cast<bool> (child.getProperty (VT::midiMappingUnipolar, false));
        m.takeoverMode = static_cast<int> (child.getProperty (VT::midiMappingTakeoverMode, 0));
        m.relative = static_cast<bool> (child.getProperty (VT::midiMappingRelative, false));
        m.momentary = static_cast<bool> (child.getProperty (VT::midiMappingMomentary, false));
        mappings.push_back (m);
    }

    return mappings;
}

void ProjectState::setArrangement (const PersistedArrangement& arrangement)
{
    beginStep();
    setArrangementNoTransaction (arrangement);
}

void ProjectState::setArrangementNoTransaction (const PersistedArrangement& a)
{
    for (int i = tree.getNumChildren() - 1; i >= 0; --i)
        if (tree.getChild (i).getType() == VT::Arrangement)
            tree.removeChild (i, &undoManager);

    const bool isDefault = a.lanes.empty() && a.markers.empty() && a.songEnd <= 0.0 && a.snap == 0
                           && a.tempoPoints.empty() && a.meters.empty() && a.beatsPerBar == 4 && a.beatUnit == 4
                           && ! a.tempoLaneShown && ! a.meterRowShown;
    if (isDefault)
        return;

    // Built detached, so undo sees one remove and one add.
    juce::ValueTree vt { VT::Arrangement };
    vt.setProperty (VT::arrLoopEnabled, a.loopEnabled, nullptr);
    vt.setProperty (VT::arrLoopStart, a.loopStart, nullptr);
    vt.setProperty (VT::arrLoopEnd, a.loopEnd, nullptr);
    vt.setProperty (VT::arrSnap, a.snap, nullptr);
    vt.setProperty (VT::arrSongEnd, a.songEnd, nullptr);
    vt.setProperty (VT::arrNextId, static_cast<int64_t> (a.nextId), nullptr);
    if (a.beatsPerBar != 4)
        vt.setProperty (VT::arrBeatsPerBar, a.beatsPerBar, nullptr);
    if (a.beatUnit != 4)
        vt.setProperty (VT::arrBeatUnit, a.beatUnit, nullptr);
    if (a.tempoLaneShown)
        vt.setProperty (VT::arrTempoLaneShown, true, nullptr);
    if (a.meterRowShown)
        vt.setProperty (VT::arrMeterRowShown, true, nullptr);

    for (const auto& p : a.tempoPoints)
    {
        juce::ValueTree pointVt { VT::ArrTempoPoint };
        pointVt.setProperty (VT::arrId, static_cast<int64_t> (p.id), nullptr);
        pointVt.setProperty (VT::arrStart, p.start, nullptr);
        pointVt.setProperty (VT::arrBpm, p.bpm, nullptr);
        if (p.ramp)
            pointVt.setProperty (VT::arrRamp, true, nullptr);
        vt.appendChild (pointVt, nullptr);
    }

    for (const auto& m : a.meters)
    {
        juce::ValueTree meterVt { VT::ArrMeter };
        meterVt.setProperty (VT::arrId, static_cast<int64_t> (m.id), nullptr);
        meterVt.setProperty (VT::arrBar, m.bar, nullptr);
        meterVt.setProperty (VT::arrNumerator, m.numerator, nullptr);
        if (m.denominator != 4)
            meterVt.setProperty (VT::arrDenominator, m.denominator, nullptr);
        vt.appendChild (meterVt, nullptr);
    }

    for (const auto& m : a.markers)
    {
        juce::ValueTree markerVt { VT::ArrMarker };
        markerVt.setProperty (VT::arrId, static_cast<int64_t> (m.id), nullptr);
        markerVt.setProperty (VT::arrName, m.name, nullptr);
        markerVt.setProperty (VT::arrColour, m.colour, nullptr);
        markerVt.setProperty (VT::arrStart, m.start, nullptr);
        vt.appendChild (markerVt, nullptr);
    }

    for (const auto& lane : a.lanes)
    {
        juce::ValueTree laneVt { VT::ArrLane };
        laneVt.setProperty (VT::arrNodeId, static_cast<int64_t> (lane.nodeId), nullptr);
        if (lane.kind != 0)
        {
            laneVt.setProperty (VT::arrLaneKind, lane.kind, nullptr);
            laneVt.setProperty (VT::arrParamId, static_cast<int64_t> (lane.paramId), nullptr);
        }
        if (lane.height != 0)
            laneVt.setProperty (VT::arrLaneHeight, lane.height, nullptr);
        if (lane.collapsed)
            laneVt.setProperty (VT::arrLaneCollapsed, true, nullptr);
        laneVt.setProperty (VT::arrLaneColour, lane.colour, nullptr);

        for (const auto& c : lane.clips)
        {
            juce::ValueTree clipVt { VT::ArrClip };
            clipVt.setProperty (VT::arrId, static_cast<int64_t> (c.id), nullptr);
            clipVt.setProperty (VT::arrName, c.name, nullptr);
            clipVt.setProperty (VT::arrColour, c.colour, nullptr);
            clipVt.setProperty (VT::arrStart, c.start, nullptr);
            clipVt.setProperty (VT::arrLength, c.length, nullptr);
            clipVt.setProperty (VT::arrKind, c.kind, nullptr);
            clipVt.setProperty (VT::arrPort, static_cast<int> (c.port), nullptr);
            for (const auto& point : c.points)
            {
                juce::ValueTree pointVt { VT::ArrPoint };
                pointVt.setProperty (VT::arrOffset, point.offset, nullptr);
                pointVt.setProperty (VT::arrValue, point.value, nullptr);
                pointVt.setProperty (VT::arrTension, point.tension, nullptr);
                clipVt.appendChild (pointVt, nullptr);
            }
            laneVt.appendChild (clipVt, nullptr);
        }

        vt.appendChild (laneVt, nullptr);
    }

    tree.appendChild (vt, &undoManager);
}

ProjectState::PersistedArrangement ProjectState::getArrangement() const
{
    PersistedArrangement a;
    const auto vt = tree.getChildWithName (VT::Arrangement);
    if (! vt.isValid())
        return a;

    a.loopEnabled = static_cast<bool> (vt.getProperty (VT::arrLoopEnabled, false));
    a.loopStart = static_cast<double> (vt.getProperty (VT::arrLoopStart, 0.0));
    a.loopEnd = static_cast<double> (vt.getProperty (VT::arrLoopEnd, 0.0));
    a.snap = static_cast<int> (vt.getProperty (VT::arrSnap, 0));
    a.songEnd = static_cast<double> (vt.getProperty (VT::arrSongEnd, 0.0));
    a.nextId = static_cast<uint32_t> (static_cast<int64_t> (vt.getProperty (VT::arrNextId, 1)));
    a.beatsPerBar = static_cast<int> (vt.getProperty (VT::arrBeatsPerBar, 4));
    a.beatUnit = static_cast<int> (vt.getProperty (VT::arrBeatUnit, 4));
    a.tempoLaneShown = static_cast<bool> (vt.getProperty (VT::arrTempoLaneShown, false));
    a.meterRowShown = static_cast<bool> (vt.getProperty (VT::arrMeterRowShown, false));

    for (const auto& child : vt)
    {
        if (child.getType() == VT::ArrTempoPoint)
        {
            PersistedArrangement::TempoPoint p;
            p.id = static_cast<uint32_t> (static_cast<int64_t> (child.getProperty (VT::arrId, 0)));
            p.start = static_cast<double> (child.getProperty (VT::arrStart, 0.0));
            p.bpm = static_cast<double> (child.getProperty (VT::arrBpm, 120.0));
            p.ramp = static_cast<bool> (child.getProperty (VT::arrRamp, false));
            a.tempoPoints.push_back (p);
        }
        else if (child.getType() == VT::ArrMeter)
        {
            PersistedArrangement::Meter m;
            m.id = static_cast<uint32_t> (static_cast<int64_t> (child.getProperty (VT::arrId, 0)));
            m.bar = static_cast<int> (child.getProperty (VT::arrBar, 1));
            m.numerator = static_cast<int> (child.getProperty (VT::arrNumerator, 4));
            m.denominator = static_cast<int> (child.getProperty (VT::arrDenominator, 4));
            a.meters.push_back (m);
        }
        else if (child.getType() == VT::ArrMarker)
        {
            PersistedArrangement::Marker m;
            m.id = static_cast<uint32_t> (static_cast<int64_t> (child.getProperty (VT::arrId, 0)));
            m.name = child.getProperty (VT::arrName).toString();
            m.colour = arrangementColourFromVar (child.getProperty (VT::arrColour), ArrangementMarker{}.colour);
            m.start = static_cast<double> (child.getProperty (VT::arrStart, 0.0));
            a.markers.push_back (std::move (m));
        }
        else if (child.getType() == VT::ArrLane)
        {
            PersistedArrangement::Lane lane;
            lane.nodeId = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::arrNodeId, 0)));
            lane.kind = static_cast<int> (child.getProperty (VT::arrLaneKind, 0));
            lane.paramId = static_cast<uint32_t> (static_cast<int64_t> (child.getProperty (VT::arrParamId, 0)));
            lane.height = static_cast<int> (child.getProperty (VT::arrLaneHeight, 0));
            lane.collapsed = static_cast<bool> (child.getProperty (VT::arrLaneCollapsed, false));
            for (const auto& clipVt : child)
            {
                if (clipVt.getType() != VT::ArrClip)
                    continue;

                PersistedArrangement::Clip c;
                c.id = static_cast<uint32_t> (static_cast<int64_t> (clipVt.getProperty (VT::arrId, 0)));
                c.name = clipVt.getProperty (VT::arrName).toString();
                c.colour = arrangementColourFromVar (clipVt.getProperty (VT::arrColour), ArrangementClip{}.colour);
                c.start = static_cast<double> (clipVt.getProperty (VT::arrStart, 0.0));
                c.length = static_cast<double> (clipVt.getProperty (VT::arrLength, 0.0));
                c.kind = static_cast<int> (clipVt.getProperty (VT::arrKind, 2));
                c.port = static_cast<uint32_t> (static_cast<int> (clipVt.getProperty (VT::arrPort, 0)));
                for (const auto& pointVt : clipVt)
                    if (pointVt.getType() == VT::ArrPoint)
                        c.points.push_back ({ static_cast<double> (pointVt.getProperty (VT::arrOffset, 0.0)),
                                              static_cast<double> (pointVt.getProperty (VT::arrValue, 0.5)),
                                              static_cast<double> (pointVt.getProperty (VT::arrTension, 0.0)) });
                lane.clips.push_back (std::move (c));
            }
            // An old lane takes its first clip's color.
            const juce::String fallbackColour = lane.clips.empty() ? ArrangementLane{}.colour : lane.clips.front().colour;
            lane.colour = arrangementColourFromVar (child.getProperty (VT::arrLaneColour), fallbackColour);
            a.lanes.push_back (std::move (lane));
        }
    }

    return a;
}

void ProjectState::setNodePosition (NodeId nodeId, juce::Point<float> position)
{
    beginStep();
    setNodePositionNoTransaction (nodeId, position);
}

void ProjectState::setNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;
    child.setProperty (VT::x, static_cast<double> (position.x), &undoManager);
    child.setProperty (VT::y, static_cast<double> (position.y), &undoManager);
}

void ProjectState::setNodeAudioThreadOnly (NodeId nodeId, bool audioThreadOnly)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    // Absent means off, the same convention as inOverview below.
    if (audioThreadOnly)
        it->second.setProperty (VT::audioThreadOnly, true, &undoManager);
    else
        it->second.removeProperty (VT::audioThreadOnly, &undoManager);
}

void ProjectState::setNodeFreezeNoTransaction (const NodeDescriptor& d)
{
    const auto it = nodeIndex.find (d.id);
    if (it == nodeIndex.end())
        return;

    auto& vt = it->second;
    const bool target = d.frozenBy != invalidNodeId && d.freezeLengthBeats > 0.0;

    if (d.frozenBy != invalidNodeId)
        vt.setProperty (VT::frozenBy, static_cast<int64_t> (d.frozenBy), &undoManager);
    else
        vt.removeProperty (VT::frozenBy, &undoManager);

    if (target)
    {
        vt.setProperty (VT::freezeFile, d.freezeFile, &undoManager);
        vt.setProperty (VT::freezeStartBeats, d.freezeStartBeats, &undoManager);
        vt.setProperty (VT::freezeLengthBeats, d.freezeLengthBeats, &undoManager);
        vt.setProperty (VT::freezeStartBar, d.freezeStartBar, &undoManager);
        vt.setProperty (VT::freezeBars, d.freezeBars, &undoManager);
    }
    else
    {
        for (const auto& id : { VT::freezeFile, VT::freezeStartBeats, VT::freezeLengthBeats, VT::freezeStartBar, VT::freezeBars })
            vt.removeProperty (id, &undoManager);
    }
}

void ProjectState::setNodeInOverview (NodeId nodeId, bool inOverview)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    // Absent means default, so remove instead of writing false.
    if (! inOverview)
    {
        it->second.removeProperty (VT::inOverview, &undoManager);
        it->second.removeProperty (VT::overviewX, &undoManager);
        it->second.removeProperty (VT::overviewY, &undoManager);
    }
    else
    {
        it->second.setProperty (VT::inOverview, true, &undoManager);
    }
}

void ProjectState::setOverviewNodePosition (NodeId nodeId, juce::Point<float> position)
{
    beginStep();
    setOverviewNodePositionNoTransaction (nodeId, position);
}

void ProjectState::setOverviewNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    auto child = it->second;
    child.setProperty (VT::overviewX, static_cast<double> (position.x), &undoManager);
    child.setProperty (VT::overviewY, static_cast<double> (position.y), &undoManager);
}

void ProjectState::setNodeParentGroup (NodeId nodeId, NodeId parentGroupId)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    if (parentGroupId == invalidNodeId)
        it->second.removeProperty (VT::parentGroupId, &undoManager);
    else
        it->second.setProperty (VT::parentGroupId, static_cast<int64_t> (parentGroupId), &undoManager);
}

void ProjectState::setGroupName (NodeId nodeId, juce::String name)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::groupName, name, &undoManager);
}

void ProjectState::setNodeColor (NodeId nodeId, juce::String color)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::nodeColor, color, &undoManager);
}

void ProjectState::setPianoInputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    if (identifier.isEmpty())
    {
        // The explicit "None" choice.
        it->second.removeProperty (VT::midiInputDeviceId, &undoManager);
        it->second.removeProperty (VT::midiInputDeviceName, &undoManager);
        return;
    }

    it->second.setProperty (VT::midiInputDeviceId, identifier, &undoManager);
    it->second.setProperty (VT::midiInputDeviceName, deviceName, &undoManager);
}

void ProjectState::setMidiOutputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    if (identifier.isEmpty())
    {
        it->second.removeProperty (VT::midiOutputDeviceId, &undoManager);
        it->second.removeProperty (VT::midiOutputDeviceName, &undoManager);
        return;
    }

    it->second.setProperty (VT::midiOutputDeviceId, identifier, &undoManager);
    it->second.setProperty (VT::midiOutputDeviceName, deviceName, &undoManager);
}

void ProjectState::setTunnelNoTransaction (NodeId nodeId, juce::String channel, const std::vector<PortDescriptor>& ports)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::tunnelChannel, channel, &undoManager);
    setNodePortsImpl (nodeId, ports, {});
}

void ProjectState::setNoteText (NodeId nodeId, juce::String text)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::noteText, text, &undoManager);
}

void ProjectState::setNoteStyle (NodeId nodeId, int fontSize, juce::String color)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::noteFontSize, fontSize, &undoManager);
    it->second.setProperty (VT::noteColor, color, &undoManager);
}

void ProjectState::setNoteSize (NodeId nodeId, float width, float height)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::noteWidth, static_cast<double> (width), &undoManager);
    it->second.setProperty (VT::noteHeight, static_cast<double> (height), &undoManager);
}

void ProjectState::setMeterSize (NodeId nodeId, float width, float height)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::meterWidth, static_cast<double> (width), &undoManager);
    it->second.setProperty (VT::meterHeight, static_cast<double> (height), &undoManager);
}

void ProjectState::setPianoRollSize (NodeId nodeId, float width, float height)
{
    beginStep();

    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::pianoRollWidth, static_cast<double> (width), &undoManager);
    it->second.setProperty (VT::pianoRollHeight, static_cast<double> (height), &undoManager);
}

void ProjectState::setPianoRollScroll (NodeId nodeId, float x, float y)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    it->second.setProperty (VT::pianoRollScrollX, static_cast<double> (x), nullptr);
    it->second.setProperty (VT::pianoRollScrollY, static_cast<double> (y), nullptr);
}

void ProjectState::setEditorView (NodeId nodeId, const juce::String& view)
{
    const auto it = nodeIndex.find (nodeId);
    if (it == nodeIndex.end())
        return;

    if (view.isEmpty())
        it->second.removeProperty (VT::editorView, nullptr);
    else
        it->second.setProperty (VT::editorView, view, nullptr);
}

void ProjectState::setArrangementLive (bool live)
{
    if (live)
        tree.setProperty (VT::arrangementLive, true, nullptr);
    else
        tree.removeProperty (VT::arrangementLive, nullptr);   // the default saves no trace
}

bool ProjectState::getArrangementLive() const
{
    return static_cast<bool> (tree.getProperty (VT::arrangementLive, false));
}

void ProjectState::resetToEmpty()
{
    clearTree();
    tree.removeProperty (VT::arrangementLive, nullptr);
    undoManager.clearUndoHistory();
}

void ProjectState::saveFrom (const GraphModel& model)
{
    clearTree();

    for (const auto& [id, desc] : model.getAllNodes())
        addNode (desc);

    for (const auto& [id, edge] : model.getAllEdges())
        connect (edge.id, edge.fromNode, edge.fromPort, edge.toNode, edge.toPort, edge.amount, edge.unipolar);

    // A snapshot is not undoable: drop the history just built.
    undoManager.clearUndoHistory();
}

static bool restoreEdgeFromVT (GraphModel& model, const juce::ValueTree& child, bool skipCycleCheck)
{
    const auto edgeId = static_cast<EdgeId> (static_cast<int64_t> (child.getProperty (VT::edgeId)));
    const auto from = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::fromNode)));
    const auto fromPort = static_cast<PortId> (static_cast<int> (child.getProperty (VT::fromPort)));
    const auto to = static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::toNode)));
    const auto toPort = static_cast<PortId> (static_cast<int> (child.getProperty (VT::toPort)));
    const auto amount = static_cast<float> (static_cast<double> (child.getProperty (VT::edgeAmount, 0.0)));
    const auto unipolar = static_cast<bool> (child.getProperty (VT::edgeUnipolar, false));
    return model.restoreEdge (edgeId, from, fromPort, to, toPort, amount, unipolar, skipCycleCheck);
}

void ProjectState::loadInto (GraphModel& model, const std::unordered_set<NodeId>& keepLiveNodeIds) const
{
    // One render plan for the whole load.
    const auto renderBatch = model.batchLiveGraphChanges();

    model.clear (keepLiveNodeIds);

    for (const auto& child : tree)
        if (child.getType() == VT::Node)
            model.addNode (nodeDescriptorFromVT (child));

    // Two passes: restoreEdge() needs both endpoints first.
    for (const auto& child : tree)
    {
        if (child.getType() != VT::Edge)
            continue;

        // One batch cycle check below, not one per edge.
        if (! restoreEdgeFromVT (model, child, /*skipCycleCheck=*/true))
            juce::Logger::writeToLog ("ProjectState::loadInto: failed to restore edge "
                                      + juce::String (static_cast<int64_t> (child.getProperty (VT::edgeId)))
                                      + " - continuing with the rest");
    }

    model.rejectIllegalCyclesAfterBatchRestore();
}

std::optional<NodeDescriptor> ProjectState::getNodeDescriptorFromTree (NodeId nodeId) const
{
    for (const auto& child : tree)
        if (child.getType() == VT::Node && static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id))) == nodeId)
            return nodeDescriptorFromVT (child);
    return std::nullopt;
}

bool ProjectState::restoreEdgeInto (GraphModel& model, EdgeId edgeId) const
{
    for (const auto& child : tree)
        if (child.getType() == VT::Edge
            && static_cast<EdgeId> (static_cast<int64_t> (child.getProperty (VT::edgeId))) == edgeId)
            return restoreEdgeFromVT (model, child, /*skipCycleCheck=*/false);
    return false;
}

std::optional<Edge> ProjectState::getEdgeFromTree (EdgeId edgeId) const
{
    const auto it = edgeIndex.find (edgeId);
    if (it == edgeIndex.end() || ! it->second.getParent().isValid())
        return std::nullopt;
    return edgeFromVT (it->second);
}

void ProjectState::beginStep (const juce::String& name)
{
    if (stepGroupDepth > 0 && stepGroupStarted)
        return;

    undoManager.beginNewTransaction (name);
    stepGroupStarted = stepGroupDepth > 0;
}

void ProjectState::endStepGroup()
{
    if (stepGroupDepth > 0 && --stepGroupDepth == 0)
        stepGroupStarted = false;
}

void ProjectState::undo()
{
    // Grouped edits after an undo need a fresh step.
    stepGroupStarted = false;
    undoManager.undo();
    rebuildIndices();
}

void ProjectState::redo()
{
    stepGroupStarted = false;
    undoManager.redo();
    rebuildIndices();
}

bool ProjectState::canUndo() const { return undoManager.canUndo(); }
bool ProjectState::canRedo() const { return undoManager.canRedo(); }

juce::String ProjectState::toXmlString() const
{
    return tree.toXmlString();
}

bool ProjectState::fromXmlString (const juce::String& xml)
{
    auto parsed = juce::ValueTree::fromXml (xml);

    if (! parsed.isValid() || parsed.getType() != VT::Root)
        return false;

    tree = parsed;

    // Old history points at the replaced tree. Undo would
    // silently edit it. The project would turn dirty.
    undoManager.clearUndoHistory();

    // Repairs old files with duplicate node ids. Those crashed.
    // Must run before rebuildIndices() and loadInto().
    if (const auto dropped = dropDuplicateNodeChildren(); dropped > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: dropped " + juce::String (dropped)
                                  + " stale duplicate <Node> child(ren) - keeping the last of each id");

    if (const auto added = addMissingMixerParams(); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Mixer param(s) missing from an older project");

    if (const auto moved = repairMixerPortCollisions (tree); moved > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: moved " + juce::String (moved)
                                  + " Mixer mod port(s) off an input's id");

    if (const auto converted = migrateLegacyParams (tree); converted > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: rewrote " + juce::String (converted)
                                  + " param(s) saved by an older version");

    if (const auto migrated = migrateRetiredSaturationNodes (tree); migrated > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: rewrote " + juce::String (migrated)
                                  + " old Saturation node(s) as the current Saturation");

    if (const auto added = addMissingCurveLfoParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Custom Curve param(s) missing from an older project");

    if (const auto added = addMissingAudioSwitchParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Audio Clips Fade param(s) missing from an older project");

    if (const auto added = addMissingMidiOutputParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " MIDI Output Offset param(s) missing from an older project");

    if (const auto added = addMissingPianoInputParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Piano Input Timing param(s) missing from an older project");

    if (const auto added = addMissingSamplerParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Sampler param(s) missing from an older project");

    if (const auto added = addMissingDrumSynthParams (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Drum Synth param(s) missing from an older project");

    if (const auto migrated = migrateMeterParams (tree); migrated > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: brought " + juce::String (migrated)
                                  + " Meter node(s) saved by an older version up to date");

    if (const auto dropped = dropDeadGroupMirrors (tree); dropped > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: dropped " + juce::String (dropped)
                                  + " Group param mirror(s) whose source no longer exists");

    if (const auto added = addMissingScaleFitParts (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Scale Fit param(s)/port(s) missing from an older project");

    if (const auto added = addMissingPianoRollParts (tree); added > 0)
        juce::Logger::writeToLog ("ProjectState::fromXmlString: added " + juce::String (added)
                                  + " Piano Roll MIDI In/Arm part(s) missing from an older project");

    rebuildIndices();
    return true;
}

namespace
{
    // Saved shape of the removed tanh Saturation.
    // Ports: 1 Audio In, 2 Audio Out, control from 3.
    // Run migrateLegacyParams first: Output Gain was linear.
    namespace retiredSaturation
    {
        constexpr uint32_t driveParamId = 1;        // linear, 1..20
        constexpr uint32_t mixParamId = 2;
        constexpr uint32_t outputGainParamId = 3;
        constexpr uint32_t oversampleParamId = 4;   // stepped, 4x IIR when on
        constexpr DecibelRange outputGainRange { -24.0f, 12.0f, false };
        constexpr PortId audioInPortId = 1;
        constexpr PortId audioOutPortId = 2;
    }

    // A param that moved from linear {0, oldMax} to dB.
    // The old range identifies an old save.
    struct LinearGainMigration
    {
        NodeKind kind;
        uint32_t paramId;
        float oldMax;
        DecibelRange newRange;
    };

    const LinearGainMigration* findLinearGainMigration (NodeKind kind, uint32_t paramId)
    {
        static const LinearGainMigration table[] = {
            { NodeKind::Gain,          1,                                       5.0f, GainProcessor::gainRange },
            { NodeKind::Sampler,       SamplerProcessor::gainParamId,           1.0f, SamplerProcessor::gainRange },
            { NodeKind::Oscillator,    OscillatorProcessor::gainParamId,        1.0f, OscillatorProcessor::gainRange },
            { NodeKind::Compressor,    CompressorProcessor::makeupGainParamId,  4.0f, CompressorProcessor::makeupGainRange },
            { NodeKind::RetiredSaturation, retiredSaturation::outputGainParamId, 2.0f, retiredSaturation::outputGainRange },
            { NodeKind::StereoUtility, StereoUtilityProcessor::trimGainParamId, 2.0f, StereoUtilityProcessor::trimGainRange },
            { NodeKind::Recorder,      RecorderProcessor::inputGainParamId,     4.0f, RecorderProcessor::inputGainRange },
        };

        for (const auto& m : table)
            if (m.kind == kind && m.paramId == paramId)
                return &m;
        return nullptr;
    }

    // Linear 0 lands on minDb.
    float linearGainToDb (float linear, DecibelRange range)
    {
        if (linear <= 0.0f)
            return range.minDb;
        return juce::jlimit (range.minDb, range.maxDb, juce::Decibels::gainToDecibels (linear, -200.0f));
    }

    // Old synced Rate index to beats, clamped to {0.25, 64}.
    float syncDivisionIndexToBeats (float index)
    {
        static constexpr float beatsPerDivision[10] = { 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f };
        const auto i = juce::jlimit (0, 9, static_cast<int> (std::round (index)));
        return juce::jlimit (0.25f, 64.0f, beatsPerDivision[i]);
    }

    // Old Resampler Length was a choice: Free, then 1 to 16 bars.
    float resamplerLengthIndexToBeats (float index)
    {
        static constexpr float beats[6] = { 0.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f };
        return beats[juce::jlimit (0, 5, static_cast<int> (std::round (index)))];
    }

    bool isLegacySyncDivision (NodeKind kind, int paramId)
    {
        return (kind == NodeKind::CurveLfo && paramId == static_cast<int> (CurveLfoProcessor::syncDivisionParamId))
            || (kind == NodeKind::NoiseModulator && paramId == static_cast<int> (NoiseModulatorProcessor::syncDivisionParamId));
    }

    using ParamKey = std::pair<int64_t, int>;

    ParamKey paramKeyOf (const juce::ValueTree& node, const juce::ValueTree& param)
    {
        return { static_cast<int64_t> (node.getProperty (VT::id)), static_cast<int> (param.getProperty (VT::paramId)) };
    }

    // Group knobs copy member params, so resync them.
    // Repeats for nested Groups. Returns how many changed.
    int resyncGroupMirrors (juce::ValueTree& root, std::set<ParamKey>& migrated)
    {
        int converted = 0;

        for (bool changed = ! migrated.empty(); changed;)
        {
            changed = false;

            for (auto node : root)
            {
                if (node.getType() != VT::Node)
                    continue;

                for (auto param : node)
                {
                    if (param.getType() != VT::Param || ! param.hasProperty (VT::paramGroupExposedFromNode))
                        continue;

                    const auto self = paramKeyOf (node, param);
                    const ParamKey source { static_cast<int64_t> (param.getProperty (VT::paramGroupExposedFromNode)),
                                            static_cast<int> (param.getProperty (VT::paramGroupExposedFromParam)) };
                    if (migrated.count (self) != 0 || migrated.count (source) == 0)
                        continue;

                    for (const auto& sourceNode : root)
                    {
                        if (sourceNode.getType() != VT::Node || static_cast<int64_t> (sourceNode.getProperty (VT::id)) != source.first)
                            continue;

                        for (const auto& sourceParam : sourceNode)
                        {
                            if (sourceParam.getType() != VT::Param || static_cast<int> (sourceParam.getProperty (VT::paramId)) != source.second)
                                continue;

                            for (const auto* prop : { &VT::paramName, &VT::paramDefault, &VT::paramReset, &VT::paramRangeStart, &VT::paramRangeEnd, &VT::paramStepped })
                                param.setProperty (*prop, sourceParam.getProperty (*prop), nullptr);
                        }
                    }

                    migrated.insert (self);
                    changed = true;
                    ++converted;
                }
            }
        }

        return converted;
    }
}

namespace
{
    // Ports and params renamed after release. Matched by old name.
    struct NameRename
    {
        NodeKind kind;
        bool port;
        uint32_t id;
        const char* oldName;
        const char* newName;
    };

    const NameRename* findNameRename (NodeKind kind, bool port, uint32_t id, const juce::String& name)
    {
        static const NameRename table[] = {
            { NodeKind::Compressor,     true, 2,                                   "Sidechain", "Sidechain In" },
            { NodeKind::Gate,           true, 2,                                   "Sidechain", "Sidechain In" },
            { NodeKind::Reverb,         true, ReverbProcessor::sidechainPortId,    "Sidechain", "Sidechain In" },
            { NodeKind::Saturation,     true, SaturationProcessor::keyInPortId,    "Key In",    "Sidechain In" },
            { NodeKind::Sequencer,      true, 2,                                   "Trigger",   "Trigger In" },
            { NodeKind::DrumPattern,    true, 2,                                   "Trigger",   "Trigger In" },
            { NodeKind::Oscillator,     true, OscillatorProcessor::envOutPortId,   "Env",       "Env Out" },
            { NodeKind::Oscillator,     true, OscillatorProcessor::gateOutPortId,  "Gate",      "Gate Out" },
            { NodeKind::NoiseModulator, true, NoiseModulatorProcessor::outBPortId, "Out B",     "Mod Out B" },
            { NodeKind::NoiseModulator, true, NoiseModulatorProcessor::retriggerPortId, "Retrigger", "Retrigger In" },
            { NodeKind::Lfo,            true, 2,                                   "Retrigger", "Retrigger In" },
            { NodeKind::CurveLfo,       true, 2,                                   "Retrigger", "Retrigger In" },
            { NodeKind::Envelope,       true, 2,                                   "Retrigger", "Retrigger In" },
            { NodeKind::Vocoder,        true, 2,                                   "Modulator", "Modulator In" },
            { NodeKind::Math,           true, MathProcessor::outPortId,            "Out",       "Mod Out" },
            { NodeKind::MidiClock,      true, MidiClockProcessor::resetPortId,     "Reset",     "Reset In" },
            { NodeKind::ScaleFit,       true, ScaleFitProcessor::keyInPortId,      "Key",       "Key In" },
            { NodeKind::ScaleFit,       true, ScaleFitProcessor::chordInPortId,    "Chord",     "Chord In" },
            { NodeKind::Sampler,        false, SamplerProcessor::gainParamId,      "Gain",      "Output Gain" },
            { NodeKind::Oscillator,     false, OscillatorProcessor::gainParamId,   "Gain",      "Output Gain" },
            { NodeKind::Granular,       false, GranularProcessor::gainParamId,     "Gain",      "Output Gain" },
            { NodeKind::DrumSynth,      false, drumsynth::levelParamId,            "Level",     "Output Gain" },
            { NodeKind::Looper,         false, LooperProcessor::levelParamId,      "Level",     "Output Gain" },
            { NodeKind::Resampler,      false, ResamplerPlaybackProcessor::playGainParamId, "Play Gain", "Output Gain" },
            { NodeKind::StereoUtility,  false, StereoUtilityProcessor::trimGainParamId, "Trim Gain", "Gain" },
        };
        for (const auto& r : table)
            if (r.kind == kind && r.port == port && r.id == id && name == r.oldName)
                return &r;
        return nullptr;
    }
}

int ProjectState::migrateLegacyParams (juce::ValueTree& root)
{
    int converted = 0;
    // Converted node and param pairs, plus resynced mirrors.
    std::set<ParamKey> migrated;

    for (auto node : root)
    {
        if (node.getType() != VT::Node)
            continue;

        const auto kind = static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind)));

        for (auto param : node)
        {
            const bool isPort = param.getType() == VT::Port;
            if (isPort || param.getType() == VT::Param)
            {
                const auto& idKey = isPort ? VT::portId : VT::paramId;
                const auto& nameKey = isPort ? VT::portName : VT::paramName;
                const auto id = static_cast<uint32_t> (static_cast<int> (param.getProperty (idKey)));
                if (const auto* r = findNameRename (kind, isPort, id, param.getProperty (nameKey).toString()))
                {
                    param.setProperty (nameKey, r->newName, nullptr);
                    if (! isPort)
                        migrated.insert (paramKeyOf (node, param));
                    ++converted;
                }
            }

            if (param.getType() != VT::Param)
                continue;

            const auto paramId = static_cast<int> (param.getProperty (VT::paramId));

            // Load-time repairs pass nullptr: never undoable.
            if (isLegacySyncDivision (kind, paramId) && static_cast<bool> (param.getProperty (VT::paramStepped, false)))
            {
                const auto index = static_cast<float> (static_cast<double> (param.getProperty (VT::paramDefault, 3.0)));
                const auto resetIndex = static_cast<float> (static_cast<double> (param.getProperty (VT::paramReset, index)));
                param.setProperty (VT::paramDefault, syncDivisionIndexToBeats (index), nullptr);
                param.setProperty (VT::paramReset, syncDivisionIndexToBeats (resetIndex), nullptr);
                param.setProperty (VT::paramRangeStart, 0.25f, nullptr);
                param.setProperty (VT::paramRangeEnd, 64.0f, nullptr);
                param.setProperty (VT::paramStepped, false, nullptr);
                migrated.insert (paramKeyOf (node, param));
                ++converted;
                continue;
            }

            if (kind == NodeKind::Resampler && paramId == static_cast<int> (ResamplerCaptureProcessor::lengthParamId)
                && static_cast<bool> (param.getProperty (VT::paramStepped, false)))
            {
                const auto index = static_cast<float> (static_cast<double> (param.getProperty (VT::paramDefault, 0.0)));
                const auto resetIndex = static_cast<float> (static_cast<double> (param.getProperty (VT::paramReset, index)));
                param.setProperty (VT::paramDefault, resamplerLengthIndexToBeats (index), nullptr);
                param.setProperty (VT::paramReset, resamplerLengthIndexToBeats (resetIndex), nullptr);
                param.setProperty (VT::paramRangeStart, 0.0f, nullptr);
                param.setProperty (VT::paramRangeEnd, (float) ResamplerCaptureProcessor::maxLengthBeats, nullptr);
                param.setProperty (VT::paramStepped, false, nullptr);
                migrated.insert (paramKeyOf (node, param));
                ++converted;
                continue;
            }

            if (kind == NodeKind::Delay && paramId == static_cast<int> (DelayProcessor::dryWetParamId)
                && param.getProperty (VT::paramName).toString() == "Dry/Wet")
            {
                param.setProperty (VT::paramName, "Mix", nullptr);
                migrated.insert (paramKeyOf (node, param));
                ++converted;
                continue;
            }

            const auto* m = findLinearGainMigration (kind, static_cast<uint32_t> (paramId));
            if (m == nullptr)
                continue;

            const auto start = static_cast<float> (static_cast<double> (param.getProperty (VT::paramRangeStart, 0.0)));
            const auto end = static_cast<float> (static_cast<double> (param.getProperty (VT::paramRangeEnd, 1.0)));
            if (start != 0.0f || end != m->oldMax)
                continue;

            const auto value = static_cast<float> (static_cast<double> (param.getProperty (VT::paramDefault, 0.0)));
            const auto reset = static_cast<float> (static_cast<double> (param.getProperty (VT::paramReset, value)));

            param.setProperty (VT::paramDefault, linearGainToDb (value, m->newRange), nullptr);
            param.setProperty (VT::paramReset, linearGainToDb (reset, m->newRange), nullptr);
            param.setProperty (VT::paramRangeStart, m->newRange.minDb, nullptr);
            param.setProperty (VT::paramRangeEnd, m->newRange.maxDb, nullptr);

            migrated.insert (paramKeyOf (node, param));
            ++converted;
        }
    }

    // Old Reverbs get missing params and ports appended.
    // Decay derives from Room Size, keeping the tail length.
    // v2 params take legacy values, so the sound is unchanged.
    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::Reverb)
            continue;

        std::unordered_set<uint32_t> ids;
        std::unordered_set<int> portIds;
        float roomSize = 0.5f;
        for (const auto& child : node)
        {
            if (child.getType() == VT::Port)
            {
                portIds.insert (static_cast<int> (child.getProperty (VT::portId)));
                continue;
            }
            if (child.getType() != VT::Param)
                continue;
            const auto id = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId)));
            ids.insert (id);
            if (id == ReverbProcessor::roomSizeParamId)
                roomSize = static_cast<float> (static_cast<double> (child.getProperty (VT::paramDefault, 0.5)));
        }

        for (auto p : ReverbProcessor::makeParams())
        {
            if (ids.count (p.id) != 0)
                continue;
            p.resetValue = p.defaultValue;
            if (p.id == ReverbProcessor::decayParamId)
                p.defaultValue = ReverbProcessor::legacyRoomSizeToDecaySeconds (roomSize);
            else
                p.defaultValue = ReverbProcessor::legacyParamValue (p.id, p.defaultValue);
            node.appendChild (paramDescriptorToVT (p), nullptr);
            ++converted;
        }

        // Appended after the old ports, keeping bus order.
        NodeDescriptor fresh;
        fresh.kind = NodeKind::Reverb;
        if (const auto build = nodeKindTraits (NodeKind::Reverb).buildDescriptor)
            build (fresh);
        for (const auto& port : fresh.ports)
        {
            if (portIds.count (static_cast<int> (port.id)) != 0)
                continue;
            node.appendChild (portDescriptorToVT (port), nullptr);
            ++converted;
        }
    }

    // Old Choruses get new params at legacy values.
    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::Chorus)
            continue;

        std::unordered_set<uint32_t> ids;
        for (const auto& child : node)
            if (child.getType() == VT::Param)
                ids.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))));

        for (auto p : ChorusProcessor::makeParams())
        {
            if (ids.count (p.id) != 0)
                continue;
            p.resetValue = p.defaultValue;
            p.defaultValue = ChorusProcessor::legacyParamValue (p.id, p.defaultValue);
            node.appendChild (paramDescriptorToVT (p), nullptr);
            ++converted;
        }
    }

    // Old Filters and EQs get Auto Gain, off.
    for (auto node : root)
    {
        if (node.getType() != VT::Node)
            continue;

        const auto kind = static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind)));
        if (kind != NodeKind::Filter && kind != NodeKind::ParametricEq)
            continue;

        const auto autoGain = kind == NodeKind::Filter ? FilterProcessor::makeAutoGainParam()
                                                       : ParametricEqProcessor::makeAutoGainParam();
        bool has = false;
        for (const auto& child : node)
            if (child.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))) == autoGain.id)
                has = true;

        if (has)
            continue;

        node.appendChild (paramDescriptorToVT (autoGain), nullptr);
        ++converted;
    }

    // Old Envelopes get Velocity at 0, ignoring velocity.
    NodeDescriptor freshEnvelope;
    freshEnvelope.kind = NodeKind::Envelope;
    nodeKindTraits (NodeKind::Envelope).buildDescriptor (freshEnvelope);
    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::Envelope)
            continue;

        bool has = false;
        for (const auto& child : node)
            if (child.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId)))
                       == EnvelopeProcessor::velocityParamId)
                has = true;
        if (has)
            continue;

        for (const auto& p : freshEnvelope.params)
            if (p.id == EnvelopeProcessor::velocityParamId)
            {
                node.appendChild (paramDescriptorToVT (p), nullptr);
                ++converted;
            }
    }

    return converted + resyncGroupMirrors (root, migrated);
}

int ProjectState::migrateRetiredSaturationNodes (juce::ValueTree& root)
{
    namespace R = retiredSaturation;
    using S = SaturationProcessor;

    // Old id -> new id, per migrated node.
    struct Remap
    {
        std::unordered_map<uint32_t, uint32_t> params;
        std::unordered_map<PortId, PortId> ports;
    };
    std::unordered_map<int64_t, Remap> remaps;

    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        const auto old = root.getChild (i);
        if (old.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (old.getProperty (VT::kind))) != NodeKind::RetiredSaturation)
            continue;

        const auto oldDesc = nodeDescriptorFromVT (old);

        // A fresh Saturation carrying the old node's identity.
        NodeDescriptor d;
        d.kind = NodeKind::Saturation;
        nodeKindTraits (d.kind).buildDescriptor (d);
        for (auto& p : d.params)
            p.resetValue = p.defaultValue;
        applyDerivedParamFlags (d);

        d.id = oldDesc.id;
        d.canvasPosition = oldDesc.canvasPosition;
        d.parentGroupId = oldDesc.parentGroupId;
        d.name = oldDesc.name;
        d.nodeColor = oldDesc.nodeColor;
        d.editorView = oldDesc.editorView;
        d.inOverview = oldDesc.inOverview;
        d.overviewPosition = oldDesc.overviewPosition;

        auto& remap = remaps[static_cast<int64_t> (d.id)];
        remap.params = { { R::driveParamId, S::driveParamId },
                         { R::mixParamId, S::mixParamId },
                         { R::outputGainParamId, S::outputGainParamId },
                         { R::oversampleParamId, S::oversamplingParamId } };
        remap.ports = { { R::audioInPortId, S::audioInPortId },
                        { R::audioOutPortId, S::audioOutPortId } };

        float drive = 1.0f, mix = 1.0f, outputDb = 0.0f;
        bool oversample = false;
        for (const auto& p : oldDesc.params)
        {
            if (p.id == R::driveParamId)            drive = p.defaultValue;
            else if (p.id == R::mixParamId)         mix = p.defaultValue;
            else if (p.id == R::outputGainParamId)  outputDb = p.defaultValue;
            else if (p.id == R::oversampleParamId)  oversample = p.defaultValue >= 0.5f;
        }

        // Soft at this Shape is close to tanh.
        // Output Gain takes over the old tanh(drive) normalization.
        constexpr float tanhLikeShape = 0.21f;
        const float driveDb = juce::jlimit (0.0f, 48.0f, juce::Decibels::gainToDecibels (juce::jmax (1.0f, drive)));
        const float shapedPeak = S::shape (S::Mode::Soft, juce::Decibels::decibelsToGain (driveDb), tanhLikeShape, nullptr);
        const float makeupDb = -juce::Decibels::gainToDecibels (shapedPeak);

        const auto findParam = [&d] (uint32_t id) -> ParamDescriptor*
        {
            for (auto& p : d.params)
                if (p.id == id)
                    return &p;
            return nullptr;
        };
        const auto setValue = [&] (uint32_t id, float value)
        {
            if (auto* p = findParam (id))
                p->defaultValue = juce::jlimit (p->range.getStart(), p->range.getEnd(), value);
        };
        setValue (S::modeAParamId, static_cast<float> (S::Mode::Soft));
        setValue (S::modeBParamId, static_cast<float> (S::Mode::Soft));
        setValue (S::shapeAParamId, tanhLikeShape);
        setValue (S::shapeBParamId, tanhLikeShape);
        setValue (S::driveParamId, driveDb);
        setValue (S::mixParamId, mix);
        setValue (S::outputGainParamId, outputDb + makeupDb);
        setValue (S::autoGainParamId, 0.0f);
        setValue (S::oversamplingParamId, oversample ? 2.0f : 0.0f);   // 4x, IIR

        // A modulated param gets a port past fixed ones.
        PortId nextPortId = 0;
        for (const auto& port : d.ports)
            nextPortId = juce::jmax (nextPortId, port.id);

        for (const auto& oldParam : oldDesc.params)
        {
            const auto it = remap.params.find (oldParam.id);
            auto* p = it != remap.params.end() ? findParam (it->second) : nullptr;
            if (p == nullptr)
                continue;

            p->exposed = oldParam.exposed;
            p->exposedToGroup = oldParam.exposedToGroup;

            if (oldParam.mappedControlPort.has_value())
            {
                const PortDescriptor port { ++nextPortId, p->name + " Mod", PortKind::Control, PortDirection::In, 0 };
                d.ports.push_back (port);
                p->mappedControlPort = port.id;
                remap.ports[*oldParam.mappedControlPort] = port.id;
            }
        }

        root.removeChild (i, nullptr);
        root.addChild (nodeDescriptorToVT (d), i, nullptr);
    }

    if (remaps.empty())
        return 0;

    const auto remapPort = [&remaps] (juce::ValueTree& vt, const juce::Identifier& nodeProp, const juce::Identifier& portProp)
    {
        const auto it = remaps.find (static_cast<int64_t> (vt.getProperty (nodeProp)));
        if (it == remaps.end())
            return;
        const auto port = it->second.ports.find (static_cast<PortId> (static_cast<int> (vt.getProperty (portProp))));
        if (port != it->second.ports.end())
            vt.setProperty (portProp, static_cast<int> (port->second), nullptr);
    };
    const auto remapParam = [&remaps] (juce::ValueTree& vt, int64_t nodeId, const juce::Identifier& paramProp)
    {
        const auto it = remaps.find (nodeId);
        if (it == remaps.end() || ! vt.hasProperty (paramProp))
            return false;
        const auto param = it->second.params.find (static_cast<uint32_t> (static_cast<int64_t> (vt.getProperty (paramProp))));
        if (param == it->second.params.end())
            return false;
        // Keep the var type: int or int64 by owner.
        if (vt.getProperty (paramProp).isInt64())
            vt.setProperty (paramProp, static_cast<int64_t> (param->second), nullptr);
        else
            vt.setProperty (paramProp, static_cast<int> (param->second), nullptr);
        return true;
    };

    // Renumber every other reference to these ports and params.
    std::set<ParamKey> migrated;
    for (const auto& [nodeId, remap] : remaps)
        for (const auto& [oldId, newId] : remap.params)
            migrated.insert ({ nodeId, static_cast<int> (newId) });

    for (auto child : root)
    {
        if (child.getType() == VT::Edge)
        {
            remapPort (child, VT::fromNode, VT::fromPort);
            remapPort (child, VT::toNode, VT::toPort);
        }
        else if (child.getType() == VT::MidiMapping)
        {
            remapParam (child, static_cast<int64_t> (child.getProperty (VT::midiMappingTargetNode)), VT::midiMappingTargetParam);
            remapPort (child, VT::midiMappingTargetNode, VT::midiMappingTargetPort);
        }
        else if (child.getType() == VT::Arrangement)
        {
            for (auto lane : child)
            {
                if (lane.getType() != VT::ArrLane)
                    continue;
                const auto it = remaps.find (static_cast<int64_t> (lane.getProperty (VT::arrNodeId)));
                if (it == remaps.end())
                    continue;

                remapParam (lane, it->first, VT::arrParamId);

                for (auto clip : lane)
                {
                    if (clip.getType() != VT::ArrClip || ! clip.hasProperty (VT::arrPort))
                        continue;
                    const auto port = it->second.ports.find (static_cast<PortId> (static_cast<int> (clip.getProperty (VT::arrPort))));
                    if (port != it->second.ports.end())
                        clip.setProperty (VT::arrPort, static_cast<int> (port->second), nullptr);
                }
            }
        }
        else if (child.getType() == VT::Node)
        {
            for (auto param : child)
                if (param.getType() == VT::Param && param.hasProperty (VT::paramGroupExposedFromNode))
                    remapParam (param, static_cast<int64_t> (param.getProperty (VT::paramGroupExposedFromNode)),
                                VT::paramGroupExposedFromParam);
        }
    }

    resyncGroupMirrors (root, migrated);
    return static_cast<int> (remaps.size());
}

int ProjectState::addMissingMixerParams()
{
    int added = 0;

    for (auto node : tree)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::Mixer)
            continue;

        std::unordered_set<uint32_t> ids;
        for (const auto& child : node)
            if (child.getType() == VT::Param)
                ids.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))));

        // Level N marks input N as present.
        for (uint32_t n = 1; n <= (uint32_t) MixerProcessor::maxInputs; ++n)
        {
            if (ids.count (n) == 0 || ids.count (MixerProcessor::recordArmParamBase + n) != 0)
                continue;

            ParamDescriptor rec { MixerProcessor::recordArmParamBase + n, "Rec " + juce::String (n), 0.0f,
                                  { 0.0f, 1.0f }, false, std::nullopt, true };
            node.appendChild (paramDescriptorToVT (rec), nullptr);
            ++added;
        }

        if (ids.count (MixerProcessor::outputLevelParamId) == 0)
        {
            node.appendChild (paramDescriptorToVT (MixerProcessor::makeOutputLevelParam()), nullptr);
            ++added;
        }
    }

    return added;
}

int ProjectState::repairMixerPortCollisions (juce::ValueTree& root)
{
    const auto intOf = [] (const juce::ValueTree& vt, const juce::Identifier& id)
    { return static_cast<int> (vt.getProperty (id)); };
    const auto nodeIdOf = [] (const juce::ValueTree& vt, const juce::Identifier& id)
    { return static_cast<NodeId> (static_cast<int64_t> (vt.getProperty (id))); };

    std::unordered_map<NodeId, juce::ValueTree> nodes;
    for (auto child : root)
        if (child.getType() == VT::Node)
            nodes[nodeIdOf (child, VT::id)] = child;

    // Edges share one id, so the source port's kind decides.
    const auto sourceIsControl = [&] (const juce::ValueTree& edge)
    {
        const auto it = nodes.find (nodeIdOf (edge, VT::fromNode));
        if (it == nodes.end())
            return false;
        for (const auto& port : it->second)
            if (port.getType() == VT::Port && intOf (port, VT::portId) == intOf (edge, VT::fromPort)
                && intOf (port, VT::portDirection) == static_cast<int> (PortDirection::Out))
                return intOf (port, VT::portKind) == static_cast<int> (PortKind::Control);
        return false;
    };

    int moved = 0;
    for (auto& [mixerId, node] : nodes)
    {
        if (static_cast<NodeKind> (intOf (node, VT::kind)) != NodeKind::Mixer)
            continue;

        std::unordered_set<int> audioInIds;
        int nextPortId = 2 * MixerProcessor::maxInputs - 1;
        for (const auto& port : node)
        {
            if (port.getType() != VT::Port)
                continue;
            nextPortId = juce::jmax (nextPortId, intOf (port, VT::portId));
            if (intOf (port, VT::portKind) == static_cast<int> (PortKind::Audio)
                && intOf (port, VT::portDirection) == static_cast<int> (PortDirection::In))
                audioInIds.insert (intOf (port, VT::portId));
        }

        for (auto port : node)
        {
            const auto oldId = intOf (port, VT::portId);
            if (port.getType() != VT::Port || audioInIds.count (oldId) == 0
                || intOf (port, VT::portKind) != static_cast<int> (PortKind::Control)
                || intOf (port, VT::portDirection) != static_cast<int> (PortDirection::In))
                continue;

            const auto newId = ++nextPortId;
            port.setProperty (VT::portId, newId, nullptr);

            for (auto param : node)
                if (param.getType() == VT::Param && param.hasProperty (VT::paramMappedControlPort)
                    && intOf (param, VT::paramMappedControlPort) == oldId)
                    param.setProperty (VT::paramMappedControlPort, newId, nullptr);

            for (auto edge : root)
                if (edge.getType() == VT::Edge && nodeIdOf (edge, VT::toNode) == mixerId
                    && intOf (edge, VT::toPort) == oldId && sourceIsControl (edge))
                    edge.setProperty (VT::toPort, newId, nullptr);

            ++moved;
        }
    }

    return moved;
}

int ProjectState::addMissingCurveLfoParams (juce::ValueTree& root)
{
    int added = 0;
    const auto params = CurveLfoProcessor::makeAddedParams();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::CurveLfo)
            continue;

        std::unordered_set<uint32_t> ids;
        for (const auto& child : node)
            if (child.getType() == VT::Param)
                ids.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))));

        for (const auto& p : params)
        {
            if (ids.count (p.id) != 0)
                continue;
            node.appendChild (paramDescriptorToVT (p), nullptr);
            ++added;
        }
    }

    return added;
}

int ProjectState::addMissingAudioSwitchParams (juce::ValueTree& root)
{
    int added = 0;
    const auto fade = AudioSwitchProcessor::makeFadeParam();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::AudioSwitch)
            continue;

        bool hasFade = false;
        for (const auto& child : node)
            if (child.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))) == fade.id)
                hasFade = true;

        if (hasFade)
            continue;

        node.appendChild (paramDescriptorToVT (fade), nullptr);
        ++added;
    }

    return added;
}

int ProjectState::migrateMeterParams (juce::ValueTree& root)
{
    NodeDescriptor current;
    current.kind = NodeKind::Meter;
    nodeKindTraits (NodeKind::Meter).buildDescriptor (current);

    const auto paramIdOf = [] (const juce::ValueTree& child)
    { return static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))); };
    const auto valueOf = [] (const juce::ValueTree& child, const juce::Identifier& id)
    { return static_cast<float> (static_cast<double> (child.getProperty (id, 0.0))); };

    int changed = 0;
    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::Meter)
            continue;

        bool touched = false;
        juce::ValueTree viewParam;
        for (auto child : node)
            if (child.getType() == VT::Param && paramIdOf (child) == kMeterViewParamId)
                viewParam = child;

        // Old views: Level, Spectrum, Spectrogram, Loudness, Scope,
        // Correlation, Gonio. Spectrogram is now Sono, index 2.
        bool sonoFromOldView = false;
        if (viewParam.isValid() && valueOf (viewParam, VT::paramRangeEnd) >= 6.0f)
        {
            static constexpr int oldToNew[] = { 0, 1, 1, 2, 4, 3, 3 };
            const auto remap = [] (float v) { return (float) oldToNew[juce::jlimit (0, 6, juce::roundToInt (v))]; };
            const auto oldView = juce::roundToInt (valueOf (viewParam, VT::paramDefault));
            viewParam.setProperty (VT::paramDefault, (double) remap (valueOf (viewParam, VT::paramDefault)), nullptr);
            viewParam.setProperty (VT::paramReset, (double) remap (valueOf (viewParam, VT::paramReset)), nullptr);
            sonoFromOldView = oldView == 2;
            touched = true;
        }

        for (const auto& p : current.params)
        {
            juce::ValueTree saved;
            for (auto child : node)
                if (child.getType() == VT::Param && paramIdOf (child) == p.id)
                    saved = child;

            if (! saved.isValid())
            {
                node.appendChild (paramDescriptorToVT (p), nullptr);
                touched = true;
                continue;
            }

            const auto start = p.range.getStart();
            const auto end = p.range.getEnd();
            if (valueOf (saved, VT::paramRangeStart) != start || valueOf (saved, VT::paramRangeEnd) != end
                || static_cast<bool> (saved.getProperty (VT::paramStepped, false)) != p.stepped)
            {
                saved.setProperty (VT::paramRangeStart, (double) start, nullptr);
                saved.setProperty (VT::paramRangeEnd, (double) end, nullptr);
                saved.setProperty (VT::paramStepped, p.stepped, nullptr);
                saved.setProperty (VT::paramDefault, (double) juce::jlimit (start, end, valueOf (saved, VT::paramDefault)), nullptr);
                saved.setProperty (VT::paramReset, (double) juce::jlimit (start, end, valueOf (saved, VT::paramReset)), nullptr);
                touched = true;
            }
        }

        // After the range pass, which widened Shape to 0..2.
        if (sonoFromOldView)
            for (auto child : node)
                if (child.getType() == VT::Param && paramIdOf (child) == kMeterSpectrumShapeParamId)
                    child.setProperty (VT::paramDefault, 2.0, nullptr);

        if (touched)
            ++changed;
    }
    return changed;
}

int ProjectState::addMissingSamplerParams (juce::ValueTree& root)
{
    return addMissingParams (root, NodeKind::Sampler, SamplerProcessor::makeAddedParams());
}

int ProjectState::addMissingDrumSynthParams (juce::ValueTree& root)
{
    return addMissingParams (root, NodeKind::DrumSynth, DrumSynthProcessor::makeAddedParams());
}

int ProjectState::addMissingParams (juce::ValueTree& root, NodeKind kind, const std::vector<ParamDescriptor>& params)
{
    int added = 0;

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != kind)
            continue;

        std::unordered_set<uint32_t> ids;
        for (const auto& child : node)
            if (child.getType() == VT::Param)
                ids.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))));

        for (const auto& p : params)
        {
            if (ids.count (p.id) != 0)
                continue;
            node.appendChild (paramDescriptorToVT (p), nullptr);
            ++added;
        }
    }

    return added;
}

int ProjectState::addMissingMidiOutputParams (juce::ValueTree& root)
{
    int added = 0;
    const auto offset = MidiOutputProcessor::makeOffsetParam();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::MidiOutput)
            continue;

        bool hasOffset = false;
        for (const auto& child : node)
            if (child.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))) == offset.id)
                hasOffset = true;

        if (hasOffset)
            continue;

        node.appendChild (paramDescriptorToVT (offset), nullptr);
        ++added;
    }

    return added;
}

int ProjectState::addMissingPianoInputParams (juce::ValueTree& root)
{
    int added = 0;
    const auto timing = PianoInputProcessor::makeTimingParam();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::PianoInput)
            continue;

        bool hasTiming = false;
        for (const auto& child : node)
            if (child.getType() == VT::Param
                && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))) == timing.id)
                hasTiming = true;

        if (hasTiming)
            continue;

        node.appendChild (paramDescriptorToVT (timing), nullptr);
        ++added;
    }

    return added;
}

int ProjectState::dropDeadGroupMirrors (juce::ValueTree& root)
{
    int dropped = 0;

    for (bool changed = true; changed;)
    {
        changed = false;

        std::unordered_map<NodeId, juce::ValueTree> nodes;
        for (auto child : root)
            if (child.getType() == VT::Node)
                nodes[static_cast<NodeId> (static_cast<int64_t> (child.getProperty (VT::id)))] = child;

        // Only a missing source counts as dead.
        const auto sourceResolves = [&nodes] (NodeId sourceId, uint32_t sourceParamId)
        {
            const auto it = nodes.find (sourceId);
            if (it == nodes.end())
                return false;

            for (const auto& p : it->second)
                if (p.getType() == VT::Param
                    && static_cast<uint32_t> (static_cast<int> (p.getProperty (VT::paramId))) == sourceParamId)
                    return true;
            return false;
        };

        for (auto& [groupId, group] : nodes)
        {
            for (int c = group.getNumChildren() - 1; c >= 0; --c)
            {
                auto param = group.getChild (c);
                if (param.getType() != VT::Param || ! param.hasProperty (VT::paramGroupExposedFromNode))
                    continue;

                const auto sourceId = static_cast<NodeId> (static_cast<int64_t> (param.getProperty (VT::paramGroupExposedFromNode)));
                const auto sourceParamId = static_cast<uint32_t> (static_cast<int> (param.getProperty (VT::paramGroupExposedFromParam)));
                if (sourceResolves (sourceId, sourceParamId))
                    continue;

                if (param.hasProperty (VT::paramMappedControlPort))
                {
                    const auto port = static_cast<PortId> (static_cast<int> (param.getProperty (VT::paramMappedControlPort)));
                    for (int p = group.getNumChildren() - 1; p >= 0; --p)
                        if (const auto portVt = group.getChild (p); portVt.getType() == VT::Port
                            && static_cast<PortId> (static_cast<int> (portVt.getProperty (VT::portId))) == port)
                            group.removeChild (p, nullptr);

                    for (int e = root.getNumChildren() - 1; e >= 0; --e)
                        if (const auto edge = root.getChild (e); edge.getType() == VT::Edge
                            && static_cast<NodeId> (static_cast<int64_t> (edge.getProperty (VT::toNode))) == groupId
                            && static_cast<PortId> (static_cast<int> (edge.getProperty (VT::toPort))) == port)
                            root.removeChild (e, nullptr);
                }

                group.removeChild (param, nullptr);
                c = juce::jmin (c, group.getNumChildren());
                ++dropped;
                changed = true;
            }
        }
    }

    return dropped;
}

int ProjectState::addMissingScaleFitParts (juce::ValueTree& root)
{
    int added = 0;
    const auto params = ScaleFitProcessor::makeSnapAndDegreeParams();
    const auto ports = ScaleFitProcessor::makeSideInputPorts();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::ScaleFit)
            continue;

        std::unordered_set<uint32_t> paramIds, portIds;
        for (const auto& child : node)
        {
            if (child.getType() == VT::Param)
                paramIds.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))));
            else if (child.getType() == VT::Port)
                portIds.insert (static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::portId))));
        }

        for (const auto& p : params)
        {
            if (paramIds.count (p.id) != 0)
                continue;
            node.appendChild (paramDescriptorToVT (p), nullptr);
            ++added;
        }

        for (const auto& port : ports)
        {
            if (portIds.count (port.id) != 0)
                continue;
            node.appendChild (portDescriptorToVT (port), nullptr);
            ++added;
        }
    }

    return added;
}

int ProjectState::addMissingPianoRollParts (juce::ValueTree& root)
{
    int added = 0;
    const auto arm = PianoRollProcessor::makeArmParam();
    const auto midiIn = PianoRollProcessor::makeMidiInPort();

    for (auto node : root)
    {
        if (node.getType() != VT::Node
            || static_cast<NodeKind> (static_cast<int> (node.getProperty (VT::kind))) != NodeKind::PianoRoll)
            continue;

        bool hasArm = false, hasIn = false;
        for (const auto& child : node)
        {
            if (child.getType() == VT::Param && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::paramId))) == arm.id)
                hasArm = true;
            else if (child.getType() == VT::Port && static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::portId))) == midiIn.id)
                hasIn = true;
        }

        if (! hasArm)
        {
            node.appendChild (paramDescriptorToVT (arm), nullptr);
            ++added;
        }
        if (! hasIn)
        {
            node.appendChild (portDescriptorToVT (midiIn), nullptr);
            ++added;
        }
    }

    return added;
}

} // namespace loom
