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
// Modulation system: a MIDI-gated one-shot ADSR-shaped control-rate
// source, see EnvelopeProcessor.h. Same real MIDI "Retrigger" input
// as NodeKind::Lfo above (a Note On restarts the shape from Attack),
// but unlike Lfo there's no single shared Rate/Sync period:
// Attack/Decay/Release each resolve their own duration independently
// (ms in Free mode, a tempo-relative division+mod in Sync mode, one
// pair per stage, same shape as NodeKind::Delay's per-channel
// Division/Mod), with Release starting the instant Decay ends
// (Sustain is a level, not a time). See that file's DESIGN NOTEs for
// the exact math and for why, unlike every other current Control
// source, this one's Mod Out port is declared with
// controlSourceRange's NodeKind::Envelope branch (native unipolar
// [0, 1]) rather than the struct default bipolar [-1, 1].
void buildEnvelope (NodeDescriptor& d)
{
    const auto modRange = controlSourceRange (NodeKind::Envelope);
    // false = sumsWiderSources: irrelevant for a Control port (that
    // field is meaningful only for PortKind::Audio + In), spelled
    // out explicitly since it now sits between `channels` and
    // controlRangeMin/Max in PortDescriptor's field order and this
    // positional init sets both of those.
    d.ports.push_back ({ EnvelopeProcessor::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0,
                          false, modRange.getStart(), modRange.getEnd() });
    d.ports.push_back ({ 2, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ EnvelopeProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Attack's own floor is 0 (not 1ms like Decay/Release) - a 0ms
    // Attack is a valid, deliberately-supported instant-on shape,
    // see EnvelopeProcessor.h's "per-stage curve shape and a 0ms
    // Attack" DESIGN NOTE.
    d.params.push_back ({ EnvelopeProcessor::attackMsParamId, "Attack", 10.0f, { 0.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::attackDivisionParamId, "Attack Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::attackNoteModParamId, "Attack Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::decayMsParamId, "Decay", 150.0f, { 1.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::decayDivisionParamId, "Decay Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::decayNoteModParamId, "Decay Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::sustainLevelParamId, "Sustain", 0.7f, { 0.0f, 1.0f }, true });
    // Sustain knob taper toggle: off (linear) by default so an
    // existing patch's Sustain knob keeps its feel; on = the
    // perceptual dB curve Sampler/Oscillator Sustain use. A real
    // stepped-bool param (persists, undoes, MIDI-learnable) but the
    // processor ignores it, see EnvelopeProcessor.h's note and the
    // tail loop below that maps it onto Sustain's
    // ParamDescriptor::logarithmic.
    d.params.push_back ({ EnvelopeProcessor::sustainLogParamId, "Log Sustain", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::releaseMsParamId, "Release", 300.0f, { 1.0f, 5000.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::releaseDivisionParamId, "Release Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ EnvelopeProcessor::releaseNoteModParamId, "Release Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    // Curve shape per stage, [-1, 1], 0 = linear (the pre-existing
    // shape, so old projects are unaffected); see EnvelopeProcessor.h's
    // "per-stage curve shape" DESIGN NOTE. rangeStart < 0 already
    // makes isLogarithmicParamName's heuristic skip these, so no
    // separate opt-out is needed to keep them linear knobs.
    d.params.push_back ({ EnvelopeProcessor::attackCurveParamId, "Attack Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::decayCurveParamId, "Decay Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ EnvelopeProcessor::releaseCurveParamId, "Release Curve", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back (makeControlQualityParam());
}

// Sustain's log taper is the "Log Sustain" toggle (sustainLogParamId), not
// its name. A pre-toggle project has no toggle child, so it stays linear.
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

// Same single-Control-Out-cell wiring as Lfo, see EnvelopeProcessor.h.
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
