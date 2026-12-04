#include "SettingsBridge.h"
#include "BridgeArgs.h"
#include "../LoomAudioEngine.h"
#include "../AudioDeviceFallback.h"
#include "../DebugLogging.h"
#include "../FileAssociation.h"
#include "../PowerScheme.h"
#include "../../Graph/HardwareInputBus.h"

#include <algorithm>

namespace loom
{

using namespace bridge;

void SettingsBridge::start()
{
    // §4.1: open JUCE's own default device first as the guaranteed fallback
    // (it tries every device type in turn), then attempt to restore
    // whatever the user last configured in Settings on top of it. 0/2: a
    // persisted input device (see initialiseAudioDeviceFromSettings) still
    // overrides this once applied.
    deviceManager.initialiseWithDefaultDevices (0, 2);

    // Apply the persisted Modulation block size before the callback is
    // registered, so the very first audio callback already renders
    // sub-blocked rather than briefly at the full device buffer.
    ctx.audioEngine.setModulationBlockSize (appSettings.getModulationBlockSize());
    ctx.audioEngine.setMetronomeEnabled (appSettings.isMetronomeEnabled());

    // Parallel graph render: workers start here, before the first callback.
    controller.getAudioProcessorGraph().getRenderer().setThreadCount (
        AppSettings::resolveAudioThreadCount (appSettings.getAudioThreadCount()));
    applyGraphRendererEngine();

    deviceManager.addAudioCallback (&ctx.audioEngine);
    initialiseAudioDeviceFromSettings();
    applyPowerPlanSetting();
    applyFileAssociationSetting();
}

SettingsBridge::~SettingsBridge()
{
    if (const auto restore = appSettings.getPowerSchemeToRestore(); restore.isNotEmpty())
    {
        // If the active plan is no longer High Performance the user changed
        // it during the session, so leave it alone.
        if (getActivePowerSchemeGuid() == juce::String (highPerformancePowerSchemeGuid))
        {
            const bool ok = setActivePowerSchemeGuid (restore);
            juce::Logger::writeToLog ("Power plan: restored " + restore + (ok ? "" : " (failed)"));
        }
        appSettings.setPowerSchemeToRestore ({});
    }

    if (const auto restore = appSettings.getPowerOverlayToRestore(); restore.isNotEmpty())
    {
        // Same rule as the plan: only restore if Best performance is still active.
        if (getActivePowerOverlayGuid() == juce::String (bestPerformancePowerOverlayGuid))
        {
            const bool ok = setActivePowerOverlayGuid (restore);
            juce::Logger::writeToLog ("Power mode: restored " + restore + (ok ? "" : " (failed)"));
        }
        appSettings.setPowerOverlayToRestore ({});
    }
}

void SettingsBridge::tick (BridgeTick& tick)
{
    watchForDropouts();
    logRenderCostsIfOverloaded();
    tick.mark ("renderCosts");
}

void SettingsBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getArrangementView", this, &SettingsBridge::handleGetArrangementView);
    r.add ("setArrangementView", this, &SettingsBridge::handleSetArrangementView);
    r.add ("getMeterIntensity", this, &SettingsBridge::handleGetMeterIntensity);
    r.add ("setMeterIntensity", this, &SettingsBridge::handleSetMeterIntensity);
    r.add ("getAudioDeviceOptions", this, &SettingsBridge::handleGetAudioDeviceOptions);
    r.add ("getAudioDeviceSettings", this, &SettingsBridge::handleGetAudioDeviceSettings);
    r.add ("setAudioDeviceSettings", this, &SettingsBridge::handleSetAudioDeviceSettings);
    r.add ("getGeneralSettings", this, &SettingsBridge::handleGetGeneralSettings);
    r.add ("setGeneralSettings", this, &SettingsBridge::handleSetGeneralSettings);
    r.add ("getVisualSettings", this, &SettingsBridge::handleGetVisualSettings);
    r.add ("setVisualSettings", this, &SettingsBridge::handleSetVisualSettings);
    // Polled by the canvas's debug-info overlay while Settings > General's
    // "Debug info" is on - see handleGetDebugStats.
    r.add ("getDebugStats", this, &SettingsBridge::handleGetDebugStats);
}

juce::var SettingsBridge::handleGetMeterIntensity() const
{
    return juce::var (static_cast<double> (appSettings.getMeterIntensity()));
}

juce::var SettingsBridge::handleSetMeterIntensity (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    appSettings.setMeterIntensity (static_cast<float> (static_cast<double> (args[0])));
    return juce::var (true);
}

