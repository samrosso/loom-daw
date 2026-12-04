#pragma once

#include "../Graph/DeviceOutputLatency.h"
#include "../Graph/HardwareInputBus.h"
#include "../Graph/ModulationRouter.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Graph/TransportState.h"
#include "Metronome.h"
#include "RealtimeThreadPriority.h"
#include "SamplePreviewPlayer.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

namespace loom
{

/** Told after each render pass, before the transport moves and before
    the modulation pass. A freeze render uses it to record Control sources,
    whose per-pass values live in router cells, not in the graph. */
struct RenderPassObserver
{
    virtual ~RenderPassObserver() = default;
    virtual void passRendered (int numSamples) noexcept = 0;
};

/**
    Bridges a real audio device to the live juce::AudioProcessorGraph — §4.1.

    Owns no state of its own beyond the graph/transport/router/preview-player
    references: AudioProcessorGraph already handles its own message-thread/
    audio-thread handoff when the topology changes (§4.1), so there is
    nothing else for this class to coordinate. It exists purely to adapt
    AudioIODeviceCallback's shape to AudioProcessorGraph::processBlock(), to
    drive TransportState's sample clock forward each callback (M10), to
    drive ModulationRouter's per-block delivery pass (modulation system),
    and to mix in the Sampler picker's audio preview (SamplePreviewPlayer).
*/
class LoomAudioEngine final : public juce::AudioIODeviceCallback
{
public:
    LoomAudioEngine (juce::AudioProcessorGraph& g, TransportState& t, ModulationRouter& r, SamplePreviewPlayer& p)
        : graph (g), transport (t), router (r), previewPlayer (p) {}

    // 0 (the default) = off: render one pass per device callback, exactly
    // as before this existed. Any other value is the target sub-block size
    // in samples; audioDeviceIOCallbackWithContext clamps it to
    // [32, numSamples] per callback, and only while at least one modulation
    // route exists (otherwise one pass). Read with a relaxed load once per
    // callback - a change takes effect on the next callback with no torn
    // state and no device restart. Set from MainComponent (constructor +
    // every applied audio-device settings change that carried the field).
    void setModulationBlockSize (int samples) noexcept
    {
        modulationBlockSamples.store (samples, std::memory_order_relaxed);
    }

    [[nodiscard]] int getModulationBlockSize() const noexcept
    {
        return modulationBlockSamples.load (std::memory_order_relaxed);
    }

    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData, int numInputChannels,
                                           float* const* outputChannelData, int numOutputChannels,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override
    {
        // DESIGN NOTE: one guard here, not one per node. FTZ/DAZ denormal
        // protection is per-thread CPU state, so this covers every node
        // graph.processBlock() recurses into for the rest of this scope.
        juce::ScopedNoDenormals noDenormals;
        const auto callbackStart = juce::Time::getHighResolutionTicks();

        // One syscall per device start, never in steady state. Armed only by
        // audioDeviceAboutToStart, so unit tests calling this directly never
        // promote the test thread. The check runs per callback because a
        // driver may hand the callback to a different thread after a restart.
        if (promotionArmed.load (std::memory_order_relaxed))
        {
            const auto thisThread = juce::Thread::getCurrentThreadId();
            if (thisThread != promotedThreadId)
            {
                promotedThreadId = thisThread;
                realtimePromotionOk.store (promoteCurrentThreadToRealtime(), std::memory_order_relaxed);
            }
        }

        // Hardware Input nodes read the device input through
        // HardwareInputBus. Copied first, before the output clear below:
        // JUCE does not promise the input and output arrays never share
        // memory, and the copy also outlives nothing the driver owns. A
        // callback longer than the scratch (some drivers overshoot their
        // reported buffer size) publishes no input rather than allocating.
        auto& inputBus = HardwareInputBus::get();
        const int numInputsToCopy = juce::jmin (numInputChannels, inputScratch.getNumChannels());
        if (numInputsToCopy > 0 && numSamples <= inputScratch.getNumSamples())
        {
            for (int ch = 0; ch < numInputsToCopy; ++ch)
            {
                if (inputChannelData[ch] != nullptr)
                    inputScratch.copyFrom (ch, 0, inputChannelData[ch], numSamples);
                else
                    inputScratch.clear (ch, 0, numSamples);
            }
            inputBus.beginCallback (inputScratch.getArrayOfReadPointers(), numInputsToCopy, numSamples);
        }
        else
        {
            inputBus.endCallback();
        }

        juce::AudioBuffer<float> buffer (outputChannelData, numOutputChannels, numSamples);

        // AudioProcessorGraph::processBlock reads and writes buffer in place
        // and juce::AudioBuffer's external-pointer constructor does not zero
        // it, so clear the whole output up front.
        buffer.clear();

        // Hoisted and cleared per pass rather than constructed per pass:
        // juce::MidiBuffer::clear() keeps its storage, so no pass allocates.
        juce::MidiBuffer midi;

        // External sync (Source/Sync/ExternalSync): when this callback's
        // first sample will be heard, on the clock MIDI timestamps and
        // Link's host clock share. An armed start lands on its sample here,
        // and the anchor stamped after rendering lets the message thread
        // measure Loom's beat at any moment. One QPC read, no syscall.
        const double audibleHostSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001 + DeviceOutputLatency::get();
        transport.serviceArmedStart (audibleHostSeconds, numSamples);

        renderGraphPasses (graph, transport, router, outputChannelData, numOutputChannels, numSamples,
                           modulationBlockSamples.load (std::memory_order_relaxed), midi, &metronome);

        if (const double sr = transport.getSampleRate(); sr > 0.0)
            transport.stampSyncAnchor (audibleHostSeconds + numSamples / sr);

        // Additive, post-graph mix, once per callback on the whole buffer -
        // a preview is never part of the graph topology or the modulation
        // system, so subdividing it would buy nothing. See
        // SamplePreviewPlayer's own class comment.
        previewPlayer.renderNextBlock (buffer);

        inputBus.endCallback();

        noteCallbackTime (juce::Time::getHighResolutionTicks() - callbackStart, numSamples);
    }

