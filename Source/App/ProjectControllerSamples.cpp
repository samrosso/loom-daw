// Sample-holding nodes: loading, decoding, decode cache.
// Also Audio Loop tracks and UI waveform windows.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/GranularProcessor.h"

#include <cmath>
#include <limits>
#include <unordered_set>

namespace loom
{

// False if `processor` holds no samples.
static bool pushSampleToProcessor (juce::AudioProcessor* processor, juce::AudioBuffer<float> buffer, double sampleRate)
{
    if (auto* sampler = dynamic_cast<SamplerProcessor*> (processor))
    {
        sampler->setSample (std::move (buffer), sampleRate);
        return true;
    }

    if (auto* granular = dynamic_cast<GranularProcessor*> (processor))
    {
        granular->setSample (std::move (buffer), sampleRate);
        return true;
    }

    return false;
}

bool ProjectController::loadSample (NodeId id, const juce::File& file, bool joinNodeAdd)
{
    if (refuseFrozenEdit (id, "loadSample"))
        return false;

    if (! loadSampleLive (id, file))
        return false;

    if (const auto* updated = graphModel.getNodeDescriptor (id))
        projectState.replaceNode (*updated, joinNodeAdd);

    return true;
}

bool ProjectController::loadSampleLive (NodeId id, const juce::File& file)
{
    lastSampleError.clear();

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || ! nodeKindHoldsSample (desc->kind))
    {
        lastSampleError = "not a Sampler or Granular node";
        return false;
    }

    if (! file.existsAsFile())
    {
        lastSampleError = "file does not exist: " + file.getFullPathName();
        return false;
    }

    const auto decoded = decodeSampleCached (file);
    if (! decoded.has_value())
    {
        lastSampleError = "unrecognized or unreadable audio file: " + file.getFullPathName();
        return false;
    }

    auto* processor = graphModel.getLiveProcessor (id);
    if (processor == nullptr)
    {
        lastSampleError = "node has no live processor";
        return false;
    }

    if (! pushSampleToProcessor (processor, juce::AudioBuffer<float> (*decoded->buffer), decoded->sampleRate))
    {
        lastSampleError = "node's live processor does not take a sample";
        return false;
    }

    graphModel.setSamplerSample (id, file.getFullPathName(), file.getFileName());
    return true;
}

void ProjectController::reloadLiveSamplerNodes (const std::unordered_set<NodeId>* only)
{
    // Snapshot first, like reloadLivePluginNodes().
    std::vector<NodeDescriptor> samplerDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (nodeKindHoldsSample (desc.kind) && desc.samplePath.isNotEmpty() && (only == nullptr || only->count (id) != 0))
            samplerDescriptors.push_back (desc);

    for (const auto& desc : samplerDescriptors)
    {
        const juce::File file (desc.samplePath);
        if (! file.existsAsFile())
        {
            juce::Logger::writeToLog ("ProjectController::reloadLiveSamplerNodes: file no longer exists, "
                                      "leaving node " + juce::String (desc.id) + " silent: " + desc.samplePath);
            continue;
        }

        const auto decoded = decodeSampleCached (file);
        if (! decoded.has_value())
        {
            juce::Logger::writeToLog ("ProjectController::reloadLiveSamplerNodes: unreadable file, "
                                      "leaving node " + juce::String (desc.id) + " silent: " + desc.samplePath);
            continue;
        }

        auto* processor = graphModel.getLiveProcessor (desc.id);
        if (processor == nullptr)
            continue;

        (void) pushSampleToProcessor (processor, juce::AudioBuffer<float> (*decoded->buffer), decoded->sampleRate);
    }
}

