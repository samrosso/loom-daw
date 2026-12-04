#pragma once

#include "BridgeModule.h"
#include "../../Graph/Render/ParallelGraphRenderer.h"

#include <array>

namespace loom
{

/*  Machine-level settings: the General tab, meter intensity, the
    arrangement panel's view, the audio device, the Windows power plan, the
    .loomproj file association and the graph renderer choice. Also the
    debug overlay's stats pull and the "PERF render" log. */
class SettingsBridge final : public BridgeModule
{
public:
    explicit SettingsBridge (BridgeContext& context) : BridgeModule (context) {}
    ~SettingsBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

    // Opens the audio device, restores last session's choice over it, and
    // applies the power plan and file association settings.
    void start();

private:
    // The canvas wire visualizer's intensity setting — see AppSettings::
    // getMeterIntensity's doc comment. Thin AppSettings passthroughs, same
    // shape as handleGetPluginFolders/handleSetPluginFolders.
    juce::var handleGetMeterIntensity() const;
    juce::var handleSetMeterIntensity (const juce::Array<juce::var>& args);

    // The arrangement panel's height, zoom and fullscreen, kept across
    // launches. Same thin AppSettings passthrough as the pair above.
    juce::var handleGetArrangementView() const;
    juce::var handleSetArrangementView (const juce::Array<juce::var>& args);

    // Read-only catalogue: available device types (WASAPI/DirectSound/ASIO/
    // etc, whatever this build/machine has), and, for whichever type is
    // currently selected, its output/input device names and available
    // sample rates/buffer sizes. Same "return a catalogue" shape as
    // handleGetAvailablePlugins. Not const: AudioDeviceManager::
    // getAvailableDeviceTypes()/AudioIODeviceType::scanForDevices() aren't
    // const in this JUCE version, even though this handler never mutates
    // which device is actually open.
    juce::var handleGetAudioDeviceOptions();

    // The live, actually-open device setup (not just what's persisted in
    // AppSettings) — current type, output/input device name, sample rate,
    // buffer size, and whether a device is open at all.
    juce::var handleGetAudioDeviceSettings() const;

    // Applies a partial { deviceType?, outputDeviceName?, inputDeviceName?,
    // sampleRate?, bufferSize? } via deviceManager.setAudioDeviceSetup, then
    // persists whatever the device actually ended up with (not blindly the
    // request — JUCE may clamp an unsupported rate) into appSettings. Returns
    // { ok, error? } rather than a bare bool so the Settings panel can show
    // why a device failed to open (e.g. an ASIO device already claimed by
    // another app) — see applyAudioDeviceSettings's own comment.
    juce::var handleSetAudioDeviceSettings (const juce::Array<juce::var>& args);

    // Shared by the constructor (restoring last session's persisted choice)
    // and handleSetAudioDeviceSettings (a live change from the Settings
    // panel) — builds a juce::AudioDeviceManager::AudioDeviceSetup from
    // deviceManager's current setup overlaid with whichever fields `args`
    // supplies, applies it, and reports what happened.
    struct AudioDeviceApplyResult
    {
        bool ok = false;
        juce::String error;
        juce::String fallbackDevice;   // on failure: the device reopened instead, empty if none
    };
    AudioDeviceApplyResult applyAudioDeviceSettings (const juce::var& request, bool persistOnSuccess);

    // Restores last session's persisted device choice at startup, after the
    // usual initialiseWithDefaultDevices(0, 2) fallback is already open —
    // see the constructor's own comment for why a fallback always opens
    // first (a since-unplugged device shouldn't leave audio dead at launch).
    void initialiseAudioDeviceFromSettings();

    // Switches Windows to the High Performance plan and the Best performance
    // Power mode overlay while Loom is open (and back on disable/exit), per
    // AppSettings::isHighPerformancePowerPlanEnabled. Plan and overlay each
    // keep their own restore record.
    void applyPowerPlanSetting();

    // Registers or removes the .loomproj association per
    // AppSettings::isFileAssociationEnabled. Cheap when nothing changed.
    void applyFileAssociationSetting();
    void applyPowerSchemeSetting();
    void applyPowerOverlaySetting();

    // Thin AppSettings passthroughs, same shape as handleGetMeterIntensity/
    // handleSetMeterIntensity. defaultTempo only ever takes effect for a
    // brand new project (see MainComponent's constructor); it doesn't touch
    // the currently-open project's own live tempo.
    juce::var handleGetGeneralSettings() const;
    juce::var handleSetGeneralSettings (const juce::Array<juce::var>& args);

    // Settings > Visual: { pageZoom, canvasGridVisible, minimapVisible, signalFieldEnabled, stillWhenZoomedOut, accentHue }.
    // Same partial-update shape as setGeneralSettings. A pageZoom change is
    // applied to the WebView at once, then returned clamped.
    juce::var handleGetVisualSettings() const;
    juce::var handleSetVisualSettings (const juce::Array<juce::var>& args);

    // Settings > General's "Debug info" overlay (ui/src/DebugOverlay.tsx):
    // one flat snapshot of everything worth watching live — audio device/
    // CPU/xruns, the graph's node/edge/plugin counts and its rolled-up
    // latency, and the 30Hz message-thread tick cost recorded by
    // timerCallback below. A plain pull the overlay polls a few times a
    // second while it's mounted, deliberately NOT another push event: it is
    // off by default, and a push would cost every user a per-tick payload
    // nobody is looking at. Cheap enough to answer synchronously — every
    // field is already a counter or a cached number.
    juce::var handleGetDebugStats() const;

    // "PERF render" log: ticks until the next overload check, so a pass
    // running over budget names its costliest nodes every ~2s, not 30x/s.
    int renderCostLogCountdown = 0;
    void logRenderCostsIfOverloaded();

    // The costliest render tasks, one per line, for both PERF logs.
    [[nodiscard]] juce::String describeTopRenderTasks() const;

    // "PERF dropout": every tick, collects the audio callback's worst load
    // and checks the device xrun count and LoomAudioEngine's own overrun
    // count. On any new one, logs it with the costliest nodes, at most every
    // few seconds, even with debug logging off (writeToLogAlways): the next
    // real dropout leaves the node that caused it in loom.log.
    void watchForDropouts();
    std::array<float, 60> worstCallbackLoads {};   // last ~2s of ticks, for the overlay
    size_t worstCallbackLoadIndex = 0;
    int lastXRunCount = -1;
    int lastCallbackOverruns = 0;
    int pendingXRuns = 0, pendingOverruns = 0;
    float pendingWorstLoad = 0.0f;
    juce::String pendingRenderState;   // taken at the batch's first dropout, not when the line is written
    juce::uint32 lastDropoutLogMs = 0;

    // Parallel graph render: the previous getDebugStats poll's renderer
    // counters, so the overlay shows rates rather than lifetime totals.
    mutable render::ParallelGraphRenderer::Stats lastRenderStats;
    mutable juce::int64 lastRenderStatsTicks = 0;

    // Applies AppSettings' hidden "legacy renderer" fallback to the graph.
    void applyGraphRendererEngine();

    JUCE_DECLARE_NON_COPYABLE (SettingsBridge)
};

} // namespace loom
