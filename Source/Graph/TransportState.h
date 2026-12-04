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
    M10: the project's tempo/position source, and the mechanism a piano-roll
    node uses to know "where" it is in beats.

    Rather than inventing a bespoke side-channel for this, it's a real
    juce::AudioPlayHead handed to the live AudioProcessorGraph via
    GraphModel's constructor (graph.setPlayHead(&transport)). Confirmed by
    reading juce_AudioProcessorGraph.cpp (NodeOp::process) that the graph
    calls processor.setPlayHead(...) on every child node before each block —
    so this one object is also what any host-tempo-aware hosted VST3/CLAP
    synth sees via its own getPlayHead(), for free, not just PianoRollProcessor.

    RT-safe by construction for both directions: setTempo()/play()/stop()/
    advance() (writer side, message thread and audio thread respectively) and
    getPosition() (reader side, any node's processBlock) only ever touch
    plain atomics and fixed-size tempo maps — no lock, no allocation,
    matching §2.3.

    Play/stop transport: playing starts true at the class level — plenty of
    call sites (audio-selftest's standalone graph, and the many *Tests.cpp
    files that bind a bare TransportState straight to a processor under
    test, e.g. PianoRollProcessorTests.cpp/AudioLoopProcessorTests.cpp) rely
    on that default so they can drive advance()/processBlock() without an
    extra play() call. Product-level "project opens stopped" behavior is
    layered on top instead, at the ProjectController level — its
    constructor, newProject(), and loadProjectFromFile() each call stop()
    explicitly, so a freshly launched, newly created, or freshly loaded
    project always opens stopped and the user presses Play to start sound.
    stop() also resets the sample clock to zero (a classic two-button
    tape-transport model, not play/pause) so repeated Stop presses are
    idempotent and Play always resumes from the top. advance() is a no-op
    while stopped, so the position genuinely freezes rather than merely
    being reported frozen — this is what makes it safe for a reader like
    PianoRollProcessor to gate on getIsPlaying() and otherwise ignore
    position while stopped, rather than having to notice "hasn't the
    position stopped changing" itself.

    Tempo and meter maps: the sample clock stays the one source of truth,
    and a TempoMap (the project tempo at beat 0, the arrangement's tempo
    points, its time signature changes) turns it into beats, bars and the
    tempo of the moment. With no tempo points every conversion is bit for
    bit the old single-tempo formula; see TempoMap's own DESIGN NOTE.
*/
class TransportState final : public juce::AudioPlayHead
{
public:
    TransportState() : maps (std::make_unique<std::array<TempoMap, 3>>()) {}

    // The project tempo: the tempo at beat 0, and everywhere when the song
    // has no tempo points. Message thread.
    void setTempo (double newBpm) noexcept
    {
        bpm.store (newBpm, std::memory_order_relaxed);
        publishMap();
    }

    [[nodiscard]] double getTempo() const noexcept { return bpm.load (std::memory_order_relaxed); }

    // Message thread. The arrangement's tempo points (sorted, beats > 0) and
    // meter (bar 0's numerator and denominator plus later changes, sorted,
    // bar > 0), built on top of the project tempo. Allocates only to keep
    // its own copy; later setTempo() calls rebuild from that copy without
    // allocating. The three-argument form puts bar 0 in N/4.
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

    // The map the audio thread plays against right now. Audio thread, or
    // the message thread; see the hand-off DESIGN NOTE below.
    [[nodiscard]] const TempoMap& getActiveTempoMap() const noexcept
    {
        return (*maps)[(size_t) front.load (std::memory_order_acquire)];
    }

    // DESIGN NOTE, who adopts a new map: while an audio device (or the song
    // export) drives this transport, only that thread adopts a new map, at
    // the top of a pass (applyPendingSeek), so a pass never sees two maps.
    // With nothing driving it (no device yet, unit tests binding a bare
    // TransportState) the writer adopts on the spot. LoomAudioEngine and
    // SongExporter bracket their rendering with these calls; a counter, so
    // a device restart overlapping an export can't strand either.
    void beginAudioThreadDriving() noexcept { audioDrivers.fetch_add (1, std::memory_order_acq_rel); }

    void endAudioThreadDriving() noexcept
    {
        if (audioDrivers.fetch_sub (1, std::memory_order_acq_rel) <= 1)
        {
            audioDrivers.store (0, std::memory_order_release);
            adoptPublishedMap();   // anything published while it ran
        }
    }

    // DESIGN NOTE, a rate change keeps the song position: the clock counts
    // samples at the old rate, so storing the new rate alone moved the
    // playhead (bar 50 at 48k read as bar ~54 at 44.1k), could skip past
    // the loop end or the song end, and no jump was reported to recorders.
    // The position, or a sample seek still waiting, is converted to beats
    // at the old rate and parked as a beat seek; the next pass applies it
    // at the new rate and counts it as a jump. Callers change the rate with
    // the audio thread stopped (audioDeviceAboutToStart, offline render).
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

    // At the top, the clock and the song agree: a rebase that raced a Stop
    // can't leave the next Play starting anywhere but bar 1.
    //
    // DESIGN NOTE, the start gate: with Ableton Link on (ExternalSync), a
    // Play must wait for the session's next bar line. play() then only
    // parks a request (consumeStartRequest) and ExternalSync arms the start
    // at the right moment (armStartAt). Every user-facing Play goes through
    // ProjectController::play() into here, so all of them obey it. An
    // offline render that owns the transport calls playNow() instead.
    void play() noexcept
    {
        if (startGate.load (std::memory_order_relaxed) && ! playing.load (std::memory_order_relaxed))
        {
            startRequested.store (true, std::memory_order_release);
            return;
        }
        playNow();
    }

    // Starts at once, past any start gate. Song export and freeze use it.
    void playNow() noexcept
    {
        startRequested.store (false, std::memory_order_relaxed);
        armedStartHostSeconds.store (-1.0, std::memory_order_relaxed);
        armedStartCountdown.store (-1, std::memory_order_relaxed);
        if (samplePosition.load (std::memory_order_relaxed) == 0)
            originShift.store (0, std::memory_order_relaxed);
        playing.store (true, std::memory_order_relaxed);
    }

    // Resets position to the top rather than merely pausing - see this
    // class's own comment for why (two-button transport, not play/pause).
    // Also drops a seek still waiting for the audio thread: Stop always
    // means bar 1, even right after a ruler click. Drops a gated or armed
    // start too.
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

    // Called once per audio callback, after the block that was just
    // processed against the pre-advance position — see LoomAudioEngine's
    // call site for why this runs after graph.processBlock(), not before.
    // A no-op while stopped - see this class's own comment - except that it
    // counts down an armed start, which samplesUntilBoundary already made
    // land exactly on a pass edge.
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

        // CAS, not a store: a Stop racing this must win, never be undone.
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

    // --- External sync: Settings > Sync (Source/Sync/ExternalSync) --------
    //
    // Message thread. > 0 plays the whole song at this tempo, ignoring the
    // project tempo and every tempo point, while Ableton Link or an external
    // MIDI clock leads. 0 hands the tempo back to the project. The project
    // tempo (getTempo) and the tempo map's source are never touched, so
    // switching sync off restores the song exactly. Meters still apply.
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

    // Message thread. Starts playback on the sample that becomes audible at
    // `audibleHostSeconds` (Time::getMillisecondCounterHiRes() / 1000). The
    // device callback turns it into a sample countdown, see
    // serviceArmedStart. With no device running there is no audible time to
    // aim at, so it plays at once.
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

    // Device callback thread, before rendering. `audibleHostSeconds` is
    // when this callback's first sample will be heard. Arms the countdown
    // once the start falls inside this callback; a start already in the
    // past plays from the first sample.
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
            return;   // a Stop got there first

        if (playing.load (std::memory_order_relaxed))
            return;

        const auto samples = (int64_t) std::llround (juce::jmax (0.0, delay));
        if (samples <= 0)
            startFromAudioThread();
        else
            armedStartCountdown.store (samples, std::memory_order_release);
    }

    // Message thread (the 30Hz tick): true once after an armed start began
    // playback, so the UI hears about a Play it did not just make.
    [[nodiscard]] bool consumeAutoStarted() noexcept
    {
        return autoStarted.exchange (false, std::memory_order_acq_rel);
    }

    // Message thread. While an external MIDI clock leads, the master owns
    // the song position: the loop wrap and the song-end stop would only
    // fight it, so both are skipped. The arrangement's own settings stay.
    void setSongRegionSuspended (bool suspended) noexcept
    {
        songRegionSuspended.store (suspended, std::memory_order_relaxed);
    }

    // Where the clock was when the last device callback ended, and when the
    // sample after it becomes audible. ExternalSync measures Loom's beat at
    // any moment from it. A seqlock over three atomics: the audio thread
    // writes once per callback, the message thread retries a torn read.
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

    // Message thread. The song beat heard at host time `hostSeconds`,
    // extrapolated from the last anchor. False when no device has stamped
    // one yet, or the transport was stopped at that callback.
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

    // Audio thread, right before rendering a pass: its length in samples.
    // getPosition() reports the pass's average tempo inside a ramp, so a
    // processor extrapolating ppq + n * bpm lands on the next pass's start.
    void setPassLength (int numSamples) noexcept { passLength.store (numSamples, std::memory_order_relaxed); }

    // The longest pass the graph may render, 0 for no limit. A FeedbackDelay
    // loop is FeedbackDelayState::loopDelaySamples long, and a pass longer
    // than its own loop cannot be rendered causally, so GraphModel sets this
    // while one exists. renderGraphPasses (device, export, freeze) obeys it.
    // Message thread writes, audio thread reads.
    void setMaxPassLength (int numSamples) noexcept { maxPassLength.store (juce::jmax (0, numSamples), std::memory_order_relaxed); }
    [[nodiscard]] int getMaxPassLength() const noexcept { return maxPassLength.load (std::memory_order_relaxed); }

    // --- Arrangement panel: seek, loop region, end of song ---------------
    //
    // DESIGN NOTE, seek is a request, not a store: the message thread only
    // parks the target here. The audio thread applies it at the start of
    // its next sub-block (applyPendingSeek, called by LoomAudioEngine), so
    // advance()'s fetch_add and a seek never race on samplePosition, and a
    // seek can never land in the middle of a block a node is rendering.
    // Works while stopped too: it sets where the next Play starts.
    void requestSeek (int64_t samples) noexcept
    {
        pendingSeekBeats.store (-1.0, std::memory_order_relaxed);
        pendingSeek.store (juce::jmax<int64_t> (0, samples), std::memory_order_release);
    }

    // The bridge speaks beats. Held in beats until the audio thread applies
    // it, so it converts with the very map that pass plays against.
    void requestSeekBeats (double beats) noexcept
    {
        pendingSeek.store (-1, std::memory_order_relaxed);
        pendingSeekBeats.store (juce::jmax (0.0, beats), std::memory_order_release);
    }

    // Audio thread, once per sub-block before rendering it. Adopts a newly
    // published tempo map first, then applies a pending seek. True if a
    // seek was applied.
    bool applyPendingSeek() noexcept
    {
        adoptPublishedMap();

        // Targets are song samples. A seek is a jump anyway, so it also
        // lines the clock back up with the song (originShift 0).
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

    // Message thread, whenever the arrangement or its loop settings change.
    // Stored in beats and converted with the live tempo at read time, so a
    // tempo change keeps the loop and the song end on the same bar.
    //
    // DESIGN NOTE, five independent atomics, no lock: a reader that sees a
    // half-updated set (new loop start, old loop end) mis-clamps exactly
    // one sub-block, then sees the full set. Same "one harmless stale
    // block" argument this class's play/stop pair already relies on.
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

    // Audio thread. How many samples, at most `maxSamples`, the next
    // sub-block may render without crossing loop end, song end or a tempo
    // point. Always at least 1. LoomAudioEngine clamps every pass with
    // this, which is what makes the wrap and the stop sample-accurate with
    // no change to any processor's own block handling, and keeps every
    // pass inside one tempo segment: a held tempo, or a single ramp.
    [[nodiscard]] int samplesUntilBoundary (int maxSamples) const noexcept
    {
        if (maxSamples <= 1)
            return juce::jmax (1, maxSamples);

        // Stopped: only an armed start cuts the pass, so it begins on its
        // own sample (see advance).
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

    // Audio thread, right after advance(n). `positionBeforeAdvance` is the
    // sample position the pass just rendered started at. Wraps to loop
    // start when the pass reached loop end, but only if it started before
    // it: playback that starts past loop end plays on to song end. Stops
    // exactly like stop() when the song end is reached with Loop off, or
    // when an edit left the position past the new song end.
    void handleBoundaryAfterAdvance (int64_t positionBeforeAdvance) noexcept
    {
        if (! playing.load (std::memory_order_relaxed))
            return;

        const int64_t pos = samplePosition.load (std::memory_order_relaxed);
        const auto loopEnd = activeLoopEndSamples();

        if (loopEnd > 0 && positionBeforeAdvance < loopEnd && pos >= loopEnd)
        {
            // In song samples, like a seek, which lines the clock back up.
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

    // Bumped on every applied seek, loop wrap and end-of-song stop. A cheap
    // "did the clock jump" signal for anything that can reach this object.
    [[nodiscard]] uint32_t getJumpCount() const noexcept { return jumpCount.load (std::memory_order_relaxed); }

    // --- Phased rendering: the held segment view --------------------------
    //
    // DESIGN NOTE: with the Modulation block on, a segment's post nodes
    // render after its fine passes already moved the clock (and maybe
    // wrapped the loop or stopped at song end). They must see the segment
    // as a whole, from its start, as they would with the Modulation block
    // off. LoomAudioEngine captures the view at the segment start and holds
    // it while post renders. Held, the node-facing readers (getPosition,
    // ppqAtSample, isPlainClock, getReaderView) answer from it; the clock,
    // isPlaying/getJumpCount (the message thread's record logic reads
    // those) and the writers are untouched, so a play or stop landing
    // meanwhile is not lost. Audio thread holds and releases. A
    // message-thread reader racing a hold sees the segment start: at most
    // one callback stale, the same harmless staleness as everywhere here.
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

    // Audio thread: the held view while one is held, else the live state.
    // What a pass renderer outside the graph (the Metronome) reads.
    [[nodiscard]] PassView getReaderView() const noexcept { return readerView(); }

    // Message thread (the 30Hz tick): true once after the song end stopped
    // playback, so MainComponent can finalize takes and push the new
    // transport state. Nothing else ever stops the transport from the audio
    // thread, so no user action exists to trigger the usual refetch.
    [[nodiscard]] bool consumeAutoStopped() noexcept
    {
        return autoStopped.exchange (false, std::memory_order_acq_rel);
    }

    // The CLOCK sample (what getSamplePosition() counts) at which the song
    // reaches `beats`. See originShift for how it can differ from the song.
    [[nodiscard]] int64_t beatsToSamples (double beats) const noexcept
    {
        const double bpmValue = bpm.load (std::memory_order_relaxed);
        const double sr = sampleRate.load (std::memory_order_relaxed);
        if (bpmValue <= 0.0 || sr <= 0.0)
            return 0;
        return songSampleAtBeat (beats) - originShift.load (std::memory_order_relaxed);
    }

    // True while the clock is the plain single-tempo clock from the song
    // start: one tempo throughout, and no rebase since the last seek or
    // Stop. Processors keep their own samples * bpm formulas then.
    [[nodiscard]] bool isPlainClock() const noexcept
    {
        return getActiveTempoMap().hasConstantTempo() && readerView().originShift == 0;
    }

    // The song position in beats at sample `samples`, through the live map.
    // Exactly the ppq getPosition() reports for a pass starting there, so a
    // processor that needs its block's END position gets the next pass's
    // start, bit for bit (see BlockPpq.h).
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
            // Song time, not clock time: the same at every playthrough, and
            // what the song export renders. timeInSamples stays the clock,
            // so a rebase never reads as a jump.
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

            // A held tempo reports itself exactly. Inside a ramp, the
            // pass's average: see setPassLength().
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
    // Loop end in samples when the loop is on and well formed, else 0.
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

    // The song sample (clock + originShift) at which the song reaches `beats`.
    [[nodiscard]] int64_t songSampleAtBeat (double beats) const noexcept
    {
        const double sr = sampleRate.load (std::memory_order_relaxed);
        if (bpm.load (std::memory_order_relaxed) <= 0.0 || sr <= 0.0)
            return 0;
        return (int64_t) std::llround (getActiveTempoMap().secondsAtBeat (beats) * sr);
    }

    // The clock sample of the first tempo point after `pos`, or -1 when none.
    [[nodiscard]] int64_t nextTempoPointSample (int64_t pos) const noexcept
    {
        const auto& map = getActiveTempoMap();
        if (map.hasConstantTempo() || sampleRate.load (std::memory_order_relaxed) <= 0.0
            || bpm.load (std::memory_order_relaxed) <= 0.0)
            return -1;

        // Sitting exactly on a point's sample can floor to just before it:
        // then the one after is the boundary that matters.
        double beat = ppqAtSample (pos);
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            const double next = map.nextTempoPointAfter (beat);
            if (! std::isfinite (next))
                return -1;
            const auto s = beatsToSamples (next);
            if (s > pos)
                return s;
            beat = next;
        }
        return -1;
    }

    // Message thread (or whoever writes the map). Builds the next map into
    // the writer's own slot and publishes it.
    //
    // DESIGN NOTE, a classic triple buffer, not PianoRollProcessor's
    // rotating publish: the audio thread must hold the map it adopted for a
    // whole pass and also read the old one once to rebase the clock, so it
    // owns a slot outright (`front`) and the writer can never touch it. The
    // message thread also reads `front` (the UI's play head, record
    // stamps); that is safe because only the message thread ever writes a
    // slot, and never the one it is reading.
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

    // DESIGN NOTE, the song keeps its BEAT when the map changes: an edit to
    // the tempo before the play head (the project tempo, an earlier point)
    // moves the current beat to a different song time. Playback carries on
    // from the same beat, as in any DAW, instead of leaping to wherever the
    // old time now falls. The sample clock itself is NOT moved: only
    // originShift (song samples minus clock samples) is, so processors see
    // a continuous clock and PlayheadJumpDetector never reads a tempo edit
    // as a seek. The next seek, loop wrap or Stop lines the two up again.
    bool adoptPublishedMap() noexcept
    {
        if ((middle.load (std::memory_order_acquire) & dirtyFlag) == 0)
            return false;

        const int oldFront = front.load (std::memory_order_relaxed);
        const double sr = sampleRate.load (std::memory_order_relaxed);
        const int64_t pos = samplePosition.load (std::memory_order_relaxed);
        const int64_t shift = originShift.load (std::memory_order_relaxed);
        const bool rebase = (pos != 0 || shift != 0) && sr > 0.0 && bpm.load (std::memory_order_relaxed) > 0.0;

        // Read off the old map while this thread still owns it.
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
    std::atomic<int> front { 0 };      // the reader's slot
    std::atomic<int> middle { 1 };     // the hand-off slot, | dirtyFlag when fresh
    int back = 2;                      // the writer's slot, message thread only
    std::atomic<int> audioDrivers { 0 };

    // Message thread: what every rebuild starts from.
    std::vector<TempoPoint> sourcePoints;
    std::vector<MeterChange> sourceMeters;
    int sourceNumerator = 4;
    int sourceDenominator = 4;
    double tempoOverride = 0.0;   // message thread, see setTempoOverride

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
    std::atomic<int64_t> samplePosition { 0 };   // the clock
    std::atomic<int64_t> originShift { 0 };      // song samples minus clock samples, see adoptPublishedMap
    std::atomic<bool> playing { true };
    std::atomic<int> passLength { 0 };
    std::atomic<int> maxPassLength { 0 };

    std::atomic<int64_t> pendingSeek { -1 };   // -1 = no seek waiting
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

    // What the reader side reports: the held view while one is held, else
    // the live state.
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