juce::var SettingsBridge::handleGetArrangementView() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("height", appSettings.getArrangementPanelHeight());
    obj->setProperty ("zoom", appSettings.getArrangementZoom());
    obj->setProperty ("fullscreen", appSettings.isArrangementFullscreen());
    return juce::var (obj);
}

juce::var SettingsBridge::handleSetArrangementView (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto& view = args[0];
    appSettings.setArrangementView (static_cast<int> (view.getProperty ("height", appSettings.getArrangementPanelHeight())),
                                    static_cast<double> (view.getProperty ("zoom", appSettings.getArrangementZoom())),
                                    static_cast<bool> (view.getProperty ("fullscreen", appSettings.isArrangementFullscreen())));
    return juce::var (true);
}

juce::var SettingsBridge::handleGetAudioDeviceOptions()
{
    auto* obj = new juce::DynamicObject();

    juce::Array<juce::var> deviceTypes;
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        deviceTypes.add (type->getTypeName());
    obj->setProperty ("deviceTypes", deviceTypes);

    auto* currentType = deviceManager.getCurrentDeviceTypeObject();
    obj->setProperty ("currentType", currentType != nullptr ? currentType->getTypeName() : juce::String());

    juce::Array<juce::var> outputNames, inputNames;
    juce::Array<juce::var> sampleRates, bufferSizes;
    if (currentType != nullptr)
    {
        currentType->scanForDevices();

        for (const auto& name : currentType->getDeviceNames (false))
            outputNames.add (name);
        for (const auto& name : currentType->getDeviceNames (true))
            inputNames.add (name);

        // Sample rates/buffer sizes are properties of a specific device, not
        // the type as a whole. Read them off whichever output device is
        // currently open, falling back to empty lists if none is (e.g. the
        // device this type last had open was unplugged).
        if (auto* currentDevice = deviceManager.getCurrentAudioDevice())
        {
            for (auto rate : currentDevice->getAvailableSampleRates())
                sampleRates.add (rate);
            for (auto size : currentDevice->getAvailableBufferSizes())
                bufferSizes.add (size);
        }
    }
    obj->setProperty ("outputDeviceNames", outputNames);
    obj->setProperty ("inputDeviceNames", inputNames);
    obj->setProperty ("sampleRates", sampleRates);
    obj->setProperty ("bufferSizes", bufferSizes);

    // A fixed list, not device-derived: this is not a device property.
    // 0 renders in the UI as "Off (buffer size)".
    juce::Array<juce::var> modulationBlockSizes;
    for (int v : { 0, 32, 64, 128, 256, 512 })
        modulationBlockSizes.add (v);
    obj->setProperty ("modulationBlockSizes", modulationBlockSizes);

    // Audio threads: Auto's resolved count and the highest fixed count.
    obj->setProperty ("autoAudioThreads", AppSettings::resolveAudioThreadCount (0));
    obj->setProperty ("maxAudioThreads", AppSettings::maxAudioThreadCount());

    return juce::var (obj);
}

juce::var SettingsBridge::handleGetAudioDeviceSettings() const
{
    auto* obj = new juce::DynamicObject();

    auto setup = deviceManager.getAudioDeviceSetup();
    auto* currentType = deviceManager.getCurrentDeviceTypeObject();
    auto* currentDevice = deviceManager.getCurrentAudioDevice();

    obj->setProperty ("deviceType", currentType != nullptr ? currentType->getTypeName() : juce::String());
    obj->setProperty ("outputDeviceName", setup.outputDeviceName);
    obj->setProperty ("inputDeviceName", setup.inputDeviceName);
    obj->setProperty ("sampleRate", currentDevice != nullptr ? currentDevice->getCurrentSampleRate() : setup.sampleRate);
    obj->setProperty ("bufferSize", currentDevice != nullptr ? currentDevice->getCurrentBufferSizeSamples() : setup.bufferSize);
    obj->setProperty ("isOpen", currentDevice != nullptr);

    // The open input channels' names, in the order the audio callback (and
    // so HardwareInputBus) numbers them: Hardware Input nodes label their
    // Channel choices with these. Empty with no input device.
    juce::Array<juce::var> inputChannelNames;
    if (currentDevice != nullptr)
    {
        const auto names = currentDevice->getInputChannelNames();
        const auto active = currentDevice->getActiveInputChannels();
        for (int i = 0; i < names.size() && inputChannelNames.size() < HardwareInputBus::maxChannels; ++i)
            if (active[i])
                inputChannelNames.add (names[i]);
    }
    obj->setProperty ("inputChannelNames", inputChannelNames);

    // latency-compensation pass: the graph's current total round-trip
    // latency in samples. Every plugin node's real reported latency
    // (VST3/in-process CLAP/sandboxed alike) rolled up through
    // AudioProcessorGraph's automatic per-path delay compensation. Purely
    // informational: Settings' Audio tab reads this alongside sample
    // rate/buffer size so a plugin-heavy project's round-trip delay isn't
    // invisible; nothing downstream changes behaviour based on it.
    obj->setProperty ("graphLatencySamples", controller.getGraphModel().getTotalLatencySamples());

    // Read from appSettings, not the device: not a device property.
    obj->setProperty ("modulationBlockSize", appSettings.getModulationBlockSize());
    obj->setProperty ("audioThreads", appSettings.getAudioThreadCount());

    return juce::var (obj);
}

