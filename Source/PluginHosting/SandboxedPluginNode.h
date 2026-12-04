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
    M9, §5.3/§8: a juce::AudioPluginInstance that doesn't host a plugin
    in-process at all — it's a proxy standing in for one that's actually
    running inside a disposable PluginSandboxWorker child process (see its
    class comment for the worker half). Slots into GraphModel/
    ProjectController exactly the way ClapPluginInstance/VST3's own instance
    type do (same base class, same addPluginNode() path, same generic
    buildPluginDescriptor() derivation of ports/params from the
    AudioPluginInstance interface) — nothing downstream needs to know a
    node's plugin is out-of-process.

    What crossing a process boundary actually buys (§8 M9's acceptance
    criterion): if the plugin crashes, only PluginSandboxWorker's process
    dies. juce::ChildProcessCoordinator::handleConnectionLost() (fired from
    the pipe breaking) is the crash signal — see hasCrashed(). The rest of
    the AudioProcessorGraph keeps playing because this node's processBlock()
    just starts outputting silence once crashed is set, exactly like any
    other node whose live processor is temporarily unable to produce valid
    output (§2.3: "a node that can't produce valid output should output
    silence and report the failure elsewhere").

    Two independent state-carrying mechanisms, deliberately not unified:
      - getStateInformation()/setStateInformation() round-trip the plugin's
        *full* state through the live child (blocking IPC, message-thread
        only) — this is what ProjectController::saveProjectToFile/
        reloadLivePluginNodes already call generically on every plugin node,
        so project persistence (§7, M8) works for a sandboxed node the same
        way it does for an in-process one, with no special-casing there.
      - Every SandboxParameter's cached value lives host-side (this
        process), independent of the child entirely. That's the *only*
        thing still available after a crash — the dead child obviously can't
        be asked for its state — and it's what ProjectController::
        restartPlugin() reads via getCachedParamValues() and reapplies to
        the freshly-created replacement node via applyCachedParamValues().
        See restartPlugin()'s own comment for why "replace the node" rather
        than "repair this one in place".

    DESIGN NOTE: no remote GUI. §6.2's Edit button opens a plugin's own
    native window by embedding its HWND into a PluginEditorWindow — doing
    that across a process boundary needs a real windowing/embedding protocol
    of its own (broadly the same class of problem as VST3's own
    inter-process GUI wrapping, which is a mature subsystem in its own
    right), and no milestone's acceptance criteria (M9's own included) asks
    for it. hasEditor() is false; createEditor() returns nullptr. A user who
    wants to see a sandboxed plugin's native GUI can only do so through the
    macro strip / mapped parameters, same as any unmapped parameter on an
    in-process plugin today.
*/
class SandboxedPluginNode final : public juce::AudioPluginInstance
{
public:
    // Launches a worker process, loads `path` (format inferred the same way
    // PluginHost::loadPlugin's caller already infers it — see
    // PluginHost::formatNameForPath), and blocks the calling thread (message
    // thread only — same "blocks the message thread, never the audio
    // thread" precedent PluginScanner::scanIsolated already established for
    // this project's other isolated-process handshake) until the load
    // either succeeds or fails. Returns nullptr with `error` set on failure,
    // matching PluginHost::loadPlugin/ClapPluginInstance::create's contract.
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

    // Every call re-does the shared-memory attach handshake from scratch
    // (blocking, message-thread only — see prepareToPlay()'s definition) —
    // safe to call more than once (e.g. a device buffer-size change), same
    // "deactivate, then reactivate" shape ClapPluginInstance::prepareToPlay
    // already uses for the same reason. Also (latency-compensation pass)
    // where this node's own getLatencySamples() gets set from the real
    // underlying plugin's, reported by the worker in its attachAck reply —
    // see PluginSandboxProtocol.h's encodeAttachAck comment.
    void prepareToPlay (double newSampleRate, int newBlockSize) override;
    void releaseResources() override;

    // Lock-free: only ever touches std::atomics in the shared region and a
    // bounded spin/timeout — see the .cpp for the full real-time-safety
    // reasoning (§2.3) and why a single-slot handshake, not a deeper ring,
    // is what's actually implemented here.
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using AudioProcessor::processBlock;

