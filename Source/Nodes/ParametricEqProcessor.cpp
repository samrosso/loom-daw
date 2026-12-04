#include "ParametricEqProcessor.h"
#include "NonFiniteGuard.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    // Butterworth section Qs, lowest first, for the 24 and 48 dB/oct cut
    // cascades: Q_k = 1 / (2 cos ((2k - 1) pi / 2N)) for order N = 4 and 8.
    // See ParametricEqProcessor.h's cut slopes DESIGN NOTE.
    constexpr double butterworthQ4[] = { 0.54119610, 1.30656296 };
    constexpr double butterworthQ8[] = { 0.50979558, 0.60134489, 0.89997622, 2.56291545 };
    constexpr double butterworthQ2 = 0.70710678;

    ParametricEqProcessor::Section normalised (double b0, double b1, double b2, double a0, double a1, double a2) noexcept
    {
        const double inv = 1.0 / a0;
        return { b0 * inv, b1 * inv, b2 * inv, a1 * inv, a2 * inv };
    }

    bool isGainType (int type) noexcept
    {
        return type == (int) ParametricEqProcessor::BandType::Bell
            || type == (int) ParametricEqProcessor::BandType::LowShelf
            || type == (int) ParametricEqProcessor::BandType::HighShelf;
    }
}

void ParametricEqProcessor::Band::clearState() noexcept
{
    for (auto& section : state)
        for (auto& channel : section)
            channel[0] = channel[1] = 0.0;
}

ParametricEqProcessor::ParametricEqProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    for (int b = 0; b < numBands; ++b)
    {
        const auto& def = bandDefaults[(size_t) b];
        auto& band = bands[(size_t) b];
        band.on.store (def.on ? 1 : 0);
        band.type.store ((int) def.type);
        band.slope.store ((int) def.slope);
        band.freq.setCurrentAndTargetValue (def.freq);
        band.gain.setCurrentAndTargetValue (0.0f);
        band.q.setCurrentAndTargetValue (def.q);
    }
}

int ParametricEqProcessor::designBand (int type, int slope, double freq, double gainDb, double q,
                                       double sampleRate, std::array<Section, maxSections>& out) noexcept
{
    const double f = juce::jlimit (1.0, sampleRate * 0.45, freq);
    const double qq = juce::jmax (0.025, q);
    const double w0 = juce::MathConstants<double>::twoPi * f / sampleRate;
    const double cosW0 = std::cos (w0);
    const double sinW0 = std::sin (w0);

    switch ((BandType) type)
    {
        case BandType::Bell:
        {
            const double A = std::pow (10.0, gainDb / 40.0);
            const double alpha = sinW0 / (2.0 * qq);
            out[0] = normalised (1.0 + alpha * A, -2.0 * cosW0, 1.0 - alpha * A,
                                 1.0 + alpha / A, -2.0 * cosW0, 1.0 - alpha / A);
            return 1;
        }

        case BandType::LowShelf:
        case BandType::HighShelf:
        {
            // juce::dsp::IIR::Coefficients::makeLowShelf/makeHighShelf's own
            // form, which is RBJ with beta = 2 sqrt(A) alpha.
            const double A = std::pow (10.0, gainDb / 40.0);
            const double beta = sinW0 * std::sqrt (A) / qq;
            const double am1 = A - 1.0, ap1 = A + 1.0;
            if ((BandType) type == BandType::LowShelf)
                out[0] = normalised (A * (ap1 - am1 * cosW0 + beta), 2.0 * A * (am1 - ap1 * cosW0), A * (ap1 - am1 * cosW0 - beta),
                                     ap1 + am1 * cosW0 + beta, -2.0 * (am1 + ap1 * cosW0), ap1 + am1 * cosW0 - beta);
            else
                out[0] = normalised (A * (ap1 + am1 * cosW0 + beta), -2.0 * A * (am1 + ap1 * cosW0), A * (ap1 + am1 * cosW0 - beta),
                                     ap1 - am1 * cosW0 + beta, 2.0 * (am1 - ap1 * cosW0), ap1 - am1 * cosW0 - beta);
            return 1;
        }

        case BandType::LowCut:
        case BandType::HighCut:
        {
            const bool lowCut = (BandType) type == BandType::LowCut;
            const int count = slope == (int) Slope::Slope48 ? 4 : slope == (int) Slope::Slope24 ? 2 : 1;
            const double* table = count == 4 ? butterworthQ8 : count == 2 ? butterworthQ4 : nullptr;

            for (int s = 0; s < count; ++s)
            {
                // 12 dB/oct uses the band's own Q directly; a cascade uses
                // Butterworth Qs with the last section scaled by Q/0.7071.
                double sectionQ = table == nullptr ? qq : table[s];
                if (table != nullptr && s == count - 1)
                    sectionQ *= qq / butterworthQ2;

                const double alpha = sinW0 / (2.0 * sectionQ);
                if (lowCut)
                    out[(size_t) s] = normalised ((1.0 + cosW0) * 0.5, -(1.0 + cosW0), (1.0 + cosW0) * 0.5,
                                                  1.0 + alpha, -2.0 * cosW0, 1.0 - alpha);
                else
                    out[(size_t) s] = normalised ((1.0 - cosW0) * 0.5, 1.0 - cosW0, (1.0 - cosW0) * 0.5,
                                                  1.0 + alpha, -2.0 * cosW0, 1.0 - alpha);
            }
            return count;
        }

        case BandType::Notch:
        {
            const double alpha = sinW0 / (2.0 * qq);
            out[0] = normalised (1.0, -2.0 * cosW0, 1.0, 1.0 + alpha, -2.0 * cosW0, 1.0 - alpha);
            return 1;
        }
    }

    out[0] = {};
    return 1;
}

void ParametricEqProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    for (auto& band : bands)
    {
        band.freq.prepare (currentSampleRate, samplesPerBlock);
        band.gain.prepare (currentSampleRate, samplesPerBlock);
        band.q.prepare (currentSampleRate, samplesPerBlock);
        band.clearState();
        band.appliedOn = band.appliedType = band.appliedSlope = -1;   // force a full re-apply on the first block
        band.appliedFreq = -1.0f;
        band.identity = false;
    }
    outputGain.prepare (currentSampleRate, samplesPerBlock);

    autoGainCurve.prepare (currentSampleRate);
    autoGainRamp.reset (currentSampleRate, 0.05);
    autoGainRamp.setCurrentAndTargetValue (1.0f);
    autoGainTargetDb.store (0.0f);
    appliedAutoGain = 0;
    autoGainDirty = true;
    autoGainSnap = true;
    samplesSinceAutoGain = 0;

    spectrumScratch.assign ((size_t) fftSize * 2, 0.0f);
    outputSpectrum.prepare (currentSampleRate);
}

void ParametricEqProcessor::releaseResources() {}

void ParametricEqProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numChannels = juce::jmin (buffer.getNumChannels(), maxChannels);
    const int numSamples = buffer.getNumSamples();

    for (auto& band : bands)
    {
        band.freq.beginBlock();
        band.gain.beginBlock();
        band.q.beginBlock();

        const int on = band.on.load (std::memory_order_relaxed);
        const int type = band.type.load (std::memory_order_relaxed);
        const int slope = band.slope.load (std::memory_order_relaxed);
        if (on != band.appliedOn || type != band.appliedType || slope != band.appliedSlope)
        {
            // Hard switch - see the flat bands DESIGN NOTE.
            band.appliedOn = on;
            band.appliedType = type;
            band.appliedSlope = slope;
            band.appliedFreq = -1.0f;   // force a coefficient recompute below
            band.identity = false;
            band.clearState();
            autoGainDirty = true;
        }
    }
    outputGain.beginBlock();

    const int autoGain = autoGainValue.load (std::memory_order_relaxed);
    if (autoGain != appliedAutoGain)
    {
        appliedAutoGain = autoGain;
        if (autoGain != 0)
        {
            autoGainDirty = true;
            samplesSinceAutoGain = autoGainInterval;   // evaluate in the first chunk
        }
        else
        {
            autoGainTargetDb.store (0.0f, std::memory_order_relaxed);
            autoGainRamp.setTargetValue (1.0f);
        }
    }

    for (int start = 0; start < numSamples; start += coefficientInterval)
    {
        const int len = juce::jmin (coefficientInterval, numSamples - start);

        for (auto& band : bands)
        {
            // One value per chunk; the rest of the chunk is walked so the
            // smoother and any router ramp stay in lockstep with the block.
            const float f = band.freq.getNextValue();
            const float g = band.gain.getNextValue();
            const float q = band.q.getNextValue();
            if (len > 1)
            {
                band.freq.skip (len - 1);
                band.gain.skip (len - 1);
                band.q.skip (len - 1);
            }

            if (band.appliedOn == 0)
                continue;

            if (f != band.appliedFreq || g != band.appliedGain || q != band.appliedQ)
            {
                band.sectionCount = designBand (band.appliedType, band.appliedSlope, f, g, q, currentSampleRate, band.sections);
                const bool flat = isGainType (band.appliedType) && std::abs (g) < 1.0e-3f;
                if (band.identity && ! flat)
                    band.clearState();
                band.identity = flat;
                band.appliedFreq = f;
                band.appliedGain = g;
                band.appliedQ = q;
                autoGainDirty = true;
            }

            if (band.identity)
                continue;

            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* data = buffer.getWritePointer (ch) + start;
                for (int s = 0; s < band.sectionCount; ++s)
                {
                    const auto& c = band.sections[(size_t) s];
                    double z1 = band.state[s][ch][0];
                    double z2 = band.state[s][ch][1];
                    for (int i = 0; i < len; ++i)
                    {
                        // Transposed direct form II.
                        const double x = data[i];
                        const double y = c.b0 * x + z1;
                        z1 = c.b1 * x - c.a1 * y + z2;
                        z2 = c.b2 * x - c.a2 * y;
                        data[i] = (float) y;
                    }
                    band.state[s][ch][0] = z1;
                    band.state[s][ch][1] = z2;
                }
            }
        }

        // Throttled: see the Auto Gain DESIGN NOTE. The first evaluation
        // after prepare or after switching on is never held back.
        samplesSinceAutoGain += len;
        if (appliedAutoGain != 0 && autoGainDirty && (autoGainSnap || samplesSinceAutoGain >= autoGainInterval))
        {
            updateAutoGainTarget();
            autoGainDirty = false;
            samplesSinceAutoGain = 0;
        }

        for (int i = 0; i < len; ++i)
        {
            // Unity Auto Gain multiplies by exactly 1, so the default (off)
            // stays bit-identical.
            const float gainValue = outputGain.getNextValue() * autoGainRamp.getNextValue();
            for (int ch = 0; ch < numChannels; ++ch)
                buffer.getWritePointer (ch)[start + i] *= gainValue;
        }
    }
    autoGainSnap = false;

    // See NonFiniteGuard.h: the biquad state holds a NaN.
    if (! bufferIsFinite (buffer))
    {
        for (auto& band : bands)
            band.clearState();
        buffer.clear();
    }

    outputSpectrum.feedBlock (buffer, spectrumFft, spectrumWindow, spectrumScratch);
}