juce::var SettingsBridge::handleSetAudioDeviceSettings (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto result = applyAudioDeviceSettings (args[0], true);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    if (! result.ok)
        obj->setProperty ("error", result.error);
    return juce::var (obj);
}

SettingsBridge::AudioDeviceApplyResult SettingsBridge::applyAudioDeviceSettings (const juce::var& request, bool persistOnSuccess)
{
    // The Modulation block size is live-appliable with no device restart:
    // LoomAudioEngine reads it once per callback and the graph is already
    // prepared for the full device buffer either way. Handle it first and
    // separately, then skip setAudioDeviceSetup entirely if nothing in the
    // request touches the device: deviceManager.setAudioDeviceSetup restarts
    // the device on any call, an audible gap for no reason.
    if (request.hasProperty ("modulationBlockSize"))
    {
        const int value = static_cast<int> (request.getProperty ("modulationBlockSize", 128));
        if (persistOnSuccess)
            appSettings.setModulationBlockSize (value);
        ctx.audioEngine.setModulationBlockSize (appSettings.getModulationBlockSize());
    }

    // Audio threads: also live, no device restart. The renderer starts or
    // stops workers right here on the message thread.
    if (request.hasProperty ("audioThreads"))
    {
        if (persistOnSuccess)
            appSettings.setAudioThreadCount (static_cast<int> (request.getProperty ("audioThreads", 0)));
        controller.getAudioProcessorGraph().getRenderer().setThreadCount (
            AppSettings::resolveAudioThreadCount (appSettings.getAudioThreadCount()));
    }

    const bool touchesDevice = request.hasProperty ("deviceType")
                            || request.hasProperty ("outputDeviceName")
                            || request.hasProperty ("inputDeviceName")
                            || request.hasProperty ("sampleRate")
                            || request.hasProperty ("bufferSize");
    if (! touchesDevice)
        return { true, {} };

    // A failed open leaves no device at all, so remember what to go back to.
    const auto previous = audiodevice::capture (deviceManager);

    const auto requestedType = request.getProperty ("deviceType", juce::var()).toString();
    if (requestedType.isNotEmpty())
    {
        auto* currentType = deviceManager.getCurrentDeviceTypeObject();
        if (currentType == nullptr || currentType->getTypeName() != requestedType)
            deviceManager.setCurrentAudioDeviceType (requestedType, true);
    }

    auto setup = deviceManager.getAudioDeviceSetup();

    // outputDeviceName/inputDeviceName being set (even to "", meaning "no
    // device" per AudioDeviceSetup's doc comment) is the signal JUCE wants.
    // useDefaultOutput/InputChannels below is a separate
    // channel-selection-only flag, left false to keep this app's
    // "explicit channel count, not whatever's default" convention
    // (originally initialiseWithDefaultDevices(0, 2)) rather than reverting
    // to JUCE's default channel choice for the newly-selected device.
    if (request.hasProperty ("outputDeviceName"))
    {
        setup.outputDeviceName = request.getProperty ("outputDeviceName", juce::var()).toString();
        setup.useDefaultOutputChannels = false;
    }
    if (request.hasProperty ("inputDeviceName"))
    {
        setup.inputDeviceName = request.getProperty ("inputDeviceName", juce::var()).toString();
        setup.useDefaultInputChannels = false;

        // Every channel the device has, up to what a Hardware Input node can
        // address. Each node picks its own channels from these, so opening
        // a subset here would only hide channels from them. The device clips
        // the mask to what it really has.
        setup.inputChannels.clear();
        if (setup.inputDeviceName.isNotEmpty())
            setup.inputChannels.setRange (0, HardwareInputBus::maxChannels, true);
    }
    if (request.hasProperty ("sampleRate"))
        setup.sampleRate = static_cast<double> (request.getProperty ("sampleRate", 0.0));
    if (request.hasProperty ("bufferSize"))
        setup.bufferSize = static_cast<int> (request.getProperty ("bufferSize", 0));

    auto error = deviceManager.setAudioDeviceSetup (setup, true);

    // A type switch opens that type's defaults; a failure there leaves
    // nothing open even when setAudioDeviceSetup itself had nothing to do.
    if (error.isEmpty() && deviceManager.getCurrentAudioDevice() == nullptr
        && (setup.outputDeviceName.isNotEmpty() || setup.inputDeviceName.isNotEmpty()))
        error = "Could not open the audio device.";

    if (error.isNotEmpty())
    {
        juce::Logger::writeToLog ("MainComponent: failed to apply audio device settings - " + error);

        const auto reopened = audiodevice::reopenAfterFailure (deviceManager, previous);
        if (reopened.isNotEmpty())
        {
            juce::Logger::writeToLog ("MainComponent: fell back to audio device \"" + reopened + "\"");
            error << "\n\nUsing \"" << reopened << "\" instead.";
        }
        else
        {
            juce::Logger::writeToLog ("MainComponent: no fallback audio device could be opened");
        }

        return { false, error, reopened };
    }

    if (persistOnSuccess)
    {
        // Persist what the device actually ended up with, not the request:
        // setAudioDeviceSetup may have silently adjusted an unsupported
        // rate/buffer size to the nearest valid one.
        const auto applied = deviceManager.getAudioDeviceSetup();
        if (auto* currentType = deviceManager.getCurrentDeviceTypeObject())
            appSettings.setAudioDeviceType (currentType->getTypeName());
        appSettings.setAudioOutputDeviceName (applied.outputDeviceName);
        appSettings.setAudioInputDeviceName (applied.inputDeviceName);
        appSettings.setAudioSampleRate (applied.sampleRate);
        appSettings.setAudioBufferSize (applied.bufferSize);
    }

    return { true, {} };
}

