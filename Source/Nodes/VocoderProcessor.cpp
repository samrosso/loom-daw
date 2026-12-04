#include "VocoderProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // Same per-sample one-pole as GateProcessor.cpp: reaches ~0.1% of the
    // starting error after `seconds`.
    float onePoleCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;

        return 1.0f - static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, seconds * sampleRate)));
    }

    // A cascade of two identical 2nd-order bandpasses is 3 dB down where
    // each stage is 1.5 dB down, which is 0.6426 of one stage's bandwidth.
    // Each stage's Q is scaled by this so the pair keeps the bandwidth asked for.
    constexpr float cascadeQScale = 0.6426f;

    constexpr float minQ = 0.3f;
    constexpr float maxQ = 60.0f;
    constexpr float smoothingSeconds = 0.02f;
    constexpr uint32_t noiseSeed = 0x5eed;
}

void VocoderProcessor::SvfCoeffs::set (double sampleRate, float hz, float q) noexcept
{
    const auto g = static_cast<float> (std::tan (juce::MathConstants<double>::pi * hz / sampleRate));
    k = 1.0f / q;
    a1 = 1.0f / (1.0f + g * (g + k));
    a2 = g * a1;
    a3 = g * a2;
}

VocoderProcessor::VocoderProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("Carrier", juce::AudioChannelSet::stereo())
                           .withInput ("Modulator", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

float VocoderProcessor::bandCentreHz (int index, int count, float lowHz, float highHz) noexcept
{
    if (count <= 1)
        return lowHz;

    return lowHz * std::pow (highHz / lowHz, (float) index / (float) (count - 1));
}

void VocoderProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    activeBands = 0;   // forces updateCoefficients on the first block
    resetFilters();
    sawPhase = 0.0;
    noise.setSeed (noiseSeed);

    sibilanceCoeffs.set (sampleRate, juce::jmin (sibilanceCutoffHz, (float) (sampleRate * 0.45)), juce::MathConstants<float>::sqrt2 * 0.5f);

    mixSmoothed.reset (sampleRate, smoothingSeconds);
    sibilanceSmoothed.reset (sampleRate, smoothingSeconds);
    outputGainSmoothed.reset (sampleRate, smoothingSeconds);
    mixSmoothed.setCurrentAndTargetValue (mix.load (std::memory_order_relaxed));
    sibilanceSmoothed.setCurrentAndTargetValue (sibilance.load (std::memory_order_relaxed));
    outputGainSmoothed.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (outputGainDb.load (std::memory_order_relaxed)));

    for (auto& level : bandLevels)
        level.store (0.0f, std::memory_order_relaxed);
    displayBandCount.store (bandCountForIndex (bandsIndex.load (std::memory_order_relaxed)), std::memory_order_relaxed);
}

void VocoderProcessor::releaseResources() {}

void VocoderProcessor::resetFilters() noexcept
{
    for (auto& f : modFilters)
        f.reset();
    for (auto& channel : carFilters)
        for (auto& f : channel)
            f.reset();
    envelopes.fill (0.0f);
    sibilanceFilter[0].reset();
    sibilanceFilter[1].reset();
}

