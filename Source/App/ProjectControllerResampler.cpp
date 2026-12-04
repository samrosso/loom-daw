// Resampler nodes: capture sessions, stored sections, playback and
// conversion to a Sampler.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Midi/MidiControllerHub.h"
#include "../PluginHosting/SandboxedPluginNode.h"

#include <cmath>
#include <limits>
#include <unordered_set>

namespace loom
{

namespace
{
    // "Resample N.wav", scanned fresh so numbers never collide.
    juce::File nextResampleFile (const juce::File& folder)
    {
        int highest = 0;

        for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, "Resample *.wav"))
        {
            const auto numberText = file.getFileNameWithoutExtension().fromFirstOccurrenceOf ("Resample ", false, false);
            if (numberText.containsOnly ("0123456789"))
                highest = juce::jmax (highest, numberText.getIntValue());
        }

        return folder.getChildFile ("Resample " + juce::String (highest + 1) + ".wav");
    }
}

void ProjectController::closeResamplerSession (NodeId id)
{
    const auto it = resamplerSessions.find (id);
    if (it == resamplerSessions.end())
        return;

    it->second.writer.reset();   // flushes and finalizes the header.
    resamplerSessions.erase (it);
}

void ProjectController::beginResamplerSession (NodeId id, ResamplerCaptureProcessor& capture,
                                                const ResamplerCaptureProcessor::CaptureEvent& event)
{
    // Close any session that missed its SessionEnd.
    closeResamplerSession (id);

    const auto folder = recordingsFolderForCurrentProject();
    if (! folder.createDirectory().wasOk())
    {
        juce::Logger::writeToLog ("ProjectController::beginResamplerSession: cannot create folder: "
                                   + folder.getFullPathName());
        return;
    }

    const auto file = nextResampleFile (folder);
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    if (stream == nullptr)
    {
        juce::Logger::writeToLog ("ProjectController::beginResamplerSession: cannot open output stream: "
                                   + file.getFullPathName());
        return;
    }

    const double rate = capture.getSampleRate();

    juce::WavAudioFormat wavFormat;
    using Opts = juce::AudioFormatWriterOptions;
    const auto options = Opts{}.withSampleRate (rate).withNumChannels (2)
                                .withBitsPerSample (32).withSampleFormat (Opts::SampleFormat::floatingPoint);
    auto writer = wavFormat.createWriterFor (stream, options);
    if (writer == nullptr)
    {
        juce::Logger::writeToLog ("ProjectController::beginResamplerSession: format rejected writer creation: "
                                   + file.getFullPathName());
        return;
    }

    ResamplerCaptureSession session;
    session.file = file;
    session.writer.reset (writer.release());

    // Start at pre-roll, for negative Start Offsets.
    session.fileStartAbs = event.preRollAbs;
    session.writtenUpToAbs = event.preRollAbs;
    session.sampleRate = rate;
    session.segmentCount = 0;

    resamplerSessions[id] = std::move (session);
}

void ProjectController::appendResamplerSessionAudio (NodeId id, ResamplerCaptureProcessor& capture, juce::int64 toAbs)
{
    const auto it = resamplerSessions.find (id);
    if (it == resamplerSessions.end() || it->second.writer == nullptr)
        return;

    auto& session = it->second;
    if (toAbs <= session.writtenUpToAbs)
        return;

    const auto wanted = toAbs - session.writtenUpToAbs;
    const int numSamples = (int) juce::jmin<juce::int64> (wanted, (juce::int64) std::numeric_limits<int>::max());

    juce::AudioBuffer<float> buffer;
    if (! capture.readRange (session.writtenUpToAbs, numSamples, buffer))
    {
        // Drain lapped the ring, so audio is gone.
        // Report it and resync, never writing garbage.
        capture.reportDrainOverrun();
        juce::Logger::writeToLog ("ProjectController::appendResamplerSessionAudio: capture ring lapped for node "
                                   + juce::String (id) + "; lost " + juce::String (numSamples) + " samples");
        session.writtenUpToAbs = toAbs;
        return;
    }

    session.writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples());

    // Flush so the open file stays decodable.
    session.writer->flush();
    session.writtenUpToAbs = toAbs;
}

