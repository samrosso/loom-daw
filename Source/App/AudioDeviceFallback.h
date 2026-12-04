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
    Message thread. Call after a failed device change.
    Tries the previous device, then default outputs.
    Returns the opened output name, or empty.

    DESIGN NOTE: never counts as the user's choice.
    Nothing is persisted, so unplugged devices get retried.
*/
juce::String reopenAfterFailure (juce::AudioDeviceManager& deviceManager, const Snapshot& previous);

} // namespace loom::audiodevice
