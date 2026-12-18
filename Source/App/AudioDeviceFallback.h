#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

namespace loom::audiodevice
{

/** The device open before a change, for rollback. */
struct Snapshot
{
    juce::String typeName;
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    bool wasOpen = false;
};

/** Message thread. Call before touching the device type or setup. */
Snapshot capture (juce::AudioDeviceManager& deviceManager);

/**
    Message thread, at startup, with nothing open.
    Opens only the saved device. Returns an error, or empty.

    DESIGN NOTE: a type switch first opens that type's default.
    For ASIO, an unrelated driver. JUCE also sleeps 1.5 s.
*/
juce::String openSaved (juce::AudioDeviceManager& deviceManager, const juce::String& typeName,
                        const juce::AudioDeviceManager::AudioDeviceSetup& setup);

/** Message thread. Opens the current type's default output.
    Failing that, the first one that opens. No input. */
bool openAnyOutput (juce::AudioDeviceManager& deviceManager, const juce::AudioDeviceManager::AudioDeviceSetup& base);

/**
    Message thread. Call after a failed device change.
    Tries the previous device, then any output per type.
    Returns the opened output name, or empty.

    DESIGN NOTE: Loom's settings never record the fallback.
    So unplugged devices get retried on replug or relaunch.
    JUCE's own unplug recovery does follow it, as it must.
*/
juce::String reopenAfterFailure (juce::AudioDeviceManager& deviceManager, const Snapshot& previous);

/** Message thread. Every type's cached device names.
    Only JUCE's scans change it. A change means hardware moved. */
juce::String describeDeviceLists (juce::AudioDeviceManager& deviceManager);

/** Message thread. True if the type lists the setup's devices.
    ASIO lists installed drivers, so absent hardware still counts. */
bool isListed (juce::AudioDeviceManager& deviceManager, const juce::String& typeName,
               const juce::AudioDeviceManager::AudioDeviceSetup& setup);

} // namespace loom::audiodevice
