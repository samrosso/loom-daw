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
    initialiseAudioDeviceFromSettings();

    // Before the callback registers, so block one is sub-blocked.
    ctx.audioEngine.setModulationBlockSize (appSettings.getModulationBlockSize());
    ctx.audioEngine.setMetronomeEnabled (appSettings.isMetronomeEnabled());

    // Start render workers before the first callback.
    controller.getAudioProcessorGraph().getRenderer().setThreadCount (
        AppSettings::resolveAudioThreadCount (appSettings.getAudioThreadCount()));
    applyGraphRendererEngine();

    deviceManager.addAudioCallback (&ctx.audioEngine);
    lastDeviceListing = audiodevice::describeDeviceLists (deviceManager);
    savedDeviceWasListed = audiodevice::isListed (deviceManager, appSettings.getAudioDeviceType(), savedDeviceSetup());
    if (deviceManager.getCurrentAudioDevice() != nullptr)
        lastAliveDevice = audiodevice::capture (deviceManager);
    deviceManager.addChangeListener (this);
    applyPowerPlanSetting();
    applyFileAssociationSetting();
}

void SettingsBridge::changeListenerCallback (juce::ChangeBroadcaster*)
{
    followDeviceListChange();
    if (auto* device = deviceManager.getCurrentAudioDevice(); device != nullptr && device->isOpen())
        lastAliveDevice = audiodevice::capture (deviceManager);
    emitEvent ("audio-device-changed", juce::var (new juce::DynamicObject()));
}

void SettingsBridge::followDeviceListChange()
{
    auto listing = audiodevice::describeDeviceLists (deviceManager);
    if (listing == lastDeviceListing)
        return;
    lastDeviceListing = std::move (listing);

    const auto saved = savedDeviceSetup();
    const bool savedListed = audiodevice::isListed (deviceManager, appSettings.getAudioDeviceType(), saved);
    const bool savedAppeared = savedListed && ! savedDeviceWasListed;
    savedDeviceWasListed = savedListed;

    const auto current = deviceManager.getAudioDeviceSetup();
    auto* currentType = deviceManager.getCurrentDeviceTypeObject();
    const bool onSaved = deviceManager.getCurrentAudioDevice() != nullptr && currentType != nullptr
                      && currentType->getTypeName() == appSettings.getAudioDeviceType()
                      && current.outputDeviceName == saved.outputDeviceName
                      && current.inputDeviceName == saved.inputDeviceName;

    if (savedAppeared && ! onSaved)
        restoreSavedDevice();
    else if (deviceManager.getCurrentAudioDevice() == nullptr)
        recoverAudioDevice ("none");
}

void SettingsBridge::restoreSavedDevice()
{
    const auto saved = savedDeviceSetup();
    auto* request = new juce::DynamicObject();
    request->setProperty ("deviceType", appSettings.getAudioDeviceType());
    request->setProperty ("outputDeviceName", saved.outputDeviceName);
    request->setProperty ("inputDeviceName", saved.inputDeviceName);
    request->setProperty ("sampleRate", saved.sampleRate);
    request->setProperty ("bufferSize", saved.bufferSize);

    const auto result = applyAudioDeviceSettings (juce::var (request));
    writeToLogAlways ("Audio device \"" + saved.outputDeviceName + "\" is back. "
                      + (result.ok ? juce::String ("Restored it.") : "Restore failed: " + result.error));
}

