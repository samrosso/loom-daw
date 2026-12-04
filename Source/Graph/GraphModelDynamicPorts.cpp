// Nodes whose port count changes at runtime: Mixer inputs, Macro
// knobs, Math inputs, Button Macro buttons, Audio Loop tracks and MIDI
// Splitter outputs.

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

    // Ids are dense and positional here (input N is port id 2N-1, Level id
    // N, Mute id muteParamBase+N — see MixerProcessor.h's own comment), the
    // same "no gaps, ever" contract Macro's knobs use and MidiSwitch's
    // inputs deliberately don't — removeMixerInput below renumbers on any
    // removal specifically so this always-append id scheme stays valid,
    // unlike MidiSwitch's own lowest-free-id reuse (which that node needs
    // instead, since its ids are baked into a live per-input graph node - a
    // Mixer input has no such live node of its own, see MixerProcessor's
    // class comment on why its bus is always pre-allocated at max width).
    const int newIndex = inputCount + 1;
    const PortDescriptor newPort { (PortId) (2 * newIndex - 1), "Audio In " + juce::String (newIndex),
                                    PortKind::Audio, PortDirection::In, 2 };
    // dB fader pass: 0dB (unity) default, MixerProcessor::minLevelDb/
    // maxLevelDb range — matches ProjectController::buildDescriptor's
    // initial two inputs exactly, see MixerProcessor.h's own comment.
    ParamDescriptor newParam { (uint32_t) newIndex, "Level " + juce::String (newIndex),
                               0.0f, { MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb }, true };
    newParam.resetValue = newParam.defaultValue;   // see ParamDescriptor::resetValue's own comment
    // A grown input's "Level N" should feel identical to the initial two
    // inputs' own "Level 1"/"Level 2" (set via this same helper by
    // ProjectController::buildDescriptor) - not left defaulted false just
    // because this param is minted here instead.
    newParam.logarithmic = isLogarithmicParamName (newParam.name, newParam.range.getStart());

    // Mute buttons (ui/src/nodes/MixerNode.tsx) — grown in lockstep with
    // the Level param above, same id scheme ProjectController::
    // buildDescriptor's initial two inputs already use (MixerProcessor::
    // muteParamBase+N). `exposed = false`, unlike newParam above: Mute
    // isn't meant to show up as a generic auto-knob (DeviceNode.tsx's
    // `params.filter(p => p.exposed)` list) — MixerNode.tsx renders it
    // itself as a dedicated button instead.
    ParamDescriptor newMuteParam { MixerProcessor::muteParamBase + (uint32_t) newIndex,
                                   "Mute " + juce::String (newIndex), 0.0f, { 0.0f, 1.0f }, false };
    newMuteParam.stepped = true;

    // Record button, grown in lockstep the same way (MixerProcessor::
    // recordArmParamBase+N).
    ParamDescriptor newRecordParam { MixerProcessor::recordArmParamBase + (uint32_t) newIndex,
                                     "Rec " + juce::String (newIndex), 0.0f, { 0.0f, 1.0f }, false };
    newRecordParam.stepped = true;

    desc.ports.push_back (newPort);
    desc.params.push_back (newParam);
    desc.params.push_back (newMuteParam);
    desc.params.push_back (newRecordParam);

    // The live bus already has all maxInputs pairs — see MixerProcessor's
    // class comment — so growth here only needs to sync the new params'
    // defaults onto the already-live processor, not touch its bus.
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

    // Ordered list of the node's current audio input ports, in the SAME
    // array order MixerProcessor's live channel assignment and this node's
    // own Level/Mute param ids already implicitly depend on (see
    // audioChannelRangeForPort's cumulative-sum walk over desc.ports, and
    // MixerProcessor.h's own class comment: "channels 4/5, 6/7 ... in
    // port-array order"). `removedIndex` (0-based) is where in that order
    // the requested port sits.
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

    // Unlike MidiSwitch's own removal (ids are permanent, only display
    // names shift), a Mixer input's port id/Level id/Mute id AND its live
    // channel pair are all derived from cumulative ARRAY POSITION, not the
    // port's own id (audioChannelRangeForPort) - so removing anything but
    // the last input must renumber every survivor after it, or the
    // survivors would silently point at the wrong live channels the moment
    // their position in the array shifts down by one. Confirmed with the
    // user before implementing (the simpler "only the last input can be
    // removed" alternative was the other option on the table).
    //
    // Every currently-wired edge into ANY input on this node — audio edges
    // into "Audio In N" itself, and Control edges into that input's own
    // Level's modulation port ("Level N Mod", if the "mod" toggle is on for
    // it) — is unwired live first (their channel/route resolution is about
    // to become stale the instant the descriptor's port/param arrays are
    // rewritten below), then re-wired afterward at each survivor's NEW id.
    // The removed input's own edge(s) are simply dropped, not re-wired.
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

        // A Level param's own mod port isn't in oldInputs (PortKind::Control,
        // not Audio) - cross-referenced the same way republishModulationRoutes
        // does, by finding which param currently claims this edge's toPort
        // as its mappedControlPort, then mapping that param's id (1-based,
        // matching its own input's index+1 - see MixerProcessor.h) back to
        // an input index.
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

    // Rebuild ports/params from oldInputs with the removed index dropped -
    // everything after it shifts down by one position, minting fresh
    // sequential ids exactly like addMixerInput above does for a freshly
    // appended input (2*newIndex-1 for the port, newIndex for Level,
    // muteParamBase+newIndex for Mute). oldIndexToNewPortId lets the
    // edge-remap pass below translate each survivor's old (pre-removal)
    // index into its new port id without re-deriving this same arithmetic
    // twice.
    std::vector<PortDescriptor> newPorts;
    std::vector<ParamDescriptor> newParams;
    std::unordered_map<int, PortId> oldIndexToNewPortId;

    // Non-input ports/params (Audio Out, and any Level's own mod Control
    // port, handled separately below) pass through untouched here.
    for (const auto& p : desc.ports)
        if (! (p.kind == PortKind::Audio && p.direction == PortDirection::In))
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

        // Level/Mute themselves keep whatever the user last set (value,
        // mappedControlPort, exposedToGroup, ...) - only the id and the
        // display name shift, found by their OLD id since desc.params
        // hasn't been touched yet.
        for (const auto& p : desc.params)
        {
            if (p.id == oldLevelId)
            {
                ParamDescriptor renumbered = p;
                renumbered.id = (uint32_t) newIndex;
                renumbered.name = "Level " + juce::String (newIndex);
                newParams.push_back (renumbered);
            }
            else if (p.id == MixerProcessor::muteParamBase + oldLevelId)
            {
                ParamDescriptor renumbered = p;
                renumbered.id = MixerProcessor::muteParamBase + (uint32_t) newIndex;
                renumbered.name = "Mute " + juce::String (newIndex);
                newParams.push_back (renumbered);
            }
            else if (p.id == MixerProcessor::recordArmParamBase + oldLevelId)
            {
                ParamDescriptor renumbered = p;
                renumbered.id = MixerProcessor::recordArmParamBase + (uint32_t) newIndex;
                renumbered.name = "Rec " + juce::String (newIndex);
                newParams.push_back (renumbered);
            }
        }

        ++newIndex;
    }

    // A survivor's own Level mod port ("Level N Mod") isn't renumbered
    // above (it lives in desc.ports, found by matching mappedControlPort,
    // not by the Audio-In id scheme) - its id stays exactly as it was, only
    // the param.mappedControlPort field that references it moves onto the
    // renumbered Level param above (already carried over verbatim by
    // `renumbered = p` before the id/name overwrite). Nothing further to do
    // for it here.
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Control && p.direction == PortDirection::In)
            newPorts.push_back (p);

    desc.ports = std::move (newPorts);
    desc.params = std::move (newParams);

    // Re-point each surviving edge at its input's new port id (audio) or
    // leave its toPort untouched (a mod-Control edge always targets its own
    // fixed "Level N Mod" port, which never moved above), then re-wire it
    // live against the now-current descriptor - wireLiveConnection
    // re-resolves audioChannelRangeForPort fresh every call, so this alone
    // is what makes a survivor's live channel pair correct again.
    for (const auto& a : affected)
    {
        if (a.oldIndex == removedIndex)
            continue;   // the removed input's own edge - dropped, not re-wired

        auto edgeIt = edges.find (a.edgeId);
        if (edgeIt == edges.end())
            continue;

        if (! a.isControlEdge)
            edgeIt->second.toPort = oldIndexToNewPortId.at (a.oldIndex);

        wireLiveConnection (edgeIt->second);
    }

    // The removed input's own edge(s) (audio and/or a mod-Control edge)
    // never got re-wired above - drop them from the edge map entirely, same
    // "don't leave dangling metadata" precedent removeNode()/setNodePorts()
    // both already establish for an edge whose endpoint just vanished.
    for (const auto& a : affected)
        if (a.oldIndex == removedIndex)
            edges.erase (a.edgeId);

    // The live bus is always pre-allocated at max width (MixerProcessor's
    // own class comment) - nothing to release there - but every surviving
    // Level/Mute's value must be re-pushed at its NEW id so the live
    // processor's per-pair state (levels[]/storedLevel[]/muted[], all
    // indexed by param id - 1) lines up with the just-renumbered descriptor.
    // `newIndex - 1` (the renumbering loop's own final count, one fewer than
    // oldInputs.size() since exactly one input was just removed) is the new
    // input count - Level ids [1, count], Mute ids [muteParamBase+1,
    // muteParamBase+count].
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

            // The pair that dropped off the end keeps no stale record arm.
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

    // Knob N is port id N AND param id N (see MacroProcessor.h), so the
    // count of existing Control Out ports is the only thing that decides the
    // next index — no separate max-id scan needed the way maybeGrowMixerInput
    // does, since these ids are never sparse: removeMacroKnob renumbers.
    int knobCount = 0;
    for (const auto& p : desc.ports)
        if (p.kind == PortKind::Control && p.direction == PortDirection::Out)
            ++knobCount;

    if (knobCount >= MacroProcessor::maxKnobs)
        return std::nullopt;

    const int newIndex = knobCount + 1;
    const auto knobRange = controlSourceRange (NodeKind::Macro);
    // false = sumsWiderSources: irrelevant for a Control port (meaningful
    // only for PortKind::Audio + In - see its own comment), spelled out
    // explicitly since it now sits between `channels` and controlRangeMin/
    // Max in PortDescriptor's field order and this positional init sets
    // both of those.
    const PortDescriptor newPort { MacroProcessor::portIdForKnob (newIndex),
                                    "Macro " + juce::String (newIndex),
                                    PortKind::Control, PortDirection::Out, 0,
                                    false, knobRange.getStart(), knobRange.getEnd() };

    ParamDescriptor newParam { MacroProcessor::paramIdForKnob (newIndex),
                               "Macro " + juce::String (newIndex),
                               0.0f, knobRange, true };
    newParam.resetValue = newParam.defaultValue;   // see ParamDescriptor::resetValue's own comment

    desc.ports.push_back (newPort);
    desc.params.push_back (newParam);

    // Hand the new knob its own router-owned output cell and push its
    // initial value, same post-construction wiring addLiveNode does for
    // every knob a node is created/reloaded with.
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

    // The knob being removed may itself be a modulation TARGET (a mod-in
    // port minted by setControlTarget onto this knob's own param), not just
    // a source — that port is Control/In, so the Control-Out renumbering
    // loop below never recognises it as "belonging" to this knob. Found here
    // so it can be excluded from newPorts and its edge dropped below, same
    // cleanup setControlTarget's own disable path already does when a
    // target is turned off directly.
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

    // A removed knob mirrored on its parent Group takes the mirror with it.
    // ProjectController::removeMacroKnob un-exposes it first (it has to
    // persist the cascade), so this only catches a direct GraphModel caller.
    if (removedKnobExposedToGroup)
        (void) setGroupParamExposed (id, MacroProcessor::paramIdForKnob (knobIndex), false);

    // Knob ids are dense and positional (knob N == port/param id N), so
    // removing one in the middle renumbers everything above it rather than
    // leaving a hole — otherwise the next addMacroKnob (which derives its
    // index from the count) would collide with a surviving higher id. A
    // knob's user-given NAME travels with it through the renumber, so
    // removing "Macro 2" leaves a knob the user named "Cutoff" still called
    // "Cutoff" even though its id shifted.
    std::vector<PortDescriptor> newPorts;
    std::vector<ParamDescriptor> newParams;
    int nextIndex = 1;

    for (const auto& p : desc.ports)
    {
        if (p.kind != PortKind::Control || p.direction != PortDirection::Out)
        {
            // Drop the removed knob's own mod-in port along with it, rather
            // than letting it survive as an orphan with no backing param.
            // A surviving knob's mod-in port is untouched: unlike a
            // Control-Out port, it isn't id'd by knob index, so nothing
            // above renumbers it out from under its param.
            if (removedKnobModPort.has_value() && p.id == *removedKnobModPort)
                continue;

            newPorts.push_back (p);   // a Macro has no other ports today, but don't assume it never will
            continue;
        }

        const auto oldIndex = (int) p.id;
        if (oldIndex == knobIndex)
            continue;

        auto moved = p;
        moved.id = MacroProcessor::portIdForKnob (nextIndex);
        newPorts.push_back (moved);

        // The matching param rides along with its port, keeping the two ids
        // in lockstep (they're the same number by construction).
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

    // Capture the surviving knobs' live values BEFORE setNodePorts swaps the
    // port list — renumbering means knob K's value has to be re-pushed into
    // the live processor under its NEW id, or every knob above the removed
    // one would silently inherit its neighbour's value.
    std::vector<float> survivingValues;
    survivingValues.reserve (newParams.size());
    for (const auto& param : newParams)
        survivingValues.push_back (param.defaultValue);

    // Drop EVERY modulation edge out of this node, not just the removed
    // knob's own. setNodePorts's usual "orphaned port => drop the edge"
    // rule is not enough here and would be actively wrong: renumbering
    // means the surviving ids overlap the old ones (removing knob 1 of 2
    // renames knob 2 to knob 1), so an edge that pointed at the removed
    // knob still finds a port with that id in the new list and would
    // silently survive, now driving a DIFFERENT knob's target than the user
    // wired it to. Dropping them all is the honest option: a knob removal
    // is a deliberate, undoable structural edit, and a silently re-pointed
    // modulation cable is far harder to notice than a missing one.
    //
    // Also drops the one edge feeding removedKnobModPort, if any — that
    // port is being deleted above, so setNodePorts's orphaned-port rule
    // WOULD catch it on its own, but doing it here keeps every edge this
    // removal invalidates in one place rather than split across two
    // different cleanup mechanisms.
    std::vector<EdgeId> outgoing;
    for (const auto& [edgeId, edge] : edges)
    {
        if (edge.fromNode == id)
            outgoing.push_back (edgeId);
        else if (removedKnobModPort.has_value() && edge.toNode == id && edge.toPort == *removedKnobModPort)
            outgoing.push_back (edgeId);
    }

    for (const auto edgeId : outgoing)
        disconnect (edgeId);

    setNodePorts (id, newPorts, desc.pluginInputBuses);
    it->second.params = std::move (newParams);

    // Every knob above the removed one moved down one id, so a Group mirror
    // of one must follow it or it would drive its neighbour instead.
    if (const auto groupIt = descriptors.find (it->second.parentGroupId); groupIt != descriptors.end())
        for (auto& mirror : groupIt->second.params)
            if (mirror.groupExposedFromNode == id && mirror.groupExposedFromParam.has_value()
                && *mirror.groupExposedFromParam > MacroProcessor::paramIdForKnob (knobIndex))
                mirror.groupExposedFromParam = *mirror.groupExposedFromParam - 1;

    // Re-wire every surviving knob's output cell under its new id and
    // re-push its value — the cells are keyed by (node, port), so a
    // renumbered knob genuinely needs a different cell than it had before.
    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* macro = dynamic_cast<MacroProcessor*> (node->getProcessor()))
        {
            // Clear every slot first: the node just lost a knob, so the
            // highest slot must stop publishing rather than keep the stale
            // cell it was handed when it still existed.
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

    // A Control port just disappeared and others were renumbered, so any
    // route built against the old ids is stale — same republish every other
    // Control-affecting mutator in this class ends with.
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

    // Port and param names are kept in lockstep — see this method's own
    // doc comment in GraphModel.h.
    for (auto& param : desc.params)
    {
        if (param.id == paramId)
        {
            param.name = name;
            break;
        }
    }

    // A Group mirror is a copy of its source's name, and a Macro knob is the
    // one source whose name the user edits. Follow it up through every
    // Group that re-exposes it.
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

    // Tell the live processor first, so the audio thread stops reading the
    // input before its route disappears.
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

    // Lowest free id, same "ids are permanent for their own lifetime, reuse
    // the lowest currently-unused one" contract addMidiSwitchInput's own
    // doc comment establishes — see ButtonMacroButtonGrowth's own comment
    // in GraphModel.h for why (unlike a Macro knob) there's nothing dense
    // to keep tidy here.
    std::array<bool, ButtonMacroButtonProcessor::maxButtons + 1> used {};   // 1-based, [0] unused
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
        return std::nullopt;   // defensive only - the cap check above already guarantees a free id exists

    const ButtonMacroButton newButton { newId, "Button " + juce::String (newId) };
    desc.buttonMacroButtons.push_back (newButton);

    const auto controlRange = controlSourceRange (NodeKind::ButtonMacro);
    // false = sumsWiderSources - see the matching comment on
    // GraphModel::addMacroKnob's own Control port just above.
    const PortDescriptor controlPort { ButtonMacroButtonProcessor::controlOutPortId (newId), newButton.name,
                                        PortKind::Control, PortDirection::Out, 0,
                                        false, controlRange.getStart(), controlRange.getEnd() };
    // The Midi Out port gets its own distinct "(MIDI)"-suffixed name so a
    // generic edge/port list (e.g. a delete-connection tooltip) can tell a
    // button's two ports apart at a glance rather than showing the same
    // label twice — see renameButtonMacroButton's own matching comment.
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

    setNodePorts (id, newPorts, desc.pluginInputBuses);   // unwires/drops any edge on either removed port

    // The hidden per-button live node is its own separate graph node
    // (toButtonMacroButtonGraphNodeId), not touched by setNodePorts above —
    // same "would otherwise leak as an orphaned node" hazard
    // removeMidiSwitchInput's own cleanup already guards against.
    graph.removeNode (toButtonMacroButtonGraphNodeId (id, buttonId));

    // A Control Out port just disappeared, so any route built against it is
    // stale — same republish removeMacroKnob ends with.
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

    // Port and button names are kept in lockstep — see this method's own
    // doc comment in GraphModel.h. The Midi Out port keeps its own distinct
    // "(MIDI)"-suffixed name (see addButtonMacroButton's own port-naming
    // choice), mirrored here so both ports agree the button was renamed.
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
    applyFrozenSuspension (id);   // resumes unless frozen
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

    // Same suspend/release/mutate/prepare/rebuild/resume dance as
    // setPluginBusEnabled just above - see AudioLoopProcessor.h's own
    // "dynamic buses" DESIGN NOTE for why that's the right precedent to
    // reuse here even though this adds a bus rather than toggling one.
    audioLoop->suspendProcessing (true);
    audioLoop->releaseResources();
    const bool ok = audioLoop->addBus (false);
    if (ok)
    {
        audioLoop->addTrackSlot();
        audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
    }
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen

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

    // Ordered list of the node's current track output ports (id >= 100
    // distinguishes them from the fixed "Audio Out" master port at id 2) -
    // the same array order this node's own live bus index (trackIndex + 1,
    // bus 0 is always the master) and audioChannelRangeForPort both depend
    // on. `removedIndex` (0-based) is where the requested port sits.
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

    // Track ports are OUTPUTS - an edge off one has this node as fromNode,
    // not toNode, unlike removeMixerInput's own affected-edge scan (Mixer's
    // growable ports are inputs). Every edge off the removed track's port,
    // or off a SURVIVING track port that's about to be renumbered, is
    // unwired first (its channel resolution is about to become stale the
    // instant the descriptor's port array is rewritten below), then
    // re-wired afterward at each survivor's new id - same dance
    // removeMixerInput uses for its own affected edges.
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

    // Rebuild ports with the removed track dropped - everything after it
    // shifts down by one position, minting a fresh contiguous "Track N Out"
    // id/name exactly like addAudioLoopTrack does for a freshly appended
    // track. oldIndexToNewPortId lets the edge-remap pass below translate
    // each survivor's old (pre-removal) index into its new port id.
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

    // Track identity is array order (see AudioLoopTrackDescriptor's own
    // comment) - the clip-data array shifts in lockstep with the port
    // renumbering just above.
    desc.audioLoopTracks.erase (desc.audioLoopTracks.begin() + removedIndex);

    // Re-point each surviving edge at its track's new port id, then re-wire
    // it live (wireLiveConnection re-resolves audioChannelRangeForPort
    // fresh, so this alone makes a survivor's live channel pair correct
    // again). The removed track's own edge(s), if any, are simply dropped.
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

    // A JUCE bus carries no identity beyond its position - removeBus()
    // always drops the TRAILING bus regardless of which logical track was
    // conceptually removed (see AudioLoopProcessor.h's own "dynamic buses"
    // DESIGN NOTE), so the live bus-count shrink and the snapshot's own
    // removeTrackSlot(removedIndex) are two separate calls here, not one:
    // the bus mutation always targets the end, the snapshot mutation
    // targets the actual logical index that moved.
    audioLoop->suspendProcessing (true);
    audioLoop->releaseResources();
    audioLoop->removeTrackSlot (removedIndex);
    if (audioLoop->removeBus (false))
        audioLoop->prepareToPlay (audioLoop->getSampleRate(), audioLoop->getBlockSize());
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen

    return true;
}

