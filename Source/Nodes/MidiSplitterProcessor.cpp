#include "MidiSplitterProcessor.h"

#include <cmath>

namespace loom
{

MidiSplitterOutputs::MidiSplitterOutputs()
{
    for (auto& b : buffers)
        b.ensureSize (4096);
}

MidiSplitterProcessor::MidiSplitterProcessor()
    : juce::AudioProcessor (BusesProperties()),   // no audio buses - pure MIDI effect
      outputs (std::make_shared<MidiSplitterOutputs>())
{
    for (int i = 0; i < maxOutputs; ++i)
    {
        keySplits[(size_t) i].store (0);
        velocitySplits[(size_t) i].store (1);
        channels[(size_t) i].store (i + 1);
    }
}

void MidiSplitterProcessor::prepareToPlay (double, int) {}
void MidiSplitterProcessor::releaseResources() {}

std::optional<MidiSplitterProcessor::DecodedParam> MidiSplitterProcessor::decodeOutputParam (std::uint32_t paramId) noexcept
{
    const auto decode = [paramId] (std::uint32_t base, OutputParam param) -> std::optional<DecodedParam>
    {
        if (paramId > base && paramId <= base + (std::uint32_t) maxOutputs)
            return DecodedParam { param, (int) (paramId - base) - 1 };
        return std::nullopt;
    };

    if (auto d = decode (keyParamBase, OutputParam::Key))
        return d;
    if (auto d = decode (velocityParamBase, OutputParam::Velocity))
        return d;
    return decode (channelParamBase, OutputParam::Channel);
}

PortDescriptor MidiSplitterProcessor::makeOutputPort (int outputNumber)
{
    return { (PortId) outputNumber, "MIDI Out " + juce::String (outputNumber), PortKind::Midi, PortDirection::Out, 0 };
}

std::vector<ParamDescriptor> MidiSplitterProcessor::makeOutputParams (int outputNumber, int key, int velocity, int channel)
{
    const auto n = (std::uint32_t) outputNumber;
    const auto prefix = "Out " + juce::String (outputNumber) + " ";

    // Unexposed: MidiSplitterNode.tsx draws each output's row itself.
    // Key and Velocity are whole numbers, rounded in setParamValue, and
    // stay continuous so they can be modulated or automated.
    ParamDescriptor keyParam { keyParamBase + n, prefix + "Key", (float) key, { 0.0f, 127.0f }, false };
    ParamDescriptor velocityParam { velocityParamBase + n, prefix + "Velocity", (float) velocity, { 1.0f, 127.0f }, false };
    ParamDescriptor channelParam { channelParamBase + n, prefix + "Channel", (float) channel, { 0.0f, 16.0f }, false };
    channelParam.stepped = true;

    std::vector<ParamDescriptor> params { keyParam, velocityParam, channelParam };
    for (auto& p : params)
        p.resetValue = p.defaultValue;
    return params;
}

void MidiSplitterProcessor::setParamValue (std::uint32_t paramId, float value)
{
    const int rounded = (int) std::lround (value);

    if (paramId == modeParamId)
    {
        mode.store (juce::jlimit (0, 3, rounded));
        return;
    }

    const auto decoded = decodeOutputParam (paramId);
    if (! decoded.has_value())
        return;

    const auto i = (size_t) decoded->index;
    switch (decoded->param)
    {
        case OutputParam::Key:      keySplits[i].store (juce::jlimit (0, 127, rounded)); break;
        case OutputParam::Velocity: velocitySplits[i].store (juce::jlimit (1, 127, rounded)); break;
        case OutputParam::Channel:  channels[i].store (juce::jlimit (0, 16, rounded)); break;
    }
}

void MidiSplitterProcessor::setOutputCount (int count) noexcept
{
    outputCount.store (juce::jlimit (minOutputs, maxOutputs, count));
}

MidiSplitterProcessor::Mask MidiSplitterProcessor::allOutputsMask (int count) const noexcept
{
    return (Mask) ((1u << count) - 1u);
}

MidiSplitterProcessor::Mask MidiSplitterProcessor::splitMask (int value, const std::array<std::atomic<int>, maxOutputs>& splits,
                                                               int count) const noexcept
{
    // Out 1 always starts at the bottom; each later output takes over from
    // its own split upward.
    int target = 0;
    for (int i = 1; i < count; ++i)
        if (value >= splits[(size_t) i].load (std::memory_order_relaxed))
            target = i;

    return (Mask) (1u << target);
}

MidiSplitterProcessor::Mask MidiSplitterProcessor::channelMask (int channel, int count) const noexcept
{
    Mask exact = 0;
    Mask rest = 0;
    for (int i = 0; i < count; ++i)
    {
        const int c = channels[(size_t) i].load (std::memory_order_relaxed);
        if (c == channel)
            exact |= (Mask) (1u << i);
        else if (c == restChannel)
            rest |= (Mask) (1u << i);
    }

    return exact != 0 ? exact : rest;
}

void MidiSplitterProcessor::emit (Mask mask, const juce::MidiMessage& msg, int samplePosition) noexcept
{
    for (int i = 0; i < maxOutputs; ++i)
        if ((mask & (1u << i)) != 0)
            outputs->buffers[(size_t) i].addEvent (msg, samplePosition);
}

void MidiSplitterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    const int count = outputCount.load (std::memory_order_relaxed);
    const auto currentMode = (Mode) mode.load (std::memory_order_relaxed);

