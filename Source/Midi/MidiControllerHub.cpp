#include "MidiControllerHub.h"

namespace loom
{

MidiControllerHub::~MidiControllerHub()
{
    closeDevice();
}

juce::Array<juce::MidiDeviceInfo> MidiControllerHub::getAvailableDevices()
{
    return juce::MidiInput::getAvailableDevices();
}

bool MidiControllerHub::openDevice (const juce::String& identifier)
{
    stopCurrentInput();

    // M-MIDI.11: recorded even on a failed open below, deliberately; see
    // this method's header comment.
    desiredDeviceIdentifier = identifier;

    midiInput = juce::MidiInput::openDevice (identifier, this);
    if (midiInput == nullptr)
    {
        juce::Logger::writeToLog ("MidiControllerHub: failed to open MIDI input device " + identifier);
        return false;
    }

    midiInput->start();
    openDeviceIdentifier = identifier;
    juce::Logger::writeToLog ("MidiControllerHub: opened MIDI input device \"" + midiInput->getName() + "\"");
    return true;
}

void MidiControllerHub::closeDevice()
{
    stopCurrentInput();
    desiredDeviceIdentifier.clear();
}

void MidiControllerHub::stopCurrentInput()
{
    // Destroying the juce::MidiInput stops its callback thread first (its
    // destructor's contract), safe to do even while a message is mid-flight
    // through handleIncomingMidiMessage() below, same as any other JUCE
    // device teardown here (e.g. deviceManager.removeAudioCallback() in
    // MainComponent's destructor).
    midiInput.reset();
    openDeviceIdentifier.clear();
}

void MidiControllerHub::startWatchingForHotPlug()
{
    deviceListConnection = juce::MidiDeviceListConnection::make ([this] { handleDeviceListChanged(); });
}

MidiControllerHub::HotPlugAction MidiControllerHub::decideHotPlugAction (
    bool isOpen, const juce::String& desiredIdentifier, const juce::Array<juce::MidiDeviceInfo>& available)
{
    if (desiredIdentifier.isEmpty())
        return HotPlugAction::none;

    bool desiredIsPresent = false;
    for (const auto& info : available)
    {
        if (info.identifier == desiredIdentifier)
        {
            desiredIsPresent = true;
            break;
        }
    }

    if (isOpen && ! desiredIsPresent)
        return HotPlugAction::closeMissingDevice;
    if (! isOpen && desiredIsPresent)
        return HotPlugAction::reopenDesiredDevice;
    return HotPlugAction::none;
}

void MidiControllerHub::handleDeviceListChanged()
{
    switch (decideHotPlugAction (isDeviceOpen(), desiredDeviceIdentifier, getAvailableDevices()))
    {
        case HotPlugAction::closeMissingDevice:
            juce::Logger::writeToLog ("MidiControllerHub: device \"" + openDeviceIdentifier
                                      + "\" disappeared, closing (will auto-reopen if it returns)");
            stopCurrentInput();
            break;

        case HotPlugAction::reopenDesiredDevice:
            juce::Logger::writeToLog ("MidiControllerHub: desired device \"" + desiredDeviceIdentifier
                                      + "\" is available, auto-reopening");
            openDevice (desiredDeviceIdentifier);
            break;

        case HotPlugAction::none:
            break;
    }

    if (deviceStateChanged)
        deviceStateChanged();
}

void MidiControllerHub::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message)
{
    // Nothing here routes SysEx, and one longer than MidiMessage's inline
    // storage would heap-allocate on this thread when copied into the ring.
    if (message.isSysEx())
        return;

    // Clock (24 a beat) and active sensing (every 300 ms) would keep the
    // activity light lit and eat ring space. Nothing reads them from here:
    // the drain only feeds MIDI Learn and mappings, which ignore both.
    if (message.isMidiClock() || message.isActiveSense())
        return;

    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
        ringBuffer[(size_t) scope.startIndex1] = message;
    else
        droppedMessages.fetch_add (1, std::memory_order_relaxed);   // logged by the drain, never from here
}

std::vector<juce::MidiMessage> MidiControllerHub::drainPendingMessages()
{
    std::vector<juce::MidiMessage> result;

    if (const int dropped = droppedMessages.exchange (0, std::memory_order_relaxed); dropped > 0)
        juce::Logger::writeToLog ("MidiControllerHub: ring buffer full, dropped " + juce::String (dropped)
                                  + " incoming message(s)");

    const int numReady = fifo.getNumReady();
    if (numReady <= 0)
        return result;

    result.reserve ((size_t) numReady);
    const auto scope = fifo.read (numReady);

    for (int i = 0; i < scope.blockSize1; ++i)
        result.push_back (ringBuffer[(size_t) (scope.startIndex1 + i)]);
    for (int i = 0; i < scope.blockSize2; ++i)
        result.push_back (ringBuffer[(size_t) (scope.startIndex2 + i)]);

    return result;
}

} // namespace loom
