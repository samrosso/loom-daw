#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "EnvelopeFollowerProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
// Envelope follower, see EnvelopeFollowerProcessor.h. Audio In only, no
// Audio Out: the input is analysed, never passed through. Mod Out is
// unipolar [0, 1] like Envelope's (controlRange below).
void buildEnvelopeFollower (NodeDescriptor& d)
{
    using P = EnvelopeFollowerProcessor;
    const auto modRange = controlSourceRange (NodeKind::EnvelopeFollower);
    d.ports.push_back ({ P::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ P::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0,
                          false, modRange.getStart(), modRange.getEnd() });
    // A stepped 0..1 param, so DeviceNode draws it as a checkbox: off is
    // Peak, on is RMS.
    d.params.push_back ({ P::rmsParamId, "RMS", (float) P::Mode::Peak, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::gainParamId, "Gain", 0.0f, { P::minGainDb, P::maxGainDb }, true });
    d.params.push_back ({ P::attackParamId, "Attack", P::defaultAttackMs, { 0.0f, P::maxAttackMs }, true });
    d.params.push_back ({ P::releaseParamId, "Release", P::defaultReleaseMs, { P::minReleaseMs, P::maxReleaseMs }, true });
    d.params.push_back ({ P::floorParamId, "Floor", P::defaultFloorDb, { P::minFloorDb, P::maxFloorDb }, true });
    d.params.push_back (makeControlQualityParam());
}

// Same single-Control-Out-cell wiring as Lfo and Envelope.
void restoreEnvelopeFollower (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    using P = EnvelopeFollowerProcessor;
    if (auto* follower = dynamic_cast<P*> (&processor))
        if (const auto* port = findNodePort (d, P::modOutPortId, PortDirection::Out))
            follower->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
}

// Reading consumes the display hops since the previous poll, so this must
// stay the only reader.
void pollEnvelopeFollower (const NodePollContext& ctx)
{
    if (auto* follower = dynamic_cast<EnvelopeFollowerProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.envelopeFollowerChanges.push_back ({ ctx.id, follower->readDisplayState() });
}
} // namespace

const NodeKindTraits& envelopeFollowerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::EnvelopeFollower,
        .wireName = "envelopeFollower",
        .buildDescriptor = &buildEnvelopeFollower,
        .createProcessor = &makeNodeProcessor<EnvelopeFollowerProcessor>,
        .restoreLiveState = &restoreEnvelopeFollower,
        .pollState = &pollEnvelopeFollower,
        .controlRange = juce::Range<float> { 0.0f, 1.0f },
    };
    return traits;
}

} // namespace loom
