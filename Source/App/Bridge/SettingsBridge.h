#pragma once

#include "BridgeModule.h"
#include "../AudioDeviceFallback.h"
#include "../../Graph/Render/ParallelGraphRenderer.h"

#include <array>

namespace loom
{

/*  Machine-level settings, audio device and Windows integration.
    Also debug stats and the PERF logs. */
class SettingsBridge final : public BridgeModule,
                             private juce::ChangeListener
{
public:
    explicit SettingsBridge (BridgeContext& context) : BridgeModule (context) {}
    ~SettingsBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Opens audio, restores choices, applies power and association.
    void start();

private:
    // Unplug, replug, restarts. Settings refetches on the push.
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    // Wire visualizer intensity, from AppSettings.
    juce::var handleGetMeterIntensity() const;
    juce::var handleSetMeterIntensity (const juce::Array<juce::var>& args);

    // Arrangement panel view, kept across launches.
    juce::var handleGetArrangementView() const;
    juce::var handleSetArrangementView (const juce::Array<juce::var>& args);

    // Device types, plus the current type's devices and rates.
    // Not const: JUCE's scan calls aren't const.
    juce::var handleGetAudioDeviceOptions();

    // The actually open setup, not just the persisted one.
    juce::var handleGetAudioDeviceSettings() const;

    // Applies a partial { deviceType?, outputDeviceName?,
    //   inputDeviceName?, sampleRate?, bufferSize? }.
    // Persists what the device accepted.
    // Returns { ok, error? } so Settings can show why.
    juce::var handleSetAudioDeviceSettings (const juce::Array<juce::var>& args);

    struct AudioDeviceApplyResult
    {
        bool ok = false;
        juce::String error;
    };
    AudioDeviceApplyResult applyAudioDeviceSettings (const juce::var& request);

    // Opens the persisted device, else a default one.
    void initialiseAudioDeviceFromSettings();
    [[nodiscard]] juce::AudioDeviceManager::AudioDeviceSetup savedDeviceSetup() const;

    // JUCE misses failed ASIO resets and dead WASAPI threads.
    // WASAPI rate restarts send no change message either.
    // Polled ~1 Hz. One reopen per loss, so no retry loop.
    void watchAudioDevice();
    int deviceCheckCountdown = 0;
    int deadDeviceChecks = 0;
    bool deviceWasAlive = false;
    double lastDeviceRate = 0.0;
    int lastDeviceBufferSize = 0;

    // Closes what is left and opens the next best device.
    // JUCE's unplug path can leave none: reuse the last live setup.
    void recoverAudioDevice (const juce::String& lost);
    audiodevice::Snapshot lastAliveDevice;

    // Acts only when the device lists change. So no loop.
    // Restores the saved device when it reappears after a fallback.
    // With nothing open, any new device is worth a retry.
    void followDeviceListChange();
    void restoreSavedDevice();
    juce::String lastDeviceListing;
    bool savedDeviceWasListed = true;

    // High Performance plan and overlay while Loom is open.
    // Each keeps its own restore record.
    void applyPowerPlanSetting();

    // Registers or removes the .loomproj association.
    void applyFileAssociationSetting();
    void applyPowerSchemeSetting();
    void applyPowerOverlaySetting();

    // defaultTempo only affects brand new projects.
    juce::var handleGetGeneralSettings() const;
    juce::var handleSetGeneralSettings (const juce::Array<juce::var>& args);

    // Settings > Visual: { pageZoom, canvasGridVisible, minimapVisible,
    //   signalFieldEnabled, stillWhenZoomedOut, accentHue }.
    // Partial updates. pageZoom applies at once, returned clamped.
    juce::var handleGetVisualSettings() const;
    juce::var handleSetVisualSettings (const juce::Array<juce::var>& args);

    // Snapshot for the "Debug info" overlay.
    // Pulled, not pushed: it is off by default.
    juce::var handleGetDebugStats() const;

    // Ticks until the next overload check.
    int renderCostLogCountdown = 0;
    void logRenderCostsIfOverloaded();

    // Costliest render tasks, one per line, for PERF logs.
    [[nodiscard]] juce::String describeTopRenderTasks() const;

    // "PERF dropout": checks load and xruns every tick.
    // Logs costliest nodes, even with debug logging off.
    void watchForDropouts();
    std::array<float, 60> worstCallbackLoads {};   // last ~2s of ticks, for the overlay
    size_t worstCallbackLoadIndex = 0;
    int lastXRunCount = -1;
    int lastCallbackOverruns = 0;
    int pendingXRuns = 0, pendingOverruns = 0;
    float pendingWorstLoad = 0.0f;
    juce::String pendingRenderState;   // Taken at the first dropout, not at write.
    juce::uint32 lastDropoutLogMs = 0;

    // Previous poll's counters, so the overlay shows rates.
    mutable render::ParallelGraphRenderer::Stats lastRenderStats;
    mutable juce::int64 lastRenderStatsTicks = 0;

    // Applies the hidden "legacy renderer" fallback.
    void applyGraphRendererEngine();

    JUCE_DECLARE_NON_COPYABLE (SettingsBridge)
};

} // namespace loom
