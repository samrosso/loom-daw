// Sample-holding nodes: loading and decoding files, the decode cache,
// Audio Loop track resolution and waveform windows for the UI.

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

// Hands a decoded file to the live processor of a nodeKindHoldsSample kind.
// False when `processor` is not one, so the caller can report it.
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
    // Snapshot first, same rationale as reloadLivePluginNodes() — this loop
    // only reads graphModel, but matching that precedent keeps the two
    // reload passes obviously parallel to read side by side.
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

        sampleDecodeCache.erase (it);   // edited on disk since: decode again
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

    // Evict least recently used entries over budget, never the one just added.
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
            return it->second;

        if (! file.existsAsFile())
            return std::nullopt;

        std::unique_ptr<juce::AudioFormatReader> reader (sampleFormatManager.createReaderFor (file));
        if (reader == nullptr)
            return std::nullopt;

        const auto numChannels = juce::jmax (1, static_cast<int> (reader->numChannels));
        const auto numSamples = static_cast<int> (juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                            std::numeric_limits<int>::max()));

        auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, numSamples);
        reader->read (buffer.get(), 0, numSamples, 0, true, true);

        AudioLoopCachedSample cached { buffer, reader->sampleRate };
        audioLoopSampleCache[path] = cached;
        return cached;
    }

    if (const auto it = audioLoopReversedSampleCache.find (path); it != audioLoopReversedSampleCache.end())
        return it->second;

    // Built from the forward cache's own decode (one file read, shared by
    // both directions) rather than decoding `file` a second time - see
    // audioLoopReversedSampleCache's own comment (ProjectController.h).
    const auto forward = resolveAudioLoopSample (file, false);
    if (! forward)
        return std::nullopt;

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

    // AudioLoop editor Tier 1 §2.4: solo resolution happens once here, not
    // per track, so every track's own `audible` can see whether ANY track on
    // this node is soloed. Mute beats solo on the same track - the standard
    // behavior everywhere. The audio thread never scans for solo state
    // itself; it only ever sees the resolved `audible` flag (ResolvedTrack::
    // audible).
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

            // gainDb -> linear is converted exactly once here, on the
            // message thread - the audio thread never calls
            // Decibels::decibelsToGain (AudioLoopClipDescriptor::gainDb's
            // own comment, GraphTypes.h). -60 is a sentinel treated as EXACT
            // silence, not merely a very quiet gain (decibelsToGain(-60.0)
            // alone would still be a small nonzero number).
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
        // A live processor rebuilt from scratch by loadInto() always starts
        // with exactly one track bus - grow it to match before publishing
        // any clip data. See GraphModel::reconcileAudioLoopTrackBuses's own
        // comment for why no other node kind needs this.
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
    // Shared by ProjectController::getSampleWaveformWindow's two source
    // branches (an already-cached whole-file buffer vs. a scratch buffer
    // holding just the requested span) — buckets `[0, numSamplesInWindow)`
    // relative to `windowOffsetSamples` into `buffer`, using the exact same
    // integer arithmetic the deleted computeSampleWaveform() used
    // (`bucket * numSamples / numBuckets`), so a whole-file window at
    // buckets == 256 stays bit-identical to that old call (AudioLoop editor
    // Tier 1 §3.4 — offset 0, numSamplesInWindow == the whole file's own
    // sample count reduces every index computed here to exactly what the
    // old fixed loop computed). SamplerNode.tsx's visualizer depends on
    // this not changing appearance. `lo`/`hi` are seeded at 0 and widened
    // by jmin/jmax exactly like the old per-bucket loop, not left at
    // whatever a smaller window's own natural range would be, so a silent/
    // near-silent bucket still reports a real [0, 0] rather than float
    // garbage.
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
                continue;   // shorter than numBuckets samples - leave this bucket's [0, 0] default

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

    // §3.3: served from the already-decoded cache with no disk read at all
    // when this path is one an AudioLoop clip already resolved through
    // resolveAudioLoopSample() - a peaks request must never itself grow
    // that cache (see audioLoopSampleCache's own comment); only clip
    // resolution is allowed to do that.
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

    // Not cached - read ONLY the requested span from a fresh reader,
    // discarded at the end of this call. Never inserted into
    // audioLoopSampleCache - see that field's own comment (ProjectController.h).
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
