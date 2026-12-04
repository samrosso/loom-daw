#include "NodeKindTraits.h"
#include "PitchShifterProcessor.h"

namespace loom
{

namespace
{
using P = PitchShifterProcessor;

// Audio In -> Audio Out, plain params, see PitchShifterProcessor.h. Mode
// is stepped and decides the latency, so the Limiter's latency hooks
// apply: only GraphModel::setParam writes it and re-reports the latency.
// STEPPED_OPTION_LABELS["pitchShifter"]["Mode"] (DeviceNode.tsx) holds its
// labels, in Mode's declaration order. Window only drives Live mode.
void buildPitchShifter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ P::modeParamId, "Mode", (float) P::Mode::HighQuality, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::semitonesParamId, "Semitones", 0.0f, { -P::maxSemitones, P::maxSemitones }, true });
    d.params.push_back ({ P::fineParamId, "Fine", 0.0f, { -P::maxCents, P::maxCents }, true });
    d.params.push_back ({ P::windowParamId, "Window", P::defaultWindowMs, { P::minWindowMs, P::maxWindowMs }, true });
    d.params.push_back ({ P::feedbackParamId, "Feedback", 0.0f, { 0.0f, P::maxFeedback }, true });
    d.params.push_back ({ P::mixParamId, "Mix", 1.0f, { 0.0f, 1.0f }, true });
}

// Mode lands before the node joins the graph, so a loaded or duplicated
// node reports the right latency from the start (createLimiter's
// precedent).
std::unique_ptr<juce::AudioProcessor> createPitchShifter (const NodeDescriptor& d)
{
    auto shifter = std::make_unique<P>();
    for (const auto& param : d.params)
        if (param.id == P::modeParamId)
            shifter->setParamValue (param.id, param.defaultValue);
    shifter->syncLatencyToMode();
    return shifter;
}

bool pitchShifterParamAffectsLatency (uint32_t paramId)
{
    return paramId == P::modeParamId;
}

bool syncPitchShifterLatency (juce::AudioProcessor& processor)
{
    auto* shifter = dynamic_cast<P*> (&processor);
    return shifter != nullptr && shifter->syncLatencyToMode();
}
} // namespace

const NodeKindTraits& pitchShifterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PitchShifter,
        .wireName = "pitchShifter",
        .buildDescriptor = &buildPitchShifter,
        .createProcessor = &createPitchShifter,
        .paramAffectsLatency = &pitchShifterParamAffectsLatency,
        .syncLatency = &syncPitchShifterLatency,
    };
    return traits;
}

} // namespace loom
