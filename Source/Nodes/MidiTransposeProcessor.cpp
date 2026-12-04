#include "MidiTransposeProcessor.h"

#include <cmath>

namespace loom
{

MidiTransposeProcessor::MidiTransposeProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - pure MIDI effect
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
    buffer.clear();   // defensive, even with no audio buses - same precedent ScaleFitProcessor::processBlock sets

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

            // A repeated Note On with no Off in between: release the
            // previous mapping first, or a Semitones change since then
            // would leave its output pitch held forever.
            if (slot != -1)
            {
                const int previous = slot;
                slot = -1;
                releaseOutput (channelIndex, previous, 0.0f, metadata.samplePosition);
            }

            // See this class's own DESIGN NOTE: record what THIS incoming
            // pitch's Note On actually produced, so a later Note Off at the
            // same incoming pitch reuses it rather than re-shifting fresh
            // against whatever Semitones value happens to be live by then.
            slot = outgoingPitch;
            acquireOutput (channelIndex, outgoingPitch, msg.getFloatVelocity(), metadata.samplePosition);
            noteActivity.record (incomingPitch, msg.getVelocity(), outgoingPitch, msg.getVelocity());
        }
        else if (msg.isNoteOff())
        {
            const int channelIndex = msg.getChannel() - 1;
            auto& slot = activeOutputPitch[(size_t) channelIndex][(size_t) msg.getNoteNumber()];

            // Only forward a Note Off for a pitch this processor actually
            // turned on - guards against a stray/duplicate Off with no
            // matching On.
            if (slot != -1)
            {
                const int owned = slot;
                slot = -1;
                releaseOutput (channelIndex, owned, msg.getFloatVelocity(), metadata.samplePosition);
            }
        }
        else if (msg.isAftertouch())
        {
            // Polyphonic aftertouch names a note: send it to the pitch that
            // note's Note On produced, not the untouched incoming pitch,
            // which nothing downstream holds. Dropped for a note this node
            // never turned on (filtered out, or held from before).
            const int channelIndex = msg.getChannel() - 1;
            const int owned = activeOutputPitch[(size_t) channelIndex][(size_t) msg.getNoteNumber()];
            if (owned != -1)
                scratchOutput.addEvent (juce::MidiMessage::aftertouchChange (channelIndex + 1, owned, msg.getAfterTouchValue()),
                                        metadata.samplePosition);
        }
        else
        {
            // Every other message (CC, pitch bend, All Notes Off, ...)
            // passes through unmodified - only note pitch is this node's
            // concern. All Notes Off / All Sound Off are channel messages,
            // so only that channel's bookkeeping is cleared.
            if (msg.isAllNotesOff() || msg.isAllSoundOff())
                resetChannel (msg.getChannel() - 1);

            scratchOutput.addEvent (msg, metadata.samplePosition);
        }
    }

    // Copy rather than swapWith(): swapping would hand this member the
    // CALLER's buffer storage in exchange for our own, so after the first
    // block scratchOutput would no longer hold the 4096 bytes prepareToPlay
    // reserved for it - the "never allocates" guarantee would then depend
    // on whatever capacity the caller's buffer happened to have, not on
    // anything this class controls. addEvents() is a small bounded copy
    // (this block's event count only) into midi, leaving scratchOutput's
    // own reserved storage untouched and reused as-is next block.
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