void ProjectController::finishResamplerSegment (NodeId id, const ResamplerCaptureProcessor::CaptureEvent& event)
{
    const auto it = resamplerSessions.find (id);
    if (it == resamplerSessions.end() || it->second.writer == nullptr)
        return;

    auto& session = it->second;
    const double rate = session.sampleRate > 0.0 ? session.sampleRate : 44100.0;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return;

    const auto startAbs = juce::jmax (event.startAbs, session.fileStartAbs);
    const auto endAbs = juce::jmax (startAbs, event.endAbs);
    if (endAbs <= startAbs)
        return;

    ResamplerSection section;
    section.name = session.file.getFileNameWithoutExtension() + " " + juce::String (session.segmentCount + 1);
    section.samplePath = session.file.getFullPathName();
    section.startSeconds = (double) (startAbs - session.fileStartAbs) / rate;
    section.durationSeconds = (double) (endAbs - startAbs) / rate;
    section.sourceBpm = event.sourceBpm;
    section.lengthBeats = event.sourceBpm > 0.0 ? section.durationSeconds * event.sourceBpm / 60.0 : 0.0;

    // Nominal, not actual, length. 0 for Free.
    section.nominalLengthBeats = event.lengthBeats;

    // Look-back allowance from the continuous file.
    section.preRollSeconds = juce::jmin ((double) ResamplerCaptureProcessor::preRollSeconds,
                                          section.startSeconds);

    auto sections = desc->resamplerSections;
    sections.push_back (section);
    const int newIndex = (int) sections.size() - 1;
    ++session.segmentCount;

    graphModel.setResamplerSections (id, sections, newIndex);
    projectState.setResamplerSections (id, sections, newIndex);

    // Select the new segment. Safe: playback is muted
    // during capture.
    decodeAndPublishResamplerSection (id, newIndex);
}

bool ProjectController::drainResamplerCaptures (std::vector<NodeId>* drainedNodeIds)
{
    bool drainedAny = false;

    // Snapshot ids: the loop mutates the node map.
    std::vector<NodeId> resamplerIds;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::Resampler)
            resamplerIds.push_back (id);

    for (const auto id : resamplerIds)
    {
        auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (graphModel.getLiveProcessor (id));
        if (capture == nullptr)
            continue;

        // Events FIRST, write head second. Reversed order
        // could yield events past the captured head.
        const auto events = capture->drainEvents();
        const auto writtenUpTo = capture->getTotalSamplesWritten();
        if (! events.empty())
        {
            drainedAny = true;
            if (drainedNodeIds != nullptr)
                drainedNodeIds->push_back (id);
        }

        using EventType = ResamplerCaptureProcessor::CaptureEvent::Type;

        for (const auto& event : events)
        {
            // Append up to each event before acting on it.
            switch (event.type)
            {
                case EventType::SessionStart:
                    beginResamplerSession (id, *capture, event);
                    break;

                case EventType::Segment:
                    appendResamplerSessionAudio (id, *capture, event.endAbs);
                    finishResamplerSegment (id, event);
                    break;

                case EventType::SessionEnd:
                    appendResamplerSessionAudio (id, *capture, event.endAbs);
                    closeResamplerSession (id);
                    break;
            }
        }

        // Keep the file current, so crashes lose little.
        appendResamplerSessionAudio (id, *capture, writtenUpTo);
    }

    return drainedAny;
}

