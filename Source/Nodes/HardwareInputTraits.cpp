#include "NodeKindTraits.h"
#include "HardwareInputProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// The audio device's input, see HardwareInputProcessor.h. No inputs, one
// stereo Audio Out. Channel is stepped (one undo step per pick, never a
// modulation target); Gain is a modulatable dB trim.
void buildHardwareInput (NodeDescriptor& d)
{
    using P = HardwareInputProcessor;
    d.ports.push_back ({ P::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ P::channelParamId, "Channel", 0.0f, { 0.0f, (float) (P::numChannelChoices - 1) }, true,
                          std::nullopt, true });
    d.params.push_back ({ P::gainParamId, "Gain", 0.0f, { P::gainRange.minDb, P::gainRange.maxDb }, true });
}

void pollHardwareInput (const NodePollContext& ctx)
{
    if (auto* input = dynamic_cast<HardwareInputProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.hardwareInputStates.push_back ({ ctx.id, input->getPeakLevel(), input->getRmsLevel(),
                                                      input->hasSignalSource() });
}
} // namespace

const NodeKindTraits& hardwareInputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::HardwareInput,
        .wireName = "hardwareInput",
        .buildDescriptor = &buildHardwareInput,
        .createProcessor = &makeNodeProcessor<HardwareInputProcessor>,
        .pollState = &pollHardwareInput,
    };
    return traits;
}

} // namespace loom
