#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Live processor for NodeKind::GroupInput / NodeKind::GroupOutput, and also
    NodeKind::Meter — a pure identity pass-through, dumb wire-forwarding with
    zero DSP. For GroupInput/GroupOutput it exists purely so GraphModel::
    wireLiveConnection has a real juce::AudioProcessorGraph node to redirect
    a group-boundary connection onto (see GraphModel.cpp's Group case), the
    same "extra graph node, not a graph-level hook" shape FeedbackDelay's
    tap/capture split and LevelTapProcessor already use for different
    reasons. NodeKind::Meter reuses it for a different reason: its "advanced"
    peak/RMS gauges (ui/src/nodes/MeterNode.tsx) read entirely off the
    LevelTapProcessor already auto-inserted on whichever edge feeds its
    input port, so its own live processor never needs to do anything besides
    forward audio through unchanged.

    Audio: a single discrete bus, input and output channel counts both
    fixed at maxChannels (mirrors MixerProcessor::maxInputs's "always
    max-capacity wide bus, reveal N via the descriptor" trick — adding or
    removing a declared Group Input/Output port never touches this live
    channel layout, only which of the always-present channels the
    descriptor currently exposes). processBlock() is deliberately EMPTY:
    the buffer already contains this block's input on every channel when
    JUCE calls processBlock(); leaving it untouched makes it this node's
    output on the same channel indices, which *is* a pass-through — no
    copy, no DSP, nothing to get wrong.

    MIDI: AudioProcessorGraph models MIDI as a single dedicated pin per
    node regardless of how many named Midi ports a NodeDescriptor declares
    (see GraphModel::wireLiveConnection's own comment) — so MIDI
    pass-through is free too, no extra code needed beyond declaring
    accepts/producesMidi.

    No editor, no params — every Group Input/Output port is user-editable
    metadata (name/kind), not a knob.
*/
class PassthroughProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int maxChannels = 32;   // 16 stereo pairs, matches MixerProcessor::maxInputs

    PassthroughProcessor();

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }

    const juce::String getName() const override { return "Passthrough"; }
    double getTailLengthSeconds() const override { return 0.0; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PassthroughProcessor)
};

} // namespace loom
