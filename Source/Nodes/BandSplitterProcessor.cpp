#include "BandSplitterProcessor.h"

#include <cmath>

namespace loom
{

BandSplitterProcessor::BandSplitterProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Low", juce::AudioChannelSet::stereo())
                           .withOutput ("Mid", juce::AudioChannelSet::stereo())
                           .withOutput ("High", juce::AudioChannelSet::stereo()))
{
}

void BandSplitterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    for (int ch = 0; ch < numChannels; ++ch)
    {
        lowMidLowPass[ch].prepare (sampleRate, samplesPerBlock);
        lowMidHighPass[ch].prepare (sampleRate, samplesPerBlock);
        midHighLowPass[ch].prepare (sampleRate, samplesPerBlock);
        midHighHighPass[ch].prepare (sampleRate, samplesPerBlock);
        lowCompLowPass[ch].prepare (sampleRate, samplesPerBlock);
        lowCompHighPass[ch].prepare (sampleRate, samplesPerBlock);
    }

    lowScratch.setSize (numChannels, samplesPerBlock);
    midHighScratch.setSize (numChannels, samplesPerBlock);
    midScratch.setSize (numChannels, samplesPerBlock);
    highScratch.setSize (numChannels, samplesPerBlock);
    lowCompScratch.setSize (numChannels, samplesPerBlock);

    lowGain.prepare (sampleRate, samplesPerBlock);
    midGain.prepare (sampleRate, samplesPerBlock);
    highGain.prepare (sampleRate, samplesPerBlock);
    dbToGainScratch.assign ((size_t) juce::jmax (1, samplesPerBlock), 0.0f);

    // Force the first block to recompute real crossover coefficients.
    appliedLowMidFreqHz = -1.0f;
    appliedMidHighFreqHz = -1.0f;
    appliedSlopeOrder = -1;
}

void BandSplitterProcessor::releaseResources() {}

void BandSplitterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto inBus = getBusBuffer (buffer, true, 0);
    const int numSamples = inBus.getNumSamples();
    const int channels = juce::jmin (numChannels, inBus.getNumChannels());

    const auto lowMidFreqHzValue = lowMidFreqHz.load (std::memory_order_relaxed);
    const auto midHighFreqHzValue = midHighFreqHz.load (std::memory_order_relaxed);
    const auto order = juce::jlimit (1, maxSlopeOrder, (int) std::round (slopeValue.load (std::memory_order_relaxed)));

    if (lowMidFreqHzValue != appliedLowMidFreqHz || midHighFreqHzValue != appliedMidHighFreqHz || order != appliedSlopeOrder)
    {
        // Plain arrays, written into each cascade's own coefficient object:
        // no allocation (see the block-rate coefficients DESIGN NOTE). Mid/
        // High Freq reaches 20 kHz, past Nyquist below 40 kHz rates.
        using IirArrays = juce::dsp::IIR::ArrayCoefficients<float>;
        constexpr float q = 0.7071f;
        const auto nyquistGuard = (float) (currentSampleRate * 0.45);
        const auto lowMidHz = juce::jmin (lowMidFreqHzValue, nyquistGuard);
        const auto midHighHz = juce::jmin (midHighFreqHzValue, nyquistGuard);
        const auto lowMidLp = IirArrays::makeLowPass (currentSampleRate, lowMidHz, q);
        const auto lowMidHp = IirArrays::makeHighPass (currentSampleRate, lowMidHz, q);
        const auto midHighLp = IirArrays::makeLowPass (currentSampleRate, midHighHz, q);
        const auto midHighHp = IirArrays::makeHighPass (currentSampleRate, midHighHz, q);

        for (int ch = 0; ch < numChannels; ++ch)
        {
            lowMidLowPass[ch].setCoefficients (lowMidLp);
            lowMidHighPass[ch].setCoefficients (lowMidHp);
            midHighLowPass[ch].setCoefficients (midHighLp);
            midHighHighPass[ch].setCoefficients (midHighHp);
            lowCompLowPass[ch].setCoefficients (midHighLp);
            lowCompHighPass[ch].setCoefficients (midHighHp);

            // A steeper Slope wakes stages that last ran at some earlier
            // setting. appliedSlopeOrder is -1 after prepare, which already
            // cleared every stage.
            if (appliedSlopeOrder > 0 && order > appliedSlopeOrder)
                for (auto* cascade : { &lowMidLowPass[ch], &lowMidHighPass[ch], &midHighLowPass[ch],
                                       &midHighHighPass[ch], &lowCompLowPass[ch], &lowCompHighPass[ch] })
                    cascade->resetFrom (appliedSlopeOrder);
        }

        appliedLowMidFreqHz = lowMidFreqHzValue;
        appliedMidHighFreqHz = midHighFreqHzValue;
        appliedSlopeOrder = order;
    }

    // Read the input into independent scratch copies BEFORE writing any
    // output below — output bus 0 (Low) aliases these same buffer channels
    // (see this class's own "multi-output buses" DESIGN NOTE).
    for (int ch = 0; ch < channels; ++ch)
    {
        lowScratch.copyFrom (ch, 0, inBus, ch, 0, numSamples);
        midHighScratch.copyFrom (ch, 0, inBus, ch, 0, numSamples);
    }

    for (int ch = 0; ch < channels; ++ch)
    {
        lowMidLowPass[ch].process (lowScratch.getWritePointer (ch), numSamples, order);
        lowMidHighPass[ch].process (midHighScratch.getWritePointer (ch), numSamples, order);
    }

    for (int ch = 0; ch < channels; ++ch)
    {
        midHighLowPass[ch].processFrom (midHighScratch.getReadPointer (ch), midScratch.getWritePointer (ch),
                                        numSamples, order);
        midHighHighPass[ch].processFrom (midHighScratch.getReadPointer (ch), highScratch.getWritePointer (ch),
                                         numSamples, order);

        // Low through the Mid/High crossover's LP + HP sum, the phase shift
        // Mid and High already carry - see the phase compensation DESIGN
        // NOTE.
        auto* low = lowScratch.getWritePointer (ch);
        auto* lowHigh = lowCompScratch.getWritePointer (ch);
        lowCompHighPass[ch].processFrom (low, lowHigh, numSamples, order);
        lowCompLowPass[ch].process (low, numSamples, order);
        juce::FloatVectorOperations::add (low, lowHigh, numSamples);
    }

    lowGain.beginBlock();
    midGain.beginBlock();
    highGain.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        const auto lowGainNow = lowGain.getNextValue();
        const auto midGainNow = midGain.getNextValue();
        const auto highGainNow = highGain.getNextValue();

        for (int ch = 0; ch < channels; ++ch)
        {
            lowScratch.getWritePointer (ch)[i] *= lowGainNow;
            midScratch.getWritePointer (ch)[i] *= midGainNow;
            highScratch.getWritePointer (ch)[i] *= highGainNow;
        }
    }

    auto lowOut = getBusBuffer (buffer, false, 0);
    auto midOut = getBusBuffer (buffer, false, 1);
    auto highOut = getBusBuffer (buffer, false, 2);

    for (int ch = 0; ch < channels; ++ch)
    {
        lowOut.copyFrom (ch, 0, lowScratch, ch, 0, numSamples);
        midOut.copyFrom (ch, 0, midScratch, ch, 0, numSamples);
        highOut.copyFrom (ch, 0, highScratch, ch, 0, numSamples);
    }
}

void BandSplitterProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case lowMidFreqParamId:  lowMidFreqHz.store (juce::jlimit (20.0f, 2000.0f, value)); break;
        case midHighFreqParamId: midHighFreqHz.store (juce::jlimit (200.0f, 20000.0f, value)); break;
        case slopeParamId:       slopeValue.store (juce::jlimit (1.0f, (float) maxSlopeOrder, value)); break;
        case lowGainParamId:     lowGain.setTargetValue (juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, value))); break;
        case midGainParamId:     midGain.setTargetValue (juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, value))); break;
        case highGainParamId:    highGain.setTargetValue (juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, value))); break;
        default: break;
    }
}

void BandSplitterProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    ModulatableParam* target = paramId == lowGainParamId  ? &lowGain
                             : paramId == midGainParamId  ? &midGain
                             : paramId == highGainParamId ? &highGain
                                                          : nullptr;
    if (target == nullptr)
    {
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
        return;
    }

    // The router's ramp is in this param's descriptor dB units; the
    // SmoothedValue behind `target` holds post-decibelsToGain LINEAR gain.
    const int n = juce::jmin (numSamples, (int) dbToGainScratch.size());
    for (int i = 0; i < n; ++i)
        dbToGainScratch[(size_t) i] = juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, values[i]));
    target->pushRamp (dbToGainScratch.data(), n);
}

void BandSplitterProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case lowGainParamId:  lowGain.setModulationMode (mode); break;
        case midGainParamId:  midGain.setModulationMode (mode); break;
        case highGainParamId: highGain.setModulationMode (mode); break;
        default: break;
    }
}

} // namespace loom
