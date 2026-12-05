#pragma once

#include "../AppSettings.h"
#include "../GraphStateSerialization.h"
#include "../ProjectController.h"
#include "../PushEventBatch.h"
#include "../SamplePreviewPlayer.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <functional>
#include <map>
#include <type_traits>
#include <vector>

/*  The native bridge, split by domain.
    MainComponent owns one BridgeModule per domain.
    Each registers its functions and does its 30Hz share.
    Shared state lives in BridgeContext.
    Argument shapes are documented in ui/src/bridge.ts. Keep both agreeing. */

namespace loom
{

// Forward-declared: LoomAudioEngine.h pulls in the whole render pipeline.
class LoomAudioEngine;

// Every push event leaves through here.
// Inside a tick, push() coalesces and skips unchanged payloads.
// Outside a tick it emits at once.
class BridgeEvents
{
public:
    void setBrowser (juce::WebBrowserComponent* browserToUse) noexcept { browser = browserToUse; }

    void push (const juce::String& eventId, const juce::var& payload);

    // Batched like push(), but never dropped as a repeat.
    // The frontend may have changed the value since last send.
    void pushDiscrete (const juce::String& eventId, const juce::var& payload);

    // Never batched. For events where skipping repeats is wrong.
    void emitNow (const juce::String& eventId, const juce::var& payload);

    // forgetSent makes this tick re-send everything.
    void beginTick (bool forgetSent);

    // Emits queued events as one "tick-batch".
    void flushTick();

    // Next tick re-sends all, e.g. once nodes come into view.
    void forgetSent() { batch.reset(); }

    // Sees every event before batching and dedup. Control API.
    std::function<void (const juce::String& eventId, const juce::var& payload)> tap;

private:
    juce::WebBrowserComponent* browser = nullptr;
    PushEventBatch batch;

    // This tick's pushDiscrete() entries, in PushEventBatch's { e, p } shape.
    juce::Array<juce::var> discrete;
    bool batching = false;
};

// A project change, as seen by modules caching state.
enum class ProjectChange
{
    undoRedo,   // ProjectState moved under every module's feet.
    replaced    // Load, new project or shell open. New node ids.
};

// Last tick's timings. Written by the timer, read by getDebugStats.
struct TickStats
{
    double totalMs = 0.0;
    double gapMs = 0.0;
    double slowestMs = 0.0;
    const char* slowestSection = "";
};

class BridgeModule;

// One native function as registered: arguments, then completion.
using NativeCompletion = std::function<void (juce::var)>;
using NativeHandler = std::function<void (const juce::Array<juce::var>&, NativeCompletion)>;

// State shared between modules. Owned by MainComponent.
// Every reference here outlives every module.
struct BridgeContext
{
    ProjectController& controller;
    AppSettings& appSettings;
    juce::AudioDeviceManager& deviceManager;
    LoomAudioEngine& audioEngine;
    SamplePreviewPlayer& samplePreviewPlayer;
    BridgeEvents& events;

    // The component hosting the WebView.
    juce::Component& hostComponent;

    // The WebView, set once it exists. Page zoom uses it.
    juce::WebBrowserComponent* browser = nullptr;

    // Export or freeze render owns the transport. Device detached.
    // Transport calls are refused while set.
    bool offlineRenderActive = false;

    // Page fetched a graph. Main.cpp closes the splash.
    std::function<void()> frontendReady;

    // User-opened load. Main.cpp shows the splash.
    std::function<void (const juce::String& name)> projectLoadStarting;
    std::function<void (bool ok)> projectLoadEnded;

    TickStats tickStats;

    // Every module, in tick order. MainComponent fills it once.
    std::vector<BridgeModule*> modules;

    // Every native function by name, for the Control API.
    std::map<juce::String, NativeHandler> commands;

    // See ProjectChange.
    void projectChanged (ProjectChange change);

    // "param-changed": a value the frontend did not set moved.
    void pushParamChanged (NodeId id, uint32_t paramId, float value);

    // "transport-state", emitted at once. See TransportBridge::tick.
    void pushTransportState();
};

// Node state and perf marks for one tick.
// Each module marks its sections, so slow ticks name culprits.
class BridgeTick
{
public:
    struct Mark { const char* label; double ms; };

    BridgeTick (const AllNodeStateSnapshot& state, int ticksSinceResync, std::vector<Mark>& marksToUse)
        : nodeState (state), ticksSinceBatchResync (ticksSinceResync), marks (marksToUse) {}

    void mark (const char* label) { marks.push_back ({ label, juce::Time::getMillisecondCounterHiRes() }); }

    const AllNodeStateSnapshot& nodeState;

    // 0 on the once-a-second full re-send tick.
    const int ticksSinceBatchResync;

private:
    std::vector<Mark>& marks;
};

// Adds one module's handlers to the WebView options.
// add() picks the adapter from the handler's signature:
// - `juce::var handler (const juce::Array<juce::var>&)`
// - `juce::var handler()`
// - `void handler (const juce::Array<juce::var>&, Completion)`
// - `void handler (Completion)`
// Async handlers complete the JS promise themselves, later.
class NativeFunctionRegistrar
{
public:
    using Completion = NativeCompletion;

    NativeFunctionRegistrar (juce::WebBrowserComponent::Options& optionsToExtend,
                             std::map<juce::String, NativeHandler>& commandsToFill)
        : options (optionsToExtend), commands (commandsToFill) {}

    template <typename Self, typename Handler>
    NativeFunctionRegistrar& add (const char* name, Self* self, Handler handler)
    {
        using Args = const juce::Array<juce::var>&;

        NativeHandler native = [self, handler] (Args args, Completion complete)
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
        };
        commands[name] = native;
        options = options.withNativeFunction (name, std::move (native));
        return *this;
    }

private:
    juce::WebBrowserComponent::Options& options;
    std::map<juce::String, NativeHandler>& commands;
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

    // Every domain uses these three. Named as handlers use them.
    ProjectController& controller;
    AppSettings& appSettings;
    juce::AudioDeviceManager& deviceManager;

    void pushEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.push (eventId, payload); }
    void pushDiscreteEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.pushDiscrete (eventId, payload); }
    void emitEvent (const juce::String& eventId, const juce::var& payload) { ctx.events.emitNow (eventId, payload); }

    // GraphModel to juce::var. Bodies in GraphStateSerialization.cpp.
    //
    // Some mutations have effects the frontend can't predict.
    // Snapshot topology before and after: ids, parents, edges.
    // graphDeltaToVar() diffs the two. Never compares params.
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