std::optional<ProjectController::DecodedSample> ProjectController::decodeSampleCached (const juce::File& file)
{
    const auto path = file.getFullPathName();
    const auto modified = file.getLastModificationTime();
    const auto fileSize = file.getSize();

    if (const auto it = sampleDecodeCache.find (path); it != sampleDecodeCache.end())
    {
        if (it->second.modified == modified && it->second.fileSize == fileSize)
        {
            it->second.lastUse = ++sampleDecodeUseCounter;
            return it->second;
        }

        sampleDecodeCache.erase (it);   // edited on disk since: decode again.
    }

    std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
    if (reader == nullptr)
        return std::nullopt;

    const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
    const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                        std::numeric_limits<int>::max()));

    auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, numSamples);
    reader->read (buffer.get(), 0, numSamples, 0, true, true);
    ++sampleDecodeCount;

    DecodedSample decoded { std::move (buffer), reader->sampleRate, modified, fileSize, ++sampleDecodeUseCounter };
    sampleDecodeCache[path] = decoded;

    // Evict LRU entries over budget, never the newest.
    const auto bytesOf = [] (const DecodedSample& s)
    {
        return static_cast<size_t> (s.buffer->getNumChannels()) * static_cast<size_t> (s.buffer->getNumSamples()) * sizeof (float);
    };

    size_t total = 0;
    for (const auto& [p, s] : sampleDecodeCache)
        total += bytesOf (s);

    while (total > sampleDecodeCacheBudgetBytes && sampleDecodeCache.size() > 1)
    {
        auto oldest = sampleDecodeCache.end();
        for (auto it = sampleDecodeCache.begin(); it != sampleDecodeCache.end(); ++it)
            if (it->first != path && (oldest == sampleDecodeCache.end() || it->second.lastUse < oldest->second.lastUse))
                oldest = it;

        total -= bytesOf (oldest->second);
        sampleDecodeCache.erase (oldest);
    }

    return decoded;
}

bool ProjectController::isSamplePathDecodeCached (const juce::String& path) const
{
    return sampleDecodeCache.find (juce::File (path).getFullPathName()) != sampleDecodeCache.end();
}

std::optional<ProjectController::AudioLoopCachedSample> ProjectController::resolveAudioLoopSample (const juce::File& file, bool reversed)
{
    const auto path = file.getFullPathName();

    if (! reversed)
    {
        if (const auto it = audioLoopSampleCache.find (path); it != audioLoopSampleCache.end())
        {
            // A missing file keeps its decoded audio.
            if (! file.existsAsFile()
                || (it->second.modified == file.getLastModificationTime() && it->second.fileSize == file.getSize()))
                return it->second;

            replacedAudioLoopBuffers.push_back (it->second.buffer);
            audioLoopSampleCache.erase (it);

            if (const auto old = audioLoopReversedSampleCache.find (path); old != audioLoopReversedSampleCache.end())
            {
                replacedAudioLoopBuffers.push_back (old->second.buffer);
                audioLoopReversedSampleCache.erase (old);
            }
        }

        if (! file.existsAsFile())
            return std::nullopt;

        const auto modified = file.getLastModificationTime();
        const auto fileSize = file.getSize();
        std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
        if (reader == nullptr)
            return std::nullopt;

        const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
        const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                            std::numeric_limits<int>::max()));

        auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, numSamples);
        reader->read (buffer.get(), 0, numSamples, 0, true, true);

        AudioLoopCachedSample cached { buffer, reader->sampleRate, modified, fileSize };
        audioLoopSampleCache[path] = cached;
        return cached;
    }

    // Built from the forward decode: one file read.
    // Forward first: a changed file drops the reversed copy.
    const auto forward = resolveAudioLoopSample (file, false);
    if (! forward)
        return std::nullopt;

    if (const auto it = audioLoopReversedSampleCache.find (path); it != audioLoopReversedSampleCache.end())
        return it->second;

    auto reversedBuffer = std::make_shared<juce::AudioBuffer<float>> (*forward->buffer);
    reversedBuffer->reverse (0, reversedBuffer->getNumSamples());

    AudioLoopCachedSample cached { reversedBuffer, forward->sampleRate };
    audioLoopReversedSampleCache[path] = cached;
    return cached;
}

