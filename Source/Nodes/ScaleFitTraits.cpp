#include "NodeKindTraits.h"
#include "MixerProcessor.h"
#include "ScaleFitProcessor.h"

namespace loom
{

namespace
{
// Labels in DeviceNode.tsx must match enum order.
// "Custom Notes" is hidden: ScaleFitNode.tsx edits it.
void buildScaleFit (NodeDescriptor& d)
{
    d.ports.push_back ({ ScaleFitProcessor::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ ScaleFitProcessor::midiOutPortId, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    for (const auto& port : ScaleFitProcessor::makeSideInputPorts())
        d.ports.push_back (port);
    d.params.push_back ({ ScaleFitProcessor::rootParamId, "Root", 0.0f,
                           { 0.0f, (float) ScaleFitProcessor::numRoots - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ScaleFitProcessor::scaleParamId, "Scale", 0.0f,
                           { 0.0f, (float) ScaleFitProcessor::numScales - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ScaleFitProcessor::customMaskParamId, "Custom Notes",
                           (float) ScaleFitProcessor::customMaskAllNotes,
                           { 0.0f, (float) ScaleFitProcessor::customMaskAllNotes }, false, std::nullopt, true });
    for (const auto& param : ScaleFitProcessor::makeSnapAndDegreeParams())
        d.params.push_back (param);
}
} // namespace

const NodeKindTraits& scaleFitTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::ScaleFit,
        .wireName = "scaleFit",
        .buildDescriptor = &buildScaleFit,
        .createProcessor = &makeNodeProcessor<ScaleFitProcessor>,
    };
    return traits;
}

} // namespace loom
