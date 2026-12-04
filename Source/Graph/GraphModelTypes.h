#pragma once

// Value types of GraphModel's public API, moved out of the class to keep
// GraphModel.h navigable. The class aliases each one, so GraphModel::X
// still names them.

#include "AutomationCurve.h"
#include "GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace loom
{

// M10 polish, extended for the per-input mute button: the three
// descriptor pieces GraphModel::addMixerInput mints together for one
// freshly-added Mixer input pair — a new input port, its Level knob,
// and its paired Mute button. Kept as one named struct rather than
// growing the old pair into an unlabeled triple, so the call site
// (ProjectController::addMixerInput) can mirror each piece into
// ProjectState by name rather than std::get<N>.
struct MixerInputGrowth
{
    PortDescriptor port;
    ParamDescriptor levelParam;
    ParamDescriptor muteParam;
};

// Macro node: the port + param a freshly-added knob mints together —
// one Control Out port and its own knob, sharing the same 1-based index
// as both their ids (see MacroProcessor.h). Kept as one named struct for
// the same reason MixerInputGrowth above is: the call site
// (ProjectController::addMacroKnob) mirrors each piece into ProjectState
// by name rather than std::get<N>.
struct MacroKnobGrowth
{
    PortDescriptor port;
    ParamDescriptor param;
};

// Button Macro node: the port pair + descriptor entry a freshly-added
// button mints together — see ButtonMacroButtonProcessor::
// controlOutPortId/midiOutPortId. Kept as one named struct for the same
// reason MacroKnobGrowth above is: the call site (ProjectController::
// addButtonMacroButton) mirrors each piece into ProjectState by name.
struct ButtonMacroButtonGrowth
{
    ButtonMacroButton button;
    PortDescriptor controlPort;
    PortDescriptor midiPort;
};

// M-MIDI.5: a MIDI Learn mapping's own contribution to the modulation
// snapshot — a plain, Midi-agnostic shape (GraphModel has no dependency
// on Source/Midi/, matching MidiMappingManager's own decoupling from
// Graph/ in the other direction; ProjectController is what translates a
// real MidiMapping into this on every capture/amount/unipolar edit, via
// GraphModel::setMidiModulationRoutes). Meaningful only for a route whose
// target resolves to a CONTINUOUS (non-stepped) param — republishModulationRoutes()
// silently skips one that doesn't, same "stepped can't be a modulation
// target" rule setControlTarget already enforces for real Control edges
// (a stepped/boolean-target mapping keeps M-MIDI.4's original jump-mode
// delivery entirely outside this system — see ProjectController::
// updateMidiMappingSourceValue's own comment).
struct MidiModulationRoute
{
    // Mirrors MidiMappingId (Source/Midi/MidiMappingManager.h) in shape
    // only, deliberately as a plain uint32_t rather than an #include of
    // that type — see this struct's own comment on why GraphModel stays
    // free of any Source/Midi/ dependency. 0 is never a real mapping id
    // (MidiMappingManager's own nextMappingId counter starts at 1).
    uint32_t mappingId = 0;
    NodeId targetNodeId = invalidNodeId;
    uint32_t targetParamId = 0;
    float amount = 0.0f;
    bool unipolar = false;
};

// Arrangement automation (the removed spec 2026-11-05-arrangement-automation-design (git history)): one automated param, its flattened curve and
// whether its lane is attached. ProjectController builds these from the
// arrangement on every arrangement edit, detach and reattach; the list
// is cached and folded into every republishModulationRoutes() call, the
// same "member state" contract setMidiModulationRoutes has. A stepped or
// unknown target is skipped there.
struct AutomationRouteSpec
{
    NodeId targetNodeId = invalidNodeId;
    uint32_t targetParamId = 0;
    bool attached = true;
    std::shared_ptr<const AutomationCurve> curve;
};

// GraphModel::getFreezeSource()'s result, see its comment.
struct FreezeSource
{
    juce::AudioProcessorGraph::NodeID graphId;
    int numChannels = 0;
};

} // namespace loom