namespace
{
// A MIDI Splitter's output ports in port-array order, which is output order.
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

    // The new output continues the split upward from the current last one:
    // an octave above its key, halfway from its velocity to the top. Its
    // channel is its own number.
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

    const auto renderBatch = batchLiveGraphChanges();   // one plan rebuild for every graph call below

    // Every output edge is unwired, not only the shifted ones: unwiring a
    // MIDI edge releases what it held at its receiver (MidiReleaseProcessor),
    // and the splitter forgets its note owners on a shrink, so every
    // downstream note must be released. Same unwire/renumber/rewire shape as
    // removeAudioLoopTrack.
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

    // The removed output's own params may carry a "mod" Control In port.
    // It goes with them, and so does any cable into it.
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

    // Rebuild ports and the per-output params, shifting every output after
    // the removed one down by one. Values, modulation ports and the rest
    // ride along; only ids and names move.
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

    // A shifted param's "mod" port is named after the param ("Out 3 Key
    // Mod"), so it follows the param's new name.
    for (const auto& param : newParams)
        if (param.mappedControlPort.has_value() && P::decodeOutputParam (param.id).has_value())
            for (auto& port : newPorts)
                if (port.id == *param.mappedControlPort && port.direction == PortDirection::In)
                    port.name = param.name + " Mod";

    const int newCount = newNumber - 1;
    desc.ports = std::move (newPorts);
    desc.params = std::move (newParams);

    // The trailing hidden node goes; port N still reads buffer N - 1.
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

} // namespace loom
