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
    // Resampler node design: "Resample N.wav" auto-numbering - the exact
    // scan-fresh-every-call algorithm RecorderProcessor.cpp's own (file-
    // private) nextTakeFile() uses, duplicated here with a different
    // filename prefix since that helper isn't exported. Scanning fresh
    // rather than keeping an in-memory counter means numbering survives a
    // restart and never collides with a file a previous session created -
    // same rationale as Recorder's own takes, and the same shared-folder/
    // numbering-sequence tradeoff the design spec's own "Open risks"
    // section accepts.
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

    it->second.writer.reset();   // flushes and finalizes the header
    resamplerSessions.erase (it);
}

void ProjectController::beginResamplerSession (NodeId id, ResamplerCaptureProcessor& capture,
                                                const ResamplerCaptureProcessor::CaptureEvent& event)
{
    // A previous session that never saw its own SessionEnd (a graph rebuild
    // mid-capture, say) is closed rather than leaked.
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

    // The file starts at the pre-roll, not at the musical start: that is what
    // gives a negative Start Offset on the session's FIRST segment real audio
    // to reach back into. Every later segment's pre-roll allowance is simply
    // the previous segment's tail, already in the same continuous file.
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
        // The one failure this design can still have: the drain fell more
        // than the ring's whole capacity behind (see
        // ResamplerCaptureProcessor::maxRecordSeconds) and the audio is
        // genuinely gone. Say so through the flag the node's UI already
        // reads rather than writing whatever the ring happens to hold at
        // those indices now, and resync so the same lost range is never
        // requested again.
        capture.reportDrainOverrun();
        juce::Logger::writeToLog ("ProjectController::appendResamplerSessionAudio: capture ring lapped for node "
                                   + juce::String (id) + "; lost " + juce::String (numSamples) + " samples");
        session.writtenUpToAbs = toAbs;
        return;
    }

    session.writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples());

    // Flushed every time: WavAudioFormatWriter::flush() rewrites the header
    // and seeks back, so the session file is a readable WAV at all times.
    // That is what lets finishResamplerSegment() below decode a just-recorded
    // segment straight back out of the still-open file through the ONE decode
    // path every other section already uses, instead of needing a second
    // publish-from-memory path of its own.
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

    // The Length that cut this segment, not the length it came out at - a
    // partial differs in exactly the way the node's waveform canvas exists
    // to show. 0 for Free, which pushes no nominal length at all.
    section.nominalLengthBeats = event.lengthBeats;

    // A look-back allowance, not a copied head: however much of the
    // continuous session file sits in front of this segment's own start,
    // capped at the capture processor's own pre-roll window. For segment 1
    // that is the session's pre-roll; for every segment after it, it is the
    // previous segment's tail.
    section.preRollSeconds = juce::jmin ((double) ResamplerCaptureProcessor::preRollSeconds,
                                          section.startSeconds);

    auto sections = desc->resamplerSections;
    sections.push_back (section);
    const int newIndex = (int) sections.size() - 1;
    ++session.segmentCount;

    graphModel.setResamplerSections (id, sections, newIndex);
    projectState.setResamplerSections (id, sections, newIndex);

    // A freshly finalized segment becomes the selected, currently playable
    // one - the natural "just recorded this" default a resampling workflow
    // wants. Safe to swap under a running session precisely because playback
    // is muted for the whole of a capture (see ResamplerState::captureActive):
    // nothing can be sounding to swap out from under.
    decodeAndPublishResamplerSection (id, newIndex);
}

bool ProjectController::drainResamplerCaptures (std::vector<NodeId>* drainedNodeIds)
{
    bool drainedAny = false;

    // Snapshot ids first - the loop body below mutates graphModel's own
    // descriptor map (setResamplerSections), which iterating getAllNodes()
    // directly while mutating would be undefined behaviour.
    std::vector<NodeId> resamplerIds;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::Resampler)
            resamplerIds.push_back (id);

    for (const auto id : resamplerIds)
    {
        auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (graphModel.getLiveProcessor (id));
        if (capture == nullptr)
            continue;

        // Events FIRST, the write head second. Both are monotonic, and the
        // audio thread publishes the head (release) before pushing the event
        // that refers to it, so draining in this order guarantees every event
        // points at audio this drain is already allowed to read. The reverse
        // order does not - a block landing between the two reads would hand
        // us an event pointing past the head we captured.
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
            // Appending up to each event's own index before acting on it is
            // what keeps an unlikely stop-and-restart inside a single tick
            // landing in the right files rather than smearing across them.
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

        // Keep an open session's file current even between boundaries, so a
        // crash mid-segment costs at most one tick of audio rather than the
        // whole segment recorded so far.
        appendResamplerSessionAudio (id, *capture, writtenUpTo);
    }

    return drainedAny;
}

