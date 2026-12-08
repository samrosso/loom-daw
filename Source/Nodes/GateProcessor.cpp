#include "GateProcessor.h"

#include "FastDsp.h"

#include <cmath>

namespace loom
{

namespace
{
    // Same one-pole as CompressorProcessor.cpp.
    float onePoleCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;

        return 1.0f - static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, seconds * sampleRate)));
    }
}

GateProcessor::GateProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withInput ("Sidechain", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void GateProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    detectorEnvelope = 0.0f;
    gain = 1.0f;
    open = false;
    holdRemaining = 0;
    currentGainReductionDb.store (0.0f, std::memory_order_relaxed);
}

void GateProcessor::releaseResources() {}

void GateProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto thresh = thresholdDb.load (std::memory_order_relaxed);
    const auto range = rangeDb.load (std::memory_order_relaxed);
    const auto ratioValue = ratio.load (std::memory_order_relaxed);
    const auto closeThresh = thresh - hysteresisDb.load (std::memory_order_relaxed);
    const auto currentMode = static_cast<Mode> (mode.load (std::memory_order_relaxed));
    const auto attackCoeff = onePoleCoeff (currentSampleRate, attackMs.load (std::memory_order_relaxed) * 0.001f);
    const auto releaseCoeff = onePoleCoeff (currentSampleRate, releaseMs.load (std::memory_order_relaxed) * 0.001f);
    const auto detectorCoeff = onePoleCoeff (currentSampleRate, detectorReleaseSeconds);
    const auto holdSamples = (int) std::lround (holdMs.load (std::memory_order_relaxed) * 0.001 * currentSampleRate);
    const auto floorGain = juce::Decibels::decibelsToGain (-range, -200.0f);

    auto mainBlock = getBusBuffer (buffer, true, 0);
    const auto numSamples = mainBlock.getNumSamples();
    const auto mainChannels = mainBlock.getNumChannels();

    // A wired Sidechain detects, even silent.
    auto sidechainBlock = getBusBuffer (buffer, true, 1);
    const bool hasSidechain = isKeyInputWired() && sidechainBlock.getNumChannels() > 0;
    auto detectorBlock = hasSidechain ? sidechainBlock : mainBlock;
    const auto detectorChannels = detectorBlock.getNumChannels();

    float minGain = 1.0f;

    // Under this, decisions match -200 dB. Skips the log.
    const auto skipDb = currentMode == Mode::Gate ? closeThresh
                        : ratioValue > 1.0001f   ? thresh - range / (ratioValue - 1.0f)
                                                 : thresh;
    const auto skipLevel = juce::jmax (1.0e-10f, juce::Decibels::decibelsToGain (skipDb, -300.0f) * 0.98f);

    for (int i = 0; i < numSamples; ++i)
    {
        float detectorSample = 0.0f;
        for (int ch = 0; ch < detectorChannels; ++ch)
            detectorSample = juce::jmax (detectorSample, std::abs (detectorBlock.getSample (ch, i)));

        // Else an Inf latches NaN and closes the gate.
        if (! std::isfinite (detectorSample))
            detectorSample = 0.0f;

        if (detectorSample > detectorEnvelope)
            detectorEnvelope = detectorSample;
        else
            detectorEnvelope += (detectorSample - detectorEnvelope) * detectorCoeff;

        const auto levelDb = detectorEnvelope >= skipLevel
                                 ? juce::Decibels::gainToDecibels (detectorEnvelope, -200.0f)
                                 : -200.0f;

        float target;
        if (currentMode == Mode::Gate)
        {
            if (open)
            {
                if (levelDb >= closeThresh)
                    holdRemaining = holdSamples;
                else if (holdRemaining > 0)
                    --holdRemaining;
                else
                    open = false;
            }
            else if (levelDb >= thresh)
            {
                open = true;
                holdRemaining = holdSamples;
            }

            target = open ? 1.0f : floorGain;
        }
        else
        {
            float reductionDb = 0.0f;
            if (levelDb >= thresh)
                holdRemaining = holdSamples;
            else if (holdRemaining > 0)
                --holdRemaining;
            else
                reductionDb = juce::jmin (range, (thresh - levelDb) * (ratioValue - 1.0f));

            // Track state so Gate mode resumes sensibly.
            open = reductionDb <= 0.0f;
            target = reductionDb > 0.0f ? fastdsp::fastDbToGain (-reductionDb) : 1.0f;
        }

        gain += (target - gain) * (target > gain ? attackCoeff : releaseCoeff);
        minGain = juce::jmin (minGain, gain);

        for (int ch = 0; ch < mainChannels; ++ch)
            mainBlock.setSample (ch, i, mainBlock.getSample (ch, i) * gain);
    }

    currentGainReductionDb.store (minGain < 1.0f ? juce::jmin (range, -juce::Decibels::gainToDecibels (minGain, -200.0f)) : 0.0f,
                                  std::memory_order_relaxed);
}

void GateProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case thresholdParamId:  thresholdDb.store (juce::jlimit (-80.0f, 0.0f, value)); break;
        case rangeParamId:      rangeDb.store (juce::jlimit (0.0f, 80.0f, value)); break;
        case ratioParamId:      ratio.store (juce::jlimit (1.0f, 20.0f, value)); break;
        case attackParamId:     attackMs.store (juce::jlimit (0.1f, 100.0f, value)); break;
        case holdParamId:       holdMs.store (juce::jlimit (0.0f, 500.0f, value)); break;
        case releaseParamId:    releaseMs.store (juce::jlimit (1.0f, 2000.0f, value)); break;
        case hysteresisParamId: hysteresisDb.store (juce::jlimit (0.0f, 12.0f, value)); break;
        case modeParamId:       mode.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        default: break;
    }
}

} // namespace loom
