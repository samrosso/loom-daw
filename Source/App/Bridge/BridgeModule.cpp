#include "BridgeModule.h"

namespace loom
{

void BridgeEvents::push (const juce::String& eventId, const juce::var& payload)
{
    if (! batching)
    {
        emitNow (eventId, payload);
        return;
    }

    if (tap != nullptr)
        tap (eventId, payload);

    batch.add (eventId, payload);
}

void BridgeEvents::pushDiscrete (const juce::String& eventId, const juce::var& payload)
{
    if (! batching)
    {
        emitNow (eventId, payload);
        return;
    }

    if (tap != nullptr)
        tap (eventId, payload);

    auto* entry = new juce::DynamicObject();
    entry->setProperty ("e", eventId);
    entry->setProperty ("p", payload);
    discrete.add (juce::var (entry));
}

void BridgeEvents::emitNow (const juce::String& eventId, const juce::var& payload)
{
    if (tap != nullptr && eventId != "tick-batch")
        tap (eventId, payload);

    if (browser != nullptr)
        browser->emitEventIfBrowserIsVisible (eventId, payload);
}

void BridgeEvents::beginTick (bool forgetSentPayloads)
{
    batching = true;
    if (forgetSentPayloads)
        batch.reset();
}

void BridgeEvents::flushTick()
{
    batching = false;

    // An unchanged tick emits nothing, the common idle case.
    if (batch.isEmpty() && discrete.isEmpty())
        return;

    auto entries = batch.take();
    for (const auto& entry : discrete)
        entries.append (entry);
    discrete.clearQuick();

    emitNow ("tick-batch", entries);
}

void BridgeContext::projectChanged (ProjectChange change)
{
    for (auto* module : modules)
        module->projectChanged (change);
}

void BridgeContext::pushParamChanged (NodeId id, uint32_t paramId, float value)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("nodeId", static_cast<int64_t> (id));
    obj->setProperty ("paramId", static_cast<int> (paramId));
    obj->setProperty ("value", static_cast<double> (value));
    // A change, not a state. A repeated value must still arrive.
    events.pushDiscrete ("param-changed", juce::var (obj));
}

void BridgeContext::pushTransportState()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("isPlaying", controller.isPlaying());
    events.emitNow ("transport-state", juce::var (obj));
}

} // namespace loom
