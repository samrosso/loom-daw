#include "MidiVelocityProcessor.h"

#include <algorithm>
#include <cmath>

namespace loom
{

MidiVelocityProcessor::MidiVelocityProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - pure MIDI effect
{
}

void MidiVelocityProcessor::prepareToPlay (double, int)
{
    scratchOutput.ensureSize (4096);
}

void MidiVelocityProcessor::releaseResources() {}

int MidiVelocityProcessor::mapVelocity (int incoming) const noexcept
{
    const float s = scale.load (std::memory_order_relaxed);
    const int o = offset.load (std::memory_order_relaxed);
    const int a = minOut.load (std::memory_order_relaxed);
    const int b = maxOut.load (std::memory_order_relaxed);

    const int scaled = (int) std::lround ((float) incoming * s) + o;
    const int ranged = juce::jlimit (std::min (a, b), std::max (a, b), scaled);
    return juce::jlimit (minVelocity, maxVelocity, ranged);
}

void MidiVelocityProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses - same as MidiTransposeProcessor

    scratchOutput.clear();

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();

        // isNoteOn() is false for a velocity-0 Note On, so that Note Off
        // in disguise falls through untouched, as it must.
        if (msg.isNoteOn())
        {
            const auto velocity = (juce::uint8) mapVelocity (msg.getVelocity());
            scratchOutput.addEvent (juce::MidiMessage::noteOn (msg.getChannel(), msg.getNoteNumber(), velocity),
                                    metadata.samplePosition);
            noteActivity.record (msg.getNoteNumber(), msg.getVelocity(), msg.getNoteNumber(), velocity);
        }
        else
        {
            scratchOutput.addEvent (msg, metadata.samplePosition);
        }
    }

    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void MidiVelocityProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case scaleParamId:
            scale.store (juce::jlimit (0.0f, maxScale, value));
            break;
        case offsetParamId:
            offset.store (juce::jlimit (-maxOffset, maxOffset, (int) std::round (value)));
            break;
        case minParamId:
            minOut.store (juce::jlimit (minVelocity, maxVelocity, (int) std::round (value)));
            break;
        case maxParamId:
            maxOut.store (juce::jlimit (minVelocity, maxVelocity, (int) std::round (value)));
            break;
        default: break;
    }
}

} // namespace loom