void VocoderProcessor::updateCoefficients() noexcept
{
    const auto count = bandCountForIndex (bandsIndex.load (std::memory_order_relaxed));
    const auto nyquistLimit = (float) (currentSampleRate * 0.45);
    const auto low = juce::jmin (lowFreqHz.load (std::memory_order_relaxed), nyquistLimit * 0.25f);
    const auto high = juce::jlimit (low * 2.0f, nyquistLimit, highFreqHz.load (std::memory_order_relaxed));
    const auto w = width.load (std::memory_order_relaxed);
    const auto formant = formantSemitones.load (std::memory_order_relaxed);

    if (count == activeBands && low == coeffLow && high == coeffHigh && w == coeffWidth && formant == coeffFormant)
        return;

    // A new band count moves every band, so the old filter state and
    // envelopes no longer belong to the band they sit in.
    if (count != activeBands)
        resetFilters();

    activeBands = count;
    coeffLow = low;
    coeffHigh = high;
    coeffWidth = w;
    coeffFormant = formant;

    // Natural bandwidth: the spacing between neighbouring band centres, in octaves.
    const auto spacingOctaves = std::log2 (high / low) / (float) juce::jmax (1, count - 1);
    const auto ratio = std::exp2 (spacingOctaves);
    const auto naturalQ = std::sqrt (ratio) / (ratio - 1.0f);
    const auto q = juce::jlimit (minQ, maxQ, naturalQ * cascadeQScale / juce::jmax (0.05f, w));
    const auto shift = std::exp2 (formant / 12.0f);

    for (int b = 0; b < count; ++b)
    {
        const auto centre = bandCentreHz (b, count, low, high);
        modCoeffs[(size_t) b].set (currentSampleRate, juce::jmin (centre, nyquistLimit), q);
        carCoeffs[(size_t) b].set (currentSampleRate, juce::jlimit (20.0f, nyquistLimit, centre * shift), q);
    }
}

float VocoderProcessor::nextInternalCarrierSample (Carrier which, float phaseIncrement) noexcept
{
    if (which == Carrier::Noise)
        return (noise.nextFloat() * 2.0f - 1.0f) * 0.8f;

    // PolyBLEP saw.
    const auto t = (float) sawPhase;
    const auto dt = phaseIncrement;
    auto value = 2.0f * t - 1.0f;
    if (t < dt)
    {
        const auto x = t / dt;
        value -= x + x - x * x - 1.0f;
    }
    else if (t > 1.0f - dt)
    {
        const auto x = (t - 1.0f) / dt;
        value -= x * x + x + x + 1.0f;
    }

    sawPhase += phaseIncrement;
    if (sawPhase >= 1.0)
        sawPhase -= 1.0;

    return value * 0.5f;
}

void VocoderProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    updateCoefficients();

    const auto source = static_cast<Carrier> (carrier.load (std::memory_order_relaxed));
    const bool frozen = freeze.load (std::memory_order_relaxed);
    const auto attackCoeff = onePoleCoeff (currentSampleRate, attackMs.load (std::memory_order_relaxed) * 0.001f);
    const auto releaseCoeff = onePoleCoeff (currentSampleRate, releaseMs.load (std::memory_order_relaxed) * 0.001f);
    const auto pitchHz = 440.0f * std::exp2 ((pitchNote.load (std::memory_order_relaxed) - 69.0f) / 12.0f);
    const auto phaseIncrement = juce::jlimit (0.0f, 0.5f, (float) (pitchHz / currentSampleRate));
    const auto makeup = wetMakeup * std::sqrt ((float) activeBands / 16.0f);

    mixSmoothed.setTargetValue (mix.load (std::memory_order_relaxed));
    sibilanceSmoothed.setTargetValue (sibilance.load (std::memory_order_relaxed));
    outputGainSmoothed.setTargetValue (juce::Decibels::decibelsToGain (outputGainDb.load (std::memory_order_relaxed)));

    auto carrierBlock = getBusBuffer (buffer, true, 0);
    auto modulatorBlock = getBusBuffer (buffer, true, 1);
    auto outBlock = getBusBuffer (buffer, false, 0);   // aliases the carrier bus's channels

    const auto numSamples = buffer.getNumSamples();
    const auto modChannels = modulatorBlock.getNumChannels();
    const auto carChannels = juce::jmin (2, carrierBlock.getNumChannels());
    const auto outChannels = juce::jmin (2, outBlock.getNumChannels());
    const bool internal = source != Carrier::External;
    const auto modScale = modChannels > 0 ? 1.0f / (float) modChannels : 0.0f;
    const auto bands = activeBands;

    for (int i = 0; i < numSamples; ++i)
    {
        float m = 0.0f;
        for (int ch = 0; ch < modChannels; ++ch)
            m += modulatorBlock.getSample (ch, i);
        m *= modScale;

        // Carrier, one value per output channel. Internal carriers are mono.
        float c[2] = { 0.0f, 0.0f };
        int processChannels;
        if (internal)
        {
            c[0] = nextInternalCarrierSample (source, phaseIncrement);
            processChannels = 1;
        }
        else
        {
            for (int ch = 0; ch < carChannels; ++ch)
                c[ch] = carrierBlock.getSample (ch, i);
            processChannels = carChannels;
        }

        float wet[2] = { 0.0f, 0.0f };
        for (int b = 0; b < bands; ++b)
        {
            const auto bi = (size_t) b;
            const auto level = std::abs (modFilters[bi].process (modCoeffs[bi], m));
            auto& env = envelopes[bi];
            if (! frozen)
                env += (level - env) * (level > env ? attackCoeff : releaseCoeff);

            for (int ch = 0; ch < processChannels; ++ch)
                wet[ch] += carFilters[(size_t) ch][bi].process (carCoeffs[bi], c[ch]) * env;
        }

        const auto sib = sibilanceFilter[1].highpass (sibilanceCoeffs, sibilanceFilter[0].highpass (sibilanceCoeffs, m))
                         * sibilanceSmoothed.getNextValue();
        const auto wetMix = mixSmoothed.getNextValue();
        const auto gain = outputGainSmoothed.getNextValue();

        if (processChannels == 1)
        {
            wet[1] = wet[0];
            c[1] = c[0];
        }

        for (int ch = 0; ch < outChannels; ++ch)
        {
            const auto w = wet[ch] * makeup + sib;
            outBlock.setSample (ch, i, (c[ch] * (1.0f - wetMix) + w * wetMix) * gain);
        }
    }

    // Anything past the stereo pair the bank handles stays silent.
    for (int ch = outChannels; ch < outBlock.getNumChannels(); ++ch)
        outBlock.clear (ch, 0, numSamples);

    for (int b = 0; b < maxBands; ++b)
    {
        float display = 0.0f;
        if (b < bands)
        {
            const auto db = juce::Decibels::gainToDecibels (envelopes[(size_t) b], displayFloorDb);
            display = juce::jlimit (0.0f, 1.0f, (db - displayFloorDb) / -displayFloorDb);
        }
        bandLevels[(size_t) b].store (display, std::memory_order_relaxed);
    }
    displayBandCount.store (bands, std::memory_order_relaxed);
}

int VocoderProcessor::getBandLevels (float* out) const noexcept
{
    for (int b = 0; b < maxBands; ++b)
        out[b] = bandLevels[(size_t) b].load (std::memory_order_relaxed);
    return displayBandCount.load (std::memory_order_relaxed);
}

void VocoderProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case carrierParamId:    carrier.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case pitchParamId:      pitchNote.store (juce::jlimit (24.0f, 84.0f, value)); break;
        case bandsParamId:      bandsIndex.store (juce::jlimit (0, (int) bandCountOptions.size() - 1, (int) std::round (value))); break;
        case lowFreqParamId:    lowFreqHz.store (juce::jlimit (50.0f, 1000.0f, value)); break;
        case highFreqParamId:   highFreqHz.store (juce::jlimit (1000.0f, 16000.0f, value)); break;
        case widthParamId:      width.store (juce::jlimit (0.25f, 2.0f, value)); break;
        case formantParamId:    formantSemitones.store (juce::jlimit (-12.0f, 12.0f, value)); break;
        case attackParamId:     attackMs.store (juce::jlimit (0.1f, 100.0f, value)); break;
        case releaseParamId:    releaseMs.store (juce::jlimit (1.0f, 1000.0f, value)); break;
        case sibilanceParamId:  sibilance.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case freezeParamId:     freeze.store (value >= 0.5f); break;
        case mixParamId:        mix.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case outputGainParamId: outputGainDb.store (juce::jlimit (-24.0f, 24.0f, value)); break;
        default: break;
    }
}

} // namespace loom