void ProjectController::reloadLiveResamplerNodes (const std::unordered_set<NodeId>* only)
{
    // Close sessions first: stale writers append garbage.
    std::vector<NodeId> sessionsToClose;
    for (const auto& [id, session] : resamplerSessions)
        if (only == nullptr || only->count (id) != 0)
            sessionsToClose.push_back (id);
    for (const auto id : sessionsToClose)
        closeResamplerSession (id);

    // Snapshot every Resampler; all need Section re-derived.
    std::vector<NodeDescriptor> resamplerDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::Resampler && (only == nullptr || only->count (id) != 0))
            resamplerDescriptors.push_back (desc);

    for (const auto& desc : resamplerDescriptors)
    {
        // Re-derive the Section range from the loaded list.
        // Only setResamplerSections keeps them in step.
        // No projectState write, to avoid undo churn.
        graphModel.setResamplerSections (desc.id, desc.resamplerSections, desc.resamplerSelectedSection);

        if (desc.resamplerSelectedSection >= 0
            && desc.resamplerSelectedSection < (int) desc.resamplerSections.size())
            decodeAndPublishResamplerSection (desc.id, desc.resamplerSelectedSection);
    }
}

bool ProjectController::decodeAndPublishResamplerSection (NodeId id, int index)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return false;

    if (index < 0 || index >= (int) desc->resamplerSections.size())
        return false;

    const auto section = desc->resamplerSections[(size_t) index];   // copy: desc may be invalidated below.
    const juce::File file (section.samplePath);
    if (! file.existsAsFile())
    {
        juce::Logger::writeToLog ("ProjectController::decodeAndPublishResamplerSection: file no longer exists, "
                                  "leaving node " + juce::String (id) + " silent: " + section.samplePath);
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
    if (reader == nullptr)
    {
        juce::Logger::writeToLog ("ProjectController::decodeAndPublishResamplerSection: unreadable file, "
                                  "leaving node " + juce::String (id) + " silent: " + section.samplePath);
        return false;
    }

    auto* playback = dynamic_cast<ResamplerPlaybackProcessor*> (graphModel.getResamplerPlaybackProcessor (id));
    if (playback == nullptr)
        return false;

    // Publish the range plus look-back head, the layout
    // ResamplerPlaybackProcessor expects.
    const double rate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    const auto fileLength = reader->lengthInSamples;

    const auto startSample = (juce::int64) std::llround (section.startSeconds * rate);
    const auto preRollSamples = juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, startSample),
                                                           (juce::int64) std::llround (section.preRollSeconds * rate));
    const auto readFrom = juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, fileLength),
                                                      startSample - preRollSamples);
    const auto bodySamples = (juce::int64) std::llround (section.durationSeconds * rate);
    const auto available = juce::jmax<juce::int64> (0, fileLength - readFrom);
    const auto readCount = juce::jmin (available, preRollSamples + bodySamples);

    const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
    const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (readCount, std::numeric_limits<int>::max()));

    juce::AudioBuffer<float> buffer (numChannels, juce::jmax (1, numSamples));
    buffer.clear();
    if (numSamples > 0)
        reader->read (&buffer, 0, numSamples, readFrom, true, true);
    else
        buffer.setSize (numChannels, 0, false, false, true);

    playback->setSection (buffer, (double) preRollSamples / rate, rate);
    return true;
}

