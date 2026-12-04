#pragma once

#include <juce_core/juce_core.h>

#include <map>

namespace loom
{

/**
    Coalesces one 30Hz UI tick's push events into a single bridge emission,
    and drops the ones whose payload hasn't changed since the last tick.

    Why this exists: juce::WebBrowserComponent::emitEvent does NOT post a
    structured message. It serialises the payload to JSON, escapes it, pastes
    it into a fresh JavaScript source string, and hands that to
    ICoreWebView2::ExecuteScript (juce_WebBrowserComponent.cpp's emitEvent).
    Every event is therefore a separate script compile-and-evaluate on the
    WebView's renderer main thread. MainComponent::timerCallback emitted ~19
    of them unconditionally per tick; a CDP timeline trace of a 50-node
    project measured 3400 EvaluateScript calls in 6 seconds costing 1090ms on
    a renderer main thread that was already saturated at 5996ms of 6000ms.

    Two reductions, both here rather than at the call sites so every tick
    event gets them uniformly:
      - identical-payload suppression, keyed by event id, by structural\n        comparison with the last payload queued (callers must hand over a\n        payload they will not mutate afterwards, which every push builder\n        does by constructing it fresh). Most tick events
        carry an empty change list on most ticks (no Recorder armed, no
        Sequencer running, nothing modulating), and re-sending an identical
        `{"values":[]}` 30 times a second is pure cost.
      - coalescing: what survives is emitted as ONE event carrying an array
        of { e: <eventId>, p: <payload> } entries, so a tick costs one
        ExecuteScript instead of one per event.

    The frontend keeps listening on each individual event id as well as the
    batch (ui/src/bridge.ts's onBatched), so an event emitted outside a tick
    still arrives on its own id and nothing has to know which path it took.
*/
class PushEventBatch
{
public:
    // Queues one event unless its serialised payload is identical to the last
    // one queued under the same id. Returns whether it was queued.
    bool add (const juce::String& eventId, const juce::var& payload);

    [[nodiscard]] bool isEmpty() const noexcept { return queued.isEmpty(); }
    [[nodiscard]] int size() const noexcept { return queued.size(); }

    // The queued entries as a var array, leaving the queue empty. The
    // change-tracking state is deliberately NOT cleared: it spans ticks,
    // which is the entire point of it.
    juce::var take();

    // Forgets both the queue and every remembered payload, so the next add()
    // for any id queues again. MainComponent calls this periodically so a
    // frontend that somehow missed an event re-syncs within a second rather
    // than staying stale until the value happens to change.
    void reset();

private:
    std::map<juce::String, juce::var> lastPayload;
    juce::Array<juce::var> queued;
};

} // namespace loom
