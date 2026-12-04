#pragma once

#include "BridgeModule.h"
#include "../../Sync/ExternalSync.h"

namespace loom
{

/*  Settings > Sync: Ableton Link and external MIDI clock. Owns the
    ExternalSync, applies the persisted choice at launch, ticks it at 30Hz
    and pushes "sync-state" when what the Sync tab or the BPM field shows
    changes. Paused while a song export or freeze owns the transport. */
class SyncBridge final : public BridgeModule
{
public:
    explicit SyncBridge (BridgeContext& context);

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // getSyncSettings() -> { source, linkStartStopSync, midiClockInput, ok, state }
    // setSyncSettings({ source?, linkStartStopSync?, midiClockInput? }) -> the
    // same, ok false when the MIDI clock device would not open.
    juce::var handleGetSyncSettings() const;
    juce::var handleSetSyncSettings (const juce::Array<juce::var>& args);

    juce::var settingsToVar (bool ok) const;
    juce::var stateToVar() const;

    ExternalSync sync;
};

} // namespace loom
