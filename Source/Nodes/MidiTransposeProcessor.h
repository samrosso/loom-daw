#pragma once

#include "MidiNoteActivity.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    Semitone shift, NodeKind::MidiTranspose.

    DESIGN NOTE: Note Off reuses Note On's mapping.
    DESIGN NOTE: outputs are ref-counted per channel.
*/
class MidiTransposeProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t semitonesParamId = 1;

    // Must match the descriptor's range.
    static constexpr int minSemitones = -48;
    static constexpr int maxSemitones = 48;

    MidiTransposeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. Note Ons since the last call.
    [[nodiscard]] MidiNoteActivityState readNoteActivity() noexcept { return noteActivity.read(); }

    const juce::String getName() const override { return "MIDI Transpose"; }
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
    static constexpr int numChannels = 16;

    void resetChannel (int channelIndex) noexcept;
    void acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);
    void releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);

    std::atomic<int> semitones { 0 };

    // Audio only. [channel][incoming] gives outgoing, or -1.
    std::array<std::array<int, 128>, numChannels> activeOutputPitch;

    // Audio only. Held inputs per output pitch.
    std::array<std::array<uint8_t, 128>, numChannels> outputRefCount;

    // Sized once; copied, never swapped.
    juce::MidiBuffer scratchOutput;

    MidiNoteActivityRing noteActivity;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiTransposeProcessor)
};

} // namespace loom
