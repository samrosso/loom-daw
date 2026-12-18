#pragma once

#include "PluginSandboxProtocol.h"
#include "SandboxWakeEvent.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <mutex>
#include <vector>

namespace loom
{

/**
    Proxy for a plugin running in a PluginSandboxWorker child process.
    Nothing downstream needs to know it is out of process.
    A crash only kills the child. This node then outputs silence.

    Full state round-trips through the live child over blocking IPC.
    Parameter values are also cached host-side.
    Only that cache survives a crash. restartPlugin() reapplies it.

    DESIGN NOTE: no remote GUI. hasEditor() is false.
    Embedding an HWND across processes needs its own protocol.
*/
class SandboxedPluginNode final : public juce::AudioPluginInstance
{
public:
    // Message thread only. Blocks until the load succeeds or fails.
    // Returns nullptr and sets `error` on failure.
    static std::unique_ptr<SandboxedPluginNode> create (const juce::String& path, const juce::String& formatName,
                                                         double sampleRate, int blockSize, juce::String& error);

    ~SandboxedPluginNode() override;

    //==============================================================================
    // AudioPluginInstance
    void fillInPluginDescription (juce::PluginDescription& desc) const override;
    const juce::String getName() const override { return pluginName; }
    bool acceptsMidi() const override  { return shape.acceptsMidi; }
    bool producesMidi() const override { return shape.producesMidi; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool isBusesLayoutSupported (const BusesLayout&) const override;

    // Message thread only. Blocks and redoes the attach handshake.
    // Safe to call repeatedly. Takes latency from attachAck.
    void prepareToPlay (double newSampleRate, int newBlockSize) override;
    void releaseResources() override;

    // Lock-free: atomics and a bounded spin only.
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using AudioProcessor::processBlock;

    //==============================================================================
    int getNumPrograms() override                             { return 0; }
    int getCurrentProgram() override                           { return 0; }
    void setCurrentProgram (int) override                      {}
    const juce::String getProgramName (int) override           { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // Blocking IPC. Needs a live child, not the attach.
    // A dead or silent child yields the last seen state.
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    bool hasEditor() const override { return false; }   // see the class DESIGN NOTE
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }

    //==============================================================================
    // ProjectController reaches these through dynamic_cast.
    [[nodiscard]] bool hasCrashed() const noexcept;

    // Debug command. hasCrashed() flips later, when the pipe drops.
    // No-op if crashed or never attached.
    void simulateCrash();

    // Tests: the child plugin reports a non-parameter change.
    void simulateStateChange();

    [[nodiscard]] const juce::String& getPluginPath() const noexcept { return pluginPath; }
    [[nodiscard]] const juce::String& getPluginFormatName() const noexcept { return formatName; }

    // Host-side values in getParameters() order.
    [[nodiscard]] std::vector<float> getCachedParamValues() const;

    // Same order as getCachedParamValues(). Also forwards to the child.
    // restartPlugin() calls this on the fresh replacement node.
    void applyCachedParamValues (const std::vector<float>& values);

private:
    class SandboxParameter;
    class Coordinator;
    friend class SandboxParameter;

    // DESIGN NOTE: built after the worker loads the plugin.
    // JUCE fixes buses at construction, so `shape` comes first.
    // The Coordinator exists earlier, so it owns the crashed flag.
    SandboxedPluginNode (juce::String pathIn, juce::String formatNameIn, std::unique_ptr<Coordinator> coordinatorIn,
                         const sandbox::PluginShape& shapeIn);

    static BusesProperties busesFor (const sandbox::PluginShape&);
    uint32_t enabledInputBusMask() const;

    void setupParameters (const std::vector<sandbox::ParamInfo>& params);

    // Any thread. Lock-free atomic store when attached.
    // Otherwise the next attach sends the cached value.
    void pushParamValue (int index, float value) noexcept;

    // Ramps toward 0 or 1 to avoid clicks. RT safe.
    void rampGainTo (juce::AudioBuffer<float>& buffer, float target) noexcept;

    // One shared-memory round trip, frameInput to frameOutput.
    // On a stall, clears frameOutput and frameHealthy.
    void runFrameRoundTrip();

    juce::String pluginPath, formatName;
    juce::String pluginName, manufacturerName;

    std::unique_ptr<Coordinator> coordinator;   // owns the crashed flag

    // Relays the child's stateChanged to the message thread.
    // There it becomes an AudioProcessorListener change.
    struct StateChangeNotifier final : juce::AsyncUpdater
    {
        std::function<void()> onUpdate;
        void handleAsyncUpdate() override { if (onUpdate) onUpdate(); }
    };
    StateChangeNotifier stateChangeNotifier;
    sandbox::PluginShape shape;
    std::atomic<bool> attached { false };

    juce::File regionFile;   // private to this node and child, deleted on destruction
    std::unique_ptr<juce::MemoryMappedFile> mapping;
    std::unique_ptr<sandbox::RegionView> regionView;
    int regionMaxBlockSize = 0;

    // Wakes the worker's pump thread when a frame is filled.
    // Never changes after creation, so processBlock reads it freely.
    sandbox::WakeEvent wakeEvent;

    // One IPC round trip per device callback, not per sub-block.
    // Output therefore lags input by one frame.
    juce::AudioBuffer<float> frameInput, frameOutput;
    int regionChannels = 0;   // max(in, out) of the hosted plugin

    // MIDI rides the audio frames. Preallocated in prepareToPlay.
    juce::MidiBuffer frameMidiIn, frameMidiOut, scratchMidiOut;

    // DESIGN NOTE: MIDI from missed frames is carried, not dropped.
    // A lost Note Off or pedal-up leaves notes stuck.
    // Late Note Ons are dropped. Bounded by carryBytesLimit.
    juce::MidiBuffer carriedMidiIn, carriedMidiOut;
    static constexpr int carryBytesLimit = sandbox::midiAreaBytes / 4;
    static void carryStateEvents (const juce::MidiBuffer& from, juce::MidiBuffer& into) noexcept;

    // Play head at the start of the frame being filled.
    sandbox::TransportBlock frameTransport;
    int frameSize = 0;
    int frameFill = 0;
    bool frameHealthy = false;   // did the last round trip complete

    // Audio thread only. A previous slot is still outstanding.
    // Not reusing it keeps the handshake race-free.
    bool pendingSlotOutstanding = false;

    // Audio thread only. A slot unprocessed past hungWorkerMs is hung.
    // It is then marked crashed so the UI offers restart.
    double stallStartMs = 0.0;
    static constexpr double hungWorkerMs = 3000.0;

    // State calls lock the worker's pump, so slots stall.
    std::atomic<bool> stateRequestInFlight { false };

    // Starts silent, matching the unattached state.
    juce::SmoothedValue<float> outputGain { 0.0f };
    static constexpr double declickSeconds = 0.01;

    std::vector<SandboxParameter*> paramList;   // owned by the AudioProcessor parameter tree

    // Message thread only. Fallback when the child cannot answer.
    juce::MemoryBlock lastKnownState;

    static constexpr int loadTimeoutMs = 10000;    // matches PluginScanner::scanIsolated's default
    static constexpr int attachTimeoutMs = 5000;
    static constexpr int stateTimeoutMs = 5000;

    // Wall-clock bound, so slow machines do not time out early.
    // Under half a 512-sample block at 44.1 kHz.
    static constexpr double spinBudgetMs = 5.0;

    // Offline export has no deadline. Slow plugins must still render.
    // A hung worker still fails within seconds.
    static constexpr double nonRealtimeSpinBudgetMs = 2000.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SandboxedPluginNode)
};

} // namespace loom
