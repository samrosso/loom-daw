#include "AudioDeviceFallback.h"

namespace loom::audiodevice
{

namespace
{
    juce::String openOutputName (juce::AudioDeviceManager& deviceManager)
    {
        auto* device = deviceManager.getCurrentAudioDevice();
        if (device == nullptr)
            return {};
        const auto name = deviceManager.getAudioDeviceSetup().outputDeviceName;
        return name.isNotEmpty() ? name : device->getName();
    }

    // setCurrentAudioDeviceType opens the type's defaults by itself, which
    // is fine: the caller only gets here with nothing open.
    void switchType (juce::AudioDeviceManager& deviceManager, const juce::String& typeName)
    {
        auto* current = deviceManager.getCurrentDeviceTypeObject();
        if (typeName.isNotEmpty() && (current == nullptr || current->getTypeName() != typeName))
            deviceManager.setCurrentAudioDeviceType (typeName, false);
    }

    bool openDefaultOutput (juce::AudioDeviceManager& deviceManager, const juce::AudioDeviceManager::AudioDeviceSetup& base)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr)
            return false;

        type->scanForDevices();
        const auto outputs = type->getDeviceNames (false);
        if (outputs.isEmpty())
            return false;

        auto setup = base;
        setup.outputDeviceName = outputs[juce::jlimit (0, outputs.size() - 1, type->getDefaultDeviceIndex (false))];
        setup.inputDeviceName = {};
        setup.inputChannels.clear();
        setup.useDefaultInputChannels = false;
        setup.outputChannels.clear();
        setup.outputChannels.setRange (0, 2, true);
        setup.useDefaultOutputChannels = false;

        return deviceManager.setAudioDeviceSetup (setup, false).isEmpty()
               && deviceManager.getCurrentAudioDevice() != nullptr;
    }
}

Snapshot capture (juce::AudioDeviceManager& deviceManager)
{
    Snapshot snapshot;
    if (auto* type = deviceManager.getCurrentDeviceTypeObject())
        snapshot.typeName = type->getTypeName();
    snapshot.setup = deviceManager.getAudioDeviceSetup();
    snapshot.wasOpen = deviceManager.getCurrentAudioDevice() != nullptr;
    return snapshot;
}

juce::String reopenAfterFailure (juce::AudioDeviceManager& deviceManager, const Snapshot& previous)
{
    if (deviceManager.getCurrentAudioDevice() != nullptr)
        return openOutputName (deviceManager);

    if (previous.wasOpen)
    {
        switchType (deviceManager, previous.typeName);
        if (deviceManager.getCurrentAudioDevice() == nullptr)
            deviceManager.setAudioDeviceSetup (previous.setup, false);
        if (deviceManager.getCurrentAudioDevice() != nullptr)
            return openOutputName (deviceManager);
    }

    // The previous type first, then the rest in JUCE's own order.
    juce::StringArray typeNames;
    if (previous.typeName.isNotEmpty())
        typeNames.add (previous.typeName);
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        typeNames.addIfNotAlreadyThere (type->getTypeName());

    for (const auto& typeName : typeNames)
    {
        switchType (deviceManager, typeName);
        if (deviceManager.getCurrentAudioDevice() != nullptr || openDefaultOutput (deviceManager, previous.setup))
            return openOutputName (deviceManager);
    }

    return {};
}

} // namespace loom::audiodevice