void SettingsBridge::initialiseAudioDeviceFromSettings()
{
    const auto outputDeviceName = appSettings.getAudioOutputDeviceName();
    if (outputDeviceName.isEmpty())
        return;   // Nothing configured yet - keep the default device initialiseWithDefaultDevices already opened.

    auto* request = new juce::DynamicObject();
    const auto deviceType = appSettings.getAudioDeviceType();
    if (deviceType.isNotEmpty())
        request->setProperty ("deviceType", deviceType);
    request->setProperty ("outputDeviceName", outputDeviceName);
    request->setProperty ("inputDeviceName", appSettings.getAudioInputDeviceName());
    if (appSettings.getAudioSampleRate() > 0.0)
        request->setProperty ("sampleRate", appSettings.getAudioSampleRate());
    if (appSettings.getAudioBufferSize() > 0)
        request->setProperty ("bufferSize", appSettings.getAudioBufferSize());

    // Don't re-persist: this is the load path, not a user-driven change, and
    // re-saving here would silently overwrite a not-yet-reconnected device's
    // saved name with whatever the fallback default ends up being on failure.
    const auto result = applyAudioDeviceSettings (juce::var (request), false);
    if (! result.ok)
        juce::Logger::writeToLog ("MainComponent: could not restore saved audio device \"" + outputDeviceName
                                  + "\" - " + result.error + " - using \"" + result.fallbackDevice + "\".");
}

void SettingsBridge::applyPowerPlanSetting()
{
    // Plan first, then the Power mode overlay, each with its own restore record.
    applyPowerSchemeSetting();
    applyPowerOverlaySetting();
}

void SettingsBridge::applyFileAssociationSetting()
{
    // A headless selftest launch must not re-point the user's association
    // at whatever build directory it happens to run from.
    if (juce::SystemStats::getEnvironmentVariable ("LOOM_SELFTEST", {}).isNotEmpty())
        return;

    if (appSettings.isFileAssociationEnabled())
        fileassoc::registerAssociation (juce::File::getSpecialLocation (juce::File::currentExecutableFile));
    else
        fileassoc::unregisterAssociation();
}

void SettingsBridge::applyPowerSchemeSetting()
{
    const juce::String highPerf (highPerformancePowerSchemeGuid);

    if (appSettings.isHighPerformancePowerPlanEnabled())
    {
        if (appSettings.getPowerSchemeToRestore().isNotEmpty())
        {
            // Previous session crashed, or this is a re-apply: keep the
            // recorded plan and make sure High Performance is active.
            if (getActivePowerSchemeGuid() != highPerf)
                setActivePowerSchemeGuid (highPerf);
            return;
        }

        const auto active = getActivePowerSchemeGuid();
        if (active.isEmpty() || active == highPerf)
            return;

        // Persist the plan to restore BEFORE switching, so a crash is recoverable.
        appSettings.setPowerSchemeToRestore (active);
        if (setActivePowerSchemeGuid (highPerf))
        {
            juce::Logger::writeToLog ("Power plan: switched " + active + " -> high performance");
        }
        else
        {
            appSettings.setPowerSchemeToRestore ({});
            juce::Logger::writeToLog ("Power plan: switch to high performance failed");
        }
    }
    else if (const auto restore = appSettings.getPowerSchemeToRestore(); restore.isNotEmpty())
    {
        const bool ok = setActivePowerSchemeGuid (restore);
        juce::Logger::writeToLog ("Power plan: restored " + restore + (ok ? "" : " (failed)"));
        appSettings.setPowerSchemeToRestore ({});
    }
}