SettingsBridge::~SettingsBridge()
{
    deviceManager.removeChangeListener (this);

    if (const auto restore = appSettings.getPowerSchemeToRestore(); restore.isNotEmpty())
    {
        // A changed plan means the user chose. Leave it.
        if (getActivePowerSchemeGuid() == juce::String (highPerformancePowerSchemeGuid))
        {
            const bool ok = setActivePowerSchemeGuid (restore);
            juce::Logger::writeToLog ("Power plan: restored " + restore + (ok ? "" : " (failed)"));
        }
        appSettings.setPowerSchemeToRestore ({});
    }

    if (const auto restore = appSettings.getPowerOverlayToRestore(); restore.isNotEmpty())
    {
        // Same rule for the overlay.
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
    watchAudioDevice();
    tick.mark ("audioDevice");
}

void SettingsBridge::watchAudioDevice()
{
    if (--deviceCheckCountdown > 0)
        return;
    deviceCheckCountdown = 30;

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device != nullptr && device->isOpen())
    {
        deadDeviceChecks = 0;
        deviceWasAlive = true;
        lastAliveDevice = audiodevice::capture (deviceManager);

        const auto rate = device->getCurrentSampleRate();
        const auto bufferSize = device->getCurrentBufferSizeSamples();
        if (rate != lastDeviceRate || bufferSize != lastDeviceBufferSize)
        {
            lastDeviceRate = rate;
            lastDeviceBufferSize = bufferSize;
            emitEvent ("audio-device-changed", juce::var (new juce::DynamicObject()));
        }
        return;
    }

    // A WASAPI rate restart is briefly closed. Wait one more check.
    if (! deviceWasAlive || ++deadDeviceChecks < 2)
        return;

    deviceWasAlive = false;
    deadDeviceChecks = 0;
    lastDeviceRate = 0.0;
    lastDeviceBufferSize = 0;

    recoverAudioDevice (device != nullptr ? device->getName() : juce::String ("none"));
}

void SettingsBridge::recoverAudioDevice (const juce::String& lost)
{
    const auto previous = deviceManager.getCurrentAudioDevice() != nullptr ? audiodevice::capture (deviceManager)
                                                                           : lastAliveDevice;
    deviceManager.closeAudioDevice();

    const auto reopened = audiodevice::reopenAfterFailure (deviceManager, previous);
    writeToLogAlways ("Audio device lost (" + lost + "). "
                      + (reopened.isNotEmpty() ? "Reopened \"" + reopened + "\"." : juce::String ("Nothing could be opened.")));
    emitEvent ("audio-device-changed", juce::var (new juce::DynamicObject()));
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
    // Polled by the debug-info overlay.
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

        // Rates and sizes belong to a device. None open means empty.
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

    // A fixed list. 0 shows as "Off".
    juce::Array<juce::var> modulationBlockSizes;
    for (int v : { 0, 32, 64, 128, 256, 512 })
        modulationBlockSizes.add (v);
    obj->setProperty ("modulationBlockSizes", modulationBlockSizes);

    // Auto's resolved thread count and the fixed maximum.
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

    // Input channel names, numbered as the callback numbers them.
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

    // Graph round-trip latency in samples. Informational only.
    obj->setProperty ("graphLatencySamples", controller.getGraphModel().getTotalLatencySamples());

    // From appSettings: not a device property.
    obj->setProperty ("modulationBlockSize", appSettings.getModulationBlockSize());
    obj->setProperty ("audioThreads", appSettings.getAudioThreadCount());

    return juce::var (obj);
}

juce::var SettingsBridge::handleSetAudioDeviceSettings (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto result = applyAudioDeviceSettings (args[0]);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    if (! result.ok)
        obj->setProperty ("error", result.error);
    return juce::var (obj);
}

