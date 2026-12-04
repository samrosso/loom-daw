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
// Capture and playback share one param list, disjoint ids.
// Section starts as "None"; setResamplerSections widens it.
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

// One child per take, in recording order.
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

// Guarded reads keep struct defaults.
void loadResampler (NodeDescriptor& d, const juce::ValueTree& vt)
{
    // Drop the removed `Snap` param.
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
        // Absent in old saves: 0 falls back to lengthBeats.
        if (child.hasProperty (VT::resamplerSectionNominalLengthBeats))
            section.nominalLengthBeats = static_cast<double> (child.getProperty (VT::resamplerSectionNominalLengthBeats));
        if (child.hasProperty (VT::resamplerSectionSourceBpm))
            section.sourceBpm = static_cast<double> (child.getProperty (VT::resamplerSectionSourceBpm));
        if (child.hasProperty (VT::resamplerSectionDurationSeconds))
            section.durationSeconds = static_cast<double> (child.getProperty (VT::resamplerSectionDurationSeconds));
        if (child.hasProperty (VT::resamplerSectionPreRollSeconds))
            section.preRollSeconds = static_cast<double> (child.getProperty (VT::resamplerSectionPreRollSeconds));

        // Legacy sections: one file per segment, mapped
        // losslessly. New ones always write startSeconds.
        if (! child.hasProperty (VT::resamplerSectionStartSeconds) && section.preRollSeconds > 0.0)
        {
            section.startSeconds = section.preRollSeconds;
            section.durationSeconds = juce::jmax (0.0, section.durationSeconds - section.preRollSeconds);
        }

        d.resamplerSections.push_back (section);
    }
}

// The frontend derives count from the "Section" range.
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
