#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    2..8 control signals into one, NodeKind::Math.
    `out = clamp (op (inputs) * Scale + Offset, -1, 1)`

    DESIGN NOTE: inputs are params with Control In ports.
    Chains add no latency. New cables get depth 1.

    Input N is param and port id N.
    Compare outputs 1 while In 1 exceeds all.
*/
class MathProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int minInputs = 2;
    static constexpr int maxInputs = 8;

    enum class Op
    {
        Add = 0, Subtract, Multiply, Min, Max, Average, Difference,
        Abs, Invert, Quantize, SampleAndHold, Compare
    };
    static constexpr int numOps = 12;

    static constexpr uint32_t paramIdForInput (int inputIndex) noexcept { return (uint32_t) inputIndex; }
    static constexpr uint32_t portIdForInput (int inputIndex) noexcept { return (uint32_t) inputIndex; }
    static constexpr bool isInputParamId (uint32_t id) noexcept { return id >= 1 && id <= (uint32_t) maxInputs; }

    static constexpr uint32_t outPortId = 100;

    static constexpr uint32_t opParamId = 20;
    static constexpr uint32_t scaleParamId = 21;
    static constexpr uint32_t offsetParamId = 22;
    static constexpr uint32_t stepsParamId = 23;

    static constexpr float scaleMin = -2.0f;
    static constexpr float scaleMax = 2.0f;
    static constexpr int stepsMin = 2;
    static constexpr int stepsMax = 32;

    MathProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return const_cast<MathProcessor*> (this)->paramFor (paramId) != nullptr;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Inputs above it are ignored.
    void setInputCount (int count) noexcept;
    int getInputCount() const noexcept { return inputCount.load (std::memory_order_relaxed); }

    // Router cell, not owned.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // One-sample combine, public for tests.
    static float combine (Op op, const float* inputs, int count, int steps, float& held, float& previousTrigger) noexcept;

    const juce::String getName() const override { return "Math"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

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
    ModulatableParam* paramFor (uint32_t paramId) noexcept;

    std::array<ModulatableParam, maxInputs> inputs {};
    ModulatableParam scale { 1.0f };
    ModulatableParam offset { 0.0f };

    std::atomic<int> op { (int) Op::Add };
    std::atomic<int> steps { 4 };
    std::atomic<int> inputCount { minInputs };

    SourceValueBlock* outputCell = nullptr;

    // Sample & Hold state, audio thread only.
    float heldValue = 0.0f;
    float previousTrigger = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MathProcessor)
};

} // namespace loom
