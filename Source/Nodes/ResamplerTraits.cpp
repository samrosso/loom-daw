#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "ResamplerProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

#include <algorithm>

namespace loom
{

namespace
{
// Resampler node design: a feedback-safe "capture this chain's own
// output, play it back as a one-shot" node - see
// ResamplerProcessor.h and GraphTypes.h's own NodeKind::Resampler
// comment. Capture's own params (Arm/Input Gain/Length) and
// playback's (Play Gain/Start Offset/Loop/Section) share this one
// params list with disjoint ids - see ResamplerProcessor.h's class
// comment for why that's safe. Section starts at a single "None"
// choice (range collapsed to {0, 0}) since a freshly-created node
// has no sections yet - GraphModel::setResamplerSections widens it
// as sections are recorded.
void buildResampler (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ 3, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ ResamplerCaptureProcessor::armParamId, "Arm", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ResamplerCaptureProcessor::inputGainParamId, "Input Gain", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ ResamplerCaptureProcessor::lengthParamId, "Length", 0.0f,
                          { 0.0f, (float) (ResamplerCaptureProcessor::lengthChoiceCount - 1) }, true, std::nullopt, true });
    d.params.push_back ({ ResamplerPlaybackProcessor::playGainParamId, "Play Gain", 0.0f, { -60.0f, 12.0f }, true });
    d.params.push_back ({ ResamplerPlaybackProcessor::startOffsetParamId, "Start Offset", 0.0f, { -500.0f, 500.0f }, true });
    d.params.push_back ({ ResamplerPlaybackProcessor::loopParamId, "Loop", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ResamplerPlaybackProcessor::sectionParamId, "Section", 0.0f, { 0.0f, 0.0f }, true, std::nullopt, true });
}

void pollResampler (const NodePollContext& ctx)
{
    auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (capture == nullptr)
        return;

    float playbackPosition = -1.0f;
    if (auto* playback = dynamic_cast<ResamplerPlaybackProcessor*> (ctx.graph.getResamplerPlaybackProcessor (ctx.id)))
        playbackPosition = playback->getCurrentPlaybackFraction();

    ctx.snapshot.resamplerStates.push_back ({ ctx.id, capture->isArmed(), capture->isCapturing(),
                                              capture->getElapsedCaptureBeats(), capture->getCaptureLimitBeats(),
                                              capture->getPeakLevel(),
                                              capture->getRmsLevel(), capture->didOverrun(),
                                              capture->getWaveformBucketCount(), capture->getWaveformGeneration(),
                                              capture->getCaptureLimitBeats() > 0.0
                                                  ? ResamplerCaptureProcessor::waveformBucketsPerSegment : 0,
                                              (int) ctx.descriptor.resamplerSections.size(),
                                              ctx.descriptor.resamplerSelectedSection, playbackPosition });
}

// One ResamplerSection child per recorded take, array order == recording
// order. Only samplePath persists the audio itself (see ResamplerSection).
void saveResampler (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::resamplerSelectedSection, d.resamplerSelectedSection, nullptr);

    for (const auto& section : d.resamplerSections)
    {
        juce::ValueTree sectionVt { VT::ResamplerSectionVT };
        sectionVt.setProperty (VT::resamplerSectionName, section.name, nullptr);
        sectionVt.setProperty (VT::resamplerSectionSamplePath, section.samplePath, nullptr);
        sectionVt.setProperty (VT::resamplerSectionStartSeconds, section.startSeconds, nullptr);
        sectionVt.setProperty (VT::resamplerSectionLengthBeats, section.lengthBeats, nullptr);
        sectionVt.setProperty (VT::resamplerSectionNominalLengthBeats, section.nominalLengthBeats, nullptr);
        sectionVt.setProperty (VT::resamplerSectionSourceBpm, section.sourceBpm, nullptr);
        sectionVt.setProperty (VT::resamplerSectionDurationSeconds, section.durationSeconds, nullptr);
        sectionVt.setProperty (VT::resamplerSectionPreRollSeconds, section.preRollSeconds, nullptr);
        vt.appendChild (sectionVt, nullptr);
    }
}

