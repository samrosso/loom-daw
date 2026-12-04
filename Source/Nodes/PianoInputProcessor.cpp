#include "PianoInputProcessor.h"

#include <cmath>

namespace loom
{

PianoInputProcessor::PianoInputProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see this class's header comment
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
    // `buffer` is empty (no audio buses) - clearing it is a no-op, kept for
    // symmetry with every other pure-MIDI generator here (SequencerProcessor
    // etc.).
    buffer.clear();
    midiOut.clear();

    // Read the flag BEFORE draining: the old device's last messages were
    // all queued before its input was destroyed and the flag raised, so a
    // flag seen here guarantees the drain below includes them.
    const bool release = releaseRequested.exchange (false, std::memory_order_acq_rel);

    // An offline render has no real-time clock to place messages against.
    const bool stable = timing.load (std::memory_order_relaxed) == (int) Timing::Stable && ! isNonRealtime();
    if (! stable)
        haveWindowClock = false;

    // DESIGN NOTE - RT-safe drain: claim whatever the MIDI-thread producer
    // has published and copy each message straight into the graph-provided
    // buffer. juce::AbstractFifo's prepareToRead/finishedRead only touch
    // atomic indices; juce::MidiBuffer::addEvent is the same call
    // SequencerProcessor/PianoRollProcessor already make here. No
    // allocation, no lock, no syscall.
    drain (midiOut, juce::jmax (1, buffer.getNumSamples()), stable, release);

    if (release)
    {
        // After the last drained message: at sample 0 in Direct, where they
        // all are, and at the end in Stable, where they are spread out.
        held.appendReleases (midiOut, stable ? juce::jmax (0, buffer.getNumSamples() - 1) : 0);
        held.reset();
    }
}

void PianoInputProcessor::drain (juce::MidiBuffer& midiOut, int numSamples, bool stable, bool drainAll) noexcept
{
    double windowStartMs = 0.0, passMs = 0.0;
    if (stable)
    {
        // See the Timing DESIGN NOTE. The window covers this pass's length
        // and ends one device buffer behind real time once anchored.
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
                stop = true;   // a later pass's slice; the fifo keeps it in order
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
        return true;   // already open - idempotent
    }

    // Open before closing - see the "failed switch" DESIGN NOTE.
    auto opened = juce::MidiInput::openDevice (identifier, this);
    if (opened == nullptr)
    {
        juce::Logger::writeToLog ("PianoInputProcessor: failed to open MIDI input device " + identifier);

        // With nothing open (a project loaded before its hardware is
        // plugged in), record it so refreshPianoInputDevices() reopens it
        // the moment it appears. Mirrors MidiControllerHub::openDevice.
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

void PianoInputProcessor::closeDevice()
{
    stopCurrentInput();
    desiredDeviceIdentifier.clear();
}

void PianoInputProcessor::stopCurrentInput()
{
    // Destroying the juce::MidiInput stops its callback thread first (its own
    // destructor's contract), so this is safe even while a message is
    // mid-flight through handleIncomingMidiMessage() - same reasoning as
    // MidiControllerHub::stopCurrentInput.
    midiInput.reset();
    openDeviceIdentifier.clear();

    // After the reset, so every message the old device sent is already
    // queued. Raised even with nothing open: releasing nothing is a no-op.
    releaseRequested.store (true, std::memory_order_release);
}

void PianoInputProcessor::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message)
{
    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
    {
        // Stamped here, not from the driver's own timestamp, so the Stable
        // window compares times from one clock.
        ringTimeMs[(size_t) scope.startIndex1] = clockMs();
        ringBuffer[(size_t) scope.startIndex1] = message;
    }
    else
        juce::Logger::writeToLog ("PianoInputProcessor: ring buffer full, dropping incoming message");
}

} // namespace loom
