#pragma once

#include "../AppSettings.h"
#include "../GraphStateSerialization.h"
#include "../ProjectController.h"
#include "../PushEventBatch.h"
#include "../SamplePreviewPlayer.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <functional>
#include <type_traits>
#include <vector>

/*  The native bridge, split by domain. MainComponent hosts the WebView and
    owns one BridgeModule per domain (graph edits, plugins, files, MIDI, ...).
    Each module registers its own native functions, owns the state only it
    uses (file choosers, caches, last-sent payloads), and does its own share
    of the 30Hz tick. What several modules share lives in BridgeContext.
    Argument shapes are documented in ui/src/bridge.ts, the one other place
    that has to agree with each handler. */

namespace loom
{

// Forward-declared: LoomAudioEngine.h pulls in the whole render pipeline,
// and most bridge modules never touch the engine. Those that do include it.
class LoomAudioEngine;

// Every push event leaves through here. Inside a tick, push() queues into
// one coalesced "tick-batch" emission that skips unchanged payloads (see
// PushEventBatch.h). Outside a tick it emits at once, which the event-driven
// callers need (a plugin scan step, a MIDI hot-plug, an editor opening).
// ui/src/bridge.ts's onEvent subscribes to both paths, so no caller has to
// know which one it took.
class BridgeEvents
{
public:
    void setBrowser (juce::WebBrowserComponent* browserToUse) noexcept { browser = browserToUse; }

    void push (const juce::String& eventId, const juce::var& payload);

    // Batched like push(), but never dropped as a repeat. For an event that
    // reports a change rather than a state (param-changed), or whose caller
    // already pushes only on change: the batch's identical-payload skip
    // compares against the last payload under the same id, so a repeat of an
    // old value after a change the frontend made itself would be lost.
    void pushDiscrete (const juce::String& eventId, const juce::var& payload);

    // Always immediate, never batched: for an event whose identical-payload
    // skip would be wrong (a second transport auto-stop), or which does its
    // own change detection.
    void emitNow (const juce::String& eventId, const juce::var& payload);

    // Starts batching. forgetSent drops the batch's memory of what was
    // already sent, so this tick re-sends everything.
    void beginTick (bool forgetSent);

    // Emits whatever the tick queued, as one "tick-batch" event, and stops
    // batching. An unchanged tick emits nothing at all.
    void flushTick();

    // Makes the next tick re-send every payload, e.g. once nodes come into view.
    void forgetSent() { batch.reset(); }

private:
    juce::WebBrowserComponent* browser = nullptr;
    PushEventBatch batch;

    // This tick's pushDiscrete() entries, in PushEventBatch's { e, p } shape.
    juce::Array<juce::var> discrete;
    bool batching = false;
};

// What a project-level change means to the modules that cache project state.
enum class ProjectChange
{
    undoRedo,   // ProjectState moved under every module's feet
    replaced    // load, new project or shell open: new node ids too
};

// The 30Hz tick's last-run figures, written by MainComponent::timerCallback
// and read back by getDebugStats. Written every tick: the marks they come
// from are collected unconditionally anyway.
struct TickStats
{
    double totalMs = 0.0;
    double gapMs = 0.0;
    double slowestMs = 0.0;
    const char* slowestSection = "";
};

class BridgeModule;

// State and services more than one module needs. Owned by MainComponent;
// every reference here outlives every module.
struct BridgeContext
{
    ProjectController& controller;
    AppSettings& appSettings;
    juce::AudioDeviceManager& deviceManager;
    LoomAudioEngine& audioEngine;
    SamplePreviewPlayer& samplePreviewPlayer;
    BridgeEvents& events;

    // The component hosting the WebView. Window chrome reaches its top-level
    // window and native peer through it.
    juce::Component& hostComponent;

    // The WebView itself, set by MainComponent once it exists. Settings >
    // Visual's page zoom goes straight to it.
    juce::WebBrowserComponent* browser = nullptr;

    // A song export or a freeze render owns the transport and detaches the
    // device for its whole run. ProjectBridge sets it; transport calls are
    // refused while it is set.
    bool offlineRenderActive = false;

    // The page finished fetching a graph. Main.cpp closes the splash then.
    std::function<void()> frontendReady;

    // A user-opened project load. Main.cpp swaps the window for the splash.
    std::function<void (const juce::String& name)> projectLoadStarting;
    std::function<void (bool ok)> projectLoadEnded;

    TickStats tickStats;

    // Every module, in tick order. MainComponent fills it once.
    std::vector<BridgeModule*> modules;

    // Tells every module the project changed underneath it, see ProjectChange.
    void projectChanged (ProjectChange change);

    // "param-changed": a value the frontend did not set itself moved (a
    // plugin's own GUI, a MIDI jump to a stepped param).
    void pushParamChanged (NodeId id, uint32_t paramId, float value);