std::vector<AudioLoopProcessor::ResolvedTrack> ProjectController::resolveAudioLoopTracks (const std::vector<AudioLoopTrackDescriptor>& tracks)
{
    std::vector<AudioLoopProcessor::ResolvedTrack> resolved;
    resolved.reserve (tracks.size());

    // Resolve solo once here. Mute beats solo.
    // The audio thread only sees `audible`.
    bool anySoloed = false;
    for (const auto& track : tracks)
        anySoloed = anySoloed || track.soloed;

    for (const auto& track : tracks)
    {
        AudioLoopProcessor::ResolvedTrack resolvedTrack;
        resolvedTrack.clips.reserve (track.clips.size());
        resolvedTrack.audible = ! track.muted && (! anySoloed || track.soloed);

        for (const auto& clip : track.clips)
        {
            AudioLoopProcessor::ResolvedClip resolvedClip;
            resolvedClip.startBeat = clip.startBeat;
            resolvedClip.lengthBeats = clip.lengthBeats;
            resolvedClip.stretchMode = clip.stretchMode;
            resolvedClip.stretchBpm = clip.stretchBpm;
            resolvedClip.sourceOffsetSeconds = clip.sourceOffsetSeconds;

            // Converted once here. -60 means EXACT silence.
            resolvedClip.gainLinear = clip.gainDb <= -60.0 ? 0.0 : juce::Decibels::decibelsToGain (clip.gainDb);
            resolvedClip.muted = clip.muted;
            resolvedClip.fadeInBeats = clip.fadeInBeats;
            resolvedClip.fadeInCurve = clip.fadeInCurve;
            resolvedClip.fadeOutBeats = clip.fadeOutBeats;
            resolvedClip.fadeOutCurve = clip.fadeOutCurve;
            resolvedClip.pitchRatio = std::pow (2.0, juce::jlimit (-24.0, 24.0, clip.pitchSemitones) / 12.0);

            if (clip.samplePath.isNotEmpty())
            {
                if (const auto cached = resolveAudioLoopSample (juce::File (clip.samplePath), clip.reversed))
                {
                    resolvedClip.sampleBuffer = cached->buffer.get();
                    resolvedClip.sourceSampleRate = cached->sampleRate;
                }
                else
                {
                    juce::Logger::writeToLog ("ProjectController::resolveAudioLoopTracks: unreadable/missing file, "
                                              "leaving clip silent: " + clip.samplePath);
                }
            }

            resolvedTrack.clips.push_back (resolvedClip);
        }

        resolved.push_back (std::move (resolvedTrack));
    }

    return resolved;
}

void ProjectController::reloadLiveAudioLoopNodes (const std::unordered_set<NodeId>* only)
{
    std::vector<NodeDescriptor> audioLoopDescriptors;
    for (const auto& [id, desc] : graphModel.getAllNodes())
        if (desc.kind == NodeKind::AudioLoop && (only == nullptr || only->count (id) != 0))
            audioLoopDescriptors.push_back (desc);

    for (const auto& desc : audioLoopDescriptors)
    {
        // Fresh processors have one bus; grow first.
        graphModel.reconcileAudioLoopTrackBuses (desc.id);

        if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (graphModel.getLiveProcessor (desc.id)))
        {
            audioLoop->setTracks (resolveAudioLoopTracks (desc.audioLoopTracks), desc.audioLoopLengthBeats);
            // A rebuilt processor starts out of arrangement mode.
            audioLoop->setArrangementMode (findArrangementAudioLoopLane (arrangement, desc.id) != nullptr);
        }
    }
}

