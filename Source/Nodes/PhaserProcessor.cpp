#include "PhaserProcessor.h"
#include "NonFiniteGuard.h"

#include <algorithm>
#include <cmath>

namespace loom
{

PhaserProcessor::PhaserProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

float PhaserProcessor::allpassCoefficient (float hz, double sampleRate) noexcept
{
    const auto t = std::tan (juce::MathConstants<double>::pi * (double) hz / sampleRate);
    return (float) ((t - 1.0) / (t + 1.0));
}

void PhaserProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    for (auto* p : { &depth, &freqHz, &feedback, &stereo, &mix })
        p->prepare (currentSampleRate, samplesPerBlock);

    lfo.prepare (currentSampleRate);
    for (auto& channel : allpassState)
        channel.fill (0.0f);
    feedbackState.fill (0.0f);
    activeStages = -1;
}

void PhaserProcessor::releaseResources() {}

void PhaserProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = juce::jmin (2, buffer.getNumChannels());

    const double increment = lfo.beginBlock (getPlayHead(), numSamples,
                                             syncEnabled.load (std::memory_order_relaxed) != 0,
                                             rateHz.load (std::memory_order_relaxed),
                                             rateBeats.load (std::memory_order_relaxed));
    const int stages = stagesForIndex (juce::jlimit (0, maxStagesIndex, stagesIndex.load (std::memory_order_relaxed)));

    // Stages that sat idle still hold whatever they last ran, possibly
    // long ago. Wake them clean; the stages that kept running keep theirs.
    if (activeStages >= 0 && stages > activeStages)
        for (auto& channel : allpassState)
            std::fill (channel.begin() + activeStages, channel.begin() + stages, 0.0f);
    activeStages = stages;

    for (auto* p : { &depth, &freqHz, &feedback, &stereo, &mix })
        p->beginBlock();

    const float nyquistGuard = (float) (0.45 * currentSampleRate);

    for (int i = 0; i < numSamples; ++i)
    {
        const double phase = lfo.next (increment);
        const float depthNow = juce::jlimit (0.0f, 1.0f, depth.getNextValue());
        const float freqNow = juce::jlimit (minFreqHz, maxFreqHz, freqHz.getNextValue());
        const float fbNow = juce::jlimit (-maxFeedback, maxFeedback, feedback.getNextValue());
        const float stereoNow = juce::jlimit (0.0f, 1.0f, stereo.getNextValue());
        const float mixNow = juce::jlimit (0.0f, 1.0f, mix.getNextValue());

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float sweep = ModFxLfo::sineAt (phase + (ch == 1 ? (double) stereoNow : 0.0));
            const float hz = juce::jlimit (20.0f, nyquistGuard, freqNow * std::exp2 (depthNow * sweepOctaves * sweep));
            const float a = allpassCoefficient (hz, currentSampleRate);

            auto* samples = buffer.getWritePointer (ch);
            const float dry = samples[i];
            auto& state = allpassState[(size_t) ch];

            // Transposed direct form II: y = a*x + s, s = x - a*y.
            float x = dry + fbNow * feedbackState[(size_t) ch];
            for (int s = 0; s < stages; ++s)
            {
                const float y = a * x + state[(size_t) s];
                state[(size_t) s] = x - a * y;
                x = y;
            }

            feedbackState[(size_t) ch] = x;
            samples[i] = dry + mixNow * (x - dry);
        }
    }

    // See NonFiniteGuard.h: the allpass and feedback state hold a NaN.
    if (! bufferIsFinite (buffer))
    {
        for (auto& channel : allpassState)
            channel.fill (0.0f);
        feedbackState.fill (0.0f);
        buffer.clear();
    }
}

ModulatableParam* PhaserProcessor::findSmoothed (uint32_t paramId) noexcept
{
    switch (paramId)
    {
        case depthParamId:    return &depth;
        case freqParamId:     return &freqHz;
        case feedbackParamId: return &feedback;
        case stereoParamId:   return &stereo;
        case mixParamId:      return &mix;
        default:              return nullptr;
    }
}

void PhaserProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncParamId:      syncEnabled.store (value >= 0.5f ? 1 : 0); break;
        case rateHzParamId:    rateHz.store (juce::jlimit (0.01f, 10.0f, value)); break;
        case rateBeatsParamId: rateBeats.store (juce::jlimit ((float) ModFxLfo::minLengthBeats, 64.0f, value)); break;
        case stagesParamId:    stagesIndex.store (juce::jlimit (0, maxStagesIndex, (int) std::round (value))); break;
        case depthParamId:     depth.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case freqParamId:      freqHz.setTargetValue (juce::jlimit (minFreqHz, maxFreqHz, value)); break;
        case feedbackParamId:  feedback.setTargetValue (juce::jlimit (-maxFeedback, maxFeedback, value)); break;
        case stereoParamId:    stereo.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case mixParamId:       mix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

void PhaserProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (auto* p = findSmoothed (paramId))
        p->pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void PhaserProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (auto* p = findSmoothed (paramId))
        p->setModulationMode (mode);
}

} // namespace loom
