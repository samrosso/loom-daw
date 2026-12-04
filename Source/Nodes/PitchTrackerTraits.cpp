#include "NodeKindTraits.h"
#include "PitchTrackerProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Monophonic pitch tracker, see PitchTrackerProcessor.h. Audio In
// only, no Audio Out: the input is analysed, never passed through.
// Range Low/High are stepped MIDI note numbers; ui/src/nodes/
// pitchTrackerShared.ts names them. The rest are continuous.
void buildPitchTracker (NodeDescriptor& d)
{
    using P = PitchTrackerProcessor;
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ P::rangeLowParamId, "Range Low", (float) P::defaultRangeLow,
                           { (float) P::minNote, (float) P::maxNote }, true, std::nullopt, true });
    d.params.push_back ({ P::rangeHighParamId, "Range High", (float) P::defaultRangeHigh,
                           { (float) P::minNote, (float) P::maxNote }, true, std::nullopt, true });
    d.params.push_back ({ P::thresholdParamId, "Threshold", P::defaultThresholdDb, { P::minThresholdDb, P::maxThresholdDb }, true });
    d.params.push_back ({ P::confidenceParamId, "Confidence", P::defaultConfidence, { 0.0f, 1.0f }, true });
    d.params.push_back ({ P::minLengthParamId, "Min Length", P::defaultMinLengthMs, { 0.0f, P::maxMinLengthMs }, true });
}

// Reading consumes the analysis hops since the previous poll, so this must
// stay the only reader.
void pollPitchTracker (const NodePollContext& ctx)
{
    if (auto* tracker = dynamic_cast<PitchTrackerProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.pitchTrackerChanges.push_back ({ ctx.id, tracker->readDisplayState() });
}
} // namespace

const NodeKindTraits& pitchTrackerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PitchTracker,
        .wireName = "pitchTracker",
        .buildDescriptor = &buildPitchTracker,
        .createProcessor = &makeNodeProcessor<PitchTrackerProcessor>,
        .pollState = &pollPitchTracker,
    };
    return traits;
}

} // namespace loom