void SettingsBridge::applyPowerOverlaySetting()
{
    const juce::String best (bestPerformancePowerOverlayGuid);

    if (appSettings.isHighPerformancePowerPlanEnabled())
    {
        if (appSettings.getPowerOverlayToRestore().isNotEmpty())
        {
            // Previous session crashed, or this is a re-apply: keep the
            // recorded overlay and make sure Best performance is active.
            if (getActivePowerOverlayGuid() != best)
                setActivePowerOverlayGuid (best);
            return;
        }

        // Empty means the export is missing. The all-zero GUID is a real overlay.
        const auto active = getActivePowerOverlayGuid();
        if (active.isEmpty() || active == best)
            return;

        // Persist the overlay to restore BEFORE switching, so a crash is recoverable.
        appSettings.setPowerOverlayToRestore (active);
        if (setActivePowerOverlayGuid (best))
        {
            juce::Logger::writeToLog ("Power mode: switched " + active + " -> best performance");
        }
        else
        {
            appSettings.setPowerOverlayToRestore ({});
            juce::Logger::writeToLog ("Power mode: switch to best performance failed");
        }
    }
    else if (const auto restore = appSettings.getPowerOverlayToRestore(); restore.isNotEmpty())
    {
        const bool ok = setActivePowerOverlayGuid (restore);
        juce::Logger::writeToLog ("Power mode: restored " + restore + (ok ? "" : " (failed)"));
        appSettings.setPowerOverlayToRestore ({});
    }
}

juce::var SettingsBridge::handleGetGeneralSettings() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("defaultTempo", appSettings.getDefaultTempo());
    obj->setProperty ("autosaveEnabled", appSettings.isAutosaveEnabled());
    obj->setProperty ("autosaveIntervalMinutes", appSettings.getAutosaveIntervalMinutes());
    obj->setProperty ("defaultModulationUnipolar", appSettings.isDefaultModulationUnipolar());
    obj->setProperty ("debugLoggingEnabled", appSettings.isDebugLoggingEnabled());
    obj->setProperty ("debugInfoEnabled", appSettings.isDebugInfoEnabled());
    obj->setProperty ("legacyGraphRendererEnabled", appSettings.isLegacyGraphRendererEnabled());
    obj->setProperty ("highPerformancePowerPlanEnabled", appSettings.isHighPerformancePowerPlanEnabled());
    obj->setProperty ("fileAssociationEnabled", appSettings.isFileAssociationEnabled());
    return juce::var (obj);
}

juce::var SettingsBridge::handleSetGeneralSettings (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto& request = args[0];
    if (request.hasProperty ("defaultTempo"))
        appSettings.setDefaultTempo (static_cast<double> (request.getProperty ("defaultTempo", 120.0)));
    if (request.hasProperty ("autosaveEnabled"))
        appSettings.setAutosaveEnabled (static_cast<bool> (request.getProperty ("autosaveEnabled", false)));
    if (request.hasProperty ("defaultModulationUnipolar"))
        appSettings.setDefaultModulationUnipolar (static_cast<bool> (request.getProperty ("defaultModulationUnipolar", false)));
    if (request.hasProperty ("autosaveIntervalMinutes"))
        appSettings.setAutosaveIntervalMinutes (static_cast<int> (request.getProperty ("autosaveIntervalMinutes", 5)));
    if (request.hasProperty ("debugLoggingEnabled"))
    {
        const auto enabled = static_cast<bool> (request.getProperty ("debugLoggingEnabled", true));
        appSettings.setDebugLoggingEnabled (enabled);
        setFileLoggingEnabled (enabled);
    }
    // Nothing to apply natively: the overlay is purely frontend and reads
    // this field back out of getGeneralSettings.
    if (request.hasProperty ("debugInfoEnabled"))
        appSettings.setDebugInfoEnabled (static_cast<bool> (request.getProperty ("debugInfoEnabled", false)));
    if (request.hasProperty ("legacyGraphRendererEnabled"))
    {
        appSettings.setLegacyGraphRendererEnabled (static_cast<bool> (request.getProperty ("legacyGraphRendererEnabled", false)));
        applyGraphRendererEngine();
    }
    if (request.hasProperty ("highPerformancePowerPlanEnabled"))
    {
        const auto enabled = static_cast<bool> (request.getProperty ("highPerformancePowerPlanEnabled", true));
        if (enabled != appSettings.isHighPerformancePowerPlanEnabled())
        {
            appSettings.setHighPerformancePowerPlanEnabled (enabled);
            applyPowerPlanSetting();
        }
    }
    if (request.hasProperty ("fileAssociationEnabled"))
    {
        appSettings.setFileAssociationEnabled (static_cast<bool> (request.getProperty ("fileAssociationEnabled", true)));
        applyFileAssociationSetting();
    }

    return handleGetGeneralSettings();
}

