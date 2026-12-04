#include "MathProcessor.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

MathProcessor::MathProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see LfoProcessor.cpp's identical constructor
{
}

void MathProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    for (auto& in : inputs)
        in.prepare (sampleRate, samplesPerBlock);

    scale.prepare (sampleRate, samplesPerBlock);
    offset.prepare (sampleRate, samplesPerBlock);

    heldValue = 0.0f;
    previousTrigger = 0.0f;
}

void MathProcessor::releaseResources() {}

void MathProcessor::setInputCount (int count) noexcept
{
    inputCount.store (juce::jlimit (minInputs, maxInputs, count), std::memory_order_relaxed);
}

float MathProcessor::combine (Op opToApply, const float* in, int count, int stepCount, float& held,
                              float& prevTrigger) noexcept
{
    const auto sumAll = [in, count]
    {
        float s = 0.0f;
        for (int i = 0; i < count; ++i)
            s += in[i];
        return s;
    };

    switch (opToApply)
    {
        case Op::Add:
            return sumAll();

        case Op::Subtract:
        {
            float r = in[0];
            for (int i = 1; i < count; ++i)
                r -= in[i];
            return r;
        }

        case Op::Multiply:
        {
            float r = in[0];
            for (int i = 1; i < count; ++i)
                r *= in[i];
            return r;
        }

        case Op::Min:
        {
            float r = in[0];
            for (int i = 1; i < count; ++i)
                r = juce::jmin (r, in[i]);
            return r;
        }

        case Op::Max:
        {
            float r = in[0];
            for (int i = 1; i < count; ++i)
                r = juce::jmax (r, in[i]);
            return r;
        }

        case Op::Average:
            return sumAll() / (float) count;

        case Op::Difference:
        {
            float lo = in[0], hi = in[0];
            for (int i = 1; i < count; ++i)
            {
                lo = juce::jmin (lo, in[i]);
                hi = juce::jmax (hi, in[i]);
            }
            return hi - lo;
        }

        case Op::Abs:
            return std::abs (sumAll());

        case Op::Invert:
            return -sumAll();

        case Op::Quantize:
        {
            // stepCount evenly spaced levels across [-1, 1], ends included:
            // 2 levels is a sign function, 3 adds the centre.
            const float levels = (float) (juce::jlimit (stepsMin, stepsMax, stepCount) - 1);
            const float x = juce::jlimit (-1.0f, 1.0f, sumAll());
            return std::round ((x + 1.0f) * 0.5f * levels) / levels * 2.0f - 1.0f;
        }

        case Op::SampleAndHold:
        {
            const float trigger = in[1];
            if (prevTrigger <= 0.0f && trigger > 0.0f)
                held = in[0];
            prevTrigger = trigger;
            return held;
        }

        case Op::Compare:
        {
            for (int i = 1; i < count; ++i)
                if (in[0] <= in[i])
                    return 0.0f;
            return 1.0f;
        }
    }

    return 0.0f;
}

void MathProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const int count = inputCount.load (std::memory_order_relaxed);
    const auto currentOp = (Op) juce::jlimit (0, numOps - 1, op.load (std::memory_order_relaxed));
    const int stepCount = steps.load (std::memory_order_relaxed);

    for (auto& in : inputs)
        in.beginBlock();
    scale.beginBlock();
    offset.beginBlock();

    const int toWrite = outputCell != nullptr ? juce::jmin (numSamples, SourceValueBlock::maxSamples) : 0;
    std::array<float, maxInputs> frame {};

    for (int s = 0; s < numSamples; ++s)
    {
        for (int i = 0; i < count; ++i)
            frame[(size_t) i] = inputs[(size_t) i].getNextValue();

        const float raw = combine (currentOp, frame.data(), count, stepCount, heldValue, previousTrigger);
        const float out = juce::jlimit (-1.0f, 1.0f, raw * scale.getNextValue() + offset.getNextValue());

        if (s < toWrite)
            outputCell->samples[(size_t) s] = out;
    }

    // Keep an unused input's smoother/ramp cursor in step with the block so
    // growing it back later doesn't replay a stale ramp.
    for (int i = count; i < maxInputs; ++i)
        inputs[(size_t) i].skip (numSamples);

    if (outputCell != nullptr)
        outputCell->numSamples = toWrite;
}

ModulatableParam* MathProcessor::paramFor (uint32_t paramId) noexcept
{
    if (isInputParamId (paramId))
        return &inputs[(size_t) (paramId - 1)];
    if (paramId == scaleParamId)
        return &scale;
    if (paramId == offsetParamId)
        return &offset;
    return nullptr;
}

void MathProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == opParamId)
    {
        op.store (juce::jlimit (0, numOps - 1, (int) std::round (value)), std::memory_order_relaxed);
        return;
    }

    if (paramId == stepsParamId)
    {
        steps.store (juce::jlimit (stepsMin, stepsMax, (int) std::round (value)), std::memory_order_relaxed);
        return;
    }

    if (paramId == scaleParamId)
    {
        scale.setTargetValue (juce::jlimit (scaleMin, scaleMax, value));
        return;
    }

    if (auto* p = paramFor (paramId))
        p->setTargetValue (juce::jlimit (-1.0f, 1.0f, value));
}

void MathProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (auto* p = paramFor (paramId))
        p->pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void MathProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (auto* p = paramFor (paramId))
        p->setModulationMode (mode);
}

} // namespace loom