void ParametricEqProcessor::updateAutoGainTarget() noexcept
{
    autoGainCurve.beginResponse();
    for (const auto& band : bands)
    {
        if (band.appliedOn == 0 || band.identity)
            continue;
        for (int s = 0; s < band.sectionCount; ++s)
        {
            const auto& c = band.sections[(size_t) s];
            autoGainCurve.addBiquad (c.b0, c.b1, c.b2, c.a1, c.a2);
        }
    }

    const float db = autoGainCurve.compensationDb();
    autoGainTargetDb.store (db, std::memory_order_relaxed);
    const float target = juce::Decibels::decibelsToGain (db);
    if (autoGainSnap)
        autoGainRamp.setCurrentAndTargetValue (target);
    else
        autoGainRamp.setTargetValue (target);
}

void ParametricEqProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == outputGainParamId)
    {
        outputGain.setTargetDecibels (value, outputGainRange);
        return;
    }

    if (paramId == autoGainParamId)
    {
        autoGainValue.store (value >= 0.5f ? 1 : 0);
        return;
    }

    if (paramId < firstBandParamId)
        return;

    const auto rel = paramId - firstBandParamId;
    const auto bandIndex = (int) (rel / bandParamStride);
    if (bandIndex >= numBands)
        return;

    auto& band = bands[(size_t) bandIndex];
    switch ((BandField) (rel % bandParamStride))
    {
        case BandField::On:    band.on.store (value >= 0.5f ? 1 : 0); break;
        case BandField::Type:  band.type.store (juce::jlimit (0, numBandTypes - 1, (int) std::round (value))); break;
        case BandField::Freq:  band.freq.setTargetValue (juce::jlimit (minFreq, maxFreq, value)); break;
        case BandField::Gain:  band.gain.setTargetValue (juce::jlimit (minGainDb, maxGainDb, value)); break;
        case BandField::Q:     band.q.setTargetValue (juce::jlimit (minQ, maxQ, value)); break;
        case BandField::Slope: band.slope.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        default: break;
    }
}

void ParametricEqProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (numSamples <= 0)
        return;

    if (paramId == outputGainParamId)
    {
        outputGain.pushRampDecibels (values, numSamples, outputGainRange);
        return;
    }

    if (paramId >= firstBandParamId)
    {
        const auto rel = paramId - firstBandParamId;
        const auto bandIndex = (int) (rel / bandParamStride);
        if (bandIndex < numBands)
        {
            auto& band = bands[(size_t) bandIndex];
            switch ((BandField) (rel % bandParamStride))
            {
                // designBand clamps Freq/Q to a stable range itself.
                case BandField::Freq: band.freq.pushRamp (values, numSamples); return;
                case BandField::Gain: band.gain.pushRamp (values, numSamples); return;
                case BandField::Q:    band.q.pushRamp (values, numSamples); return;
                default: break;
            }
        }
    }

    // On/Type/Slope are stepped: the block-final value is all they need.
    ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void ParametricEqProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == outputGainParamId)
    {
        outputGain.setModulationMode (mode);
        return;
    }

    if (paramId < firstBandParamId)
        return;

    const auto rel = paramId - firstBandParamId;
    const auto bandIndex = (int) (rel / bandParamStride);
    if (bandIndex >= numBands)
        return;

    auto& band = bands[(size_t) bandIndex];
    switch ((BandField) (rel % bandParamStride))
    {
        case BandField::Freq: band.freq.setModulationMode (mode); break;
        case BandField::Gain: band.gain.setModulationMode (mode); break;
        case BandField::Q:    band.q.setModulationMode (mode); break;
        default: break;
    }
}

void ParametricEqProcessor::copySpectrumBands (float* dest) const noexcept { outputSpectrum.copyBands (dest); }

} // namespace loom
