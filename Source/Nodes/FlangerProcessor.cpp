#include "FlangerProcessor.h"
#include "NonFiniteGuard.h"

#include <cmath>

namespace loom
{

FlangerProcessor::FlangerProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void FlangerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    for (auto* p : { &depth, &delayMs, &feedback, &stereo, &mix })
        p->prepare (currentSampleRate, samplesPerBlock);

    lfo.prepare (currentSampleRate);

    line.prepare ((int) std::ceil ((maxDelayMs + sweepMs) * 0.001 * currentSampleRate));
}

void FlangerProcessor::releaseResources() {}

void FlangerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = juce::jmin (2, buffer.getNumChannels());
    if (! line.isPrepared())
        return;   // not prepared: pass the input through untouched

    const double increment = lfo.beginBlock (getPlayHead(), numSamples,
                                             syncEnabled.load (std::memory_order_relaxed) != 0,
                                             rateHz.load (std::memory_order_relaxed),
                                             rateBeats.load (std::memory_order_relaxed));

    for (auto* p : { &depth, &delayMs, &feedback, &stereo, &mix })
        p->beginBlock();

    const float samplesPerMs = (float) (0.001 * currentSampleRate);
    const float maxDelaySamples = line.maxDelaySamples();

    for (int i = 0; i < numSamples; ++i)
    {
        const double phase = lfo.next (increment);
        const float depthNow = juce::jlimit (0.0f, 1.0f, depth.getNextValue());
        const float baseMs = juce::jlimit (minDelayMs, maxDelayMs, delayMs.getNextValue());
        const float fbNow = juce::jlimit (-maxFeedback, maxFeedback, feedback.getNextValue());
        const float stereoNow = juce::jlimit (0.0f, 1.0f, stereo.getNextValue());
        const float mixNow = juce::jlimit (0.0f, 1.0f, mix.getNextValue());

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float sweep = ModFxLfo::sineAt (phase + (ch == 1 ? (double) stereoNow : 0.0));
            const float ms = baseMs + depthNow * sweepMs * 0.5f * (1.0f + sweep);
            const float d = juce::jlimit (minDelaySamples, maxDelaySamples, ms * samplesPerMs);

            auto* samples = buffer.getWritePointer (ch);
            const float dry = samples[i];
            const float wet = line.read (ch, d);

            line.write (ch, dry + fbNow * wet);
            samples[i] = dry + mixNow * (wet - dry);
        }

        line.advance();
    }

    if (! bufferIsFinite (buffer))
    {
        line.clear();
        buffer.clear();
    }
}

ModulatableParam* FlangerProcessor::findSmoothed (uint32_t paramId) noexcept
{
    switch (paramId)
    {
        case depthParamId:    return &depth;
        case delayParamId:    return &delayMs;
        case feedbackParamId: return &feedback;
        case stereoParamId:   return &stereo;
        case mixParamId:      return &mix;
        default:              return nullptr;
    }
}

void FlangerProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncParamId:      syncEnabled.store (value >= 0.5f ? 1 : 0); break;
        case rateHzParamId:    rateHz.store (juce::jlimit (minModRateHz, 10.0f, value)); break;
        case rateBeatsParamId: rateBeats.store (juce::jlimit ((float) ModFxLfo::minLengthBeats, maxModLengthBeats, value)); break;
        case depthParamId:     depth.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case delayParamId:     delayMs.setTargetValue (juce::jlimit (minDelayMs, maxDelayMs, value)); break;
        case feedbackParamId:  feedback.setTargetValue (juce::jlimit (-maxFeedback, maxFeedback, value)); break;
        case stereoParamId:    stereo.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case mixParamId:       mix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

void FlangerProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (auto* p = findSmoothed (paramId))
        p->pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void FlangerProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (auto* p = findSmoothed (paramId))
        p->setModulationMode (mode);
}

} // namespace loom
