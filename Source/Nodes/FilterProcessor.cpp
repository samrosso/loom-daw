#include "FilterProcessor.h"
#include "NonFiniteGuard.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    // DESIGN NOTE: 20 kHz can exceed Nyquist.
    // The filters then blow up, so clamp to 0.45 * fs.
    float clampToNyquist (float fc, double sampleRate) noexcept
    {
        return juce::jlimit (20.0f, juce::jmax (20.0f, (float) (0.45 * sampleRate)), fc);
    }
}

FilterProcessor::FilterProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void FilterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    cutoff.prepare (sampleRate, samplesPerBlock);
    resonance.prepare (sampleRate, samplesPerBlock);

    for (auto& f : tptStages)
    {
        f.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 2 });
        f.reset();
    }

    // Shared coefficients, overwritten in place:
    // allocation is forbidden in processBlock.
    using IirCoefficients = juce::dsp::IIR::Coefficients<float>;
    using IirArrays = juce::dsp::IIR::ArrayCoefficients<float>;
    IirCoefficients::Ptr firstOrderCoeffs = new IirCoefficients (IirArrays::makeFirstOrderLowPass (sampleRate, 1000.0f));
    IirCoefficients::Ptr shelfPeakCoeffs = new IirCoefficients (IirArrays::makePeakFilter (sampleRate, 1000.0f, 0.7071f, 1.0f));

    for (auto& f : firstOrderFilter)
    {
        f.coefficients = firstOrderCoeffs;
        f.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        f.reset();
    }

    for (auto& f : shelfPeakFilter)
    {
        f.coefficients = shelfPeakCoeffs;
        f.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
        f.reset();
    }

    appliedMode = -1;       // -1 forces apply.
    appliedSlope = -1;      // -1 forces apply.
    appliedCutoff = -1.0f;  // -1 forces apply.

    // Auto Gain: first block snaps to target.
    autoGainCurve.prepare (sampleRate);
    autoGainRamp.reset (sampleRate, 0.05);
    autoGainRamp.setCurrentAndTargetValue (1.0f);
    autoGainTargetDb.store (0.0f);
    autoGainMode = -1;
    autoGainSnap = true;

    // --- spectrum overlay setup ---
    spectrumScratch.assign ((size_t) fftSize * 2, 0.0f);
    inputSpectrum.prepare (sampleRate);
    outputSpectrum.prepare (sampleRate);
}

void FilterProcessor::releaseResources() {}

void FilterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const auto numChannels = buffer.getNumChannels();
    const auto numSamples = buffer.getNumSamples();

    // At most one published ramp per param per block.
    cutoff.beginBlock();
    resonance.beginBlock();

    // Input spectrum first, before any early return.
    inputSpectrum.feedBlock (buffer, spectrumFft, spectrumWindow, spectrumScratch);

    const auto mode = modeValue.load (std::memory_order_relaxed);
    const auto slope = slopeValue.load (std::memory_order_relaxed);
    if (mode != appliedMode || slope != appliedSlope)
    {
        if (! isShelfOrPeakMode (mode))
        {
            const bool isLowOrHighPass = mode == (int) Mode::LowPass || mode == (int) Mode::HighPass;
            const bool wasFirstOrder = useFirstOrderLpHp;
            const int previousTptStages = activeTptStages;

            // BandPass has no first-order tier.
            useFirstOrderLpHp = isLowOrHighPass && slope == (int) Slope::Slope6;
            activeTptStages = useFirstOrderLpHp
                                   ? 0
                               : isLowOrHighPass
                                   ? (slope == (int) Slope::Slope12 ? 1 : 2)
                                   : (slope == (int) Slope::Slope6 ? 1 : slope == (int) Slope::Slope12 ? 2 : 4);

            // Reset idle stages. Running ones keep state.
            if (useFirstOrderLpHp && ! wasFirstOrder)
                for (auto& f : firstOrderFilter)
                    f.reset();
            for (int s = previousTptStages; s < activeTptStages; ++s)
                tptStages[(size_t) s].reset();

            if (activeTptStages > 0)
            {
                const auto tptType = mode == (int) Mode::LowPass  ? juce::dsp::StateVariableTPTFilterType::lowpass
                                    : mode == (int) Mode::HighPass ? juce::dsp::StateVariableTPTFilterType::highpass
                                                                    : juce::dsp::StateVariableTPTFilterType::bandpass;
                for (int s = 0; s < activeTptStages; ++s)
                    tptStages[(size_t) s].setType (tptType);
            }
        }
        else
        {
            // Clear flags, or the old filter keeps running.
            useFirstOrderLpHp = false;
            activeTptStages = 0;
            for (auto& f : shelfPeakFilter)
                f.reset();
        }
        appliedMode = mode;
        appliedSlope = slope;
        appliedCutoff = -1.0f;   // force a coefficient recompute below on a mode/slope switch too
    }

    if (useFirstOrderLpHp)
    {
        // First-order path, block rate. Smoothers still advance.
        cutoff.skip (numSamples);
        resonance.skip (numSamples);
        const auto currentCutoff = clampToNyquist (cutoff.getCurrentValue(), currentSampleRate);

        if (currentCutoff != appliedCutoff)
        {
            // In place: shared object.
            using IirArrays = juce::dsp::IIR::ArrayCoefficients<float>;
            *firstOrderFilter[0].coefficients = mode == (int) Mode::LowPass
                                                    ? IirArrays::makeFirstOrderLowPass (currentSampleRate, currentCutoff)
                                                    : IirArrays::makeFirstOrderHighPass (currentSampleRate, currentCutoff);

            appliedCutoff = currentCutoff;
        }

        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto& f = firstOrderFilter[(size_t) juce::jmin (ch, 1)];
            auto* data = buffer.getWritePointer (ch);
            for (int i = 0; i < numSamples; ++i)
                data[i] = f.processSample (data[i]);
        }
        finishBlock (buffer, mode);
        return;
    }

    if (activeTptStages > 0)
    {
        // TPT path: per-sample coefficients, serial stages.
        // A published ramp overrides the smoother.
        for (int i = 0; i < numSamples; ++i)
        {
            // Ramp sample if present, else the smoother.
            const float cutoffValue = clampToNyquist (cutoff.valueForSample (i), currentSampleRate);
            const float resonanceValue = resonance.valueForSample (i);

            for (int s = 0; s < activeTptStages; ++s)
            {
                tptStages[(size_t) s].setCutoffFrequency (cutoffValue);
                tptStages[(size_t) s].setResonance (resonanceValue);
            }

            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* data = buffer.getWritePointer (ch);
                float x = data[i];
                for (int s = 0; s < activeTptStages; ++s)
                    x = tptStages[(size_t) s].processSample (ch, x);
                data[i] = x;
            }
        }
        finishBlock (buffer, mode);
        return;
    }

    // Shelf/Peak: block-rate IIR. Smoothers still advance.
    cutoff.skip (numSamples);
    resonance.skip (numSamples);
    const auto currentCutoff = clampToNyquist (cutoff.getCurrentValue(), currentSampleRate);
    const auto currentResonance = resonance.getCurrentValue();
    const auto currentGainDb = gainDb.load (std::memory_order_relaxed);

    if (currentCutoff != appliedCutoff || currentResonance != appliedResonance || currentGainDb != appliedGainDb)
    {
        // In place: shared object.
        using IirArrays = juce::dsp::IIR::ArrayCoefficients<float>;
        const auto gainFactor = juce::Decibels::decibelsToGain (currentGainDb);
        *shelfPeakFilter[0].coefficients = mode == (int) Mode::LowShelf
                                               ? IirArrays::makeLowShelf (currentSampleRate, currentCutoff, currentResonance, gainFactor)
                                           : mode == (int) Mode::HighShelf
                                               ? IirArrays::makeHighShelf (currentSampleRate, currentCutoff, currentResonance, gainFactor)
                                               : IirArrays::makePeakFilter (currentSampleRate, currentCutoff, currentResonance, gainFactor);

        appliedCutoff = currentCutoff;
        appliedResonance = currentResonance;
        appliedGainDb = currentGainDb;
    }

    for (int ch = 0; ch < numChannels; ++ch)
    {
        auto& f = shelfPeakFilter[(size_t) juce::jmin (ch, 1)];
        auto* data = buffer.getWritePointer (ch);
        for (int i = 0; i < numSamples; ++i)
            data[i] = f.processSample (data[i]);
    }

    finishBlock (buffer, mode);
}

void FilterProcessor::finishBlock (juce::AudioBuffer<float>& buffer, int mode)
{
    if (autoGainValue.load (std::memory_order_relaxed) != 0)
        updateAutoGainTarget (mode);
    else if (autoGainMode != -1)
    {
        // Switched off: ramp back to unity, re-evaluate when switched on.
        autoGainMode = -1;
        autoGainTargetDb.store (0.0f, std::memory_order_relaxed);
        autoGainRamp.setTargetValue (1.0f);
    }
    autoGainSnap = false;   // only the first block after prepare snaps

    // Unity with no ramp leaves audio bit-identical.
    if (autoGainRamp.isSmoothing())
    {
        const int numChannels = buffer.getNumChannels();
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float g = autoGainRamp.getNextValue();
            for (int ch = 0; ch < numChannels; ++ch)
                buffer.getWritePointer (ch)[i] *= g;
        }
    }
    else if (autoGainRamp.getCurrentValue() != 1.0f)
    {
        buffer.applyGain (autoGainRamp.getCurrentValue());
    }

    // See NonFiniteGuard.h: the TPT and IIR state hold a NaN.
    if (! bufferIsFinite (buffer))
    {
        for (auto& f : tptStages)
            f.reset();
        for (auto& f : firstOrderFilter)
            f.reset();
        for (auto& f : shelfPeakFilter)
            f.reset();
        buffer.clear();
    }

    outputSpectrum.feedBlock (buffer, spectrumFft, spectrumWindow, spectrumScratch);
}

