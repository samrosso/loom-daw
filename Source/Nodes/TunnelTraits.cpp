#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "PassthroughProcessor.h"

namespace loom
{

namespace
{
// Starts as Audio. setTunnelKind retypes it.
void buildTunnelIn (NodeDescriptor& d)
{
    d.ports.push_back (tunnelPortDescriptor (d.kind, PortKind::Audio));
}

void writeTunnelInBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeTunnelBridgeState (d, obj);
}

// Starts as Audio. setTunnelKind retypes it.
void buildTunnelOut (NodeDescriptor& d)
{
    d.ports.push_back (tunnelPortDescriptor (d.kind, PortKind::Audio));
}

void writeTunnelOutBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeTunnelBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& tunnelInTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::TunnelIn,
        .wireName = "tunnelIn",
        .buildDescriptor = &buildTunnelIn,
        .createProcessor = &makeNodeProcessor<PassthroughProcessor>,
        .saveState = &saveTunnelState,
        .loadState = &loadTunnelState,
        .writeBridgeState = &writeTunnelInBridge,
    };
    return traits;
}

const NodeKindTraits& tunnelOutTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::TunnelOut,
        .wireName = "tunnelOut",
        .buildDescriptor = &buildTunnelOut,
        .createProcessor = &makeNodeProcessor<PassthroughProcessor>,
        .saveState = &saveTunnelState,
        .loadState = &loadTunnelState,
        .writeBridgeState = &writeTunnelOutBridge,
    };
    return traits;
}

} // namespace loom
