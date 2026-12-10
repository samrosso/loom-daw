#pragma once

#include "TempoMap.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace loom
{

/**
    Tempo and position source, as a juce::AudioPlayHead.
    The graph hands it to every node and plugin.
    RT-safe: atomics and fixed-size maps only.

    Defaults to playing; tests rely on that.
    ProjectController stops it so projects open stopped.
    stop() rewinds to zero. Stopped never advances.

    The sample clock is truth; TempoMap derives beats.
*/
class TransportState final : public juce::AudioPlayHead
{
public:
    TransportState() : maps (std::make_unique<std::array<TempoMap, 3>>()) {}

    // Tempo at beat 0. Message thread.
    void setTempo (double newBpm) noexcept
    {
        bpm.store (newBpm, std::memory_order_relaxed);
        publishMap();
    }

    [[nodiscard]] double getTempo() const noexcept { return bpm.load (std::memory_order_relaxed); }

    // Message thread. Points sorted, beats and bars > 0.
    // Allocates only its own copy.
    // Three-argument form: bar 0 in N/4.
    void setTempoMap (std::vector<TempoPoint> points, int baseNumerator, std::vector<MeterChange> meters)
    {
        setTempoMap (std::move (points), baseNumerator, 4, std::move (meters));
    }

    void setTempoMap (std::vector<TempoPoint> points, int baseNumerator, int baseDenominator, std::vector<MeterChange> meters)
    {
        sourcePoints = std::move (points);
        sourceMeters = std::move (meters);
        sourceNumerator = baseNumerator;
        sourceDenominator = baseDenominator;
        publishMap();
    }

    // The map playing now. Audio or message thread.
    [[nodiscard]] const TempoMap& getActiveTempoMap() const noexcept
    {
        return (*maps)[(size_t) front.load (std::memory_order_acquire)];
    }

    // DESIGN NOTE: while audio drives, it adopts maps.
    // Passes then never see two maps.
    // Otherwise the writer adopts immediately.
    // A counter, so overlapping device and export work.
    void beginAudioThreadDriving() noexcept { audioDrivers.fetch_add (1, std::memory_order_acq_rel); }

    void endAudioThreadDriving() noexcept
    {
        if (audioDrivers.fetch_sub (1, std::memory_order_acq_rel) <= 1)
        {
            audioDrivers.store (0, std::memory_order_release);
            adoptPublishedMap();   // anything published meanwhile.
        }
    }

    // DESIGN NOTE: rate changes keep the song position.
    // It's parked as a beat seek, counting a jump.
    // Call with the audio thread stopped.
    void setSampleRate (double newSampleRate) noexcept
    {
        const double oldRate = sampleRate.load (std::memory_order_relaxed);
        const bool rateMoved = oldRate > 0.0 && newSampleRate > 0.0 && oldRate != newSampleRate
                            && bpm.load (std::memory_order_relaxed) > 0.0
                            && pendingSeekBeats.load (std::memory_order_acquire) < 0.0;

        if (rateMoved)
        {
            const int64_t waiting = pendingSeek.load (std::memory_order_acquire);
            const int64_t clock = samplePosition.load (std::memory_order_relaxed);

            if (waiting >= 0 || clock > 0)
            {
                const double beats = waiting >= 0
                                       ? getActiveTempoMap().beatAtSeconds ((double) waiting / oldRate)
                                       : ppqAtSample (clock);
                sampleRate.store (newSampleRate, std::memory_order_relaxed);
                requestSeekBeats (beats);
                return;
            }
        }

        sampleRate.store (newSampleRate, std::memory_order_relaxed);
    }

    // Clock and song agree at the top.
    //
    // DESIGN NOTE: with Link, play() only requests.
    // ExternalSync arms the start on the bar line.
    // Offline renders use playNow().
    void play() noexcept
    {
        if (startGate.load (std::memory_order_relaxed) && ! playing.load (std::memory_order_relaxed))
        {
            startRequested.store (true, std::memory_order_release);
            return;
        }
        playNow();
    }

    // Skips the start gate, for export and freeze.
    void playNow() noexcept
    {
        startRequested.store (false, std::memory_order_relaxed);
        armedStartHostSeconds.store (-1.0, std::memory_order_relaxed);
        armedStartCountdown.store (-1, std::memory_order_relaxed);
        if (samplePosition.load (std::memory_order_relaxed) == 0)
            originShift.store (0, std::memory_order_relaxed);
        playing.store (true, std::memory_order_relaxed);
    }

    // Rewinds to bar 1. Drops pending seeks and starts.
    void stop() noexcept
    {
        startRequested.store (false, std::memory_order_relaxed);
        armedStartHostSeconds.store (-1.0, std::memory_order_relaxed);
        armedStartCountdown.store (-1, std::memory_order_relaxed);
        playing.store (false, std::memory_order_relaxed);
        pendingSeek.store (-1, std::memory_order_relaxed);
        pendingSeekBeats.store (-1.0, std::memory_order_relaxed);
        samplePosition.store (0, std::memory_order_relaxed);
        originShift.store (0, std::memory_order_relaxed);
    }

    [[nodiscard]] bool isPlaying() const noexcept { return playing.load (std::memory_order_relaxed); }

    // After each rendered block. No-op while stopped,
    // except counting down an armed start.
    void advance (int numSamples) noexcept
    {
        if (playing.load (std::memory_order_relaxed))
        {
            samplePosition.fetch_add (numSamples, std::memory_order_relaxed);
            return;
        }

        auto remaining = armedStartCountdown.load (std::memory_order_acquire);
        if (remaining < 0)
            return;

        // CAS, not store: a racing Stop must win.
        const auto next = remaining - numSamples;
        if (next <= 0)
        {
            if (armedStartCountdown.compare_exchange_strong (remaining, -1, std::memory_order_acq_rel))
                startFromAudioThread();
        }
        else
        {
            armedStartCountdown.compare_exchange_strong (remaining, next, std::memory_order_acq_rel);
        }
    }

    // --- External sync: Settings > Sync, see ExternalSync -------------
    //
    // Message thread. > 0 overrides all song tempo.
    // 0 restores the project tempo. Meters still apply.
    void setTempoOverride (double overrideBpm) noexcept
    {
        const double next = overrideBpm > 0.0 ? overrideBpm : 0.0;
        if (next == tempoOverride)
            return;
        tempoOverride = next;
        publishMap();
    }

    [[nodiscard]] double getTempoOverride() const noexcept { return tempoOverride; }

    // Message thread. See play()'s start gate note.
    void setStartGate (bool on) noexcept { startGate.store (on, std::memory_order_relaxed); }
    [[nodiscard]] bool isStartGateOn() const noexcept { return startGate.load (std::memory_order_relaxed); }

    // Message thread: true once per gated play() call.
    [[nodiscard]] bool consumeStartRequest() noexcept
    {
        return startRequested.exchange (false, std::memory_order_acq_rel);
    }

    // A gated or armed start that has not happened yet.
    [[nodiscard]] bool isStartPending() const noexcept
    {
        return startRequested.load (std::memory_order_relaxed)
            || armedStartHostSeconds.load (std::memory_order_relaxed) >= 0.0
            || armedStartCountdown.load (std::memory_order_relaxed) >= 0;
    }

    // Message thread. Starts on the sample heard then.
    // Without a device, plays at once.
    void armStartAt (double audibleHostSeconds) noexcept
    {
        if (playing.load (std::memory_order_relaxed))
            return;
        if (audioDrivers.load (std::memory_order_acquire) <= 0)
        {
            playNow();
            autoStarted.store (true, std::memory_order_release);
            return;
        }
        armedStartHostSeconds.store (juce::jmax (0.0, audibleHostSeconds), std::memory_order_release);
    }

    // Device thread, before rendering. Arms the countdown.
    // Past starts play from the first sample.
    void serviceArmedStart (double audibleHostSeconds, int numSamples) noexcept
    {
        auto target = armedStartHostSeconds.load (std::memory_order_acquire);
        if (target < 0.0)
            return;

        const double sr = sampleRate.load (std::memory_order_relaxed);
        const double delay = (target - audibleHostSeconds) * sr;
        if (sr > 0.0 && delay >= (double) numSamples)
            return;

        if (! armedStartHostSeconds.compare_exchange_strong (target, -1.0, std::memory_order_acq_rel))
            return;   // a Stop got there first.

        if (playing.load (std::memory_order_relaxed))
            return;

        const auto samples = (int64_t) std::llround (juce::jmax (0.0, delay));
        if (samples <= 0)
            startFromAudioThread();
        else
            armedStartCountdown.store (samples, std::memory_order_release);
    }

    // Message thread: true once after an armed start.
    [[nodiscard]] bool consumeAutoStarted() noexcept
    {
        return autoStarted.exchange (false, std::memory_order_acq_rel);
    }

    // Message thread. An external clock owns the position.
    // So loop wrap and song-end stop are skipped.
    void setSongRegionSuspended (bool suspended) noexcept
    {
        songRegionSuspended.store (suspended, std::memory_order_relaxed);
    }

    // Last callback's end clock and audible time.
    // A seqlock: audio writes, message retries.
    struct SyncAnchor
    {
        double hostSeconds = 0.0;
        int64_t clockSample = 0;
        bool playing = false;
    };

    void stampSyncAnchor (double audibleHostSeconds) noexcept
    {
        anchorSequence.fetch_add (1, std::memory_order_acq_rel);
        anchorHostSeconds.store (audibleHostSeconds, std::memory_order_relaxed);
        anchorClockSample.store (samplePosition.load (std::memory_order_relaxed), std::memory_order_relaxed);
        anchorPlaying.store (playing.load (std::memory_order_relaxed), std::memory_order_relaxed);
        anchorSequence.fetch_add (1, std::memory_order_release);
    }

    [[nodiscard]] bool readSyncAnchor (SyncAnchor& out) const noexcept
    {
        for (int attempt = 0; attempt < 8; ++attempt)
        {
            const auto before = anchorSequence.load (std::memory_order_acquire);
            if (before == 0 || (before & 1u) != 0)
                continue;
            out.hostSeconds = anchorHostSeconds.load (std::memory_order_relaxed);
            out.clockSample = anchorClockSample.load (std::memory_order_relaxed);
            out.playing = anchorPlaying.load (std::memory_order_relaxed);
            std::atomic_thread_fence (std::memory_order_acquire);
            if (anchorSequence.load (std::memory_order_relaxed) == before)
                return true;
        }
        return false;
    }

    // Message thread. Extrapolated heard beat at `hostSeconds`.
    // False without an anchor or while stopped.
    [[nodiscard]] bool beatAtHostTime (double hostSeconds, double& beatOut) const noexcept
    {
        SyncAnchor a;
        const double sr = sampleRate.load (std::memory_order_relaxed);
        if (sr <= 0.0 || ! readSyncAnchor (a) || ! a.playing)
            return false;
        const auto sample = a.clockSample + (int64_t) std::llround ((hostSeconds - a.hostSeconds) * sr);
        beatOut = ppqAtSample (sample);
        return true;
    }

    // Audio thread: pass length, for ramp average tempo.
    void setPassLength (int numSamples) noexcept { passLength.store (numSamples, std::memory_order_relaxed); }

    // Pass length cap, 0 for none.
    // Set while a FeedbackDelay exists, for causality.
    // Message writes, audio reads.
    void setMaxPassLength (int numSamples) noexcept { maxPassLength.store (juce::jmax (0, numSamples), std::memory_order_relaxed); }
    [[nodiscard]] int getMaxPassLength() const noexcept { return maxPassLength.load (std::memory_order_relaxed); }

    // --- Arrangement panel: seek, loop region, end of song ---------------
    //
    // DESIGN NOTE: seek is a request.
    // The audio thread applies it between sub-blocks.
    // Works while stopped.
    void requestSeek (int64_t samples) noexcept
    {
        pendingSeekBeats.store (-1.0, std::memory_order_relaxed);
        pendingSeek.store (juce::jmax<int64_t> (0, samples), std::memory_order_release);
    }

    // Held in beats, converted with the playing map.
    void requestSeekBeats (double beats) noexcept
    {
        pendingSeek.store (-1, std::memory_order_relaxed);
        pendingSeekBeats.store (juce::jmax (0.0, beats), std::memory_order_release);
    }

    // Audio thread: adopts maps, then applies seeks.
    // True if a seek applied.
    bool applyPendingSeek() noexcept
    {
        adoptPublishedMap();

        // A seek also realigns clock and song.
        const auto beats = pendingSeekBeats.exchange (-1.0, std::memory_order_acq_rel);
        auto target = pendingSeek.exchange (-1, std::memory_order_acq_rel);
        if (beats >= 0.0)
            target = songSampleAtBeat (beats);
        if (target < 0)
            return false;

        originShift.store (0, std::memory_order_relaxed);
        samplePosition.store (juce::jmax<int64_t> (0, target), std::memory_order_relaxed);
        jumpCount.fetch_add (1, std::memory_order_relaxed);
        return true;
    }

    // Message thread. Stored in beats, so tempo-proof.
    //
    // DESIGN NOTE: independent atomics, no lock.
    // A torn read costs one sub-block.
    void setSongRegion (bool songEndOn, double songEndInBeats, bool loopOn,
                        double loopStartInBeats, double loopEndInBeats) noexcept
    {
        songEndBeats.store (juce::jmax (0.0, songEndInBeats), std::memory_order_relaxed);
        loopStartBeats.store (juce::jmax (0.0, loopStartInBeats), std::memory_order_relaxed);
        loopEndBeats.store (juce::jmax (0.0, loopEndInBeats), std::memory_order_relaxed);
        loopEnabled.store (loopOn, std::memory_order_relaxed);
        songEndEnabled.store (songEndOn, std::memory_order_relaxed);
    }

    [[nodiscard]] bool isSongEndEnabled() const noexcept { return songEndEnabled.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isLoopEnabled() const noexcept { return loopEnabled.load (std::memory_order_relaxed); }

    // Audio thread. Samples before loop end, song end
    // or tempo point. At least 1.
    [[nodiscard]] int samplesUntilBoundary (int maxSamples) const noexcept
    {
        if (maxSamples <= 1)
            return juce::jmax (1, maxSamples);

        // Stopped: only armed starts cut the pass.
        if (! playing.load (std::memory_order_relaxed))
        {
            const auto countdown = armedStartCountdown.load (std::memory_order_relaxed);
            return countdown > 0 ? (int) juce::jlimit<int64_t> (1, maxSamples, countdown) : maxSamples;
        }

        const int64_t pos = samplePosition.load (std::memory_order_relaxed);
        int64_t limit = maxSamples;

        if (const auto loopEnd = activeLoopEndSamples(); loopEnd > 0 && pos < loopEnd)
            limit = juce::jmin (limit, loopEnd - pos);

        if (songEndActive())
        {
            const auto songEnd = beatsToSamples (songEndBeats.load (std::memory_order_relaxed));
            if (songEnd > 0 && pos < songEnd)
                limit = juce::jmin (limit, songEnd - pos);
        }

        if (const auto tempoPoint = nextTempoPointSample (pos); tempoPoint > pos)
            limit = juce::jmin (limit, tempoPoint - pos);

        return (int) juce::jmax<int64_t> (1, limit);
    }

    // Audio thread, after advance(). Wraps or stops.
    // Wraps only if the pass started before loop end.
    void handleBoundaryAfterAdvance (int64_t positionBeforeAdvance) noexcept
    {
        if (! playing.load (std::memory_order_relaxed))
            return;

        const int64_t pos = samplePosition.load (std::memory_order_relaxed);
        const auto loopEnd = activeLoopEndSamples();

        if (loopEnd > 0 && positionBeforeAdvance < loopEnd && pos >= loopEnd)
        {
            // In song samples, like a seek.
            const auto shift = originShift.load (std::memory_order_relaxed);
            const auto loopStart = songSampleAtBeat (loopStartBeats.load (std::memory_order_relaxed));
            originShift.store (0, std::memory_order_relaxed);
            samplePosition.store (juce::jlimit<int64_t> (0, juce::jmax<int64_t> (0, loopEnd + shift - 1), loopStart),
                                  std::memory_order_relaxed);
            jumpCount.fetch_add (1, std::memory_order_relaxed);
            return;
        }

        if (songEndActive())
        {
            const auto songEnd = beatsToSamples (songEndBeats.load (std::memory_order_relaxed));
            if (songEnd > 0 && pos >= songEnd)
            {
                stop();
                jumpCount.fetch_add (1, std::memory_order_relaxed);
                autoStopped.store (true, std::memory_order_release);
            }
        }
    }

    // Bumped on seeks, loop wraps and song-end stops.
    [[nodiscard]] uint32_t getJumpCount() const noexcept { return jumpCount.load (std::memory_order_relaxed); }

    // --- Phased rendering: the held segment view --------------------------
    //
    // DESIGN NOTE: post nodes render after the clock moved.
    // The held view shows them the segment start.
    // Writers and isPlaying/getJumpCount stay live.
    // Message readers may see one callback stale.
    struct PassView
    {
        int64_t samplePosition = 0;
        int64_t originShift = 0;
        bool playing = false;
        int passLength = 0;
        uint32_t jumpCount = 0;
    };

    [[nodiscard]] PassView capturePassView() const noexcept
    {
        PassView v;
        v.samplePosition = samplePosition.load (std::memory_order_relaxed);
        v.originShift = originShift.load (std::memory_order_relaxed);
        v.playing = playing.load (std::memory_order_relaxed);
        v.passLength = passLength.load (std::memory_order_relaxed);
        v.jumpCount = jumpCount.load (std::memory_order_relaxed);
        return v;
    }

    void holdPassView (const PassView& v) noexcept
    {
        heldPosition.store (v.samplePosition, std::memory_order_relaxed);
        heldOriginShift.store (v.originShift, std::memory_order_relaxed);
        heldPlaying.store (v.playing, std::memory_order_relaxed);
        heldPassLength.store (v.passLength, std::memory_order_relaxed);
        heldJumpCount.store (v.jumpCount, std::memory_order_relaxed);
        viewHeld.store (true, std::memory_order_release);
    }

    void releasePassView() noexcept { viewHeld.store (false, std::memory_order_release); }

    // Held view if any, else live. For Metronome.
    [[nodiscard]] PassView getReaderView() const noexcept { return readerView(); }

    // Message thread: true once after song-end auto-stop.
    // Lets takes finalize and the UI update.
    [[nodiscard]] bool consumeAutoStopped() noexcept
    {
        return autoStopped.exchange (false, std::memory_order_acq_rel);
    }

    // CLOCK sample where the song reaches `beats`.
    [[nodiscard]] int64_t beatsToSamples (double beats) const noexcept
    {
        const double bpmValue = bpm.load (std::memory_order_relaxed);
        const double sr = sampleRate.load (std::memory_order_relaxed);
        if (bpmValue <= 0.0 || sr <= 0.0)
            return 0;
        return songSampleAtBeat (beats) - originShift.load (std::memory_order_relaxed);
    }

    // Single tempo and no rebase since seek.
    [[nodiscard]] bool isPlainClock() const noexcept
    {
        return getActiveTempoMap().hasConstantTempo() && readerView().originShift == 0;
    }

    // Song beat at `samples`, bit-exact with getPosition().
    // See BlockPpq.h.
    [[nodiscard]] double ppqAtSample (int64_t samples) const noexcept
    {
        const double sr = sampleRate.load (std::memory_order_relaxed);
        const double bpmValue = bpm.load (std::memory_order_relaxed);
        if (sr <= 0.0)
            return 0.0;
        const double seconds = static_cast<double> (samples + readerView().originShift) / sr;
        return bpmValue > 0.0 ? getActiveTempoMap().beatAtSeconds (seconds) : seconds * bpmValue / 60.0;
    }

    [[nodiscard]] int64_t getSamplePosition() const noexcept { return samplePosition.load (std::memory_order_relaxed); }
    [[nodiscard]] double getSampleRate() const noexcept { return sampleRate.load (std::memory_order_relaxed); }

    juce::Optional<PositionInfo> getPosition() const override
    {
        const double sr = sampleRate.load (std::memory_order_relaxed);
        const auto view = readerView();
        const int64_t samples = view.samplePosition;
        const double bpmValue = bpm.load (std::memory_order_relaxed);
        const bool isPlayingNow = view.playing;

        PositionInfo info;
        info.setBpm (bpmValue);
        info.setTimeInSamples (samples);
        info.setIsPlaying (isPlayingNow);

        if (sr > 0.0)
        {
            // Song time, matching export. timeInSamples stays the clock.
            const double seconds = static_cast<double> (samples + view.originShift) / sr;
            info.setTimeInSeconds (seconds);

            if (bpmValue <= 0.0)
            {
                info.setPpqPosition (seconds * bpmValue / 60.0);
                return juce::makeOptional (info);
            }

            const auto& map = getActiveTempoMap();
            const double ppq = map.beatAtSeconds (seconds);
            info.setPpqPosition (ppq);

            // Inside ramps, the pass average tempo.
            double tempoNow = map.bpmAtBeat (ppq);
            if (map.isRampAtBeat (ppq))
            {
                const int n = view.passLength;
                if (n > 0)
                {
                    const double endPpq = ppqAtSample (samples + n);
                    tempoNow = (endPpq - ppq) * 60.0 * sr / (double) n;
                }
            }
            info.setBpm (tempoNow);

            const auto bar = map.barAt (ppq);
            info.setTimeSignature (TimeSignature { bar.numerator, bar.denominator });
            info.setBarCount (bar.bar);
            info.setPpqPositionOfLastBarStart (bar.startBeat);
        }

        return juce::makeOptional (info);
    }

private:
    // Loop end in samples, or 0 when loop is invalid.
    [[nodiscard]] int64_t activeLoopEndSamples() const noexcept
    {
        if (! loopEnabled.load (std::memory_order_relaxed) || songRegionSuspended.load (std::memory_order_relaxed))
            return 0;

        const double start = loopStartBeats.load (std::memory_order_relaxed);
        const double end = loopEndBeats.load (std::memory_order_relaxed);
        if (end <= start)
            return 0;

        return beatsToSamples (end);
    }

    [[nodiscard]] bool songEndActive() const noexcept
    {
        return songEndEnabled.load (std::memory_order_relaxed) && ! songRegionSuspended.load (std::memory_order_relaxed);
    }

    // Audio thread: an armed start reached its sample.
    void startFromAudioThread() noexcept
    {
        if (samplePosition.load (std::memory_order_relaxed) == 0)
            originShift.store (0, std::memory_order_relaxed);
        playing.store (true, std::memory_order_relaxed);
        autoStarted.store (true, std::memory_order_release);
    }

    // Song sample, clock plus originShift, at `beats`.
    // Floors, so beat windows from here include `beats`.
    [[nodiscard]] int64_t songSampleAtBeat (double beats) const noexcept
    {
        const double sr = sampleRate.load (std::memory_order_relaxed);
        if (bpm.load (std::memory_order_relaxed) <= 0.0 || sr <= 0.0)
            return 0;
        return (int64_t) std::floor (getActiveTempoMap().secondsAtBeat (beats) * sr + 1.0e-6);
    }

    // First tempo point's clock sample after `pos`, or -1.
    [[nodiscard]] int64_t nextTempoPointSample (int64_t pos) const noexcept
    {
        const auto& map = getActiveTempoMap();
        if (map.hasConstantTempo() || sampleRate.load (std::memory_order_relaxed) <= 0.0
            || bpm.load (std::memory_order_relaxed) <= 0.0)
            return -1;

        // A point's own sample may floor just before it.
        double beat = ppqAtSample (pos);
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            const double next = map.nextTempoPointAfter (beat);
            if (! std::isfinite (next))
                return -1;
            // Nearest, so the new tempo is reported promptly.
            const auto s = (int64_t) std::llround (map.secondsAtBeat (next) * sampleRate.load (std::memory_order_relaxed))
                           - originShift.load (std::memory_order_relaxed);
            if (s > pos)
                return s;
            beat = next;
        }
        return -1;
    }

    // Writer: builds into its slot, then publishes.
    //
    // DESIGN NOTE: triple buffer; the reader owns `front`.
    // It holds a map across a whole pass.
    // The message thread may read `front` too.
    void publishMap() noexcept
    {
        auto& target = (*maps)[(size_t) back];
        if (tempoOverride > 0.0)
            target.build (tempoOverride, nullptr, 0,
                          sourceNumerator, sourceDenominator, sourceMeters.data(), (int) sourceMeters.size());
        else
            target.build (bpm.load (std::memory_order_relaxed),
                          sourcePoints.data(), (int) sourcePoints.size(),
                          sourceNumerator, sourceDenominator, sourceMeters.data(), (int) sourceMeters.size());
        back = middle.exchange (back | dirtyFlag, std::memory_order_acq_rel) & slotMask;

        if (audioDrivers.load (std::memory_order_acquire) <= 0)
            adoptPublishedMap();
    }

    // DESIGN NOTE: map edits keep the song BEAT.
    // Only originShift moves; the clock stays continuous.
    // So tempo edits never read as seeks.
    bool adoptPublishedMap() noexcept
    {
        if ((middle.load (std::memory_order_acquire) & dirtyFlag) == 0)
            return false;

        const int oldFront = front.load (std::memory_order_relaxed);
        const double sr = sampleRate.load (std::memory_order_relaxed);
        const int64_t pos = samplePosition.load (std::memory_order_relaxed);
        const int64_t shift = originShift.load (std::memory_order_relaxed);
        const bool rebase = (pos != 0 || shift != 0) && sr > 0.0 && bpm.load (std::memory_order_relaxed) > 0.0;

        // Read the old map while still owning it.
        const double beatBefore = rebase ? (*maps)[(size_t) oldFront].beatAtSeconds (static_cast<double> (pos + shift) / sr)
                                         : 0.0;

        const int newFront = middle.exchange (oldFront, std::memory_order_acq_rel) & slotMask;
        front.store (newFront, std::memory_order_release);

        if (rebase)
        {
            const auto songNow = (int64_t) std::llround ((*maps)[(size_t) newFront].secondsAtBeat (beatBefore) * sr);
            originShift.store (songNow - pos, std::memory_order_relaxed);
        }
        return true;
    }

    static constexpr int slotMask = 3;
    static constexpr int dirtyFlag = 4;

    std::unique_ptr<std::array<TempoMap, 3>> maps;
    std::atomic<int> front { 0 };      // the reader's slot.
    std::atomic<int> middle { 1 };     // hand-off slot, | dirtyFlag when fresh.
    int back = 2;                      // writer's slot, message thread only.
    std::atomic<int> audioDrivers { 0 };

    // Message thread: what every rebuild starts from.
    std::vector<TempoPoint> sourcePoints;
    std::vector<MeterChange> sourceMeters;
    int sourceNumerator = 4;
    int sourceDenominator = 4;
    double tempoOverride = 0.0;   // message thread, see setTempoOverride.

    // External sync, see play()'s start gate and armStartAt.
    std::atomic<bool> startGate { false };
    std::atomic<bool> startRequested { false };
    std::atomic<double> armedStartHostSeconds { -1.0 };
    std::atomic<int64_t> armedStartCountdown { -1 };
    std::atomic<bool> autoStarted { false };
    std::atomic<bool> songRegionSuspended { false };
    std::atomic<uint32_t> anchorSequence { 0 };
    std::atomic<double> anchorHostSeconds { 0.0 };
    std::atomic<int64_t> anchorClockSample { 0 };
    std::atomic<bool> anchorPlaying { false };

    std::atomic<double> bpm { 120.0 };
    std::atomic<double> sampleRate { 44100.0 };
    std::atomic<int64_t> samplePosition { 0 };   // the clock.
    std::atomic<int64_t> originShift { 0 };      // song minus clock samples, see adoptPublishedMap.
    std::atomic<bool> playing { true };
    std::atomic<int> passLength { 0 };
    std::atomic<int> maxPassLength { 0 };

    std::atomic<int64_t> pendingSeek { -1 };   // -1 = no seek waiting.
    std::atomic<double> pendingSeekBeats { -1.0 };
    std::atomic<double> songEndBeats { 0.0 };
    std::atomic<double> loopStartBeats { 0.0 };
    std::atomic<double> loopEndBeats { 0.0 };
    std::atomic<bool> loopEnabled { false };
    std::atomic<bool> songEndEnabled { false };
    std::atomic<uint32_t> jumpCount { 0 };
    std::atomic<bool> autoStopped { false };

    // The held segment view, see holdPassView.
    std::atomic<bool> viewHeld { false };
    std::atomic<int64_t> heldPosition { 0 }, heldOriginShift { 0 };
    std::atomic<bool> heldPlaying { false };
    std::atomic<int> heldPassLength { 0 };
    std::atomic<uint32_t> heldJumpCount { 0 };

    // Held view if any, else live state.
    [[nodiscard]] PassView readerView() const noexcept
    {
        if (! viewHeld.load (std::memory_order_acquire))
            return capturePassView();

        PassView v;
        v.samplePosition = heldPosition.load (std::memory_order_relaxed);
        v.originShift = heldOriginShift.load (std::memory_order_relaxed);
        v.playing = heldPlaying.load (std::memory_order_relaxed);
        v.passLength = heldPassLength.load (std::memory_order_relaxed);
        v.jumpCount = heldJumpCount.load (std::memory_order_relaxed);
        return v;
    }
};

} // namespace loom