    //==============================================================================
    int getNumPrograms() override                             { return 0; }
    int getCurrentProgram() override                           { return 0; }
    void setCurrentProgram (int) override                      {}
    const juce::String getProgramName (int) override           { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // Blocking IPC round-trips through the live child — see this class's
    // own comment for why this is a *different* mechanism from
    // getCachedParamValues()/applyCachedParamValues() below, not a
    // duplicate of it. Needs a live child, not the shared-memory attach.
    // With the child crashed or not answering, getStateInformation returns
    // the last state this node saw (see the DESIGN NOTE in the .cpp).
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    bool hasEditor() const override { return false; }   // see this class's own DESIGN NOTE
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }

    //==============================================================================
    // M9-specific — dynamic_cast'd to from ProjectController, the same
    // pattern this project already uses for ParameterizedNode
    // (GraphModel::setParam) rather than widening GraphModel/
    // ProjectController's public surface for a capability only one NodeKind
    // variant has.
    [[nodiscard]] bool hasCrashed() const noexcept;

    // Fire-and-forget: tells the live child to deliberately crash itself
    // (§8 M9's "a debug 'simulate crash' command"). hasCrashed() flips true
    // asynchronously, once the connection actually drops — see
    // handleConnectionLost()'s comment in the .cpp. Silent no-op if already
    // crashed or never attached.
    void simulateCrash();

    [[nodiscard]] const juce::String& getPluginPath() const noexcept { return pluginPath; }
    [[nodiscard]] const juce::String& getPluginFormatName() const noexcept { return formatName; }

    // Every hosted parameter's current cached (host-side) value, in
    // getParameters() order. See this class's own comment for why this,
    // not a state-blob round trip, is restartPlugin()'s actual mechanism.
    [[nodiscard]] std::vector<float> getCachedParamValues() const;

    // Pushes `values` (same order as getCachedParamValues()) onto this
    // node's own hosted parameters via setValueNotifyingHost() — both
    // updates each SandboxParameter's cache and, if already attached,
    // forwards to the live child. Called on a *freshly created* replacement
    // node by ProjectController::restartPlugin(), never on `this` after a
    // crash (see restartPlugin()'s comment for why the crashed node itself
    // is discarded rather than reused).
    void applyCachedParamValues (const std::vector<float>& values);

private:
    class SandboxParameter;
    class Coordinator;
    friend class SandboxParameter;

    // DESIGN NOTE: built only after the worker has loaded the plugin, so
    // the bus layout and MIDI flags can match the real plugin (`shape`):
    // JUCE fixes an AudioProcessor's buses at construction. That is why the
    // Coordinator, which has to exist first to launch the worker, owns the
    // crashed flag rather than this class.
    SandboxedPluginNode (juce::String pathIn, juce::String formatNameIn, std::unique_ptr<Coordinator> coordinatorIn,
                         const sandbox::PluginShape& shapeIn);

    static BusesProperties busesFor (const sandbox::PluginShape&);

    void setupParameters (const std::vector<sandbox::ParamInfo>& params);

    // Called by a SandboxParameter when its value changes (any thread, per
    // AudioProcessorParameter::setValue's own contract) — a lock-free
    // atomic store into the shared region if attached, otherwise a no-op
    // (the value is still cached on the SandboxParameter itself; it reaches
    // the child once prepareToPlay() finishes the next attach — see its
    // definition).
    void pushParamValue (int index, float value) noexcept;

    // M10: crash-recovery UX polish — see processBlock()'s call sites.
    // Ramps `buffer` toward `target` (0 on crash/detach, 1 on a fresh
    // attach) instead of the hard buffer.clear()/instant-passthrough this
    // class used before, so a crash or a restart doesn't produce an audible
    // click. RT-safe: outputGain is a juce::SmoothedValue, same mechanism
    // GainProcessor already uses for its own knob smoothing — no
    // allocation/lock, just a per-sample multiply.
    void rampGainTo (juce::AudioBuffer<float>& buffer, float target) noexcept;

    // Today's processBlock body, moved verbatim: one shared-memory round
    // trip reading frameInput / writing frameOutput. Sets frameHealthy;
    // clears frameOutput and sets frameHealthy = false on the
    // pendingSlotOutstanding and spin-timeout paths instead of ramping the
    // caller's buffer directly.
    void runFrameRoundTrip();

    juce::String pluginPath, formatName;
    juce::String pluginName, manufacturerName;

    std::unique_ptr<Coordinator> coordinator;   // owns the crashed flag, see the constructor's DESIGN NOTE
    sandbox::PluginShape shape;
    std::atomic<bool> attached { false };

    juce::File regionFile;   // deleted in the destructor — never shared beyond this node + its own child
    std::unique_ptr<juce::MemoryMappedFile> mapping;
    std::unique_ptr<sandbox::RegionView> regionView;
    int regionMaxBlockSize = 0;