    // A shrink renumbers outputs, so recorded owners point at the wrong
    // ones. GraphModel flushed every rewired edge, so forgetting is safe.
    if (count < lastOutputCount)
        for (auto& channelOwners : owners)
            channelOwners.fill (0);
    lastOutputCount = count;
    if (roundRobinNext >= count)
        roundRobinNext = 0;

    for (auto& b : outputs->buffers)
        b.clear();

    const Mask all = allOutputsMask (count);

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();
        const int pos = metadata.samplePosition;
        const int channel = msg.getChannel();   // 0 for a message with no channel

        if (channel < 1)
        {
            emit (all, msg, pos);
            continue;
        }

        auto& channelOwners = owners[(size_t) (channel - 1)];

        if (msg.isNoteOn())
        {
            const int pitch = msg.getNoteNumber();
            Mask mask = 0;
            switch (currentMode)
            {
                case Mode::Key:      mask = splitMask (pitch, keySplits, count); break;
                case Mode::Velocity: mask = splitMask (msg.getVelocity(), velocitySplits, count); break;
                case Mode::Channel:  mask = channelMask (channel, count); break;
                case Mode::RoundRobin:
                    // A pitch still held keeps its output, so its one Note
                    // Off releases exactly one voice.
                    mask = (Mask) (channelOwners[(size_t) pitch] & all);
                    if (mask == 0)
                    {
                        mask = (Mask) (1u << roundRobinNext);
                        roundRobinNext = (roundRobinNext + 1) % count;
                    }
                    break;
            }

            channelOwners[(size_t) pitch] |= mask;
            emit (mask, msg, pos);
            continue;
        }

        // isNoteOff() covers a velocity-0 Note On too.
        if (msg.isNoteOff())
        {
            const int pitch = msg.getNoteNumber();
            const Mask owner = (Mask) (channelOwners[(size_t) pitch] & all);
            channelOwners[(size_t) pitch] = 0;
            // Unowned (its Note On predates the node or the last shrink):
            // send it wherever a Note On would have been allowed to go.
            const Mask fallback = currentMode == Mode::Channel ? channelMask (channel, count) : all;
            emit (owner != 0 ? owner : fallback, msg, pos);
            continue;
        }

        if (msg.isAftertouch())
        {
            const Mask owner = (Mask) (channelOwners[(size_t) msg.getNoteNumber()] & all);
            if (owner != 0)
            {
                emit (owner, msg, pos);
                continue;
            }
        }

        // An All Notes Off / All Sound Off releases everything on the
        // channel, so nothing is owned there any more.
        if (msg.isAllNotesOff() || msg.isAllSoundOff())
            channelOwners.fill (0);

        emit (currentMode == Mode::Channel ? channelMask (channel, count) : all, msg, pos);
    }

    outputs->blockSerial.fetch_add (1, std::memory_order_release);
    midi.clear();
}

MidiSplitterOutputProcessor::MidiSplitterOutputProcessor (std::shared_ptr<MidiSplitterOutputs> sharedOutputs, int outputIndex)
    : juce::AudioProcessor (BusesProperties()),
      outputs (std::move (sharedOutputs)),
      index (juce::jlimit (0, MidiSplitterOutputs::maxOutputs - 1, outputIndex))
{
}

void MidiSplitterOutputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();
    midi.clear();

    const auto serial = outputs->blockSerial.load (std::memory_order_acquire);
    if (serial == lastSerial)
        return;   // the splitter did not run this pass (frozen): emit nothing

    lastSerial = serial;
    midi.addEvents (outputs->buffers[(size_t) index], 0, -1, 0);
}

} // namespace loom