juce::var SettingsBridge::handleGetVisualSettings() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("pageZoom", appSettings.getPageZoom());
    obj->setProperty ("canvasGridVisible", appSettings.isCanvasGridVisible());
    obj->setProperty ("minimapVisible", appSettings.isMinimapVisible());
    obj->setProperty ("signalFieldEnabled", appSettings.isSignalFieldEnabled());
    obj->setProperty ("stillWhenZoomedOut", appSettings.isStillWhenZoomedOut());
    obj->setProperty ("accentHue", appSettings.getAccentHue());
    return juce::var (obj);
}

juce::var SettingsBridge::handleSetVisualSettings (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto& request = args[0];
    if (request.hasProperty ("pageZoom"))
    {
        appSettings.setPageZoom (static_cast<double> (request.getProperty ("pageZoom", 1.0)));
        if (ctx.browser != nullptr)
            ctx.browser->setZoomFactor (appSettings.getPageZoom());
    }
    if (request.hasProperty ("canvasGridVisible"))
        appSettings.setCanvasGridVisible (static_cast<bool> (request.getProperty ("canvasGridVisible", true)));
    if (request.hasProperty ("minimapVisible"))
        appSettings.setMinimapVisible (static_cast<bool> (request.getProperty ("minimapVisible", true)));
    if (request.hasProperty ("signalFieldEnabled"))
        appSettings.setSignalFieldEnabled (static_cast<bool> (request.getProperty ("signalFieldEnabled", true)));
    if (request.hasProperty ("stillWhenZoomedOut"))
        appSettings.setStillWhenZoomedOut (static_cast<bool> (request.getProperty ("stillWhenZoomedOut", true)));
    if (request.hasProperty ("accentHue"))
        appSettings.setAccentHue (static_cast<double> (request.getProperty ("accentHue", AppSettings::defaultAccentHue)));

    return handleGetVisualSettings();
}

