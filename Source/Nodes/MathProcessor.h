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
    Combines 2..8 Control-rate signals into one, backing NodeKind::Math.
    out = clamp (op (In 1..In N) * Scale + Offset, -1, 1), per sample.

    DESIGN NOTE, inputs are params, not a new signal path: every input is an
    ordinary continuous param ("In N", bipolar [-1, 1]) whose Control In
    port is minted up front (ParamDescriptor::mappedControlPort set at
    construction) rather than by the "mod" toggle. A cable into it is
    therefore a normal ModulationRouter route: its depth knob, unipolar
    toggle and several-cables-sum behaviour all come for free, and with
    nothing wired the knob itself is a constant. Reading upstream
    SourceValueBlocks directly was the alternative, but Control edges are not
    AudioProcessorGraph connections, so nothing orders this node's
    processBlock after its sources'. Through the router the chain stays
    consistent: delivery after block N hands this node a one-block-ahead
    extrapolation for block N+1, it computes block N+1 from it, and delivery
    extrapolates its own output into the next target the same way, so a
    chain adds no latency beyond what one source to target hop already has.
    GraphModel::connect starts a cable into an In port at depth 1 (it would
    otherwise be inert at the usual 0), and GraphModel::setControlTarget
    refuses to remove one of these ports.

    Input N is param id N and Control In port id N, 1-based and dense:
    GraphModel::addMathInput/removeMathInput only ever add or drop the
    highest one, so nothing renumbers and no wire is re-pointed. The output
    port sits at outPortId, far above the input range, and a "mod" port the
    user adds on Scale/Offset is minted above that (setControlTarget's
    max-port-id + 1).

    Ops reduce across every live input unless noted:
      Add, Multiply, Min, Max, Average      over all inputs
      Subtract      In 1 minus every other input
      Difference    max minus min (|In 1 - In 2| for two inputs)
      Abs, Invert, Quantize                 applied to the sum of all inputs
      Sample & Hold holds In 1 each time In 2 rises through 0; In 3+ unused
      Compare       1 while In 1 is above every other input, else 0
    The output port declares the usual bipolar [-1, 1] (controlSourceRange's
    default); Compare's 0/1 gate is a subset of it.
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
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. How many In params are live (clamped to
    // [minInputs, maxInputs]); inputs above it are ignored by every op.
    void setInputCount (int count) noexcept;
    int getInputCount() const noexcept { return inputCount.load (std::memory_order_relaxed); }

    // Never owned: a router cell, same lifetime contract as LfoProcessor's.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // The one-sample combine step, public so tests can pin each op without
    // a router. `held`/`previousTrigger` carry Sample & Hold's state.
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
