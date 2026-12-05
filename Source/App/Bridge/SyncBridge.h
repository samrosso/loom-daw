#pragma once

#include "BridgeModule.h"
#include "../../Sync/ExternalSync.h"

namespace loom
{

/*  Settings > Sync: Ableton Link and MIDI clock.
    Paused while export or freeze owns the transport. */
class SyncBridge final : public BridgeModule
{
public:
    explicit SyncBridge (BridgeContext& context);

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // getSyncSettings() -> { source, linkStartStopSync,
    //   midiClockInput, ok, state }
    // setSyncSettings returns the same.
    // ok is false if the clock device won't open.
    juce::var handleGetSyncSettings() const;
    juce::var handleSetSyncSettings (const juce::Array<juce::var>& args);

    juce::var settingsToVar (bool ok) const;
    juce::var stateToVar() const;

    ExternalSync sync;
};

} // namespace loom
