#include "ChorusProcessor.h"
#include "NonFiniteGuard.h"

#include <cmath>

namespace loom
{

std::vector<ParamDescriptor> ChorusProcessor::makeParams()
{
    return {
        { rateParamId, "Rate", 1.0f, { minRateHz, maxRateHz }, true },
        { depthParamId, "Depth", 0.25f, { 0.0f, 1.0f }, true },
        { feedbackParamId, "Feedback", 0.0f, { -maxFeedback, maxFeedback }, true },
        { mixParamId, "Mix", 0.5f, { 0.0f, 1.0f }, true },
        { syncParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true },
        { rateBeatsParamId, "Rate", 4.0f, { (float) ModFxLfo::minLengthBeats, maxRateBeats }, true, std::nullopt, false },
        { delayParamId, "Delay", 7.0f, { minDelayMs, maxDelayMs }, true },
        { stereoParamId, "Stereo", 0.25f, { 0.0f, 1.0f }, true },
    };
}

float ChorusProcessor::legacyParamValue (uint32_t id, float freshDefault) noexcept
{
    // juce::dsp::Chorus ran one LFO for both channels.
    return id == stereoParamId ? 0.0f : freshDefault;
}

ChorusProcessor::ChorusProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void ChorusProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    for (auto* p : { &depth, &delayMs, &feedback, &stereo, &mix })
        p->prepare (currentSampleRate, samplesPerBlock);

    lfo.prepare (currentSampleRate);
    line.prepare ((int) std::ceil ((maxDelayMs + sweepMs) * 0.001 * currentSampleRate));
}

void ChorusProcessor::releaseResources() {}

void ChorusProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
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
        const float centreMs = juce::jlimit (minDelayMs, maxDelayMs, delayMs.getNextValue());
        const float fbNow = juce::jlimit (-maxFeedback, maxFeedback, feedback.getNextValue());
        const float stereoNow = juce::jlimit (0.0f, 1.0f, stereo.getNextValue());
        const float mixNow = juce::jlimit (0.0f, 1.0f, mix.getNextValue());

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float sweep = ModFxLfo::sineAt (phase + (ch == 1 ? (double) stereoNow : 0.0));
            const float ms = juce::jmax (minDelayMs, centreMs + depthNow * sweepMs * sweep);
            const float d = juce::jlimit (ModFxDelayLine::minDelaySamples, maxDelaySamples, ms * samplesPerMs);

            auto* samples = buffer.getWritePointer (ch);
            const float dry = samples[i];
            const float wet = line.read (ch, d);

            // JUCE's sign, kept for compatibility.
            line.write (ch, dry - fbNow * wet);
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

ModulatableParam* ChorusProcessor::findSmoothed (uint32_t paramId) noexcept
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

void ChorusProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rateParamId:      rateHz.store (juce::jlimit (minRateHz, maxRateHz, value)); break;
        case syncParamId:      syncEnabled.store (value >= 0.5f ? 1 : 0); break;
        case rateBeatsParamId: rateBeats.store (juce::jlimit ((float) ModFxLfo::minLengthBeats, maxRateBeats, value)); break;
        case depthParamId:     depth.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case delayParamId:     delayMs.setTargetValue (juce::jlimit (minDelayMs, maxDelayMs, value)); break;
        case feedbackParamId:  feedback.setTargetValue (juce::jlimit (-maxFeedback, maxFeedback, value)); break;
        case stereoParamId:    stereo.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case mixParamId:       mix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

void ChorusProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (auto* p = findSmoothed (paramId))
        p->pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void ChorusProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (auto* p = findSmoothed (paramId))
        p->setModulationMode (mode);
}

} // namespace loom
