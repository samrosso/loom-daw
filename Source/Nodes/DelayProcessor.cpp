#include "DelayProcessor.h"
#include "NonFiniteGuard.h"

#include <cmath>

namespace
{
// Copy of LfoProcessor.cpp's table.
constexpr float beatsPerDivision[10] =
{
    0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f
    // 1/32   1/16   1/8  1/4  1/2  1/1  2/1  4/1   8/1    16/1
};

constexpr float noteModMultiplier[3] = { 1.0f, 1.5f, 2.0f / 3.0f };   // Straight, Dotted, Triplet

// Ramped delay changes give a Repitch glide.
constexpr double delayTimeRampSeconds = 0.05;
}

namespace loom
{

DelayProcessor::DelayProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void DelayProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    // Headroom against rounding at the range top.
    const auto maxSamples = (int) std::ceil ((maxDelayMs + 10.0f) * 0.001f * (float) sampleRate);

    for (auto& line : delayLine)
    {
        // One channel per instance, see header.
        line.setMaximumDelayInSamples (maxSamples);
        line.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        line.reset();
    }

    // Shared coefficients, overwritten in place:
    // allocation is forbidden in processBlock.
    juce::dsp::IIR::Coefficients<float>::Ptr coeffs = new juce::dsp::IIR::Coefficients<float> (
        juce::dsp::IIR::ArrayCoefficients<float>::makeBandPass (sampleRate, (float) juce::jmin (2000.0, sampleRate * 0.45), 1.0f));
    for (auto& f : feedbackFilter)
    {
        f.coefficients = coeffs;
        f.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        f.reset();
    }

    appliedFilterFreqHz = -1.0f;   // force an apply on the first block
    appliedFilterWidth = -1.0f;
    filterWasOn = false;

    for (auto& s : delayTimeSamples)
        s.reset (sampleRate, delayTimeRampSeconds);

    // Seed targets so block one doesn't glide.
    pushParameters();
    delayTimeSamples[0].setCurrentAndTargetValue (delayTimeSamples[0].getTargetValue());
    delayTimeSamples[1].setCurrentAndTargetValue (delayTimeSamples[1].getTargetValue());
}

void DelayProcessor::releaseResources() {}

float DelayProcessor::resolveDelayMs (bool synced, float freeMs, int division, int noteMod, float offsetMs, double bpm) noexcept
{
    float baseMs;
    if (synced)
    {
        const auto div = juce::jlimit (0, 9, division);
        const auto mod = juce::jlimit (0, 2, noteMod);
        const auto beats = beatsPerDivision[(size_t) div] * noteModMultiplier[(size_t) mod];
        baseMs = (float) (beats * (60000.0 / juce::jmax (1.0, bpm)));
    }
    else
    {
        baseMs = freeMs;
    }

    return juce::jlimit (1.0f, maxDelayMs, baseMs + offsetMs);
}

void DelayProcessor::pushParameters()
{
    // No host position: 120 BPM.
    double bpm = 120.0;
    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;
    }

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;
    const bool linked = linkEnabled.load (std::memory_order_relaxed) != 0;

    const auto leftMs = resolveDelayMs (synced, leftTimeMs.load (std::memory_order_relaxed),
                                         leftDivision.load (std::memory_order_relaxed),
                                         leftNoteMod.load (std::memory_order_relaxed),
                                         leftOffsetMs.load (std::memory_order_relaxed), bpm);

    // Link: Right copies Left's time.
    const auto rightMs = linked ? leftMs
                                 : resolveDelayMs (synced, rightTimeMs.load (std::memory_order_relaxed),
                                                    rightDivision.load (std::memory_order_relaxed),
                                                    rightNoteMod.load (std::memory_order_relaxed),
                                                    rightOffsetMs.load (std::memory_order_relaxed), bpm);

    delayTimeSamples[0].setTargetValue ((float) (leftMs * 0.001 * currentSampleRate));
    delayTimeSamples[1].setTargetValue ((float) (rightMs * 0.001 * currentSampleRate));

    const auto freq = filterFreqHz.load (std::memory_order_relaxed);
    const auto width = filterWidth.load (std::memory_order_relaxed);
    if (freq != appliedFilterFreqHz || width != appliedFilterWidth)
    {
        // In place, no allocation. Clamp below Nyquist.
        const auto safeFreq = juce::jmin (freq, (float) (currentSampleRate * 0.45));
        *feedbackFilter[0].coefficients = juce::dsp::IIR::ArrayCoefficients<float>::makeBandPass (currentSampleRate, safeFreq, width);

        appliedFilterFreqHz = freq;
        appliedFilterWidth = width;
    }
}

void DelayProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    pushParameters();

    // Always stereo.
    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);
    const auto numSamples = buffer.getNumSamples();

    const auto fb = juce::jlimit (0.0f, 0.95f, feedback.load (std::memory_order_relaxed) * 0.01f);
    const bool pingPong = pingPongEnabled.load (std::memory_order_relaxed) != 0;
    const bool filterOn = filterOnEnabled.load (std::memory_order_relaxed) != 0;
    const bool frozen = freezeEnabled.load (std::memory_order_relaxed) != 0;
    const auto wet = juce::jlimit (0.0f, 1.0f, dryWet.load (std::memory_order_relaxed));

    // Reset stale filter state on enable.
    if (filterOn && ! filterWasOn)
        for (auto& f : feedbackFilter)
            f.reset();
    filterWasOn = filterOn;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto dryL = left[i];
        const auto dryR = right[i];

        // Ramped read position.
        delayLine[0].setDelay (delayTimeSamples[0].getNextValue());
        delayLine[1].setDelay (delayTimeSamples[1].getNextValue());

        const auto readL = delayLine[0].popSample (0);
        const auto readR = delayLine[1].popSample (0);

        const auto fbSigL = filterOn ? feedbackFilter[0].processSample (readL) : readL;
        const auto fbSigR = filterOn ? feedbackFilter[1].processSample (readR) : readR;

        float writeL, writeR;
        if (frozen)
        {
            // Freeze: each channel loops itself, no input.
            writeL = fbSigL;
            writeR = fbSigR;
        }
        else if (pingPong)
        {
            // Ping-pong: input enters Left, feedback crosses.
            const auto monoIn = 0.5f * (dryL + dryR);
            writeL = monoIn + fb * fbSigR;
            writeR = fb * fbSigL;
        }
        else
        {
            writeL = dryL + fb * fbSigL;
            writeR = dryR + fb * fbSigR;
        }

        delayLine[0].pushSample (0, writeL);
        delayLine[1].pushSample (0, writeR);

        left[i]  = dryL * (1.0f - wet) + readL * wet;
        right[i] = dryR * (1.0f - wet) + readR * wet;
    }

    // Else feedback lines circulate NaN forever.
    if (! bufferIsFinite (buffer))
    {
        for (auto& line : delayLine)
            line.reset();
        for (auto& f : feedbackFilter)
            f.reset();
        buffer.clear();
    }
}

void DelayProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case syncParamId:          syncEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case linkParamId:          linkEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case leftTimeMsParamId:    leftTimeMs.store (juce::jlimit (1.0f, maxDelayMs, value)); break;
        case leftDivisionParamId:  leftDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case leftNoteModParamId:   leftNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case leftOffsetParamId:    leftOffsetMs.store (juce::jlimit (-50.0f, 50.0f, value)); break;
        case rightTimeMsParamId:   rightTimeMs.store (juce::jlimit (1.0f, maxDelayMs, value)); break;
        case rightDivisionParamId: rightDivision.store (juce::jlimit (0, 9, (int) std::round (value))); break;
        case rightNoteModParamId:  rightNoteMod.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case rightOffsetParamId:   rightOffsetMs.store (juce::jlimit (-50.0f, 50.0f, value)); break;
        case feedbackParamId:      feedback.store (juce::jlimit (0.0f, 95.0f, value)); break;
        case pingPongParamId:      pingPongEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case filterOnParamId:      filterOnEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case filterFreqParamId:    filterFreqHz.store (juce::jlimit (20.0f, 20000.0f, value)); break;
        case filterWidthParamId:   filterWidth.store (juce::jlimit (0.1f, 10.0f, value)); break;
        case freezeParamId:        freezeEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case dryWetParamId:        dryWet.store (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

} // namespace loom
