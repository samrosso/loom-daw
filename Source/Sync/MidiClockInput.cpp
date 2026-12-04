#include "MidiClockInput.h"

namespace loom
{

MidiClockInput::MidiClockInput()
{
    deviceListConnection = juce::MidiDeviceListConnection::make ([this] { handleDeviceListChanged(); });
}

MidiClockInput::~MidiClockInput()
{
    input.reset();
}

bool MidiClockInput::open (const juce::String& identifier)
{
    if (identifier == desiredIdentifier && isOpen())
        return true;

    input.reset();
    desiredIdentifier = identifier;
    if (identifier.isEmpty())
        return true;

    input = juce::MidiInput::openDevice (identifier, this);
    if (input == nullptr)
    {
        juce::Logger::writeToLog ("MidiClockInput: failed to open MIDI clock input " + identifier);
        return false;
    }

    input->start();
    juce::Logger::writeToLog ("MidiClockInput: following MIDI clock from \"" + input->getName() + "\"");
    return true;
}

void MidiClockInput::close()
{
    input.reset();
    desiredIdentifier.clear();
}

void MidiClockInput::handleDeviceListChanged()
{
    if (desiredIdentifier.isEmpty())
        return;

    bool present = false;
    for (const auto& info : juce::MidiInput::getAvailableDevices())
        present = present || info.identifier == desiredIdentifier;

    if (isOpen() && ! present)
    {
        juce::Logger::writeToLog ("MidiClockInput: clock device disappeared, will reopen if it returns");
        input.reset();
    }
    else if (! isOpen() && present)
    {
        const auto id = desiredIdentifier;
        desiredIdentifier.clear();
        open (id);
    }
}

// JUCE's MIDI thread. No allocation, no lock: one POD into the ring.
void MidiClockInput::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message)
{
    MidiClockEvent e;
    if (message.isMidiClock())
        e.type = MidiClockEvent::Type::pulse;
    else if (message.isMidiStart())
        e.type = MidiClockEvent::Type::start;
    else if (message.isMidiContinue())
        e.type = MidiClockEvent::Type::resume;
    else if (message.isMidiStop())
        e.type = MidiClockEvent::Type::stop;
    else if (message.isSongPositionPointer())
    {
        e.type = MidiClockEvent::Type::songPosition;
        e.songPosition16ths = message.getSongPositionPointerMidiBeat();
    }
    else
        return;

    // JUCE stamps input in seconds on its millisecond counter. A backend
    // that leaves it unset, or on another base, gets the arrival time.
    const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    const double stamp = message.getTimeStamp();
    e.time = (stamp > 0.0 && std::abs (stamp - now) < 1.0) ? stamp : now;

    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
        ring[(size_t) scope.startIndex1] = e;
    else
        dropped.fetch_add (1, std::memory_order_relaxed);
}

void MidiClockInput::drain (std::vector<MidiClockEvent>& out)
{
    if (const int lost = dropped.exchange (0, std::memory_order_relaxed); lost > 0)
        juce::Logger::writeToLog ("MidiClockInput: ring full, dropped " + juce::String (lost) + " clock message(s)");

    const auto scope = fifo.read (fifo.getNumReady());
    for (int i = 0; i < scope.blockSize1; ++i)
        out.push_back (ring[(size_t) (scope.startIndex1 + i)]);
    for (int i = 0; i < scope.blockSize2; ++i)
        out.push_back (ring[(size_t) (scope.startIndex2 + i)]);
}

} // namespace loom
