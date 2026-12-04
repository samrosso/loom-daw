#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

namespace loom::audiodevice
{

/** What was open before a device change, so a failed change can go back. */
struct Snapshot
{
    juce::String typeName;
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    bool wasOpen = false;
};

/** Message thread. Call before touching the device type or setup. */
Snapshot capture (juce::AudioDeviceManager& deviceManager);

/**
    Message thread. A device change just failed and left nothing open. Tries,
    in order: the device that was open before, the default output of the
    previous driver type, then the default output of every other type.
    Returns the output device name that ended up open, empty if none did.

    DESIGN NOTE: none of these count as the user's choice (JUCE's
    treatAsChosenDevice is false) and nothing here writes AppSettings, so a
    saved device that is only unplugged for now is still tried next launch.
*/
juce::String reopenAfterFailure (juce::AudioDeviceManager& deviceManager, const Snapshot& previous);

} // namespace loom::audiodevice
