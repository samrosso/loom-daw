#pragma once

#include "MidiNoteActivity.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

/**
    MIDI-in, MIDI-out: reshapes every incoming Note On's velocity before
    passing it through, backing NodeKind::MidiVelocity. The velocity
    counterpart of MidiTransposeProcessor, same single-processor MIDI-effect
    shape. Rendered by ui/src/nodes/MidiVelocityNode.tsx, which draws this
    mapping as a transfer curve computed from the params.

    Per Note On, in 0..127 MIDI units:
        out = clamp (round (in * Scale + Offset), lo, hi)
    where lo/hi are Min/Max, swapped if the user crossed them. The result
    is then pinned to [1, 127]: a Note On never leaves with velocity 0,
    which MIDI reads as a Note Off and would orphan the real Note Off.

    Only Note On velocity is touched. Note Off (and a velocity-0 Note On,
    which is a Note Off), CC, pitch bend and every other message pass
    through unmodified. No per-note state is needed: unlike Transpose, a
    live param change mid-note cannot strand a Note Off, since the pitch
    never changes.
*/
class MidiVelocityProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t scaleParamId = 1;
    static constexpr uint32_t offsetParamId = 2;
    static constexpr uint32_t minParamId = 3;
    static constexpr uint32_t maxParamId = 4;

    // Declared ranges. MidiVelocityTraits.cpp builds the descriptor from
    // these, so they stay in step.
    static constexpr float maxScale = 2.0f;
    static constexpr int maxOffset = 127;
    static constexpr int minVelocity = 1;
    static constexpr int maxVelocity = 127;

    MidiVelocityProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // The velocity a Note On of `incoming` (0..127) leaves with under the
    // current params. Pure, exposed for tests.
    [[nodiscard]] int mapVelocity (int incoming) const noexcept;

    // Message thread only: the Note Ons since the previous call, each with
    // the velocity it left with, for the node's curve (MidiNoteActivity.h).
    [[nodiscard]] MidiNoteActivityState readNoteActivity() noexcept { return noteActivity.read(); }

    const juce::String getName() const override { return "MIDI Velocity"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    std::atomic<float> scale { 1.0f };
    std::atomic<int> offset { 0 };
    std::atomic<int> minOut { minVelocity };
    std::atomic<int> maxOut { maxVelocity };

    // Audio-thread only, sized once in prepareToPlay and copied into `midi`
    // with addEvents(), never swapped. Same reasoning as
    // MidiTransposeProcessor::scratchOutput.
    juce::MidiBuffer scratchOutput;

    MidiNoteActivityRing noteActivity;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiVelocityProcessor)
};

} // namespace loom
