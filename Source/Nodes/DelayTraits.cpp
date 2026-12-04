#include "NodeKindTraits.h"
#include "DelayProcessor.h"

namespace loom
{

namespace
{
// An Ableton-Delay-style stereo delay — see DelayProcessor.h. Plain
// Audio In -> Audio Out, same 2-port shape as Filter/Chorus/
// etc. Every param is an ordinary stepped/continuous ParamDescriptor
// (no structured NodeDescriptor fields, no ProjectState.cpp changes
// needed — same "plain params only" precedent Filter/Compressor/
// Reverb already set). Sync/Link/Ping Pong/Filter/Freeze are all
// 2-choice stepped params (single-step range → DeviceNode.tsx's
// ParamKnob auto-renders these as checkboxes, no option-label list
// needed); L/R Division and L/R Mod need one each — see
// ui/src/nodes/DeviceNode.tsx's STEPPED_OPTION_LABELS["delay"].
void buildDelay (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ DelayProcessor::syncParamId, "Sync", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::linkParamId, "Link", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::leftTimeMsParamId, "L Time", 375.0f, { 1.0f, DelayProcessor::maxDelayMs }, true });
    d.params.push_back ({ DelayProcessor::leftDivisionParamId, "L Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::leftNoteModParamId, "L Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::leftOffsetParamId, "L Offset", 0.0f, { -50.0f, 50.0f }, true });
    d.params.push_back ({ DelayProcessor::rightTimeMsParamId, "R Time", 375.0f, { 1.0f, DelayProcessor::maxDelayMs }, true });
    d.params.push_back ({ DelayProcessor::rightDivisionParamId, "R Division", 3.0f, { 0.0f, 9.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::rightNoteModParamId, "R Mod", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::rightOffsetParamId, "R Offset", 0.0f, { -50.0f, 50.0f }, true });
    d.params.push_back ({ DelayProcessor::feedbackParamId, "Feedback", 30.0f, { 0.0f, 95.0f }, true });
    d.params.push_back ({ DelayProcessor::pingPongParamId, "Ping Pong", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::filterOnParamId, "Filter", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::filterFreqParamId, "Filter Freq", 2000.0f, { 20.0f, 20000.0f }, true });
    d.params.push_back ({ DelayProcessor::filterWidthParamId, "Filter Width", 1.0f, { 0.1f, 10.0f }, true });
    d.params.push_back ({ DelayProcessor::freezeParamId, "Freeze", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ DelayProcessor::dryWetParamId, "Mix", 0.35f, { 0.0f, 1.0f }, true });
}
} // namespace

const NodeKindTraits& delayTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Delay,
        .wireName = "delay",
        .buildDescriptor = &buildDelay,
        .createProcessor = &makeNodeProcessor<DelayProcessor>,
    };
    return traits;
}

} // namespace loom
