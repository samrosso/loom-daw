#include "PianoInputProcessor.h"

#include <cmath>

namespace loom
{

PianoInputProcessor::PianoInputProcessor()
    : NodeProcessorBase (BusesProperties())   // no audio buses
{
}

PianoInputProcessor::~PianoInputProcessor()
{
    closeDevice();
}

void PianoInputProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    preparedBlockSize = juce::jmax (1, samplesPerBlock);
    haveWindowClock = false;
}

void PianoInputProcessor::releaseResources() {}

void PianoInputProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == timingParamId)
        timing.store (value >= 0.5f ? (int) Timing::Stable : (int) Timing::Direct, std::memory_order_relaxed);
}

void PianoInputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();
    midiOut.clear();

    // Read BEFORE draining, so the drain includes final messages.
    const bool release = releaseRequested.exchange (false, std::memory_order_acq_rel);

    // Offline renders have no real-time clock.
    const bool stable = timing.load (std::memory_order_relaxed) == (int) Timing::Stable && ! isNonRealtime();
    if (! stable)
        haveWindowClock = false;

    // DESIGN NOTE: RT-safe drain, atomic indices only.
    drain (midiOut, juce::jmax (1, buffer.getNumSamples()), stable, release);

    if (release)
    {
        // Releases follow the last drained message.
        held.appendReleases (midiOut, stable ? juce::jmax (0, buffer.getNumSamples() - 1) : 0);
        held.reset();
    }
}

void PianoInputProcessor::drain (juce::MidiBuffer& midiOut, int numSamples, bool stable, bool drainAll) noexcept
{
    double windowStartMs = 0.0, passMs = 0.0;
    if (stable)
    {
        // The window trails real time by one buffer.
        const double now = clockMs();
        passMs = (double) numSamples * 1000.0 / currentSampleRate;
        const double bufferMs = (double) juce::jmax (preparedBlockSize, numSamples) * 1000.0 / currentSampleRate;
        constexpr double maxDriftMs = 10.0;

        if (! haveWindowClock || windowEndMs + passMs > now + maxDriftMs || windowEndMs < now - bufferMs - maxDriftMs)
        {
            windowEndMs = now - bufferMs;
            haveWindowClock = true;
        }

        windowStartMs = windowEndMs;
        windowEndMs += passMs;
    }

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToRead (fifo.getNumReady(), start1, size1, start2, size2);

    int taken = 0;
    bool stop = false;
    const auto take = [&] (int index)
    {
        if (stop)
            return;

        const auto& message = ringBuffer[(size_t) index];
        int sample = 0;
        if (stable)
        {
            const double t = ringTimeMs[(size_t) index];
            if (t >= windowEndMs && ! drainAll)
            {
                stop = true;   // a later pass's slice
                return;
            }
            sample = juce::jlimit (0, numSamples - 1, (int) std::floor ((t - windowStartMs) / passMs * (double) numSamples));
        }

        midiOut.addEvent (message, sample);
        held.observe (message);
        ++taken;
    };

    for (int i = 0; i < size1; ++i)
        take (start1 + i);
    for (int i = 0; i < size2; ++i)
        take (start2 + i);

    fifo.finishedRead (taken);
}

bool PianoInputProcessor::setDevice (const juce::String& identifier)
{
    if (identifier.isEmpty())
    {
        closeDevice();
        return true;
    }

    if (openDeviceIdentifier == identifier && midiInput != nullptr)
    {
        desiredDeviceIdentifier = identifier;
        return true;   // already open: idempotent
    }

    // Open before closing, so failures keep the old device.
    auto opened = juce::MidiInput::openDevice (identifier, this);
    if (opened == nullptr)
    {
        juce::Logger::writeToLog ("PianoInputProcessor: failed to open MIDI input device " + identifier);

        // Record it, so refreshPianoInputDevices() reopens it.
        if (midiInput == nullptr)
            desiredDeviceIdentifier = identifier;
        return false;
    }

    stopCurrentInput();
    midiInput = std::move (opened);
    midiInput->start();
    openDeviceIdentifier = identifier;
    desiredDeviceIdentifier = identifier;
    juce::Logger::writeToLog ("PianoInputProcessor: opened MIDI input device \"" + midiInput->getName() + "\"");
    return true;
}

void PianoInputProcessor::refreshDevice (const juce::String& identifier,
                                         const juce::Array<juce::MidiDeviceInfo>& available)
{
    bool present = false;
    for (const auto& info : available)
        present = present || info.identifier == identifier;

    if (identifier.isEmpty() || present)
    {
        setDevice (identifier);
        return;
    }

    if (midiInput != nullptr)
    {
        juce::Logger::writeToLog ("PianoInputProcessor: device " + identifier + " went away");
        stopCurrentInput();
    }
    desiredDeviceIdentifier = identifier;
}

void PianoInputProcessor::closeDevice()
{
    stopCurrentInput();
    desiredDeviceIdentifier.clear();
}

void PianoInputProcessor::stopCurrentInput()
{
    // reset() stops the callback thread first, so this is safe.
    midiInput.reset();
    openDeviceIdentifier.clear();

    // After reset, so all old messages are queued.
    releaseRequested.store (true, std::memory_order_release);
}

void PianoInputProcessor::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message)
{
    // Ticks would fill the ring and reach every instrument.
    if (message.isMidiClock() || message.isActiveSense())
        return;

    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
    {
        // Same clock as the Stable window.
        ringTimeMs[(size_t) scope.startIndex1] = clockMs();
        ringBuffer[(size_t) scope.startIndex1] = message;
    }
    else
        droppedMessages.fetch_add (1, std::memory_order_relaxed);   // never log here
}

void PianoInputProcessor::logDroppedMessages()
{
    if (const int dropped = droppedMessages.exchange (0, std::memory_order_relaxed); dropped > 0)
        juce::Logger::writeToLog ("PianoInputProcessor: ring buffer full, dropped " + juce::String (dropped)
                                  + " incoming message(s)");
}

} // namespace loom
