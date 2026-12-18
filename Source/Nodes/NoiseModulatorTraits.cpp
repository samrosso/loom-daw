#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "NoiseModulatorProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
using Noise = NoiseModulatorProcessor;

ParamDescriptor steppedParam (uint32_t id, const juce::String& name, float value, juce::Range<float> range)
{
    return { id, name, value, range, true, std::nullopt, true };
}

ParamDescriptor plainParam (uint32_t id, const juce::String& name, float value, juce::Range<float> range)
{
    return { id, name, value, range, true };
}

// Port is built in: no knob, no "mod" toggle.
ParamDescriptor sampleInParam()
{
    ParamDescriptor p { Noise::sampleInParamId, "Sample In", 0.0f, { -1.0f, 1.0f }, false };
    p.mappedControlPort = Noise::sampleInPortId;
    return p;
}

// Hidden: NoiseNode.tsx sets it.
ParamDescriptor freezePassParam()
{
    return { Noise::freezePassParamId, "Freeze Pass", 0.0f, { 0.0f, (float) Noise::maxFreezePass }, false };
}

// v2 chain params, each defaulting to no-op.
std::vector<ParamDescriptor> chainParams()
{
    return {
        plainParam (Noise::jitterParamId, "Jitter", 0.0f, { 0.0f, Noise::maxJitter }),
        steppedParam (Noise::retrigParamId, "Retrig", 0.0f, { 0.0f, 2.0f }),
        plainParam (Noise::spreadParamId, "Spread", 0.5f, { 0.0f, 1.0f }),
        steppedParam (Noise::curveParamId, "Curve", 0.0f, { 0.0f, 2.0f }),
        plainParam (Noise::riseFallParamId, "Rise/Fall", 0.0f, { -1.0f, 1.0f }),
        steppedParam (Noise::loopLengthParamId, "Length", 1.0f, { 1.0f, (float) Noise::maxLoopLength }),
        plainParam (Noise::mutateParamId, "Mutate", 0.1f, { 0.0f, 1.0f }),
        steppedParam (Noise::freezeParamId, "Freeze", 0.0f, { 0.0f, 1.0f }),
        freezePassParam(),
        steppedParam (Noise::octavesParamId, "Octaves", 1.0f, { 1.0f, (float) Noise::maxOctaves }),
        plainParam (Noise::roughParamId, "Rough", 0.5f, { 0.0f, 1.0f }),
        plainParam (Noise::corrBParamId, "Corr B", 0.0f, { -1.0f, 1.0f }),
        plainParam (Noise::gateLengthParamId, "Gate Len", 0.5f, { Noise::minGateLength, 1.0f }),
        plainParam (Noise::rootParamId, "Root", 48.0f, { 0.0f, 127.0f }),
        plainParam (Noise::rangeParamId, "Range", 24.0f, { 0.0f, (float) Noise::maxRange }),
        sampleInParam(),
    };
}

std::vector<PortDescriptor> chainPorts()
{
    return {
        { Noise::outBPortId, "Mod Out B", PortKind::Control, PortDirection::Out, 0 },
        { Noise::gateOutPortId, "Gate Out", PortKind::Midi, PortDirection::Out, 0 },
        { Noise::sampleInPortId, "Sample In", PortKind::Control, PortDirection::In, 0 },
    };
}