SettingsBridge::AudioDeviceApplyResult SettingsBridge::applyAudioDeviceSettings (const juce::var& request)
{
    // Block size applies live, with no device restart.
    // Handle it first. setAudioDeviceSetup always causes a gap.
    if (request.hasProperty ("modulationBlockSize"))
    {
        appSettings.setModulationBlockSize (static_cast<int> (request.getProperty ("modulationBlockSize", 128)));
        ctx.audioEngine.setModulationBlockSize (appSettings.getModulationBlockSize());
    }

    // Audio threads also apply live.
    if (request.hasProperty ("audioThreads"))
    {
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

    // A failed open leaves no device. Remember the old one.
    const auto previous = audiodevice::capture (deviceManager);

    const auto requestedType = request.getProperty ("deviceType", juce::var()).toString();
    if (requestedType.isNotEmpty())
    {
        auto* currentType = deviceManager.getCurrentDeviceTypeObject();
        if (currentType == nullptr || currentType->getTypeName() != requestedType)
        {
            deviceManager.setCurrentAudioDeviceType (requestedType, true);

            // A stale ASIO driver is often first. Skip past it.
            if (deviceManager.getCurrentAudioDevice() == nullptr && ! request.hasProperty ("outputDeviceName"))
                audiodevice::openAnyOutput (deviceManager, deviceManager.getAudioDeviceSetup());
        }
    }

    auto setup = deviceManager.getAudioDeviceSetup();

    // Setting a device name, even "", is JUCE's signal.
    // useDefault channels stay false: we set counts explicitly.
    if (request.hasProperty ("outputDeviceName"))
    {
        setup.outputDeviceName = request.getProperty ("outputDeviceName", juce::var()).toString();
        setup.useDefaultOutputChannels = false;
    }
    if (request.hasProperty ("inputDeviceName"))
    {
        setup.inputDeviceName = request.getProperty ("inputDeviceName", juce::var()).toString();
        setup.useDefaultInputChannels = false;

        // Open every addressable channel. Nodes pick their own.
        setup.inputChannels.clear();
        if (setup.inputDeviceName.isNotEmpty())
            setup.inputChannels.setRange (0, HardwareInputBus::maxChannels, true);
    }
    // ASIO opens one driver for both, by output name.
    // Keep the names equal, the newer pick winning.
    if (auto* type = deviceManager.getCurrentDeviceTypeObject();
        type != nullptr && ! type->hasSeparateInputsAndOutputs() && setup.inputDeviceName.isNotEmpty())
    {
        if (request.hasProperty ("outputDeviceName"))
            setup.inputDeviceName = setup.outputDeviceName;
        else if (request.hasProperty ("inputDeviceName"))
            setup.outputDeviceName = setup.inputDeviceName;
    }

    if (request.hasProperty ("sampleRate"))
        setup.sampleRate = static_cast<double> (request.getProperty ("sampleRate", 0.0));
    if (request.hasProperty ("bufferSize"))
        setup.bufferSize = static_cast<int> (request.getProperty ("bufferSize", 0));

    auto error = deviceManager.setAudioDeviceSetup (setup, true);

    // A failed type switch clears the names and errors nowhere.
    // No device is never a valid result here.
    if (error.isEmpty() && deviceManager.getCurrentAudioDevice() == nullptr)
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

        return { false, error };
    }

    // Persist what the device accepted, not the request.
    const auto applied = deviceManager.getAudioDeviceSetup();
    if (auto* currentType = deviceManager.getCurrentDeviceTypeObject())
        appSettings.setAudioDeviceType (currentType->getTypeName());
    appSettings.setAudioOutputDeviceName (applied.outputDeviceName);
    appSettings.setAudioInputDeviceName (applied.inputDeviceName);
    appSettings.setAudioSampleRate (applied.sampleRate);
    appSettings.setAudioBufferSize (applied.bufferSize);

    return { true, {} };
}

void SettingsBridge::initialiseAudioDeviceFromSettings()
{
    const auto setup = savedDeviceSetup();
    const auto& outputDeviceName = setup.outputDeviceName;
    if (outputDeviceName.isEmpty())
    {
        deviceManager.initialiseWithDefaultDevices (0, 2);
        return;
    }

    const auto error = audiodevice::openSaved (deviceManager, appSettings.getAudioDeviceType(), setup);
    if (error.isEmpty())
        return;

    // Settings keep the saved name, so a replug restores it.
    const auto fallback = audiodevice::reopenAfterFailure (deviceManager, {});
    juce::Logger::writeToLog ("MainComponent: could not restore saved audio device \"" + outputDeviceName
                              + "\" - " + error + " - using \"" + fallback + "\".");
}

