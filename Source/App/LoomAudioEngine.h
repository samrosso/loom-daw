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

/** Told after each pass, before transport and modulation.
    Freeze uses it to record Control sources. */
struct RenderPassObserver
{
    virtual ~RenderPassObserver() = default;
    virtual void passRendered (int numSamples) noexcept = 0;
};

/** Adapts a device callback to the live graph, §4.1.

    Also drives the transport and modulation delivery.
    Mixes in the Sampler picker's preview.
*/
class LoomAudioEngine final : public juce::AudioIODeviceCallback
{
public:
    LoomAudioEngine (juce::AudioProcessorGraph& g, TransportState& t, ModulationRouter& r, SamplePreviewPlayer& p)
        : graph (g), transport (t), router (r), previewPlayer (p) {}

    // Sub-block size in samples; 0 means off.
    // Clamped per callback, only while routes exist.
    // Relaxed load: changes apply next callback.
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
        // DESIGN NOTE: FTZ/DAZ is per-thread, so one guard
        // here covers every node.
        juce::ScopedNoDenormals noDenormals;
        const auto callbackStart = juce::Time::getHighResolutionTicks();

        // One syscall per device start. Armed there, so
        // tests never promote their thread. Checked each
        // callback, since drivers may switch threads.
        if (promotionArmed.load (std::memory_order_relaxed))
        {
            const auto thisThread = juce::Thread::getCurrentThreadId();
            if (thisThread != promotedThreadId)
            {
                promotedThreadId = thisThread;
                realtimePromotionOk.store (promoteCurrentThreadToRealtime(), std::memory_order_relaxed);
            }
        }

        // Copy input before clearing output; arrays may alias.
        // Oversized callbacks publish no input, never allocate.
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

        // processBlock works in place and nothing zeroes it.
        buffer.clear();

        // Reused per pass: clear() keeps storage.
        juce::MidiBuffer midi;

        // External sync: when this callback becomes audible.
        // Armed starts land on their sample here.
        // One QPC read, no syscall.
        const double audibleHostSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001 + DeviceOutputLatency::get();
        transport.serviceArmedStart (audibleHostSeconds, numSamples);

        renderGraphPasses (graph, transport, router, outputChannelData, numOutputChannels, numSamples,
                           modulationBlockSamples.load (std::memory_order_relaxed), midi, &metronome);

        if (const double sr = transport.getSampleRate(); sr > 0.0)
            transport.stampSyncAnchor (audibleHostSeconds + numSamples / sr);

        // Preview mixes post-graph, once per callback.
        previewPlayer.renderNextBlock (buffer);

        inputBus.endCallback();