void ProjectController::reloadLiveResamplerNodes (const std::unordered_set<NodeId>* only)
{
    // Every live processor in scope is being rebuilt from scratch around us,
    // so no open session writer can still correspond to one. Close them
    // before anything else: a writer outliving the capture processor it was
    // reading from would append garbage at the next drain. A partial undo
    // rebuild leaves every other Resampler, and its session, running.
    std::vector<NodeId> sessionsToClose;
    for (const auto& [id, session] : resamplerSessions)
        if (only == nullptr || only->count (id) != 0)
            sessionsToClose.push_back (id);
    for (const auto id : sessionsToClose)
        closeResamplerSession (id);

    // Snapshot first, same rationale as reloadLiveSamplerNodes() above. EVERY
    // Resampler node is collected, not only the ones with a live selection to
    // decode - see the Section param re-derivation below, which every one of
    // them needs.
    std::vector<NodeDescriptor> resamplerDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::Resampler && (only == nullptr || only->count (id) != 0))
            resamplerDescriptors.push_back (desc);

    for (const auto& desc : resamplerDescriptors)
    {
        // Re-derive the Section param's range and value from the section list
        // that just came back off disk. GraphModel::setResamplerSections is
        // the ONLY place that keeps those two in step with the array, and a
        // project load / undo / redo rebuilds the descriptor straight from
        // ProjectState without ever going through it - the params come back
        // from their own persisted Param children, whose range was last
        // written when the node was created and has been stale ever since.
        // Deliberately GraphModel-only, with no matching projectState call:
        // this re-derives what the persisted section list already implies, so
        // writing it back would only add undo churn to a load.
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

    const auto section = desc->resamplerSections[(size_t) index];   // copy - desc may be invalidated below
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

    // A section is a RANGE of its session file, not the whole file (see
    // ResamplerSection's own comment). What gets published is that range
    // with its look-back head still in front of it, because that is the
    // layout ResamplerPlaybackProcessor expects: it resolves the bar line as
    // preRollSeconds into the published buffer, and Start Offset is measured
    // from there.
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
    writer.reset();   // flush/close before anyone reads it back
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

    // Re-fetch: decodeAndPublishResamplerSection only reads, so `desc`
    // above is still valid, but a fresh copy keeps this call site robust
    // against a future change to that method.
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

    // Copied before the call: getSampleWaveformWindow may touch the sample
    // cache, and `desc` is a pointer into graphModel's own descriptor map.
    const auto section = desc->resamplerSections[(size_t) index];

    // A section is a RANGE of its session file, not the whole file - one
    // armed pass writes every one of its segments into the same WAV. Asking
    // for the whole file (which is what this did while a section still meant
    // a file of its own) draws the entire session under every segment.
    //
    // The window matches decodeAndPublishResamplerSection's own read exactly,
    // look-back head included, so bucket 0 here is sample 0 of what the
    // playback processor holds - which is what lets the node's own bar line,
    // Start Offset and playhead be positioned against this waveform at all.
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

    // The node's own capture half already carries the live engine sample
    // rate it was prepared at (see ResamplerCaptureProcessor::getSampleRate's
    // own comment) - reused here rather than threading a sampleRate argument
    // through, since this is exactly the rate the capture it compensates for
    // ran at.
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
        playback->setSection ({}, 0.0, 44100.0);   // nothing left selected - publish an empty section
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

    // A straight file copy was right when every segment had its own file.
    // Since the length-slicing rework a segment is a RANGE of a shared
    // session file, so exporting one means cutting it out - without the
    // look-back head, since the user asked for the segment, not the segment
    // plus half a second of whatever preceded it.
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

    // Since the length-slicing rework a section is a RANGE of a shared
    // session file, and Sampler loads whole files by path - so Convert has
    // to materialise the cut. The slice KEEPS the look-back head, so a
    // negative Start Offset carried across below still has audio to reach
    // into; the Start fraction just below is computed against the sliced
    // file's own length, not the session's.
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

    // How much of the look-back head the slice actually got - the same clamp
    // writeResamplerSectionSlice applies, so the Start fraction below lines
    // up with the file that was really written.
    const double slicedPreRoll = juce::jlimit (0.0, juce::jmax (0.0, section.startSeconds), section.preRollSeconds);

    // Captured up front, before addNode()/loadSample() below can rehash
    // graphModel's own descriptor map and invalidate `desc`.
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

    // Setting up a fresh node is not a hand on a knob: no automation take.
    const juce::ScopedValueSetter<bool> suspendRecord (recordHookSuspended, true);
    setParam (newId, SamplerProcessor::startParamId, (float) startFraction);
    // Both gains are dB now; the Sampler range is narrower, so clamp.
    setParam (newId, SamplerProcessor::gainParamId,
              juce::jlimit (SamplerProcessor::gainRange.minDb, SamplerProcessor::gainRange.maxDb, playGainDb));
    // A Sampler One-Shot voice never loops (Ableton Simpler's own One-Shot
    // contract, see SamplerProcessor.h), so a looping section lands in
    // Classic mode with Loop on instead: it loops while the key is held.
    setParam (newId, SamplerProcessor::oneShotParamId, loopEnabled ? 0.0f : 1.0f);
    setParam (newId, SamplerProcessor::loopParamId, loopEnabled ? 1.0f : 0.0f);

    // Replace mode rewires this node's own edges onto the new Sampler
    // before deleting it — Trigger In (port 3) moves to Sampler's MIDI In
    // (port 1), Audio Out (port 2) moves to Sampler's own Audio Out (port
    // 2), and Audio In (port 1) edges are dropped (logged, never silently)
    // since Sampler has no audio input at all. See this method's own
    // header comment.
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