bool ProjectController::writeResamplerSectionSlice (const ResamplerSection& section, const juce::File& destination,
                                                    bool includePreRoll, juce::String& errorOut)
{
    const juce::File source (section.samplePath);
    if (! source.existsAsFile())
    {
        errorOut = "section file no longer exists on disk: " + source.getFullPathName();
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (source));
    if (reader == nullptr)
    {
        errorOut = "unreadable section file: " + source.getFullPathName();
        return false;
    }

    const double rate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    const auto fileLength = reader->lengthInSamples;

    const auto startSample = (juce::int64) std::llround (section.startSeconds * rate);
    const auto preRollSamples = includePreRoll
        ? juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, startSample),
                                      (juce::int64) std::llround (section.preRollSeconds * rate))
        : (juce::int64) 0;
    const auto readFrom = juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, fileLength),
                                                      startSample - preRollSamples);
    const auto bodySamples = (juce::int64) std::llround (section.durationSeconds * rate);
    const auto available = juce::jmax<juce::int64> (0, fileLength - readFrom);
    const auto readCount = juce::jmin (available, preRollSamples + bodySamples);

    if (readCount <= 0)
    {
        errorOut = "section range is empty in: " + source.getFullPathName();
        return false;
    }

    const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
    const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (readCount, std::numeric_limits<int>::max()));

    juce::AudioBuffer<float> buffer (numChannels, numSamples);
    reader->read (&buffer, 0, numSamples, readFrom, true, true);

    destination.deleteFile();
    std::unique_ptr<juce::OutputStream> stream (destination.createOutputStream());
    if (stream == nullptr)
    {
        errorOut = "cannot write to: " + destination.getFullPathName();
        return false;
    }

    juce::WavAudioFormat wavFormat;
    using Opts = juce::AudioFormatWriterOptions;
    const auto options = Opts{}.withSampleRate (rate).withNumChannels (numChannels)
                                .withBitsPerSample (32).withSampleFormat (Opts::SampleFormat::floatingPoint);
    auto writer = wavFormat.createWriterFor (stream, options);
    if (writer == nullptr)
    {
        errorOut = "format rejected writer creation for: " + destination.getFullPathName();
        return false;
    }

    writer->writeFromAudioSampleBuffer (buffer, 0, numSamples);
    writer.reset();   // flush and close before reading back.
    return true;
}

bool ProjectController::setResamplerSection (NodeId id, int index)
{
    if (refuseFrozenEdit (id, "setResamplerSection"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return false;

    if (index < 0 || index >= (int) desc->resamplerSections.size())
        return false;

    if (! decodeAndPublishResamplerSection (id, index))
        return false;

    // Re-fetch, robust against future changes.
    const auto sections = graphModel.getNodeDescriptor (id)->resamplerSections;
    graphModel.setResamplerSections (id, sections, index);
    projectState.setResamplerSections (id, sections, index);
    return true;
}

ProjectController::SampleWaveformWindow ProjectController::getResamplerSectionWaveform (NodeId id, int index, int buckets)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return {};

    if (index < 0 || index >= (int) desc->resamplerSections.size())
        return {};

    // Copy: `desc` points into graphModel's map.
    const auto section = desc->resamplerSections[(size_t) index];

    // A section is a RANGE, not the whole file.
    // The window matches playback's read, head included.
    if (section.durationSeconds <= 0.0)
        return getSampleWaveformWindow (section.samplePath, 0.0, 0.0, buckets);

    const auto preRoll = juce::jlimit (0.0, juce::jmax (0.0, section.startSeconds), section.preRollSeconds);
    const auto from = juce::jmax (0.0, section.startSeconds - preRoll);
    return getSampleWaveformWindow (section.samplePath, from, from + preRoll + section.durationSeconds, buckets);
}

double ProjectController::getResamplerAutoStartOffsetMs (NodeId id) const
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return 0.0;

    // The capture half knows the sample rate.
    auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (graphModel.getLiveProcessor (id));
    if (capture == nullptr)
        return 0.0;

    const double sampleRate = capture->getSampleRate();
    if (sampleRate <= 0.0)
        return 0.0;

    const double ms = (double) graphModel.getUpstreamAudioLatencySamples (id) / sampleRate * 1000.0;
    return juce::jlimit (-500.0, 500.0, ms);
}