// See this function's declaration in SettingsBridge.h for why this is a pull
// rather than another 30Hz push event. Everything here is either a live
// counter the device/graph already keeps or a value timerCallback cached on
// its way past, so answering costs no measurement of its own. That matters:
// an overlay that perturbed what it measures would be worse than no
// overlay. Frame rate is deliberately absent: the WebView renders on its
// own compositor clock, which the message thread can't see, so
// DebugOverlay.tsx measures that side itself with requestAnimationFrame.
juce::var SettingsBridge::handleGetDebugStats() const
{
    auto* obj = new juce::DynamicObject();

    auto* currentDevice = deviceManager.getCurrentAudioDevice();
    obj->setProperty ("audioDeviceOpen", currentDevice != nullptr);
    obj->setProperty ("audioDeviceName", currentDevice != nullptr ? currentDevice->getName() : juce::String());
    obj->setProperty ("sampleRate", currentDevice != nullptr ? currentDevice->getCurrentSampleRate() : 0.0);
    obj->setProperty ("bufferSize", currentDevice != nullptr ? currentDevice->getCurrentBufferSizeSamples() : 0);
    obj->setProperty ("outputLatencySamples", currentDevice != nullptr ? currentDevice->getOutputLatencyInSamples() : 0);
    obj->setProperty ("inputLatencySamples", currentDevice != nullptr ? currentDevice->getInputLatencyInSamples() : 0);

    // JUCE's own rolling estimate of how much of each callback's wall-clock
    // budget the graph render actually used: 1.0 means the audio thread is
    // exactly out of time, so anything approaching it is about to drop out.
    obj->setProperty ("audioCpuLoad", deviceManager.getCpuUsage());
    obj->setProperty ("xruns", deviceManager.getXRunCount());
    // Worst callback of the last ~2s as a fraction of its buffer's duration,
    // and every callback since launch that overran it outright.
    obj->setProperty ("worstCallbackLoad", *std::max_element (worstCallbackLoads.begin(), worstCallbackLoads.end()));
    obj->setProperty ("callbackOverruns", ctx.audioEngine.getCallbackOverruns());
    obj->setProperty ("modulationBlockSize", appSettings.getModulationBlockSize());

    const auto& graph = controller.getGraphModel();
    const auto& allNodes = graph.getAllNodes();
    auto pluginNodes = 0;
    for (const auto& [id, descriptor] : allNodes)
    {
        juce::ignoreUnused (id);
        if (descriptor.kind == NodeKind::PluginInstance)
            ++pluginNodes;
    }

    obj->setProperty ("nodeCount", static_cast<int> (allNodes.size()));
    obj->setProperty ("edgeCount", static_cast<int> (graph.getAllEdges().size()));
    obj->setProperty ("pluginNodeCount", pluginNodes);
    // Same rolled-up AudioProcessorGraph latency Settings > Audio reports;
    // see handleGetAudioDeviceSettings' comment on it.
    obj->setProperty ("graphLatencySamples", graph.getTotalLatencySamples());

    // Parallel graph render, deltas since the previous poll: per-thread
    // busy share of wall time, parallel efficiency (task time inside
    // parallel passes over their wall time times threads) and how many
    // passes ran serial versus parallel.
    {
        const auto& renderer = controller.getAudioProcessorGraph().getRenderer();
        render::ParallelGraphRenderer::Stats now;
        renderer.getStats (now);
        const auto nowTicks = juce::Time::getHighResolutionTicks();
        const auto wall = (double) juce::jmax<juce::int64> (1, nowTicks - lastRenderStatsTicks);

        juce::Array<juce::var> busy;
        for (int i = 0; i < now.threads; ++i)
            busy.add (lastRenderStatsTicks == 0 ? 0.0
                                                : (double) (now.threadBusyTicks[i] - lastRenderStats.threadBusyTicks[i]) / wall);

        const auto parallelWall = (double) (now.parallelWallTicks - lastRenderStats.parallelWallTicks);
        const auto parallelWork = (double) (now.parallelTaskTicks - lastRenderStats.parallelTaskTicks);

        obj->setProperty ("renderThreads", now.threads);
        obj->setProperty ("renderEngine", renderer.getEngine() == render::ParallelGraphRenderer::Engine::juce ? "juce" : "loom");
        obj->setProperty ("renderThreadBusy", busy);
        obj->setProperty ("renderParallelEfficiency", parallelWall > 0.0 ? parallelWork / (parallelWall * now.threads) : -1.0);
        obj->setProperty ("renderSerialPasses", (juce::int64) (now.serialPasses - lastRenderStats.serialPasses));
        obj->setProperty ("renderParallelPasses", (juce::int64) (now.parallelPasses - lastRenderStats.parallelPasses));
        obj->setProperty ("renderPassWorkUs", now.passWorkUs);
        obj->setProperty ("renderParallelism", now.parallelism);

        lastRenderStats = now;
        lastRenderStatsTicks = nowTicks;
    }

    obj->setProperty ("uiTickMs", ctx.tickStats.totalMs);
    obj->setProperty ("uiTickGapMs", ctx.tickStats.gapMs);
    obj->setProperty ("uiTickSlowestMs", ctx.tickStats.slowestMs);
    obj->setProperty ("uiTickSlowestSection", juce::String (ctx.tickStats.slowestSection));

    return juce::var (obj);
}

juce::String SettingsBridge::describeTopRenderTasks() const
{
    auto& renderer = controller.getAudioProcessorGraph().getRenderer();
    std::vector<render::ParallelGraphRenderer::TaskCost> costs;
    renderer.getTaskCosts (costs);

    const auto& descriptors = controller.getGraphModel().getAllNodes();
    const auto describe = [&descriptors] (std::uint32_t uid, const juce::String& processorName)
    {
        // Plain node uids are the NodeId itself; the reserved high bits mark
        // hidden helpers (edge taps, FeedbackDelay capture halves, ...).
        if ((uid & 0xF8000000u) == 0)
            if (const auto it = descriptors.find ((NodeId) uid); it != descriptors.end())
                return graphwire::nodeKindName (it->second.kind) + "#" + juce::String (uid)
                     + (it->second.name.isNotEmpty() ? " '" + it->second.name + "'" : juce::String())
                     + (processorName.isNotEmpty() ? " [" + processorName + "]" : juce::String());
        return "uid" + juce::String::toHexString ((juce::int64) uid) + " [" + processorName + "]";
    };

    juce::String line;

    for (size_t i = 0; i < juce::jmin<size_t> (10, costs.size()); ++i)
    {
        juce::StringArray nodes;
        for (size_t k = 0; k < costs[i].uids.size(); ++k)
            nodes.add (describe (costs[i].uids[k], costs[i].processorNames[(int) k])
                       + " " + juce::String (costs[i].nodeUs[k] / 1000.0, 2) + "ms");
        line << "\n    " << juce::String (costs[i].us / 1000.0, 2) << "ms  " << nodes.joinIntoString (" -> ");
    }

    return line;
}