        noteCallbackTime (juce::Time::getHighResolutionTicks() - callbackStart, numSamples);
    }

    /** Slowest callback since last call, as buffer fraction.
        Message thread. */
    float takeWorstCallbackLoad() noexcept { return worstCallbackLoad.exchange (0.0f, std::memory_order_relaxed); }

    /** Overrunning callbacks since launch, on any device type. */
    int getCallbackOverruns() const noexcept { return callbackOverruns.load (std::memory_order_relaxed); }

    /** Renders one callback: sub-blocks, boundaries and modulation.

        DESIGN NOTE: static so SongExporter shares this loop.
        Export must sound like playback.

        `channels` must be cleared. Never allocates.
        configuredSubBlock 0 means off. metronome is
        device-only. observer is freeze-only.
    */
    static void renderGraphPasses (juce::AudioProcessorGraph& graph, TransportState& transport,
                                   ModulationRouter& router, float* const* channels, int numChannels,
                                   int numSamples, int configuredSubBlock, juce::MidiBuffer& midi,
                                   Metronome* metronome = nullptr, RenderPassObserver* observer = nullptr) noexcept
    {
        const int configured = configuredSubBlock;
        // Without routes, subdividing only adds plugin overhead.
        int sub = (configured <= 0 || ! router.hasRoutesOnAudioThread()) ? numSamples
                                                                          : juce::jlimit (32, numSamples, configured);

        // FeedbackDelay loops cap the pass length.
        if (const int cap = transport.getMaxPassLength(); cap > 0)
            sub = juce::jmin (sub, cap);

        // Phased rendering: only sub-block nodes render per pass.
        // Not for freeze, which reads cells per pass.
        auto* loomGraph = observer == nullptr ? dynamic_cast<LoomProcessorGraph*> (&graph) : nullptr;

        const auto deliver = [&] (int passEnd)
        {
            // Automation reads the upcoming pass's clock.
            // A seek next pass is missed by one pass.
            AutomationClock clock;
            clock.playing = transport.isPlaying();
            clock.numSamples = passEnd < numSamples ? juce::jmin (sub, numSamples - passEnd) : sub;
            const double sampleRate = transport.getSampleRate();
            if (sampleRate > 0.0 && transport.getTempo() > 0.0)
            {
                // Through the tempo map. Inside ramps, use
                // the next pass's average rate.
                const auto pos = transport.getSamplePosition();
                const auto& map = transport.getActiveTempoMap();
                clock.ppq = transport.ppqAtSample (pos);
                clock.beatsPerSample = map.bpmAtBeat (clock.ppq) / 60.0 / sampleRate;
                if (map.isRampAtBeat (clock.ppq) && clock.numSamples > 0)
                    clock.beatsPerSample = (transport.ppqAtSample (pos + clock.numSamples) - clock.ppq) / (double) clock.numSamples;
            }
            router.deliverBlock (clock);
        };

        // Passes stop exactly at loop end and song end.
        // Seeks apply only at the top of passes.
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

            // Non-owning slice view; no allocation.
            juce::AudioBuffer<float> slice (channels, numChannels, offset, n);

            midi.clear();
            transport.setPassLength (n);
            // No-op outside device callbacks, e.g. export.
            HardwareInputBus::get().setPassOffset (offset);
            graph.processBlock (slice, midi);

            if (observer != nullptr)
                observer->passRendered (n);

            // Before the transport moves, to read this position.
            if (metronome != nullptr)
                metronome->renderPass (transport, positionBefore, channels, numChannels, offset, n);

            // Both run after processBlock: nodes see this pass's
            // start position. Control values apply next pass.
            transport.advance (n);
            transport.handleBoundaryAfterAdvance (positionBefore);
            deliver (offset + n);

            offset += n;
        }
    }

    /** One phased segment, uncut by any boundary.
        False, rendering nothing, if the plan lacks phases.

        DESIGN NOTE: coarse nodes see the same blocks as
        Modulation block "off". Pre renders at segment start.
        Post renders under TransportState::holdPassView, as
        does the metronome. Seeks apply at segment starts only.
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
        transport.beginAudioThreadDriving();   // the device thread adopts tempo maps from here.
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

    /** Sizes input scratch to twice the buffer.
        Called before callbacks run, so no race. */
    void prepareInput (int numInputChannels, int blockSize)
    {
        inputScratch.setSize (juce::jlimit (0, HardwareInputBus::maxChannels, numInputChannels),
                              juce::jmax (1, blockSize * 2), false, true, false);
        HardwareInputBus::get().endCallback();
    }

private:
    // Cheap atomics only. A racing reset loses
    // one sample, fine for diagnostics.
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

    // Device input copy. Sized in audioDeviceAboutToStart only.
    juce::AudioBuffer<float> inputScratch;

    std::atomic<int> modulationBlockSamples { 0 };

    std::atomic<double> callbackSampleRate { 0.0 };   // 0 until a device starts; tests skip timing.
    std::atomic<float> worstCallbackLoad { 0.0f };
    std::atomic<int> callbackOverruns { 0 };

    std::atomic<bool> promotionArmed { false };
    juce::Thread::ThreadID promotedThreadId = nullptr; // audio thread only, reset on device start.
    std::atomic<bool> realtimePromotionOk { false };
};

} // namespace loom
