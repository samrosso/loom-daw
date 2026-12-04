#include "BridgeModule.h"

namespace loom
{

void BridgeEvents::push (const juce::String& eventId, const juce::var& payload)
{
    if (batching)
        batch.add (eventId, payload);
    else
        emitNow (eventId, payload);
}

void BridgeEvents::pushDiscrete (const juce::String& eventId, const juce::var& payload)
{
    if (! batching)
    {
        emitNow (eventId, payload);
        return;
    }

    auto* entry = new juce::DynamicObject();
    entry->setProperty ("e", eventId);
    entry->setProperty ("p", payload);
    discrete.add (juce::var (entry));
}

void BridgeEvents::emitNow (const juce::String& eventId, const juce::var& payload)
{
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

    // An entirely unchanged tick emits nothing at all, which is the common
    // case on an idle graph and was previously ~19 script evaluations.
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
    // A change, not a state: the same value can legitimately repeat after
    // the frontend set the param itself (a MIDI toggle, a plugin GUI moving a
    // knob back), and the frontend must still hear it.
    events.pushDiscrete ("param-changed", juce::var (obj));
}

void BridgeContext::pushTransportState()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("isPlaying", controller.isPlaying());
    events.emitNow ("transport-state", juce::var (obj));
}

} // namespace loom
