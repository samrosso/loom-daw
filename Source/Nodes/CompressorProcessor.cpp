#include "CompressorProcessor.h"

#include "FastDsp.h"

#include <cmath>

namespace loom
{

namespace
{
    // ~300ms, matching LevelTapProcessor's RMS smoothing.
    constexpr float rmsSmoothingSeconds = 0.3f;

    // One-pole coefficient reaching ~0.1% error after `seconds`.
    float onePoleCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;

        return 1.0f - static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, seconds * sampleRate)));
    }

    // Hard-knee reduction in dB for `levelDb`.
    float staticCurveDb (float levelDb, float thresholdDbIn, float ratioIn) noexcept
    {
        if (levelDb <= thresholdDbIn)
            return 0.0f;

        const auto over = levelDb - thresholdDbIn;
        return over - over / ratioIn;
    }
}

CompressorProcessor::CompressorProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withInput ("Sidechain", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void CompressorProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    makeupGain.prepare (sampleRate, samplesPerBlock);

    smoothedGainDb = 0.0f;
    rmsEnvelope = 0.0f;
    currentGainReductionDb.store (0.0f, std::memory_order_relaxed);
}

void CompressorProcessor::releaseResources() {}

void CompressorProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto thresh = thresholdDb.load (std::memory_order_relaxed);
    const auto ratioValue = ratio.load (std::memory_order_relaxed);
    const auto attackCoeff = onePoleCoeff (currentSampleRate, attackMs.load (std::memory_order_relaxed) * 0.001f);
    const auto releaseCoeff = onePoleCoeff (currentSampleRate, releaseMs.load (std::memory_order_relaxed) * 0.001f);
    const auto mode = static_cast<DetectionMode> (detectionMode.load (std::memory_order_relaxed));
    const auto rmsCoeff = onePoleCoeff (currentSampleRate, rmsSmoothingSeconds);

    auto mainBlock = getBusBuffer (buffer, true, 0);
    const auto numSamples = mainBlock.getNumSamples();
    const auto mainChannels = mainBlock.getNumChannels();

    // Sidechain detects whenever wired, else main input.
    auto sidechainBlock = getBusBuffer (buffer, true, 1);
    const bool hasSidechain = isKeyInputWired() && sidechainBlock.getNumChannels() > 0;
    auto detectorBlock = hasSidechain ? sidechainBlock : mainBlock;
    const auto detectorChannels = detectorBlock.getNumChannels();

    float peakGrDb = 0.0f;
    // Under this the curve is 0 dB. Skips the log.
    const auto skipLevel = juce::Decibels::decibelsToGain (thresh) * 0.98f;

    makeupGain.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        float detectorSample = 0.0f;
        for (int ch = 0; ch < detectorChannels; ++ch)
            detectorSample = juce::jmax (detectorSample, std::abs (detectorBlock.getSample (ch, i)));

        // A non-finite sample would latch NaN into the envelope.
        if (! std::isfinite (detectorSample))
            detectorSample = 0.0f;

        float detectorLevel;
        if (mode == DetectionMode::Rms)
        {
            rmsEnvelope += (detectorSample * detectorSample - rmsEnvelope) * rmsCoeff;
            detectorLevel = std::sqrt (juce::jmax (0.0f, rmsEnvelope));
        }
        else
        {
            detectorLevel = detectorSample;
        }

        const auto targetGrDb = detectorLevel >= skipLevel
                                    ? staticCurveDb (20.0f * std::log10 (detectorLevel), thresh, ratioValue)
                                    : 0.0f;

        // Attack when reducing further, release when recovering.
        const auto coeff = targetGrDb > smoothedGainDb ? attackCoeff : releaseCoeff;
        smoothedGainDb += (targetGrDb - smoothedGainDb) * coeff;
        peakGrDb = juce::jmax (peakGrDb, smoothedGainDb);

        const auto linearGain = fastdsp::fastDbToGain (-smoothedGainDb) * makeupGain.getNextValue();
        for (int ch = 0; ch < mainChannels; ++ch)
            mainBlock.setSample (ch, i, mainBlock.getSample (ch, i) * linearGain);
    }

    currentGainReductionDb.store (juce::jmax (0.0f, peakGrDb), std::memory_order_relaxed);
}

void CompressorProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case thresholdParamId:     thresholdDb.store (juce::jlimit (-60.0f, 0.0f, value)); break;
        case ratioParamId:         ratio.store (juce::jlimit (1.0f, 20.0f, value)); break;
        case attackParamId:        attackMs.store (juce::jlimit (0.1f, 200.0f, value)); break;
        case releaseParamId:       releaseMs.store (juce::jlimit (1.0f, 1000.0f, value)); break;
        case makeupGainParamId:    makeupGain.setTargetDecibels (value, makeupGainRange); break;
        case detectionModeParamId: detectionMode.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        default: break;
    }
}

void CompressorProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == makeupGainParamId)
        makeupGain.pushRampDecibels (values, numSamples, makeupGainRange);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void CompressorProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == makeupGainParamId)
        makeupGain.setModulationMode (mode);
}

} // namespace loom
