#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// M3 (§8): the device's output, backed by a real
// AudioProcessorGraph::AudioGraphIOProcessor(audioOutputNode), see
// NodeKindTraits::createProcessor. In the M2 palette alongside
// Gain/Pan/Mixer since M3's acceptance test needs a real, UI-wireable
// destination for audio to reach the device.
void buildOutput (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.params.push_back (makeMeterScaleParam());
    d.params.push_back (makeMeterBallisticsParam());
    d.params.push_back (makeMeterTargetParam());
}

// The device's output: a real AudioGraphIOProcessor(audioOutputNode).
std::unique_ptr<juce::AudioProcessor> createOutput (const NodeDescriptor&)
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
    return std::make_unique<IO> (IO::audioOutputNode);
}

// Still not in the palette: a bare hardware-input-device source
// node, distinct from NodeKind::Recorder (which taps a signal
// already flowing through the graph, not a hardware input device).
// The live-processor factory already supports Input at no extra
// cost, see NodeKindTraits::createProcessor.
void buildInput (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
}

std::unique_ptr<juce::AudioProcessor> createInput (const NodeDescriptor&)
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
    return std::make_unique<IO> (IO::audioInputNode);
}
} // namespace

const NodeKindTraits& outputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Output,
        .wireName = "output",
        .buildDescriptor = &buildOutput,
        .createProcessor = &createOutput,
    };
    return traits;
}

const NodeKindTraits& inputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Input,
        .wireName = "input",
        .buildDescriptor = &buildInput,
        .createProcessor = &createInput,
    };
    return traits;
}

} // namespace loom