// "PERF render": once the graph's summed per-pass work passes half the
// device buffer, name the costliest render tasks (a fused chain lists every
// node in it). Answers "which node is eating the audio budget" from loom.log
// alone, the question the overlay's single Pass work figure cannot.
void SettingsBridge::logRenderCostsIfOverloaded()
{
    if (--renderCostLogCountdown > 0)
        return;
    renderCostLogCountdown = 60;   // ~2s at 30Hz

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr || device->getCurrentSampleRate() <= 0.0)
        return;

    auto& renderer = controller.getAudioProcessorGraph().getRenderer();
    render::ParallelGraphRenderer::Stats stats;
    renderer.getStats (stats);

    const auto budgetUs = 1.0e6 * device->getCurrentBufferSizeSamples() / device->getCurrentSampleRate();
    if (stats.passWorkUs < 0.5 * budgetUs)
        return;

    juce::String line;
    line << "PERF render: pass work " << juce::String (stats.passWorkUs / 1000.0, 2) << "ms of "
         << juce::String (budgetUs / 1000.0, 2) << "ms budget, parallelism x"
         << juce::String (stats.parallelism, 2) << ". Top:" << describeTopRenderTasks();

    juce::Logger::writeToLog (line);
}

void SettingsBridge::watchForDropouts()
{
    const float worst = ctx.audioEngine.takeWorstCallbackLoad();
    worstCallbackLoads[worstCallbackLoadIndex] = worst;
    worstCallbackLoadIndex = (worstCallbackLoadIndex + 1) % worstCallbackLoads.size();
    pendingWorstLoad = juce::jmax (pendingWorstLoad, worst);
    const bool batchOpen = pendingXRuns > 0 || pendingOverruns > 0;

    // A device restart can reset the driver's count, or a device may not
    // report one at all (-1): only a rise counts.
    const int xruns = deviceManager.getXRunCount();
    if (lastXRunCount >= 0 && xruns > lastXRunCount)
        pendingXRuns += xruns - lastXRunCount;
    lastXRunCount = xruns;

    const int overruns = ctx.audioEngine.getCallbackOverruns();
    pendingOverruns += overruns - lastCallbackOverruns;
    lastCallbackOverruns = overruns;

    if (pendingXRuns == 0 && pendingOverruns == 0)
    {
        pendingWorstLoad = 0.0f;
        return;
    }

    // The graph as it was when this batch started dropping out. Taken now,
    // not when the line is written: by then the user may have deleted the
    // very node responsible.
    if (! batchOpen)
    {
        render::ParallelGraphRenderer::Stats stats;
        controller.getAudioProcessorGraph().getRenderer().getStats (stats);

        pendingRenderState.clear();
        pendingRenderState << "pass work " << juce::String (stats.passWorkUs / 1000.0, 2) << "ms, " << stats.threads
                           << " render thread(s), " << (int) controller.getGraphModel().getAllNodes().size()
                           << " nodes. Top:" << describeTopRenderTasks();
    }

    // One line every few seconds at most: a burst of dropouts is one event
    // to diagnose, and this writes to disk even with debug logging off.
    const auto nowMs = juce::Time::getMillisecondCounter();
    if (lastDropoutLogMs != 0 && nowMs - lastDropoutLogMs < 5000)
        return;
    lastDropoutLogMs = nowMs;

    auto* device = deviceManager.getCurrentAudioDevice();
    const auto budgetMs = device != nullptr && device->getCurrentSampleRate() > 0.0
                              ? 1000.0 * device->getCurrentBufferSizeSamples() / device->getCurrentSampleRate()
                              : 0.0;

    juce::String line;
    line << "PERF dropout: " << pendingXRuns << " device xrun(s), " << pendingOverruns
         << " callback overrun(s). Worst callback " << juce::roundToInt (pendingWorstLoad * 100.0f) << "% of a "
         << juce::String (budgetMs, 2) << "ms buffer, " << pendingRenderState;

    writeToLogAlways (line);

    pendingXRuns = 0;
    pendingOverruns = 0;
    pendingWorstLoad = 0.0f;
}

void SettingsBridge::applyGraphRendererEngine()
{
    using Engine = render::ParallelGraphRenderer::Engine;
    controller.getAudioProcessorGraph().getRenderer().setEngine (
        appSettings.isLegacyGraphRendererEnabled() ? Engine::juce : Engine::loom);
}

} // namespace loom
