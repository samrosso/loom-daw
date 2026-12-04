#include "NodeKindTraits.h"
#include "ReverbProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Algorithmic reverb, see ReverbProcessor.h. Params come from
// ReverbProcessor::makeParams, in id order. Ports: Audio In and Audio Out
// keep ids 1 and 2 from v1; Sidechain (bus 1 in) and Wet Out (bus 1 out)
// come after them. GraphModel assigns channel ranges by walking each
// direction's ports in this order, so inputs and outputs each stay in bus
// order. ProjectState::migrateLegacyParams appends the two v2 ports to an
// older save.
void buildReverb (NodeDescriptor& d)
{
    using R = ReverbProcessor;
    d.ports.push_back ({ R::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ R::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ R::sidechainPortId, "Sidechain", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ R::wetOutPortId, "Wet Out", PortKind::Audio, PortDirection::Out, 2 });
    for (auto& p : R::makeParams())
        d.params.push_back (p);
}

// The name heuristic already catches Low Cut Freq and High Cut Freq. Decay
// spans two decades of seconds, so it sweeps logarithmically too, and so
// does Crossover. They are flagged here rather than through a "decay"
// keyword, which would also catch the ADSR Decay knobs whose ranges start
// at 0 ms.
void deriveReverbFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (p.id == ReverbProcessor::decayParamId || p.id == ReverbProcessor::crossoverParamId)
            p.logarithmic = true;
}

// The duck reduction rides the same live channel as the dynamics nodes'
// gain reduction.
void pollReverb (const NodePollContext& ctx)
{
    if (auto* reverb = dynamic_cast<ReverbProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.compressorGainReductionChanges.push_back ({ ctx.id, reverb->getCurrentGainReductionDb() });
}
} // namespace

const NodeKindTraits& reverbTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Reverb,
        .wireName = "reverb",
        .buildDescriptor = &buildReverb,
        .deriveParamFlags = &deriveReverbFlags,
        .createProcessor = &makeNodeProcessor<ReverbProcessor>,
        .pollState = &pollReverb,
    };
    return traits;
}

} // namespace loom
