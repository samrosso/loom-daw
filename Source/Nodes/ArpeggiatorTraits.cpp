#include "NodeKindTraits.h"
#include "ArpeggiatorProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Stepped ranges follow the processor's enums.
// arpeggiatorShared.ts labels must match their order.
// Gate and Swing are continuous, so modulatable.
void buildArpeggiator (NodeDescriptor& d)
{
    using Arp = ArpeggiatorProcessor;
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ Arp::modeParamId, "Mode", 0.0f, { 0.0f, (float) Arp::numModes - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ Arp::rateParamId, "Rate", (float) Arp::defaultRate, { 0.0f, (float) Arp::numRates - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ Arp::feelParamId, "Feel", 0.0f, { 0.0f, (float) Arp::numFeels - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ Arp::octavesParamId, "Octaves", (float) Arp::minOctaves,
                           { (float) Arp::minOctaves, (float) Arp::maxOctaves }, true, std::nullopt, true });
    d.params.push_back ({ Arp::gateParamId, "Gate", Arp::defaultGate, { Arp::minGate, Arp::maxGate }, true });
    d.params.push_back ({ Arp::swingParamId, "Swing", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ Arp::latchParamId, "Latch", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
}

void pollArpeggiator (const NodePollContext& ctx)
{
    if (auto* arp = dynamic_cast<ArpeggiatorProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.arpeggiatorChanges.push_back ({ ctx.id, arp->getDisplayState() });
}
} // namespace

const NodeKindTraits& arpeggiatorTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Arpeggiator,
        .wireName = "arpeggiator",
        .buildDescriptor = &buildArpeggiator,
        .createProcessor = &makeNodeProcessor<ArpeggiatorProcessor>,
        .pollState = &pollArpeggiator,
    };
    return traits;
}

} // namespace loom
