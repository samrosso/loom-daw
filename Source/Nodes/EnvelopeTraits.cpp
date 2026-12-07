#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "EnvelopeProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// ADSR control source, see EnvelopeProcessor.h.
// Mod Out is unipolar via controlSourceRange.
void buildEnvelope (NodeDescriptor& d)
{
    const auto modRange = controlSourceRange (NodeKind::Envelope);
    // false = sumsWiderSources, spelled out positionally.
    d.ports.push_back ({ EnvelopeProcessor::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0,
                          false, modRange.getStart(), modRange.getEnd() });
    d.ports.push_back ({ 2, "Retrigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ EnvelopeProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Attack floor 0 allows instant-on.
    d.params.push_back ({ EnvelopeProcessor::attackMsParamId, "Attack", 10.0f, { 0.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::attackDivisionParamId, "Attack Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::attackNoteModParamId, "Attack Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::decayMsParamId, "Decay", 150.0f, { 1.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::decayDivisionParamId, "Decay Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::decayNoteModParamId, "Decay Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::sustainLevelParamId, "Sustain", 0.7f, { 0.0f, 1.0f }, true });
    // Sustain taper toggle, linear by default.
    // Maps onto Sustain's ParamDescriptor::logarithmic.
    d.params.push_back ({ EnvelopeProcessor::sustainLogParamId, "Log Sustain", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::releaseMsParamId, "Release", 300.0f, { 1.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::releaseDivisionParamId, "Release Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::releaseNoteModParamId, "Release Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    // Curve per stage, 0 = linear.
    d.params.push_back ({ EnvelopeProcessor::attackCurveParamId, "Attack Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::decayCurveParamId, "Decay Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::releaseCurveParamId, "Release Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back (makeControlQualityParam());
    d.params.push_back ({ EnvelopeProcessor::velocityParamId, "Velocity", 0.0f, { 0.0f, 1.0f }, true });
}

// Sustain's taper comes from the toggle, not its name.
void deriveEnvelopeParamFlags (NodeDescriptor& d)
{
    bool sustainLog = false;
    for (const auto& p : d.params)
        if (p.id == EnvelopeProcessor::sustainLogParamId)
            sustainLog = p.defaultValue >= 0.5f;

    for (auto& p : d.params)
        if (p.id == EnvelopeProcessor::sustainLevelParamId)
            p.logarithmic = sustainLog;
}

// Same output cell wiring as Lfo.
void restoreEnvelope (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    if (auto* envelope = dynamic_cast<EnvelopeProcessor*> (&processor))
        if (const auto* port = findNodePort (d, EnvelopeProcessor::modOutPortId, PortDirection::Out))
            envelope->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
}

void pollEnvelope (const NodePollContext& ctx)
{
    if (auto* envelope = dynamic_cast<EnvelopeProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.envelopePhaseChanges.push_back ({ ctx.id, envelope->getCurrentPhase() });
}
} // namespace

const NodeKindTraits& envelopeTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Envelope,
        .wireName = "envelope",
        .buildDescriptor = &buildEnvelope,
        .deriveParamFlags = &deriveEnvelopeParamFlags,
        .createProcessor = &makeNodeProcessor<EnvelopeProcessor>,
        .restoreLiveState = &restoreEnvelope,
        .pollState = &pollEnvelope,
        .controlRange = juce::Range<float> { 0.0f, 1.0f },
    };
    return traits;
}

} // namespace loom