    // Wakes the worker's pump thread when a frame is filled. Created once,
    // with the region file, and kept for the node's lifetime, so
    // processBlock never sees it change. See SandboxWakeEvent.h.
    sandbox::WakeEvent wakeEvent;

    // Frame buffering: out-of-process plugins do exactly one IPC round trip
    // per *device callback*, not per sub-block, even when LoomAudioEngine
    // subdivides the callback. processBlock accumulates sub-blocks into one
    // device-buffer-sized frame and only crosses the process boundary when
    // the frame is full. Output therefore lags input by exactly one frame -
    // see prepareToPlay's setLatencySamples call and this class's spec entry
    // (the removed spec 2026-08-29-sub-block-render-design (git history)).
    juce::AudioBuffer<float> frameInput, frameOutput;
    int regionChannels = 0;   // max(in, out) of the hosted plugin

    // MIDI rides the same frames as audio: input events are collected at
    // their frame offset, and the plugin's output events come back one frame
    // later, in step with the audio latency. Preallocated in prepareToPlay.
    juce::MidiBuffer frameMidiIn, frameMidiOut, scratchMidiOut;

    // DESIGN NOTE, MIDI routing pass: a frame the child could not take (its
    // previous slot still outstanding) used to drop its input MIDI, and a
    // late frame's output MIDI was thrown away when the slot was reclaimed.
    // A dropped Note Off or pedal-up left the hosted synth, or whatever the
    // plugin's own MIDI out fed, holding a note forever. Everything but
    // Note On is now carried to sample 0 of the next frame instead (a late
    // Note On would only play out of time). Bounded by carryBytesLimit.
    juce::MidiBuffer carriedMidiIn, carriedMidiOut;
    static constexpr int carryBytesLimit = sandbox::midiAreaBytes / 4;
    static void carryStateEvents (const juce::MidiBuffer& from, juce::MidiBuffer& into) noexcept;

    // The play head as it was at the start of the frame being filled; what
    // the hosted plugin sees as its transport for that frame.
    sandbox::TransportBlock frameTransport;
    int frameSize = 0;
    int frameFill = 0;
    bool frameHealthy = false;   // did the last round trip complete

    // processBlock()-only bookkeeping (never touched from any other
    // thread): true when a previous block's slot is still outstanding (the
    // spin-wait gave up before the child finished it) — see processBlock()'s
    // own comment for why this, not immediately reusing the slot, is what
    // keeps the handshake race-free.
    bool pendingSlotOutstanding = false;

    // processBlock()-only: when the current outstanding slot was first
    // abandoned. A slot still unprocessed after hungWorkerMs means the
    // worker is alive (pings still answer) but stuck, so it is marked
    // crashed: the UI then offers a restart instead of staying silent.
    double stallStartMs = 0.0;
    static constexpr double hungWorkerMs = 3000.0;

    // M10: starts silent (0) — prepareToPlay() resets it back to 0 on every
    // (re)build too, matching attached's own "false until the handshake
    // actually succeeds" starting state, so the two never disagree about
    // whether there's anything worth ramping up from.
    juce::SmoothedValue<float> outputGain { 0.0f };
    static constexpr double declickSeconds = 0.01;

    std::vector<SandboxParameter*> paramList;   // owned by AudioProcessor's parameter tree, not here

    // Message-thread only: the last state blob fetched from or sent to the
    // child, returned by getStateInformation when the child cannot answer.
    juce::MemoryBlock lastKnownState;

    static constexpr int loadTimeoutMs = 10000;    // matches PluginScanner::scanIsolated's default
    static constexpr int attachTimeoutMs = 5000;
    static constexpr int stateTimeoutMs = 5000;

    // Bounded by wall-clock time, not iteration count, so a slow machine
    // doesn't spuriously time out sooner than a fast one — see
    // processBlock()'s definition. A bit under half a typical 512-sample-
    // @44.1kHz block's ~11.6ms budget, leaving headroom for whatever this
    // node's own downstream graph nodes still need to do in the same
    // callback.
    static constexpr double spinBudgetMs = 5.0;

    // Song export renders offline (isNonRealtime()), where no deadline
    // exists: a slow plugin must still land in the file rather than a
    // silent block. Long enough for any sane plugin's block, short enough
    // that a hung worker still fails the export within seconds.
    static constexpr double nonRealtimeSpinBudgetMs = 2000.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SandboxedPluginNode)
};

} // namespace loom