    /** The slowest callback since the last call, as a fraction of its own
        buffer's duration: 1.0 took exactly as long as the audio it made.
        Message thread (SettingsBridge's 30Hz dropout watch). */
    float takeWorstCallbackLoad() noexcept { return worstCallbackLoad.exchange (0.0f, std::memory_order_relaxed); }

    /** Callbacks that ran longer than their own buffer's duration since
        launch. Counted here, not by the driver, so it works on every device
        type, including ones whose getXRunCount() reports nothing. */
    int getCallbackOverruns() const noexcept { return callbackOverruns.load (std::memory_order_relaxed); }

    /** One device callback's worth of graph rendering: sub-blocks, loop and
        song-end boundaries, transport advance and the modulation pass.

        DESIGN NOTE: a static function rather than inline in the callback so
        the offline song export (SongExporter) renders through the exact same
        loop. Two copies would drift, and an export that sounds different from
        playback is the one bug an export must never have. `channels` must
        already be cleared. `configuredSubBlock` is the Modulation block
        setting (0 = off). Never allocates: `midi` is cleared, not rebuilt.

        `metronome` is the device callback's click track, null everywhere
        else (song export, freeze, tests), so a click is never rendered into
        a file. See Metronome's own DESIGN NOTEs.

        `observer`, null except in a freeze render, hears each pass.
    */
    static void renderGraphPasses (juce::AudioProcessorGraph& graph, TransportState& transport,
                                   ModulationRouter& router, float* const* channels, int numChannels,
                                   int numSamples, int configuredSubBlock, juce::MidiBuffer& midi,
                                   Metronome* metronome = nullptr, RenderPassObserver* observer = nullptr) noexcept
    {
        const int configured = configuredSubBlock;
        // With no modulation route there is nothing for deliverBlock() to
        // deliver, so subdividing would only add per-pass plugin call overhead.
        int sub = (configured <= 0 || ! router.hasRoutesOnAudioThread()) ? numSamples
                                                                          : juce::jlimit (32, numSamples, configured);

        // A FeedbackDelay's loop is a fixed length, whatever the device
        // buffer or Modulation block: passes may not outrun it.
        if (const int cap = transport.getMaxPassLength(); cap > 0)
            sub = juce::jmin (sub, cap);

        // Phased rendering (ParallelGraphRenderer's DESIGN NOTE): only the
        // sub-block nodes render per pass, the rest once per segment. Not
        // for a freeze render: its observer reads Control cells per pass,
        // and an offline render has no deadline to win back.
        auto* loomGraph = observer == nullptr ? dynamic_cast<LoomProcessorGraph*> (&graph) : nullptr;

        const auto deliver = [&] (int passEnd)
        {
            // Arrangement automation reads the clock for the pass about to
            // come: the post-wrap position and the next pass's length, so
            // a curve lands on time rather than one pass late. A seek
            // applied at the top of the next pass is the one case it misses,
            // by one pass.
            AutomationClock clock;
            clock.playing = transport.isPlaying();
            clock.numSamples = passEnd < numSamples ? juce::jmin (sub, numSamples - passEnd) : sub;
            const double sampleRate = transport.getSampleRate();
            if (sampleRate > 0.0 && transport.getTempo() > 0.0)
            {
                // Through the tempo map. A held tempo gives exactly the old
                // single-tempo numbers; inside a ramp the next pass's
                // average rate, so the curve lands where that pass ends.
                const auto pos = transport.getSamplePosition();
                const auto& map = transport.getActiveTempoMap();
                clock.ppq = transport.ppqAtSample (pos);
                clock.beatsPerSample = map.bpmAtBeat (clock.ppq) / 60.0 / sampleRate;
                if (map.isRampAtBeat (clock.ppq) && clock.numSamples > 0)
                    clock.beatsPerSample = (transport.ppqAtSample (pos + clock.numSamples) - clock.ppq) / (double) clock.numSamples;
            }
            router.deliverBlock (clock);
        };

        // Arrangement panel: each pass also stops exactly at loop end or
        // song end, so the wrap or the stop lands on its own sample with no
        // change to any processor's block handling. A pending seek is
        // applied at the top of a pass, never inside one.
        for (int offset = 0; offset < numSamples;)
        {
            transport.applyPendingSeek();

            if (loomGraph != nullptr && sub < numSamples - offset)
            {
                const int seg = transport.samplesUntilBoundary (numSamples - offset);
                if (sub < seg && renderPhasedSegment (*loomGraph, transport, channels, numChannels, offset, seg,
                                                      sub, midi, metronome, deliver))
                {
                    offset += seg;
                    continue;
                }
            }

            const int n = transport.samplesUntilBoundary (juce::jmin (sub, numSamples - offset));
            const auto positionBefore = transport.getSamplePosition();

            // Non-owning view over this pass's slice of the same output
            // memory - nothing here allocates.
            juce::AudioBuffer<float> slice (channels, numChannels, offset, n);

            midi.clear();
            transport.setPassLength (n);
            // A no-op outside a device callback (song export): the bus is
            // inactive there and Hardware Input nodes render silence.
            HardwareInputBus::get().setPassOffset (offset);
            graph.processBlock (slice, midi);

            if (observer != nullptr)
                observer->passRendered (n);

            // Additive on top of the pass the graph just wrote, before the
            // transport moves, so it reads this pass's own position.
            if (metronome != nullptr)
                metronome->renderPass (transport, positionBefore, channels, numChannels, offset, n);

            // M10 / modulation system: both run after processBlock, not
            // before, so every node's getPlayHead() sees this pass's start
            // position while it renders, and a Control source's just-computed
            // values reach their targets for the next pass. Same reasoning as
            // before, now at the finer sub-block granularity the Modulation
            // block setting chooses.
            transport.advance (n);
            transport.handleBoundaryAfterAdvance (positionBefore);
            deliver (offset + n);

            offset += n;
        }
    }