bool ProjectController::deleteResamplerSection (NodeId id, int index)
{
    if (refuseFrozenEdit (id, "deleteResamplerSection"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return false;

    if (index < 0 || index >= (int) desc->resamplerSections.size())
        return false;

    auto sections = desc->resamplerSections;
    sections.erase (sections.begin() + index);

    int newSelected = desc->resamplerSelectedSection;
    if (sections.empty())
        newSelected = -1;
    else if (newSelected == index)
        newSelected = juce::jmin (index, (int) sections.size() - 1);
    else if (newSelected > index)
        --newSelected;

    graphModel.setResamplerSections (id, sections, newSelected);
    projectState.setResamplerSections (id, sections, newSelected);

    if (newSelected >= 0)
    {
        decodeAndPublishResamplerSection (id, newSelected);
    }
    else if (auto* playback = dynamic_cast<ResamplerPlaybackProcessor*> (graphModel.getResamplerPlaybackProcessor (id)))
    {
        playback->setSection ({}, 0.0, 44100.0);   // nothing selected: publish empty.
    }

    return true;
}

bool ProjectController::renameResamplerSection (NodeId id, int index, juce::String name)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return false;

    if (index < 0 || index >= (int) desc->resamplerSections.size())
        return false;

    auto sections = desc->resamplerSections;
    sections[(size_t) index].name = std::move (name);
    const int selected = desc->resamplerSelectedSection;

    graphModel.setResamplerSections (id, sections, selected);
    projectState.setResamplerSections (id, sections, selected);
    return true;
}

void ProjectController::triggerResamplerPlayback (NodeId id, bool on)
{
    if (refuseFrozenEdit (id, "triggerResamplerPlayback"))
        return;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return;

    if (auto* playback = dynamic_cast<ResamplerPlaybackProcessor*> (graphModel.getResamplerPlaybackProcessor (id)))
        playback->triggerFromUi (on);
}

bool ProjectController::exportResamplerSection (NodeId id, int index, const juce::File& destination)
{
    lastResamplerExportError.clear();

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
    {
        lastResamplerExportError = "not a Resampler node";
        return false;
    }

    if (index < 0 || index >= (int) desc->resamplerSections.size())
    {
        lastResamplerExportError = "section index out of range";
        return false;
    }

    // Cut the range, without the look-back head.
    return writeResamplerSectionSlice (desc->resamplerSections[(size_t) index], destination, false,
                                        lastResamplerExportError);
}

NodeId ProjectController::convertResamplerToSampler (NodeId id, bool replace, juce::Point<float> offset,
                                                      double sampleRate, int blockSize)
{
    juce::ignoreUnused (sampleRate, blockSize);

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return invalidNodeId;

    const int selected = desc->resamplerSelectedSection;
    if (selected < 0 || selected >= (int) desc->resamplerSections.size())
    {
        juce::Logger::writeToLog ("ProjectController::convertResamplerToSampler: no section selected on node "
                                  + juce::String (id));
        return invalidNodeId;
    }

    const auto section = desc->resamplerSections[(size_t) selected];

    // Sampler loads whole files, so cut a slice.
    // It KEEPS the look-back head for negative offsets.
    const auto sliceFolder = recordingsFolderForCurrentProject();
    if (! sliceFolder.createDirectory().wasOk())
    {
        juce::Logger::writeToLog ("ProjectController::convertResamplerToSampler: cannot create folder: "
                                   + sliceFolder.getFullPathName());
        return invalidNodeId;
    }

    const auto sliceName = section.name.isNotEmpty() ? section.name : juce::String ("Resample");
    const auto file = sliceFolder.getNonexistentChildFile (juce::File::createLegalFileName (sliceName), ".wav");

    juce::String sliceError;
    if (! writeResamplerSectionSlice (section, file, true, sliceError))
    {
        juce::Logger::writeToLog ("ProjectController::convertResamplerToSampler: " + sliceError);
        return invalidNodeId;
    }

    // Same clamp as writeResamplerSectionSlice.
    const double slicedPreRoll = juce::jlimit (0.0, juce::jmax (0.0, section.startSeconds), section.preRollSeconds);

    // Capture first: `desc` gets invalidated below.
    float playGainDb = 0.0f;
    float startOffsetMs = 0.0f;
    bool loopEnabled = false;
    for (const auto& param : desc->params)
    {
        if (param.id == ResamplerPlaybackProcessor::playGainParamId) playGainDb = param.defaultValue;
        else if (param.id == ResamplerPlaybackProcessor::startOffsetParamId) startOffsetMs = param.defaultValue;
        else if (param.id == ResamplerPlaybackProcessor::loopParamId) loopEnabled = param.defaultValue >= 0.5f;
    }
    const NodeId parentGroupId = desc->parentGroupId;
    const auto position = desc->canvasPosition + offset;

    const NodeId newId = addNode (NodeKind::Sampler, position, parentGroupId);

    if (! loadSample (newId, file))
    {
        removeNode (newId);
        juce::Logger::writeToLog ("ProjectController::convertResamplerToSampler: could not load "
                                  + file.getFullPathName() + " into the new Sampler node");
        return invalidNodeId;
    }

    const double slicedLength = slicedPreRoll + section.durationSeconds;
    const double startFraction = slicedLength > 0.0
        ? juce::jlimit (0.0, 1.0, (slicedPreRoll + (double) startOffsetMs / 1000.0) / slicedLength)
        : 0.0;

    // Fresh-node setup must not record automation.
    const juce::ScopedValueSetter<bool> suspendRecord (recordHookSuspended, true);
    setParam (newId, SamplerProcessor::startParamId, (float) startFraction);
    // Sampler's gain range is narrower, so clamp.
    setParam (newId, SamplerProcessor::gainParamId,
              juce::jlimit (SamplerProcessor::gainRange.minDb, SamplerProcessor::gainRange.maxDb, playGainDb));
    // One-Shot never loops, so loops use Classic mode.
    setParam (newId, SamplerProcessor::oneShotParamId, loopEnabled ? 0.0f : 1.0f);
    setParam (newId, SamplerProcessor::loopParamId, loopEnabled ? 1.0f : 0.0f);

    // Replace rewires Trigger In `(3)` to MIDI In `(1)`.
    // Audio Out stays `(2)`. Audio In edges drop, logged.
    if (replace)
    {
        std::vector<EdgeId> triggerEdges, audioOutEdges, droppedAudioInEdges;

        for (const auto& [edgeId, edge] : graphModel.getAllEdges())
        {
            if (edge.toNode == id && edge.toPort == 3)
                triggerEdges.push_back (edgeId);
            else if (edge.fromNode == id && edge.fromPort == 2)
                audioOutEdges.push_back (edgeId);
            else if (edge.toNode == id && edge.toPort == 1)
                droppedAudioInEdges.push_back (edgeId);
        }

        if (! droppedAudioInEdges.empty())
            juce::Logger::writeToLog ("ProjectController::convertResamplerToSampler: dropping "
                                      + juce::String ((int) droppedAudioInEdges.size())
                                      + " Audio In edge(s) on node " + juce::String (id) + " - Sampler has no audio input");

        for (const auto edgeId : triggerEdges)
        {
            const auto* edge = graphModel.getEdge (edgeId);
            if (edge == nullptr)
                continue;
            const NodeId fromNode = edge->fromNode;
            const PortId fromPort = edge->fromPort;
            disconnectEdge (edgeId);
            connectEdge (fromNode, fromPort, newId, 1);
        }

        for (const auto edgeId : audioOutEdges)
        {
            const auto* edge = graphModel.getEdge (edgeId);
            if (edge == nullptr)
                continue;
            const NodeId toNode = edge->toNode;
            const PortId toPort = edge->toPort;
            disconnectEdge (edgeId);
            connectEdge (newId, 2, toNode, toPort);
        }

        removeNode (id);
    }

    return newId;
}

ProjectController::ResamplerWaveformDelta ProjectController::getResamplerWaveform (NodeId id, int sinceCount) const
{
    ResamplerWaveformDelta result;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Resampler)
        return result;

    auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (graphModel.getLiveProcessor (id));
    if (capture == nullptr)
        return result;

    const auto delta = capture->getWaveformSince (sinceCount);
    result.ok = true;
    result.minPeaks = delta.minPeaks;
    result.maxPeaks = delta.maxPeaks;
    result.count = delta.count;
    result.generation = delta.generation;
    return result;
}

} // namespace loom
