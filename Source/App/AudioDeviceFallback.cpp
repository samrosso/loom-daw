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

    // Opens the type's defaults itself. Fine: nothing's open.
    void switchType (juce::AudioDeviceManager& deviceManager, const juce::String& typeName)
    {
        auto* current = deviceManager.getCurrentDeviceTypeObject();
        if (typeName.isNotEmpty() && (current == nullptr || current->getTypeName() != typeName))
            deviceManager.setCurrentAudioDeviceType (typeName, true);
    }

}

bool openAnyOutput (juce::AudioDeviceManager& deviceManager, const juce::AudioDeviceManager::AudioDeviceSetup& base)
{
    auto* type = deviceManager.getCurrentDeviceTypeObject();
    if (type == nullptr)
        return false;

    type->scanForDevices();
    auto outputs = type->getDeviceNames (false);
    if (outputs.isEmpty())
        return false;

    const auto defaultIndex = type->getDefaultDeviceIndex (false);
    if (juce::isPositiveAndBelow (defaultIndex, outputs.size()))
        outputs.move (defaultIndex, 0);

    auto setup = base;
    setup.inputDeviceName = {};
    setup.inputChannels.clear();
    setup.useDefaultInputChannels = false;
    setup.outputChannels.clear();
    setup.outputChannels.setRange (0, 2, true);
    setup.useDefaultOutputChannels = false;

    for (const auto& name : outputs)
    {
        setup.outputDeviceName = name;
        if (deviceManager.setAudioDeviceSetup (setup, true).isEmpty() && deviceManager.getCurrentAudioDevice() != nullptr)
            return true;
    }
    return false;
}

juce::String openSaved (juce::AudioDeviceManager& deviceManager, const juce::String& typeName,
                        const juce::AudioDeviceManager::AudioDeviceSetup& setup)
{
    // Only this sets a type without opening its default.
    juce::XmlElement xml ("DEVICESETUP");
    xml.setAttribute ("deviceType", typeName);
    xml.setAttribute ("audioOutputDeviceName", setup.outputDeviceName);
    xml.setAttribute ("audioInputDeviceName", setup.inputDeviceName);
    xml.setAttribute ("audioDeviceRate", setup.sampleRate);
    xml.setAttribute ("audioDeviceBufferSize", setup.bufferSize);
    xml.setAttribute ("audioDeviceOutChans", setup.outputChannels.toString (2));
    if (! setup.inputChannels.isZero())
        xml.setAttribute ("audioDeviceInChans", setup.inputChannels.toString (2));

    auto error = deviceManager.initialise (0, 2, &xml, false);
    if (error.isEmpty() && deviceManager.getCurrentAudioDevice() == nullptr)
        error = "Could not open the audio device.";
    return error;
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
            deviceManager.setAudioDeviceSetup (previous.setup, true);
        if (deviceManager.getCurrentAudioDevice() != nullptr)
            return openOutputName (deviceManager);
    }

    // The previous type first, then JUCE's own order.
    juce::StringArray typeNames;
    if (previous.typeName.isNotEmpty())
        typeNames.add (previous.typeName);
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        typeNames.addIfNotAlreadyThere (type->getTypeName());

    for (const auto& typeName : typeNames)
    {
        switchType (deviceManager, typeName);
        if (deviceManager.getCurrentAudioDevice() != nullptr || openAnyOutput (deviceManager, previous.setup))
            return openOutputName (deviceManager);
    }

    return {};
}

juce::String describeDeviceLists (juce::AudioDeviceManager& deviceManager)
{
    juce::String listing;
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        listing << type->getTypeName() << ": " << type->getDeviceNames (false).joinIntoString ("|")
                << " / " << type->getDeviceNames (true).joinIntoString ("|") << "\n";
    return listing;
}

bool isListed (juce::AudioDeviceManager& deviceManager, const juce::String& typeName,
               const juce::AudioDeviceManager::AudioDeviceSetup& setup)
{
    if (setup.outputDeviceName.isEmpty())
        return false;

    for (auto* type : deviceManager.getAvailableDeviceTypes())
        if (type->getTypeName() == typeName)
            return type->getDeviceNames (false).contains (setup.outputDeviceName)
                && (setup.inputDeviceName.isEmpty() || type->getDeviceNames (true).contains (setup.inputDeviceName));
    return false;
}

} // namespace loom::audiodevice