namespace
{
    // Integer bucketing `bucket * numSamples / numBuckets`.
    // SamplerNode.tsx's look depends on it.
    // lo/hi start at 0, so silence reports [0, 0].
    void bucketWaveformPeaks (const juce::AudioBuffer<float>& buffer, int windowOffsetSamples, int numSamplesInWindow,
                               int numBuckets, std::vector<float>& outMinPeaks, std::vector<float>& outMaxPeaks)
    {
        const auto numChannels = buffer.getNumChannels();
        outMinPeaks.assign ((size_t) numBuckets, 0.0f);
        outMaxPeaks.assign ((size_t) numBuckets, 0.0f);

        for (int bucket = 0; bucket < numBuckets; ++bucket)
        {
            const juce::int64 startSample = (juce::int64) bucket * numSamplesInWindow / numBuckets;
            if (startSample >= numSamplesInWindow)
                continue;   // too few samples: keep [0, 0].

            const juce::int64 endSample = juce::jlimit<juce::int64> (startSample + 1, numSamplesInWindow,
                                                                       (juce::int64) (bucket + 1) * numSamplesInWindow / numBuckets);

            float lo = 0.0f, hi = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const auto range = buffer.findMinMax (ch, windowOffsetSamples + (int) startSample, (int) (endSample - startSample));
                lo = juce::jmin (lo, range.getStart());
                hi = juce::jmax (hi, range.getEnd());
            }

            outMinPeaks[(size_t) bucket] = lo;
            outMaxPeaks[(size_t) bucket] = hi;
        }
    }
}

ProjectController::SampleWaveformWindow ProjectController::getSampleWaveformWindow (const juce::String& path, double startSeconds,
                                                                                     double endSeconds, int buckets)
{
    SampleWaveformWindow result;
    if (path.isEmpty())
        return result;

    const auto numBuckets = juce::jlimit (16, 4096, buckets);
    const juce::File file (path);

    // Serve from cache if present, §3.3. Never grow it.
    if (const auto it = audioLoopSampleCache.find (file.getFullPathName()); it != audioLoopSampleCache.end())
    {
        const auto& cached = *it->second.buffer;
        const auto sampleRate = it->second.sampleRate;
        const auto totalSamples = cached.getNumSamples();
        if (sampleRate <= 0.0 || totalSamples <= 0)
            return result;

        const auto windowStartSample = juce::jlimit (0, totalSamples, juce::roundToInt (startSeconds * sampleRate));
        const auto windowEndSample = juce::jlimit (windowStartSample, totalSamples,
                                                     endSeconds <= 0.0 ? totalSamples : juce::roundToInt (endSeconds * sampleRate));

        bucketWaveformPeaks (cached, windowStartSample, windowEndSample - windowStartSample, numBuckets,
                              result.minPeaks, result.maxPeaks);

        result.durationSeconds = (double) totalSamples / sampleRate;
        result.windowStartSeconds = (double) windowStartSample / sampleRate;
        result.windowEndSeconds = (double) windowEndSample / sampleRate;
        result.ok = true;
        return result;
    }

    // Read only the span; never cache it.
    std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
    if (reader == nullptr || reader->sampleRate <= 0.0)
        return result;

    const auto totalSamples = static_cast<int> (juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                          std::numeric_limits<int>::max()));
    if (totalSamples <= 0)
        return result;

    const auto sampleRate = reader->sampleRate;
    const auto windowStartSample = juce::jlimit (0, totalSamples, juce::roundToInt (startSeconds * sampleRate));
    const auto windowEndSample = juce::jlimit (windowStartSample, totalSamples,
                                                 endSeconds <= 0.0 ? totalSamples : juce::roundToInt (endSeconds * sampleRate));
    const auto numSamplesInWindow = windowEndSample - windowStartSample;

    const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
    juce::AudioBuffer<float> scratch (numChannels, juce::jmax (1, numSamplesInWindow));
    if (numSamplesInWindow > 0)
        reader->read (&scratch, 0, numSamplesInWindow, windowStartSample, true, true);

    bucketWaveformPeaks (scratch, 0, numSamplesInWindow, numBuckets, result.minPeaks, result.maxPeaks);

    result.durationSeconds = (double) totalSamples / sampleRate;
    result.windowStartSeconds = (double) windowStartSample / sampleRate;
    result.windowEndSeconds = (double) windowEndSample / sampleRate;
    result.ok = true;
    return result;
}

bool ProjectController::isAudioLoopPathCached (const juce::String& path) const
{
    return audioLoopSampleCache.find (juce::File (path).getFullPathName()) != audioLoopSampleCache.end();
}

} // namespace loom
