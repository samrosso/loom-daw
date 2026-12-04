#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// The device output. See NodeKindTraits::createProcessor.
void buildOutput (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.params.push_back (makeMeterScaleParam());
    d.params.push_back (makeMeterBallisticsParam());
    d.params.push_back (makeMeterTargetParam());
}

// A real AudioGraphIOProcessor(audioOutputNode).
std::unique_ptr<juce::AudioProcessor> createOutput (const NodeDescriptor&)
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
    return std::make_unique<IO> (IO::audioOutputNode);
}

// Hardware input source, not in the palette.
// Recorder instead taps a signal inside the graph.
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