    /** One phased segment, [offset, offset + seg) of the callback, which
        no loop end, song end or tempo point cuts. False, having rendered
        nothing, when the live plan has no phases: the caller then renders
        the segment pass by pass as before.

        DESIGN NOTE, what each phase sees, so a coarse node gets exactly the
        blocks the Modulation block "off" setting gives it: pre renders at
        the segment start with pass length `seg`. Each fine pass gets the
        transport, hardware input offset, advance and modulation delivery
        the old per-pass loop gave it. Post renders after the clock moved,
        so the transport holds its segment-start view meanwhile
        (TransportState::holdPassView); the metronome renders under the
        same hold, once over the segment, after the output is summed. A
        seek is applied at segment starts only, at most one callback late.
    */
    template <typename Deliver>
    static bool renderPhasedSegment (LoomProcessorGraph& graph, TransportState& transport, float* const* channels,
                                     int numChannels, int offset, int seg, int sub, juce::MidiBuffer& midi,
                                     Metronome* metronome, Deliver&& deliver) noexcept
    {
        auto& renderer = graph.getRenderer();
        juce::AudioBuffer<float> segment (channels, numChannels, offset, seg);

        midi.clear();
        transport.setPassLength (seg);
        HardwareInputBus::get().setPassOffset (offset);
        auto view = transport.capturePassView();

        if (! renderer.beginPhasedSegment (segment, midi))
            return false;

        for (int o = 0; o < seg;)
        {
            const int n = juce::jmin (sub, seg - o);
            const auto positionBefore = transport.getSamplePosition();

            transport.setPassLength (n);
            HardwareInputBus::get().setPassOffset (offset + o);
            renderer.renderFinePass (o, n);

            transport.advance (n);
            transport.handleBoundaryAfterAdvance (positionBefore);
            deliver (offset + o + n);

            o += n;
        }

        view.passLength = seg;
        transport.holdPassView (view);
        HardwareInputBus::get().setPassOffset (offset);
        renderer.endPhasedSegment();

        if (metronome != nullptr)
            metronome->renderPass (transport, view.samplePosition, channels, numChannels, offset, seg);

        transport.releasePassView();
        return true;
    }

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override
    {
        const auto numIns = device->getActiveInputChannels().countNumberOfSetBits();
        const auto numOuts = device->getActiveOutputChannels().countNumberOfSetBits();
        const auto sampleRate = device->getCurrentSampleRate();
        const auto blockSize = device->getCurrentBufferSizeSamples();

        prepareRealtimeThreadSupport();
        promotedThreadId = nullptr;
        realtimePromotionOk.store (false, std::memory_order_relaxed);
        promotionArmed.store (true, std::memory_order_relaxed);

        transport.setSampleRate (sampleRate);
        callbackSampleRate.store (sampleRate, std::memory_order_relaxed);
        transport.beginAudioThreadDriving();   // the device thread adopts tempo maps from here on
        previewPlayer.prepareToPlay (sampleRate);
        DeviceOutputLatency::set (sampleRate > 0.0 ? device->getOutputLatencyInSamples() / sampleRate : 0.0);

        prepareInput (numIns, blockSize);

        graph.setPlayConfigDetails (numIns, numOuts, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        const int configuredSub = modulationBlockSamples.load (std::memory_order_relaxed);
        const int resolvedSub = configuredSub <= 0 ? blockSize
                                                   : juce::jlimit (32, blockSize, configuredSub);

        juce::Logger::writeToLog ("LoomAudioEngine: device started - " + device->getName()
                                  + juce::String::formatted (" (%d in, %d out, %.0f Hz, %d samples, modulation block %d)",
                                                              numIns, numOuts, sampleRate, blockSize, resolvedSub));
    }

    void audioDeviceStopped() override
    {
        promotionArmed.store (false, std::memory_order_relaxed);
        HardwareInputBus::get().endCallback();
        transport.endAudioThreadDriving();
        DeviceOutputLatency::set (0.0);
        juce::Logger::writeToLog (juce::String ("LoomAudioEngine: device stopped (audio thread MMCSS promotion ")
                                  + (didPromoteAudioThread() ? "ok)" : "failed or not attempted)"));
        graph.releaseResources();
    }

    void audioDeviceError (const juce::String& errorMessage) override
    {
        juce::Logger::writeToLog ("LoomAudioEngine: device error - " + errorMessage);
    }

    bool didPromoteAudioThread() const noexcept { return realtimePromotionOk.load (std::memory_order_relaxed); }

    // The toolbar's click toggle. Message thread; see Metronome.
    void setMetronomeEnabled (bool enabled) noexcept { metronome.setEnabled (enabled); }
    [[nodiscard]] bool isMetronomeEnabled() const noexcept { return metronome.isEnabled(); }

    /** Sizes the Hardware Input scratch so the callback never allocates.
        Twice the reported buffer covers drivers that overshoot it now and
        then. Called by audioDeviceAboutToStart, before callbacks run, so the
        resize cannot race a read; tests call it directly in place of a
        real device. */
    void prepareInput (int numInputChannels, int blockSize)
    {
        inputScratch.setSize (juce::jlimit (0, HardwareInputBus::maxChannels, numInputChannels),
                              juce::jmax (1, blockSize * 2), false, true, false);
        HardwareInputBus::get().endCallback();
    }

private:
    // Two relaxed atomics and a division per callback, nothing else. The
    // load/store max is single-writer; a reset racing it loses at most one
    // sample, which is fine for a diagnostic.
    void noteCallbackTime (juce::int64 ticks, int numSamples) noexcept
    {
        const double sampleRate = callbackSampleRate.load (std::memory_order_relaxed);
        if (sampleRate <= 0.0 || numSamples <= 0)
            return;

        const auto load = (float) (juce::Time::highResolutionTicksToSeconds (ticks) * sampleRate / numSamples);
        if (load > worstCallbackLoad.load (std::memory_order_relaxed))
            worstCallbackLoad.store (load, std::memory_order_relaxed);
        if (load >= 1.0f)
            callbackOverruns.fetch_add (1, std::memory_order_relaxed);
    }

    juce::AudioProcessorGraph& graph;
    TransportState& transport;
    ModulationRouter& router;
    SamplePreviewPlayer& previewPlayer;
    Metronome metronome;

    // The device input, copied each callback and published through
    // HardwareInputBus. Sized in audioDeviceAboutToStart only.
    juce::AudioBuffer<float> inputScratch;

    std::atomic<int> modulationBlockSamples { 0 };

    std::atomic<double> callbackSampleRate { 0.0 };   // 0 until a device starts, so direct test calls skip timing
    std::atomic<float> worstCallbackLoad { 0.0f };
    std::atomic<int> callbackOverruns { 0 };

    std::atomic<bool> promotionArmed { false };
    juce::Thread::ThreadID promotedThreadId = nullptr; // audio thread only; reset in audioDeviceAboutToStart
    std::atomic<bool> realtimePromotionOk { false };
};

} // namespace loom