void FilterProcessor::updateAutoGainTarget (int mode)
{
    const int slope = appliedSlope;
    const float fc = clampToNyquist (cutoff.getCurrentValue(), currentSampleRate);
    const float res = resonance.getCurrentValue();
    const float gain = gainDb.load (std::memory_order_relaxed);

    if (mode == autoGainMode && slope == autoGainSlope && fc == autoGainCutoff
        && res == autoGainResonance && gain == autoGainGain)
        return;

    autoGainMode = mode;
    autoGainSlope = slope;
    autoGainCutoff = fc;
    autoGainResonance = res;
    autoGainGain = gain;

    autoGainCurve.beginResponse();

    if (isShelfOrPeakMode (mode))
    {
        // Live coefficients b0, b1, b2, a1, a2. a0 is 1.
        const auto& coeffs = shelfPeakFilter[0].coefficients;
        if (coeffs != nullptr && coeffs->getFilterOrder() == 2)
        {
            const auto* c = coeffs->coefficients.begin();
            autoGainCurve.addBiquad (c[0], c[1], c[2], c[3], c[4]);
        }
    }
    else if (useFirstOrderLpHp)
    {
        // makeFirstOrderLowPass/HighPass's own bilinear form, normalised.
        const double n = std::tan (juce::MathConstants<double>::pi * (double) fc / currentSampleRate);
        const double inv = 1.0 / (n + 1.0);
        if (mode == (int) Mode::LowPass)
            autoGainCurve.addBiquad (n * inv, n * inv, 0.0, (n - 1.0) * inv, 0.0);
        else
            autoGainCurve.addBiquad (inv, -inv, 0.0, (n - 1.0) * inv, 0.0);
    }
    else if (activeTptStages > 0)
    {
        // RBJ equivalent of one TPT stage. BandPass is constant-skirt.
        const double f = juce::jmin ((double) fc, currentSampleRate * 0.49);
        const double w0 = juce::MathConstants<double>::twoPi * f / currentSampleRate;
        const double cw = std::cos (w0);
        const double sw = std::sin (w0);
        const double alpha = sw / (2.0 * juce::jmax (0.05, (double) res));
        const double inv = 1.0 / (1.0 + alpha);
        const double a1 = -2.0 * cw * inv;
        const double a2 = (1.0 - alpha) * inv;

        if (mode == (int) Mode::LowPass)
            autoGainCurve.addBiquad ((1.0 - cw) * 0.5 * inv, (1.0 - cw) * inv, (1.0 - cw) * 0.5 * inv, a1, a2, activeTptStages);
        else if (mode == (int) Mode::HighPass)
            autoGainCurve.addBiquad ((1.0 + cw) * 0.5 * inv, -(1.0 + cw) * inv, (1.0 + cw) * 0.5 * inv, a1, a2, activeTptStages);
        else
            autoGainCurve.addBiquad (sw * 0.5 * inv, 0.0, -sw * 0.5 * inv, a1, a2, activeTptStages);
    }

    const float db = autoGainCurve.compensationDb();
    autoGainTargetDb.store (db, std::memory_order_relaxed);
    const float target = juce::Decibels::decibelsToGain (db);
    if (autoGainSnap)
        autoGainRamp.setCurrentAndTargetValue (target);
    else
        autoGainRamp.setTargetValue (target);
}

void FilterProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case cutoffParamId:    cutoff.setTargetValue (juce::jlimit (20.0f, 20000.0f, value)); break;
        case resonanceParamId: resonance.setTargetValue (juce::jlimit (0.1f, 10.0f, value)); break;
        case modeParamId:      modeValue.store (juce::jlimit (0, 5, (int) std::round (value))); break;
        case gainParamId:      gainDb.store (juce::jlimit (-24.0f, 24.0f, value)); break;
        case slopeParamId:     slopeValue.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case autoGainParamId:  autoGainValue.store (value >= 0.5f ? 1 : 0); break;
        default: break;
    }
}

void FilterProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (numSamples <= 0)
        return;

    if (paramId == cutoffParamId)
        cutoff.pushRamp (values, numSamples);
    else if (paramId == resonanceParamId)
        resonance.pushRamp (values, numSamples);
    else
        // Stepped or block-rate params: the default shim suffices.
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void FilterProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == cutoffParamId)
        cutoff.setModulationMode (mode);
    else if (paramId == resonanceParamId)
        resonance.setModulationMode (mode);
}

void FilterProcessor::copyInputSpectrumBands (float* dest) const noexcept  { inputSpectrum.copyBands (dest); }
void FilterProcessor::copyOutputSpectrumBands (float* dest) const noexcept { outputSpectrum.copyBands (dest); }

} // namespace loom