    // "transport-state" { isPlaying }, emitted at once. See
    // TransportBridge::tick for the auto-stop case it exists for.
    void pushTransportState();
};

// Hands a module's tick the node state every live push reads, plus the
// timer's perf marks. Each module marks its own sections, so a slow tick's
// log line still names the push that cost it.
class BridgeTick
{
public:
    struct Mark { const char* label; double ms; };

    BridgeTick (const AllNodeStateSnapshot& state, int ticksSinceResync, std::vector<Mark>& marksToUse)
        : nodeState (state), ticksSinceBatchResync (ticksSinceResync), marks (marksToUse) {}

    void mark (const char* label) { marks.push_back ({ label, juce::Time::getMillisecondCounterHiRes() }); }

    const AllNodeStateSnapshot& nodeState;

    // 0 on the once-a-second tick that re-sends everything. Lets a module
    // align its own change detection and half-rate pushes with it.
    const int ticksSinceBatchResync;

private:
    std::vector<Mark>& marks;
};

// Adds one module's handlers to the WebView options. add() picks the right
// adapter from the handler's own signature:
//   juce::var handler (const juce::Array<juce::var>&)   sync, with args
//   juce::var handler()                                  sync, no args
//   void handler (const juce::Array<juce::var>&, Completion)  async, with args
//   void handler (Completion)                            async, no args
// An async handler completes the JS promise itself, later.
class NativeFunctionRegistrar
{
public:
    using Completion = std::function<void (juce::var)>;

    explicit NativeFunctionRegistrar (juce::WebBrowserComponent::Options& optionsToExtend)
        : options (optionsToExtend) {}

    template <typename Self, typename Handler>
    NativeFunctionRegistrar& add (const char* name, Self* self, Handler handler)
    {
        using Args = const juce::Array<juce::var>&;

        options = options.withNativeFunction (name, [self, handler] (Args args, Completion complete)
        {
            juce::ignoreUnused (args);

            if constexpr (std::is_invocable_v<Handler, Self*, Args, Completion>)
                std::invoke (handler, self, args, std::move (complete));
            else if constexpr (std::is_invocable_v<Handler, Self*, Completion>)
                std::invoke (handler, self, std::move (complete));
            else if constexpr (std::is_invocable_v<Handler, Self*, Args>)
                complete (std::invoke (handler, self, args));
            else
                complete (std::invoke (handler, self));
        });
        return *this;
    }

private:
    juce::WebBrowserComponent::Options& options;
};

class BridgeModule
{
public:
    explicit BridgeModule (BridgeContext& contextToUse)
        : ctx (contextToUse),
          controller (contextToUse.controller),
          appSettings (contextToUse.appSettings),
          deviceManager (contextToUse.deviceManager) {}

    virtual ~BridgeModule() = default;

    virtual void registerFunctions (NativeFunctionRegistrar& registrar) = 0;

    // This module's share of the 30Hz tick. Runs inside the tick batch.
    virtual void tick (BridgeTick&) {}

    virtual void projectChanged (ProjectChange) {}

protected:
    BridgeContext& ctx;

    // The three every domain reaches for, named as handler bodies use them.
    ProjectController& controller;
    AppSettings& appSettings;
    juce::AudioDeviceManager& deviceManager;

    void pushEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.push (eventId, payload); }
    void pushDiscreteEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.pushDiscrete (eventId, payload); }
    void emitEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.emitNow (eventId, payload); }

    // GraphModel -> juce::var. Bodies in GraphStateSerialization.cpp, free
    // functions over a const ProjectController so they are unit-testable.
    //
    // A handful of mutations (removeNode's Group cascade, duplicateNodes'
    // reconnected edges, createGroup's boundary rewiring) have a net
    // topology effect the frontend can't predict without re-implementing
    // that cascade. snapshotGraphTopology() captures node ids, each one's
    // parentGroupId and edge ids, never params, before and after the
    // mutation. graphDeltaToVar() diffs the two into exactly what changed:
    // full descriptors for anything new, ids for anything removed, and
    // (id, newParentGroupId) pairs for any survivor whose parent changed.
    using GraphTopologySnapshot = graphwire::TopologySnapshot;

    juce::var nodeDescriptorToVar (const NodeDescriptor& d) const
    {
        return graphwire::nodeDescriptorToVar (d, controller.hasPluginCrashed (d.id));
    }

    juce::var edgeToVar (const Edge& e) const { return graphwire::edgeToVar (e); }

    GraphTopologySnapshot snapshotGraphTopology() const { return graphwire::snapshotTopology (controller); }

    juce::var graphDeltaToVar (const GraphTopologySnapshot& before,
                               const std::vector<NodeId>& updatedNodeIds = {},
                               const std::vector<EdgeId>& updatedEdgeIds = {}) const
    {
        return graphwire::topologyDeltaToVar (controller, before, updatedNodeIds, updatedEdgeIds);
    }
};

} // namespace loom
