#include "NodeKindTraits.h"
#include "ReverbProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Port order is bus order. Audio In and Out keep ids.
// migrateLegacyParams adds v2 ports to old saves.
void buildReverb (NodeDescriptor& d)
{
    using R = ReverbProcessor;
    d.ports.push_back ({ R::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ R::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ R::sidechainPortId, "Sidechain In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ R::wetOutPortId, "Wet Out", PortKind::Audio, PortDirection::Out, 2 });
    for (auto& p : R::makeParams())
        d.params.push_back (p);
}

// Decay and Crossover are log. No "decay" keyword.
// That would catch ADSR Decay from 0 ms.
void deriveReverbFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (p.id == ReverbProcessor::decayParamId || p.id == ReverbProcessor::crossoverParamId)
            p.logarithmic = true;
}

// Shares the dynamics gain reduction channel.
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