// Length is named "Rate" to share LFO's slot.
void buildNoiseModulator (NodeDescriptor& d)
{
    d.ports.push_back ({ Noise::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.ports.push_back ({ Noise::retriggerPortId, "Retrigger In", PortKind::Midi, PortDirection::In, 0 });
    for (auto& port : chainPorts())
        d.ports.push_back (port);

    d.params.push_back ({ Noise::rateHzParamId, "Rate", 1.0f, { minModRateHz, 20.0f }, true });
    d.params.push_back ({ Noise::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ Noise::syncDivisionParamId, "Rate", 1.0f, { 0.25f, maxModLengthBeats }, true, std::nullopt, false });
    d.params.push_back ({ Noise::smoothParamId, "Smooth", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ Noise::seedParamId, "Seed", (float) Noise::defaultSeedForNode (d.id),
                          { 0.0f, (float) Noise::maxSeed }, true });
    d.params.push_back ({ Noise::chanceParamId, "Chance", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ Noise::stepsParamId, "Steps", 1.0f, { 1.0f, (float) Noise::maxSteps }, true, std::nullopt, true });
    d.params.push_back ({ Noise::biasParamId, "Bias", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ Noise::unipolarParamId, "Unipolar", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ Noise::amountParamId, "Amount", 1.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ Noise::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f }, true });
    for (auto& param : chainParams())
        d.params.push_back (param);
    d.params.push_back (makeControlQualityParam());
}

void restoreNoiseModulator (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    if (auto* noise = dynamic_cast<Noise*> (&processor))
    {
        if (const auto* port = findNodePort (d, Noise::modOutPortId, PortDirection::Out))
            noise->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
        if (const auto* port = findNodePort (d, Noise::outBPortId, PortDirection::Out))
            noise->setOutputCellB (router.getOrCreateSourceValueCell (d.id, port->id));
        noise->setRateBaseCell (router.getOrCreateBaseValueCell (d.id, Noise::syncDivisionParamId));
    }
}

void pollNoiseModulator (const NodePollContext& ctx)
{
    if (auto* noise = dynamic_cast<Noise*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        Noise::Scope scope;
        noise->computeScope (scope);

        NoiseScopeChange change;
        change.nodeId = ctx.id;
        change.position = noise->getCurrentPosition();
        change.first = scope.first;
        change.samplesPerCycle = scope.samplesPerCycle;
        change.pastOnly = scope.pastOnly;
        change.values = std::move (scope.a);
        change.valuesB = std::move (scope.b);
        change.gates = std::move (scope.gates);
        change.loopStarts = std::move (scope.loopStarts);
        ctx.snapshot.noiseScopeChanges.push_back (std::move (change));
    }
}

bool hasParam (const NodeDescriptor& d, uint32_t id)
{
    for (const auto& p : d.params)
        if (p.id == id)
            return true;
    return false;
}

void setStepped (NodeDescriptor& d, uint32_t id)
{
    for (auto& p : d.params)
        if (p.id == id)
            p.stepped = true;
}

// Backfills keep the old sound, except the seed.
void loadNoiseModulator (NodeDescriptor& d, const juce::ValueTree&)
{
    if (! hasParam (d, Noise::smoothParamId))
    {
        // Sync used to dictate the shape.
        float synced = 0.0f;
        for (const auto& p : d.params)
            if (p.id == Noise::syncEnabledParamId)
                synced = p.defaultValue;
        addParamIfMissing (d, Noise::smoothParamId, "Smooth", synced >= 0.5f ? 0.0f : 1.0f, { 0.0f, 1.0f });
    }

    addParamIfMissing (d, Noise::seedParamId, "Seed", (float) Noise::defaultSeedForNode (d.id),
                       { 0.0f, (float) Noise::maxSeed });
    addParamIfMissing (d, Noise::chanceParamId, "Chance", 1.0f, { 0.0f, 1.0f });
    if (! hasParam (d, Noise::stepsParamId))
    {
        addParamIfMissing (d, Noise::stepsParamId, "Steps", 1.0f, { 1.0f, (float) Noise::maxSteps });
        setStepped (d, Noise::stepsParamId);
    }
    addParamIfMissing (d, Noise::biasParamId, "Bias", 0.0f, { -1.0f, 1.0f });
    if (! hasParam (d, Noise::unipolarParamId))
    {
        addParamIfMissing (d, Noise::unipolarParamId, "Unipolar", 0.0f, { 0.0f, 1.0f });
        setStepped (d, Noise::unipolarParamId);
    }
    addParamIfMissing (d, Noise::amountParamId, "Amount", 1.0f, { -1.0f, 1.0f });
    addParamIfMissing (d, Noise::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f });
    widenModRateParams (d, Noise::rateHzParamId, Noise::syncDivisionParamId);

    // Whole descriptors, so flags and ports come along.
    for (auto& param : chainParams())
        if (! hasParam (d, param.id))
        {
            param.resetValue = param.defaultValue;
            d.params.push_back (param);
        }

    for (auto& port : chainPorts())
        if (findNodePort (d, port.id, port.direction) == nullptr)
            d.ports.push_back (port);
}
} // namespace

const NodeKindTraits& noiseModulatorTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::NoiseModulator,
        .wireName = "noiseModulator",
        .buildDescriptor = &buildNoiseModulator,
        .createProcessor = &makeNodeProcessor<NoiseModulatorProcessor>,
        .restoreLiveState = &restoreNoiseModulator,
        .pollState = &pollNoiseModulator,
        .loadState = &loadNoiseModulator,
    };
    return traits;
}

} // namespace loom
