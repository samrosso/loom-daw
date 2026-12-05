#pragma once

#include <juce_core/juce_core.h>

#include <map>

namespace loom
{

/**
    Coalesces a 30Hz tick's push events into one emission.
    Unchanged payloads are dropped.

    emitEvent runs a new script per call.
    About 19 events per tick saturated the renderer.

    Payloads must not be mutated after add().
    The frontend still listens on individual ids too.
*/
class PushEventBatch
{
public:
    // Queues unless unchanged. Returns whether queued.
    bool add (const juce::String& eventId, const juce::var& payload);

    [[nodiscard]] bool isEmpty() const noexcept { return queued.isEmpty(); }
    [[nodiscard]] int size() const noexcept { return queued.size(); }

    // Takes the queue. Change tracking spans ticks.
    juce::var take();

    // Forgets everything, so stale frontends resync.
    void reset();

private:
    std::map<juce::String, juce::var> lastPayload;
    juce::Array<juce::var> queued;
};

} // namespace loom
