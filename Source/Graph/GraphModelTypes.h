#pragma once

// GraphModel's public value types, aliased inside the class.

#include "AutomationCurve.h"
#include "GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace loom
{

// What addMixerInput mints: port, Level and Mute.
struct MixerInputGrowth
{
    PortDescriptor port;
    ParamDescriptor levelParam;
    ParamDescriptor muteParam;
};

// New Macro knob: port and param, sharing one index.
struct MacroKnobGrowth
{
    PortDescriptor port;
    ParamDescriptor param;
};

// New Button Macro button: ports and descriptor entry.
struct ButtonMacroButtonGrowth
{
    ButtonMacroButton button;
    PortDescriptor controlPort;
    PortDescriptor midiPort;
};

// A MIDI Learn mapping's modulation route.
// GraphModel stays independent of Source/Midi.
// Stepped targets are skipped; those jump instead.
struct MidiModulationRoute
{
    // Mirrors MidiMappingId. 0 is never real.
    uint32_t mappingId = 0;
    NodeId targetNodeId = invalidNodeId;
    uint32_t targetParamId = 0;
    float amount = 0.0f;
    bool unipolar = false;
};

// One automated param, its curve and attachment.
// Cached and applied at every route republish.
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