// Each field read behind its own hasProperty guard: a tree written without
// a given property loads back with ResamplerSection's own struct default.
void loadResampler (NodeDescriptor& d, const juce::ValueTree& vt)
{
    // `Snap` (param id 3) was removed by the length-slicing rework (see
    // ResamplerProcessor.h's note at that id). A project saved before it
    // still carries the child; drop it so the node never shows a dead control.
    d.params.erase (std::remove_if (d.params.begin(), d.params.end(),
                                    [] (const ParamDescriptor& p) { return p.id == 3; }),
                    d.params.end());

    if (vt.hasProperty (VT::resamplerSelectedSection))
        d.resamplerSelectedSection = static_cast<int> (vt.getProperty (VT::resamplerSelectedSection));

    for (auto child : vt)
    {
        if (child.getType() != VT::ResamplerSectionVT)
            continue;

        ResamplerSection section;
        if (child.hasProperty (VT::resamplerSectionName))
            section.name = child.getProperty (VT::resamplerSectionName).toString();
        if (child.hasProperty (VT::resamplerSectionSamplePath))
            section.samplePath = child.getProperty (VT::resamplerSectionSamplePath).toString();
        if (child.hasProperty (VT::resamplerSectionStartSeconds))
            section.startSeconds = static_cast<double> (child.getProperty (VT::resamplerSectionStartSeconds));
        if (child.hasProperty (VT::resamplerSectionLengthBeats))
            section.lengthBeats = static_cast<double> (child.getProperty (VT::resamplerSectionLengthBeats));
        // Absent for anything saved before the bars-wide waveform canvas; 0
        // is exactly the "fall back to lengthBeats" value the node handles.
        if (child.hasProperty (VT::resamplerSectionNominalLengthBeats))
            section.nominalLengthBeats = static_cast<double> (child.getProperty (VT::resamplerSectionNominalLengthBeats));
        if (child.hasProperty (VT::resamplerSectionSourceBpm))
            section.sourceBpm = static_cast<double> (child.getProperty (VT::resamplerSectionSourceBpm));
        if (child.hasProperty (VT::resamplerSectionDurationSeconds))
            section.durationSeconds = static_cast<double> (child.getProperty (VT::resamplerSectionDurationSeconds));
        if (child.hasProperty (VT::resamplerSectionPreRollSeconds))
            section.preRollSeconds = static_cast<double> (child.getProperty (VT::resamplerSectionPreRollSeconds));

        // Pre-rework sections: one file per segment, laid out as
        // [pre-roll head][musical body], with startSeconds absent,
        // durationSeconds covering the WHOLE file (head included) and
        // preRollSeconds naming how much of that head there was. That is a
        // session file holding one segment whose musical start sits at
        // preRollSeconds, so the layouts map onto each other with no data
        // loss. A reworked section always writes startSeconds, even as 0,
        // so this can never misfire on one that starts at its session's head.
        if (! child.hasProperty (VT::resamplerSectionStartSeconds) && section.preRollSeconds > 0.0)
        {
            section.startSeconds = section.preRollSeconds;
            section.durationSeconds = juce::jmax (0.0, section.durationSeconds - section.preRollSeconds);
        }

        d.resamplerSections.push_back (section);
    }
}

// Section count is not sent separately; the frontend derives it from the
// "Section" param's range, which GraphModel::setResamplerSections keeps in
// step with this array.
void writeResamplerBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("resamplerSelectedSection", d.resamplerSelectedSection);

    juce::Array<juce::var> sections;
    for (const auto& section : d.resamplerSections)
    {
        auto* sectionObj = new juce::DynamicObject();
        sectionObj->setProperty ("name", section.name);
        sectionObj->setProperty ("startSeconds", section.startSeconds);
        sectionObj->setProperty ("lengthBeats", section.lengthBeats);
        sectionObj->setProperty ("nominalLengthBeats", section.nominalLengthBeats);
        sectionObj->setProperty ("sourceBpm", section.sourceBpm);
        sectionObj->setProperty ("durationSeconds", section.durationSeconds);
        sectionObj->setProperty ("preRollSeconds", section.preRollSeconds);
        sections.add (juce::var (sectionObj));
    }
    obj.setProperty ("resamplerSections", sections);
}
} // namespace

const NodeKindTraits& resamplerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Resampler,
        .wireName = "resampler",
        .buildDescriptor = &buildResampler,
        .pollState = &pollResampler,
        .saveState = &saveResampler,
        .loadState = &loadResampler,
        .writeBridgeState = &writeResamplerBridge,
        .breaksFeedbackCycle = true,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

} // namespace loom