juce::AudioDeviceManager::AudioDeviceSetup SettingsBridge::savedDeviceSetup() const
{
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = appSettings.getAudioOutputDeviceName();
    setup.inputDeviceName = appSettings.getAudioInputDeviceName();
    setup.sampleRate = appSettings.getAudioSampleRate();
    setup.bufferSize = appSettings.getAudioBufferSize();
    setup.outputChannels.setRange (0, 2, true);
    if (setup.inputDeviceName.isNotEmpty())
        setup.inputChannels.setRange (0, HardwareInputBus::maxChannels, true);

    // Older builds saved unequal ASIO names. ASIO opens by output.
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        if (type->getTypeName() == appSettings.getAudioDeviceType() && ! type->hasSeparateInputsAndOutputs()
            && setup.inputDeviceName.isNotEmpty())
            setup.inputDeviceName = setup.outputDeviceName;

    return setup;
}

void SettingsBridge::applyPowerPlanSetting()
{
    // Plan first, then Power mode overlay. Separate restore records.
    applyPowerSchemeSetting();
    applyPowerOverlaySetting();
}

void SettingsBridge::applyFileAssociationSetting()
{
    // Script runs and zip previews run temp copies.
    // Registering one leaves .loomproj pointing at nothing.
    const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    if (juce::SystemStats::getEnvironmentVariable ("LOOM_SELFTEST", {}).isNotEmpty()
        || exe.isAChildOf (juce::File::getSpecialLocation (juce::File::tempDirectory)))
        return;

    if (appSettings.isFileAssociationEnabled())
        fileassoc::registerAssociation (exe);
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
            // After a crash or re-apply, keep the recorded plan.
            if (getActivePowerSchemeGuid() != highPerf)
                setActivePowerSchemeGuid (highPerf);
            return;
        }

        const auto active = getActivePowerSchemeGuid();
        if (active.isEmpty() || active == highPerf)
            return;

    // Persist BEFORE switching, so a crash is recoverable.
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
            // After a crash or re-apply, keep the record.
            if (getActivePowerOverlayGuid() != best)
                setActivePowerOverlayGuid (best);
            return;
        }

        // Empty means the export is missing. The all-zero GUID is a real overlay.
        const auto active = getActivePowerOverlayGuid();
        if (active.isEmpty() || active == best)
            return;

        // Persist BEFORE switching, so a crash is recoverable.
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
    // Nothing native to apply: the overlay is frontend only.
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

// Reads live counters and cached values only.
// The overlay must not perturb what it measures.
// Frame rate is measured in DebugOverlay.tsx instead.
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

    // JUCE's estimate of callback budget used. 1.0 drops out.
    obj->setProperty ("audioCpuLoad", deviceManager.getCpuUsage());
    obj->setProperty ("xruns", deviceManager.getXRunCount());
    // Worst recent callback load and total overruns.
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
    // Same rolled-up graph latency Settings > Audio reports.
    // See the comment in handleGetAudioDeviceSettings.
    obj->setProperty ("graphLatencySamples", graph.getTotalLatencySamples());

    // Renderer stats as deltas since the previous poll.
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
        // Reserved high bits mark hidden helper nodes.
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

// "PERF render": past half the buffer, log costliest tasks.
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

    // Count only rises. A device may reset or report -1.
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

    // Capture now: the culprit node may be deleted later.
    if (! batchOpen)
    {
        render::ParallelGraphRenderer::Stats stats;
        controller.getAudioProcessorGraph().getRenderer().getStats (stats);

        pendingRenderState.clear();
        pendingRenderState << "pass work " << juce::String (stats.passWorkUs / 1000.0, 2) << "ms, " << stats.threads
                           << " render thread(s), " << (int) controller.getGraphModel().getAllNodes().size()
                           << " nodes. Top:" << describeTopRenderTasks();
    }

    // Rate limited. Writes to disk even without debug logging.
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
