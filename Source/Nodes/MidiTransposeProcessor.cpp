#include "MidiTransposeProcessor.h"

#include <cmath>

namespace loom
{

MidiTransposeProcessor::MidiTransposeProcessor()
    : juce::AudioProcessor (BusesProperties())   // pure MIDI effect
{
    for (int c = 0; c < numChannels; ++c)
        resetChannel (c);
}

void MidiTransposeProcessor::prepareToPlay (double, int)
{
    for (int c = 0; c < numChannels; ++c)
        resetChannel (c);
    scratchOutput.ensureSize (4096);
}

void MidiTransposeProcessor::releaseResources() {}

void MidiTransposeProcessor::resetChannel (int channelIndex) noexcept
{
    activeOutputPitch[(size_t) channelIndex].fill (-1);
    outputRefCount[(size_t) channelIndex].fill (0);
}

void MidiTransposeProcessor::acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition)
{
    auto& count = outputRefCount[(size_t) channelIndex][(size_t) outputPitch];
    if (count < 255 && count++ == 0)
        scratchOutput.addEvent (juce::MidiMessage::noteOn (channelIndex + 1, outputPitch, velocity), samplePosition);
}

void MidiTransposeProcessor::releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition)
{
    auto& count = outputRefCount[(size_t) channelIndex][(size_t) outputPitch];
    if (count == 0)
        return;

    if (--count == 0)
        scratchOutput.addEvent (juce::MidiMessage::noteOff (channelIndex + 1, outputPitch, velocity), samplePosition);
}

void MidiTransposeProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses

    const int shift = semitones.load (std::memory_order_relaxed);

    scratchOutput.clear();

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();

        if (msg.isNoteOn())
        {
            const int channelIndex = msg.getChannel() - 1;
            const int incomingPitch = msg.getNoteNumber();
            const int outgoingPitch = juce::jlimit (0, 127, incomingPitch + shift);
            auto& slot = activeOutputPitch[(size_t) channelIndex][(size_t) incomingPitch];

            // Release the old mapping, or it sticks.
            if (slot != -1)
            {
                const int previous = slot;
                slot = -1;
                releaseOutput (channelIndex, previous, 0.0f, metadata.samplePosition);
            }

            // Note Off reuses this mapping.
            slot = outgoingPitch;
            acquireOutput (channelIndex, outgoingPitch, msg.getFloatVelocity(), metadata.samplePosition);
            noteActivity.record (incomingPitch, msg.getVelocity(), outgoingPitch, msg.getVelocity());
        }
        else if (msg.isNoteOff())
        {
            const int channelIndex = msg.getChannel() - 1;
            auto& slot = activeOutputPitch[(size_t) channelIndex][(size_t) msg.getNoteNumber()];

            // Only release pitches this node turned on.
            if (slot != -1)
            {
                const int owned = slot;
                slot = -1;
                releaseOutput (channelIndex, owned, msg.getFloatVelocity(), metadata.samplePosition);
            }
        }
        else if (msg.isAftertouch())
        {
            // Poly aftertouch follows the mapped pitch.
            const int channelIndex = msg.getChannel() - 1;
            const int owned = activeOutputPitch[(size_t) channelIndex][(size_t) msg.getNoteNumber()];
            if (owned != -1)
                scratchOutput.addEvent (juce::MidiMessage::aftertouchChange (channelIndex + 1, owned, msg.getAfterTouchValue()),
                                        metadata.samplePosition);
        }
        else
        {
            // All Notes Off clears only its channel.
            if (msg.isAllNotesOff() || msg.isAllSoundOff())
                resetChannel (msg.getChannel() - 1);

            scratchOutput.addEvent (msg, metadata.samplePosition);
        }
    }

    // Copy, never swapWith(): that loses reserved storage.
    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void MidiTransposeProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case semitonesParamId:
            semitones.store (juce::jlimit (minSemitones, maxSemitones, (int) std::round (value)));
            break;
        default: break;
    }
}

} // namespace loom
