#include "OscillatorProcessor.h"

#include "CurveLfoProcessor.h"   // evaluateCurve() + CurveLfoProcessor::maxPoints, reused for the Custom waveform
#include "../Graph/ModulationRouter.h"   // SourceValueBlock

#include <cmath>
#include <limits>

namespace loom
{

namespace
{

// blockScratch's rows. The first eight predate the overhaul.
enum Row
{
    RowMixL, RowAL, RowEnv, RowLeftGain, RowRightGain, RowPw, RowVel, RowFmAmount,
    RowMixR, RowAR, RowBL, RowBR, RowSub, RowTmp,
    RowSpread, RowBlend, RowAbMix, RowRing, RowSubGain, RowCentreW, RowOuterW, RowUnisonGain,
    RowHalf,   // always 0.5: the Sub's square pulse width
    RowCoarse, RowFine, RowDetune,   // FM blocks read tunes ahead
    NumRows
};

// Custom mip level whose top harmonic fits Nyquist.
// See the Custom band-limiting DESIGN NOTE.
forcedinline int mipLevelFor (double increment) noexcept
{
    int e = 0;
    const double m = std::frexp (increment, &e);
    const int level = m == 0.5 ? 10 + e : 11 + e;
    return juce::jlimit (0, OscillatorProcessor::kMipLevels - 1, level);
}

// PolyBLEP step correction. t is phase, dt increment.
// Valimaki & Huovilainen, 2007.
forcedinline float polyBlep (double t, double dt)
{
    if (t < dt)
    {
        const double x = t / dt;
        return (float) (x + x - x * x - 1.0);
    }
    if (t > 1.0 - dt)
    {
        const double x = (t - 1.0) / dt;
        return (float) (x * x + x + x + 1.0);
    }
    return 0.0f;
}

// PolyBLAMP corner correction, scaled like polyBlep.
// Esqueda, Valimaki & Bilbao, DAFx-16.
forcedinline double polyBlamp (double t, double dt)
{
    if (t < dt)
    {
        const double x = t / dt - 1.0;
        return -x * x * x * (1.0 / 3.0);
    }
    if (t > 1.0 - dt)
    {
        const double x = (t - 1.0) / dt + 1.0;
        return x * x * x * (1.0 / 3.0);
    }
    return 0.0;
}

// Polynomial sine: std::sin dominated the cost.
// Within one ulp, tested to 1e-6.
forcedinline float fastSine (double phase) noexcept
{
    double t = phase - 0.5;
    if (t > 0.25)
        t = 0.5 - t;
    else if (t < -0.25)
        t = -0.5 - t;

    const double y = juce::MathConstants<double>::twoPi * t;
    const double y2 = y * y;
    const double poly = y * (1.0 + y2 * (-1.0 / 6.0
                           + y2 * (1.0 / 120.0
                           + y2 * (-1.0 / 5040.0
                           + y2 * (1.0 / 362880.0
                           + y2 * (-1.0 / 39916800.0
                           + y2 * (1.0 / 6227020800.0
                           + y2 * (-1.0 / 1307674368000.0))))))));
    return (float) -poly;
}

// Bit-identical to fmod for this range.
forcedinline double wrapPhaseSum (double x) noexcept
{
    return x >= 1.0 ? x - 1.0 : x;
}

// Above Nyquist everything is aliasing.
constexpr double maxPhaseIncrement = 0.49;

forcedinline double clampIncrement (double increment) noexcept
{
    return increment < maxPhaseIncrement ? increment : maxPhaseIncrement;
}

// Golden-ratio phase offsets. An even spread
// would cancel harmonics. Voice 0 stays at 0.
constexpr std::array<double, (size_t) OscillatorProcessor::maxUnisonVoices> unisonStartPhase {
    0.0, 0.6180339887, 0.2360679775, 0.8541019662, 0.4721359550, 0.0901699437, 0.7082039325
};

// How a voice renders after the FM pre-pass.
enum class FmRender : uint8_t
{
    None,      // plain only.
    Warming,   // feeding the decimator.
    Engaged,   // FM only.
    FadeIn,    // plain to FM.
    FadeOut    // FM to plain.
};

forcedinline float unisonGainFor (int count) noexcept
{
    return 1.0f / std::sqrt ((float) count);
}

// Shared, so both paths stay bit-identical.
forcedinline float tableSample (const float* table, double phase) noexcept
{
    constexpr int mask = OscillatorProcessor::kWavetableSize - 1;
    const double pos = (phase - std::floor (phase)) * OscillatorProcessor::kWavetableSize;
    const int i0 = (int) pos;
    const double frac = pos - (double) i0;
    return (float) (table[i0 & mask] * (1.0 - frac)
                    + table[(i0 + 1) & mask] * frac);
}

// `polyBlepDt` is the real step's magnitude.
// `customTable` is only for Custom.
// forcedinline folds the switch away.
forcedinline float renderWaveform (OscillatorProcessor::Waveform wave, double phase, double polyBlepDt,
                                   double pulseWidth, juce::Random& noiseRandom, const float* customTable)
{
    switch (wave)
    {
        case OscillatorProcessor::Waveform::Square:
        {
            const double width = juce::jlimit (0.01, 0.99, pulseWidth);
            float value = phase < width ? 1.0f : -1.0f;
            value += polyBlep (phase, polyBlepDt);
            value -= polyBlep (wrapPhaseSum (phase + (1.0 - width)), polyBlepDt);
            return value;
        }

        case OscillatorProcessor::Waveform::Saw:
        {
            float value = (float) (2.0 * phase - 1.0);
            value -= polyBlep (phase, polyBlepDt);
            return value;
        }

        case OscillatorProcessor::Waveform::Triangle:
        {
            // Sine-aligned naive triangle with BLAMP corners.
            double value = phase < 0.25 ? 4.0 * phase
                         : phase < 0.75 ? 2.0 - 4.0 * phase
                                        : 4.0 * phase - 4.0;
            const double corner = 4.0 * polyBlepDt;
            value -= corner * polyBlamp (wrapPhaseSum (phase + 0.75), polyBlepDt);
            value += corner * polyBlamp (wrapPhaseSum (phase + 0.25), polyBlepDt);
            return (float) value;
        }

        case OscillatorProcessor::Waveform::Noise:
            return noiseRandom.nextFloat() * 2.0f - 1.0f;

        case OscillatorProcessor::Waveform::Custom:
        {
            // Mip-limited table; the mask guards i0+1.
            if (customTable == nullptr)
                return 0.0f;

            return tableSample (customTable + mipLevelFor (polyBlepDt) * OscillatorProcessor::kWavetableSize, phase);
        }

        case OscillatorProcessor::Waveform::Sine:
        default:
            return fastSine (phase);
    }
}

// Value without step corrections, for B Sync.
forcedinline float naiveWaveform (OscillatorProcessor::Waveform wave, double phase, double increment,
                                  double pulseWidth, const float* customTable) noexcept
{
    using W = OscillatorProcessor::Waveform;
    switch (wave)
    {
        case W::Square:   return phase < juce::jlimit (0.01, 0.99, pulseWidth) ? 1.0f : -1.0f;
        case W::Saw:      return (float) (2.0 * phase - 1.0);
        case W::Triangle: return (float) (phase < 0.25 ? 4.0 * phase : phase < 0.75 ? 2.0 - 4.0 * phase : 4.0 * phase - 4.0);
        case W::Custom:
            return customTable != nullptr
                       ? tableSample (customTable + mipLevelFor (increment) * OscillatorProcessor::kWavetableSize, phase)
                       : 0.0f;
        case W::Noise:
        case W::Sine:
        default:          return fastSine (phase);
    }
}

// The phase-0 step renderWaveform already corrects.
forcedinline float naturalWrapStep (OscillatorProcessor::Waveform wave) noexcept
{
    using W = OscillatorProcessor::Waveform;
    return wave == W::Saw ? -2.0f : wave == W::Square ? 2.0f : 0.0f;
}

// Block path, matching per-sample arithmetic exactly.
template <OscillatorProcessor::Waveform wave>
forcedinline void renderPlainRun (float* dst, int count, double& phaseInOut, double increment,
                                  const float* pulseWidth, juce::Random& noiseRandom,
                                  const float* customTable) noexcept
{
    double ph = phaseInOut;

    // Fixed increment, so the mip level is fixed.
    if constexpr (wave == OscillatorProcessor::Waveform::Custom)
    {
        if (customTable == nullptr)
            return;

        const float* const table = customTable + mipLevelFor (increment) * OscillatorProcessor::kWavetableSize;
        for (int i = 0; i < count; ++i)
        {
            dst[i] += tableSample (table, ph);
            ph += increment;
            if (ph >= 1.0)
                ph -= std::floor (ph);
        }
        phaseInOut = ph;
        return;
    }

    for (int i = 0; i < count; ++i)
    {
        dst[i] += renderWaveform (wave, ph, increment, (double) pulseWidth[i], noiseRandom, customTable);
        ph += increment;
        if (ph >= 1.0)
            ph -= std::floor (ph);
    }

    phaseInOut = ph;
}

// Noise falls back to Sine; it never gets here.
forcedinline void renderRun (OscillatorProcessor::Waveform wave, float* dst, int count, double& phase, double increment,
                             const float* pulseWidth, juce::Random& noiseRandom, const float* customTable) noexcept
{
    using W = OscillatorProcessor::Waveform;
    switch (wave)
    {
        case W::Triangle: renderPlainRun<W::Triangle> (dst, count, phase, increment, pulseWidth, noiseRandom, customTable); break;
        case W::Square:   renderPlainRun<W::Square>   (dst, count, phase, increment, pulseWidth, noiseRandom, customTable); break;
        case W::Saw:      renderPlainRun<W::Saw>      (dst, count, phase, increment, pulseWidth, noiseRandom, customTable); break;
        case W::Custom:   renderPlainRun<W::Custom>   (dst, count, phase, increment, pulseWidth, noiseRandom, customTable); break;
        case W::Noise:
        case W::Sine:
        default:          renderPlainRun<W::Sine>     (dst, count, phase, increment, pulseWidth, noiseRandom, customTable); break;
    }
}

// Blend weights and normalising gain.
// Without outer subs, centre stays 1.
forcedinline void blendWeights (float blend, int centreCount, int outerCount,
                                float& centreW, float& outerW, float& gain) noexcept
{
    centreW = outerCount > 0 ? juce::jmin (1.0f, 2.0f * (1.0f - blend)) : 1.0f;
    outerW = juce::jmin (1.0f, 2.0f * blend);
    const float sumSq = (float) centreCount * centreW * centreW + (float) outerCount * outerW * outerW;
    gain = sumSq > 0.0f ? 1.0f / std::sqrt (sumSq) : 0.0f;
}

// Sub's left/right weight, Blend then Spread.
forcedinline void subWeights (double spreadFraction, float spread, float blendW, float& wL, float& wR) noexcept
{
    const float x = (float) (2.0 * spreadFraction) * spread;
    wL = blendW * (1.0f - juce::jmax (0.0f, x));
    wR = blendW * (1.0f + juce::jmin (0.0f, x));
}

// A/B Mix, then Ring, then Sub.
forcedinline float combineLayers (float a, float b, float sub, float mix, float ring, float subG) noexcept
{
    float v = a + (b - a) * mix;
    v += (a * b - v) * ring;
    return v + sub * subG;
}

// Per-block unison spread layout.
struct UnisonLayout
{
    int count = 1;
    std::array<double, (size_t) OscillatorProcessor::maxUnisonVoices> fraction {};
    std::array<bool, (size_t) OscillatorProcessor::maxUnisonVoices> centre {};
    int centreCount = 1;
    int outerCount = 0;
};

UnisonLayout makeUnisonLayout (int count, bool superCurve) noexcept
{
    UnisonLayout l;
    l.count = count;
    double smallest = 1.0;
    for (int u = 0; u < count; ++u)
    {
        // Linear matches older builds bit for bit.
        double f = count > 1 ? ((double) u / (double) (count - 1) - 0.5) : 0.0;
        if (superCurve && f != 0.0)
            f = (f < 0.0 ? -0.5 : 0.5) * std::pow (std::abs (2.0 * f), 1.5);
        l.fraction[(size_t) u] = f;
        smallest = juce::jmin (smallest, std::abs (f));
    }
    l.centreCount = 0;
    for (int u = 0; u < count; ++u)
    {
        l.centre[(size_t) u] = std::abs (l.fraction[(size_t) u]) <= smallest + 1.0e-9;
        l.centreCount += l.centre[(size_t) u] ? 1 : 0;
    }
    l.outerCount = count - l.centreCount;
    return l;
}

// Ramp pending or smoother not settled.
forcedinline bool isMoving (const ModulatableParam& p) noexcept
{
    return p.rampSamplesThisBlock() > 0 || p.getCurrentValue() != p.getTargetValue();
}

// Not at `off`, or moving.
forcedinline bool isEngaged (const ModulatableParam& p, float off) noexcept
{
    return isMoving (p) || p.getCurrentValue() != off;
}

} // namespace

std::vector<CurveLfoPoint> OscillatorProcessor::defaultWaveformCurve()
{
    // DC-free triangle with zero tension.
    return { { 0.0f, 0.0f, 0.0f }, { 0.25f, 1.0f, 0.0f },
             { 0.5f, 0.0f, 0.0f }, { 0.75f, -1.0f, 0.0f } };
}

OscillatorProcessor::OscillatorProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("FM In", juce::AudioChannelSet::mono())
                              .withOutput ("Out", juce::AudioChannelSet::stereo())),
      mipFft (std::make_unique<juce::dsp::FFT> (11)),   // 2^11 = kWavetableSize
      mipSpectrum ((size_t) kWavetableSize * 2),
      mipWork ((size_t) kWavetableSize * 2)
{
    static_assert (kWavetableSize == 2048, "mipFft's order and mipLevelFor assume a 2048 table");
    // Default table, for processors without a descriptor.
    setWaveformCurve (defaultWaveformCurve());
}

void OscillatorProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    const int maxBlock = juce::jmax (1, samplesPerBlock);
    gain.prepare (sampleRate, maxBlock);
    pan.prepare (sampleRate, maxBlock);
    coarseTune.prepare (sampleRate, maxBlock);
    fineTune.prepare (sampleRate, maxBlock);
    pulseWidth.prepare (sampleRate, maxBlock);
    unisonDetuneCents.prepare (sampleRate, maxBlock);
    fmAmount.prepare (sampleRate, maxBlock);
    for (auto* p : { &unisonSpread, &unisonBlend, &bCoarseTune, &bFineTune, &abMix, &ringAmount, &subGain })
        p->prepare (sampleRate, maxBlock);

    for (auto& v : voices)
        v = Voice {};
    sustainPedalDown = false;
    pitchWheelNormalised = 0.0;
    pitchBendSemitones = 0.0;
    numHeldNotes = 0;
    newestVoice = -1;
    lastNoteOn = -1;

    maxBlockSizeSeen = juce::jmax (1, samplesPerBlock);

    fmInUpsampler = std::make_unique<juce::dsp::Oversampling<float>> (
        1, (size_t) fmOversampleFactorExponent,
        juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
    fmInUpsampler->initProcessing ((size_t) maxBlockSizeSeen);
    fmInUpsampler->reset();

    for (auto& os : voiceOversamplers)
    {
        os = std::make_unique<juce::dsp::Oversampling<float>> (
            2, (size_t) fmOversampleFactorExponent,
            juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
        os->initProcessing ((size_t) maxBlockSizeSeen);
        os->reset();
    }

    fmInBusScratch.setSize (1, maxBlockSizeSeen, false, false, true);
    silentUpsampleFeed.setSize (2, maxBlockSizeSeen, false, false, true);
    silentUpsampleFeed.clear();
    blockScratch.setSize (NumRows, maxBlockSizeSeen, false, false, true);
    blockScratch.clear();
    juce::FloatVectorOperations::fill (blockScratch.getWritePointer (RowHalf), 0.5f, maxBlockSizeSeen);
    pmScratch.setSize (1, maxBlockSizeSeen << fmOversampleFactorExponent, false, false, true);
    fmMaxChunks = (maxBlockSizeSeen + fmChunkSamples - 1) / fmChunkSamples;
    fmChunkIncrement.assign ((size_t) (numVoices * maxUnisonVoices * fmMaxChunks), 0.0);
    lastPmOffset = 0.0f;
    fmEngagedLastBlock = false;

    // Unreported FM latency, see the header.
    setLatencySamples (0);
}

void OscillatorProcessor::releaseResources() {}

void OscillatorProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case gainParamId:           gain.setTargetDecibels (value, gainRange); break;
        case panParamId:            pan.setTargetValue (juce::jlimit (-1.0f, 1.0f, value)); break;
        case waveformParamId:       waveform.store (juce::jlimit (0, 5, (int) std::round (value))); break;
        case coarseTuneParamId:     coarseTune.setTargetValue (juce::jlimit (-24.0f, 24.0f, value)); break;
        case fineTuneParamId:       fineTune.setTargetValue (juce::jlimit (-100.0f, 100.0f, value)); break;
        case pulseWidthParamId:     pulseWidth.setTargetValue (juce::jlimit (0.01f, 0.99f, value)); break;
        case unisonVoicesParamId:   unisonVoices.store (juce::jlimit (1, maxUnisonVoices, (int) std::round (value))); break;
        case unisonDetuneParamId:   unisonDetuneCents.setTargetValue (juce::jlimit (0.0f, 100.0f, value)); break;
        case attackParamId:         attackMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case decayParamId:          decayMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case sustainParamId:        sustainLevel.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case releaseParamId:        releaseMs.store (juce::jlimit (0.0f, 2000.0f, value)); break;
        case fmAmountParamId:       fmAmount.setTargetValue (juce::jlimit (0.0f, 2.0f, value)); break;
        case phaseParamId:          phaseOffset.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case resetPhaseParamId:     resetPhaseEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case alwaysOnParamId:       alwaysOnEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case voiceModeParamId:      voiceMode.store (juce::jlimit (0, 2, (int) std::round (value))); break;
        case glideParamId:          glideMs.store (juce::jlimit (0.0f, maxGlideMs, value)); break;
        case glideModeParamId:      glideMode.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case polyphonyParamId:      polyphony.store (juce::jlimit (1, numVoices, (int) std::round (value))); break;
        case velocityAmountParamId: velocityAmount.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case bendRangeParamId:      bendRange.store (juce::jlimit (0.0f, maxBendRange, value)); break;
        case unisonSpreadParamId:   unisonSpread.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case unisonBlendParamId:    unisonBlend.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case detuneCurveParamId:    detuneCurve.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case driftParamId:          driftAmount.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case bWaveformParamId:      bWaveform.store (juce::jlimit (0, 5, (int) std::round (value))); break;
        case bCoarseParamId:        bCoarseTune.setTargetValue (juce::jlimit (-24.0f, 24.0f, value)); break;
        case bFineParamId:          bFineTune.setTargetValue (juce::jlimit (-100.0f, 100.0f, value)); break;
        case abMixParamId:          abMix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case ringParamId:           ringAmount.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        case subLevelParamId:       subGain.setTargetDecibels (value, subLevelRange); break;
        case subShapeParamId:       subShape.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case subOctaveParamId:      subOctave.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case bSyncParamId:          bSync.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        default: break;
    }
}

void OscillatorProcessor::setWaveformCurve (const std::vector<CurveLfoPoint>& points)
{
    if (points.empty())
        return;   // curves need points

    const int count = juce::jmin (static_cast<int> (points.size()), CurveLfoProcessor::maxPoints);

    auto& target = waveformTables.writeBuffer();
    for (int i = 0; i < kWavetableSize; ++i)
    {
        const float phase = (float) i / (float) kWavetableSize;
        target.table[(size_t) i] = juce::jlimit (-1.0f, 1.0f,
            evaluateCurve (points.data(), count, phase));
    }

    // Mip set. Bins are interleaved re/im; JUCE scales 1/N.
    std::fill (mipSpectrum.begin(), mipSpectrum.end(), 0.0f);
    std::copy (target.table.begin(), target.table.begin() + kWavetableSize, mipSpectrum.begin());
    mipFft->performRealOnlyForwardTransform (mipSpectrum.data(), true);

    for (int level = 1; level < kMipLevels; ++level)
    {
        const int topHarmonic = (kWavetableSize / 2) >> level;
        std::copy (mipSpectrum.begin(), mipSpectrum.end(), mipWork.begin());
        for (int bin = topHarmonic + 1; bin <= kWavetableSize / 2; ++bin)
        {
            mipWork[(size_t) (2 * bin)] = 0.0f;
            mipWork[(size_t) (2 * bin + 1)] = 0.0f;
        }
        mipFft->performRealOnlyInverseTransform (mipWork.data());
        std::copy (mipWork.begin(), mipWork.begin() + kWavetableSize,
                   target.table.begin() + (ptrdiff_t) level * kWavetableSize);
    }

    waveformTables.publish();
}

void OscillatorProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    switch (paramId)
    {
        case gainParamId:         gain.pushRampDecibels (values, numSamples, gainRange); break;
        case panParamId:          pan.pushRamp (values, numSamples); break;
        case coarseTuneParamId:   coarseTune.pushRamp (values, numSamples); break;
        case fineTuneParamId:     fineTune.pushRamp (values, numSamples); break;
        case pulseWidthParamId:   pulseWidth.pushRamp (values, numSamples); break;
        case unisonDetuneParamId: unisonDetuneCents.pushRamp (values, numSamples); break;
        case fmAmountParamId:     fmAmount.pushRamp (values, numSamples); break;
        case unisonSpreadParamId: unisonSpread.pushRamp (values, numSamples); break;
        case unisonBlendParamId:  unisonBlend.pushRamp (values, numSamples); break;
        case bCoarseParamId:      bCoarseTune.pushRamp (values, numSamples); break;
        case bFineParamId:        bFineTune.pushRamp (values, numSamples); break;
        case abMixParamId:        abMix.pushRamp (values, numSamples); break;
        case ringParamId:         ringAmount.pushRamp (values, numSamples); break;
        case subLevelParamId:     subGain.pushRampDecibels (values, numSamples, subLevelRange); break;
        default:                  ParameterizedNode::setParamValueRamp (paramId, values, numSamples); break;
    }
}

void OscillatorProcessor::setParamModulated (uint32_t paramId, int mode)
{
    switch (paramId)
    {
        case gainParamId:         gain.setModulationMode (mode); break;
        case panParamId:          pan.setModulationMode (mode); break;
        case coarseTuneParamId:   coarseTune.setModulationMode (mode); break;
        case fineTuneParamId:     fineTune.setModulationMode (mode); break;
        case pulseWidthParamId:   pulseWidth.setModulationMode (mode); break;
        case unisonDetuneParamId: unisonDetuneCents.setModulationMode (mode); break;
        case fmAmountParamId:     fmAmount.setModulationMode (mode); break;
        case unisonSpreadParamId: unisonSpread.setModulationMode (mode); break;
        case unisonBlendParamId:  unisonBlend.setModulationMode (mode); break;
        case bCoarseParamId:      bCoarseTune.setModulationMode (mode); break;
        case bFineParamId:        bFineTune.setModulationMode (mode); break;
        case abMixParamId:        abMix.setModulationMode (mode); break;
        case ringParamId:         ringAmount.setModulationMode (mode); break;
        case subLevelParamId:     subGain.setModulationMode (mode); break;
        default: break;
    }
}

void OscillatorProcessor::pushHeldNote (int note) noexcept
{
    removeHeldNote (note);
    if (numHeldNotes == maxHeldNotes)
    {
        // Full: the oldest key drops off the bottom.
        std::move (heldNotes.begin() + 1, heldNotes.end(), heldNotes.begin());
        --numHeldNotes;
    }
    heldNotes[(size_t) numHeldNotes++] = note;
}

void OscillatorProcessor::removeHeldNote (int note) noexcept
{
    int kept = 0;
    for (int i = 0; i < numHeldNotes; ++i)
        if (heldNotes[(size_t) i] != note)
            heldNotes[(size_t) kept++] = heldNotes[(size_t) i];
    numHeldNotes = kept;
}

// Points `v` at `note`, gliding from `fromPitch`.
// Glide 0 lands at once.
void OscillatorProcessor::glideVoiceTo (Voice& v, int note, double fromPitch) noexcept
{
    v.note = note;
    const auto samples = (int) std::round ((double) glideMs.load (std::memory_order_relaxed) * currentSampleRate / 1000.0);

    if (samples <= 0 || fromPitch == (double) note)
    {
        v.pitch = (double) note;
        v.glideSamplesLeft = 0;
        v.glideStep = 0.0;
        return;
    }

    v.pitch = fromPitch;
    v.glideSamplesLeft = samples;
    v.glideStep = ((double) note - fromPitch) / (double) samples;
}

void OscillatorProcessor::seedDrift (Voice& v) noexcept
{
    for (size_t u = 0; u < v.drift.size(); ++u)
    {
        v.drift[u] = driftRandom.nextFloat() * 2.0f - 1.0f;
        v.driftTarget[u] = driftRandom.nextFloat() * 2.0f - 1.0f;
    }
    v.driftCountdown = (int) (currentSampleRate * (0.4 + 0.6 * driftRandom.nextDouble()));
}

// Once per block, 250 ms easing.
void OscillatorProcessor::updateDrift (int numSamples, int unisonCount) noexcept
{
    if (driftAmount.load (std::memory_order_relaxed) <= 0.0f)
        return;

    const auto k = (float) (1.0 - std::exp (-(double) numSamples / (0.25 * currentSampleRate)));
    for (auto& v : voices)
    {
        if (! v.active)
            continue;

        v.driftCountdown -= numSamples;
        if (v.driftCountdown <= 0)
        {
            for (auto& t : v.driftTarget)
                t = driftRandom.nextFloat() * 2.0f - 1.0f;
            v.driftCountdown = (int) (currentSampleRate * (0.4 + 0.6 * driftRandom.nextDouble()));
        }

        for (int u = 0; u < unisonCount; ++u)
            v.drift[(size_t) u] += (v.driftTarget[(size_t) u] - v.drift[(size_t) u]) * k;
    }
}

// Mono and Legato: one voice, last note priority.
void OscillatorProcessor::handleMonoNoteOn (int note, float velocity)
{
    pushHeldNote (note);

    Voice* held = nullptr;
    for (auto& v : voices)
        if (v.active && v.phase != EnvelopePhase::Release && (held == nullptr || v.voiceOrder > held->voiceOrder))
            held = &v;

    if (held == nullptr)
        return;

    glideVoiceTo (*held, note, held->pitch);
    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) == VoiceMode::Mono)
    {
        // Retrigger from the current level.
        held->phase = EnvelopePhase::Attack;
        held->velocityTarget = velocity;
    }
    held->heldByPedal = false;
    held->voiceOrder = ++nextVoiceOrder;
    newestVoice = (int) (held - voices.data());
    lastNoteOn = note;
}

void OscillatorProcessor::handleNoteOn (int note, float rawVelocity)
{
    // Amount 1 passes velocity unchanged.
    const float amount = juce::jlimit (0.0f, 1.0f, velocityAmount.load (std::memory_order_relaxed));
    const float velocity = (1.0f - amount) + amount * rawVelocity;

    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) != VoiceMode::Poly)
    {
        bool anyHeld = false;
        for (const auto& v : voices)
            if (v.active && v.phase != EnvelopePhase::Release) { anyHeld = true; break; }

        if (anyHeld)
        {
            handleMonoNoteOn (note, velocity);
            return;
        }

        pushHeldNote (note);
    }

    // Glide from the newest voice, else last note.
    bool otherHeld = false;
    for (const auto& v : voices)
        if (v.active && v.phase != EnvelopePhase::Release && v.note != note) { otherHeld = true; break; }

    const bool glideOn = glideMs.load (std::memory_order_relaxed) > 0.0f && lastNoteOn >= 0
                         && (static_cast<GlideMode> (glideMode.load (std::memory_order_relaxed)) == GlideMode::Always || otherHeld);
    const double glideFrom = newestVoice >= 0 && voices[(size_t) newestVoice].active ? voices[(size_t) newestVoice].pitch
                                                                                     : (double) lastNoteOn;

    // Voices caps how many slots a new note may take.
    const int limit = juce::jlimit (1, numVoices, polyphony.load (std::memory_order_relaxed));

    // Retrigger, free voice, then steal, as Sampler does.
    const bool resetPhaseOn = resetPhaseEnabled.load (std::memory_order_relaxed) != 0;

    Voice* target = nullptr;

    // Always On is mono: release other voices,
    // else notes stack forever.
    if (alwaysOnEnabled.load (std::memory_order_relaxed) != 0)
        for (auto& v : voices)
            if (v.active && v.note != note && v.phase != EnvelopePhase::Release)
                v.phase = EnvelopePhase::Release;

    if (resetPhaseOn)
    {
        // DESIGN NOTE: Reset Phase never retriggers in place.
        // Crossfading old phases clicked unpredictably.
        for (auto& v : voices)
            if (v.active && v.note == note && v.phase != EnvelopePhase::Release)
                v.phase = EnvelopePhase::Release;
    }
    else
    {
        for (auto& v : voices)
            if (v.active && v.note == note) { target = &v; break; }
    }

    if (target == nullptr)
        for (int i = 0; i < limit; ++i)
            if (! voices[(size_t) i].active) { target = &voices[(size_t) i]; break; }

    // Steal releasing voices before held ones.
    if (target == nullptr)
    {
        float quietest = std::numeric_limits<float>::max();
        for (int i = 0; i < limit; ++i)
        {
            auto& v = voices[(size_t) i];
            if (v.phase == EnvelopePhase::Release && v.envelopeLevel < quietest) { quietest = v.envelopeLevel; target = &v; }
        }
    }

    if (target == nullptr)
    {
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (int i = 0; i < limit; ++i)
            if (voices[(size_t) i].voiceOrder < oldest) { oldest = voices[(size_t) i].voiceOrder; target = &voices[(size_t) i]; }
    }

    if (target == nullptr)
        return;

    const bool wasActive = target->active;
    const int previousNote = target->note;

    target->active = true;
    target->note = note;
    target->velocityTarget = velocity;
    target->phase = EnvelopePhase::Attack;
    target->voiceOrder = ++nextVoiceOrder;
    target->heldByPedal = false;

    // freshStart snaps phase and zeroes envelope.
    // Otherwise phase runs on. And Attack starts
    // from the current level, avoiding a click.
    const bool freshStart = ! wasActive || resetPhaseOn;

    if (freshStart)
    {
        // Phase knob plus each sub's offset.
        const double startPhase = (double) phaseOffset.load (std::memory_order_relaxed);
        for (size_t u = 0; u < target->unisonPhase.size(); ++u)
        {
            target->unisonPhase[u] = wrapPhaseSum (startPhase + unisonStartPhase[u]);
            target->bPhase[u] = target->unisonPhase[u];
        }
        target->subPhase = startPhase;
        target->bSyncBlep.fill (0.0f);
        seedDrift (*target);

        // Zero level hides the phase snap.
        target->envelopeLevel = 0.0f;
        target->velocityGain = velocity;
    }

    // New trajectory: reset the FM decimator and fades.
    // Same-pitch retrigger keeps them.
    if (freshStart || previousNote != note)
    {
        target->fmOversamplerWarm = false;
        target->fmCrossfadeSamplesRemaining = 0;
        voiceOversamplers[(size_t) (target - voices.data())]->reset();

        // A new pitch trajectory: slide in from the last note, or land.
        glideVoiceTo (*target, note, glideOn ? glideFrom : (double) note);
    }

    newestVoice = (int) (target - voices.data());
    lastNoteOn = note;
}

void OscillatorProcessor::handleNoteOff (int note)
{
    // Always On ignores note-off.
    if (alwaysOnEnabled.load (std::memory_order_relaxed) != 0)
        return;

    // Mono and Legato fall back to the newest held key.
    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) != VoiceMode::Poly)
    {
        removeHeldNote (note);
        if (numHeldNotes > 0)
        {
            for (auto& v : voices)
                if (v.active && v.note == note && v.phase != EnvelopePhase::Release)
                {
                    glideVoiceTo (v, heldNotes[(size_t) (numHeldNotes - 1)], v.pitch);
                    if (static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) == VoiceMode::Mono)
                        v.phase = EnvelopePhase::Attack;
                    v.heldByPedal = false;
                }
            return;
        }
    }

    for (auto& v : voices)
        if (v.active && v.note == note && v.phase != EnvelopePhase::Release)
        {
            if (sustainPedalDown)
                v.heldByPedal = true;
            else
                v.phase = EnvelopePhase::Release;
        }
}

void OscillatorProcessor::handleSustainPedal (bool down)
{
    sustainPedalDown = down;

    if (! down)
        for (auto& v : voices)
            if (v.active && v.heldByPedal)
            {
                v.heldByPedal = false;
                if (v.phase != EnvelopePhase::Release)
                    v.phase = EnvelopePhase::Release;
            }
}

// DESIGN NOTE: FM renders at 4x in a pre-pass.
// Only the per-sample loop advances the carrier.
// Cold decimators warm first. Switches crossfade.
// FM carriers retune per fmChunkSamples; glides are predicted.
void OscillatorProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    const int outChannels = buffer.getNumChannels();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
    {
        buffer.clear();
        return;
    }

    // Reconcile modes and cursors before any read.
    gain.beginBlock();
    pan.beginBlock();
    coarseTune.beginBlock();
    fineTune.beginBlock();
    pulseWidth.beginBlock();
    unisonDetuneCents.beginBlock();
    fmAmount.beginBlock();
    for (auto* p : { &unisonSpread, &unisonBlend, &bCoarseTune, &bFineTune, &abMix, &ringAmount, &subGain })
        p->beginBlock();

    // FM Amount alone engages, never bus state:
    // that can't tell whether anything is wired.
    const float fmAmountTarget = fmAmount.getCurrentValue();
    const bool fmEngaged = fmAmountTarget != 0.0f && numSamples <= maxBlockSizeSeen;

    // Catch the blocks where FM engages or disengages.
    const bool fmJustEngaged = fmEngaged && ! fmEngagedLastBlock;
    const bool fmJustDisengaged = ! fmEngaged && fmEngagedLastBlock;
    fmEngagedLastBlock = fmEngaged;

    // Shared buffer: read FM In before overwriting.
    if (fmEngaged)
    {
        auto* fmBus = getBus (true, 0);
        fmInBusScratch.setSize (1, numSamples, false, false, true);
        auto fmIn = fmBus->getBusBuffer (buffer);
        fmInBusScratch.copyFrom (0, 0, fmIn, 0, 0, numSamples);
    }

    buffer.clear();

    const auto wave = static_cast<Waveform> (juce::jlimit (0, 5, waveform.load (std::memory_order_relaxed)));
    const int voiceUnisonCount = juce::jlimit (1, maxUnisonVoices, unisonVoices.load (std::memory_order_relaxed));
    const float unisonGain = unisonGainFor (voiceUnisonCount);
    const auto bWave = static_cast<Waveform> (juce::jlimit (0, 5, bWaveform.load (std::memory_order_relaxed)));
    const auto subWave = subShape.load (std::memory_order_relaxed) == 1 ? Waveform::Square : Waveform::Sine;
    const double subOctaves = subOctave.load (std::memory_order_relaxed) == 1 ? 2.0 : 1.0;
    const auto layout = makeUnisonLayout (voiceUnisonCount, detuneCurve.load (std::memory_order_relaxed) == 1);

    // Stored normalised, so Bend Range rescales held bends.
    pitchBendSemitones = pitchWheelNormalised * (double) bendRange.load (std::memory_order_relaxed);

    // Claim the mip set once per block.
    waveformTables.acquireLatest();
    const float* const customTable = waveformTables.readBuffer().table.data();

    const float attackSec = attackMs.load (std::memory_order_relaxed) / 1000.0f;
    const float decaySec = decayMs.load (std::memory_order_relaxed) / 1000.0f;
    const float sustain = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const float releaseSec = releaseMs.load (std::memory_order_relaxed) / 1000.0f;
    const float attackInc = attackSec > 0.0f ? (float) (1.0 / (attackSec * currentSampleRate)) : 1.0f;
    // As in SamplerProcessor::processBlock.
    const float decayRange = juce::jmax (0.0f, 1.0f - sustain);
    const float decayInc = decaySec > 0.0f && decayRange > 0.0f ? (float) (decayRange / (decaySec * currentSampleRate)) : decayRange;
    const float releaseInc = releaseSec > 0.0f ? (float) (1.0 / (releaseSec * currentSampleRate)) : 1.0f;
    // Full-scale Sustain changes glide over 5 ms.
    const float sustainGlideInc = (float) (1.0 / (0.005 * currentSampleRate));

    // No host position means playing, as TransportState defaults.
    const bool alwaysOn = alwaysOnEnabled.load (std::memory_order_relaxed) != 0;
    bool isPlayingNow = true;
    if (auto* transportPlayHead = getPlayHead())
        if (const auto position = transportPlayHead->getPosition(); position.hasValue())
            isPlayingNow = position->getIsPlaying();

    // Always On's fixed declick fade.
    constexpr float alwaysOnFadeSeconds = 0.01f;
    const float alwaysOnRateInc = (float) (1.0 / (alwaysOnFadeSeconds * currentSampleRate));

    // Always On swallowed note-offs, so release now.
    if (! alwaysOn && alwaysOnLastBlock)
    {
        for (auto& v : voices)
            if (v.active && v.phase != EnvelopePhase::Release)
                v.phase = EnvelopePhase::Release;
        numHeldNotes = 0;
    }
    alwaysOnLastBlock = alwaysOn;

    if (alwaysOn)
    {
        if (! isPlayingNow)
        {
            // Stopped: fade every voice.
            for (auto& v : voices)
                if (v.active && v.phase != EnvelopePhase::Release)
                    v.phase = EnvelopePhase::Release;
            numHeldNotes = 0;
        }
        else
        {
            // Running with nothing sustaining: start a drone.
            bool anySustaining = false;
            for (auto& v : voices)
                if (v.active && v.phase != EnvelopePhase::Release) { anySustaining = true; break; }
            if (! anySustaining)
                handleNoteOn (60, 1.0f);   // fixed drone pitch
        }
    }

    // FM edges, before anyVoiceNeedsPrePass.
    // An edge mid-crossfade reverses it in place.
    if (fmJustEngaged || fmJustDisengaged)
        for (size_t voiceIdx = 0; voiceIdx < voices.size(); ++voiceIdx)
        {
            auto& v = voices[voiceIdx];
            if (! v.active)
                continue;

            const int remaining = v.fmCrossfadeSamplesRemaining;

            if (fmJustDisengaged)
            {
                // Only warm voices had FM audible.
                if (v.fmOversamplerWarm)
                {
                    v.fmCrossfadeSamplesRemaining = fmCrossfadeSamples - remaining;
                    v.fmCrossfadeIsFadeIn = false;
                }
            }
            else if (remaining > 0 && ! v.fmCrossfadeIsFadeIn)
            {
                // Mid fade-out: still warm.
                v.fmCrossfadeSamplesRemaining = fmCrossfadeSamples - remaining;
                v.fmCrossfadeIsFadeIn = true;
            }
            else
            {
                // Idle decimator holds stale history.
                voiceOversamplers[voiceIdx]->reset();
                v.fmOversamplerWarm = false;
                v.fmCrossfadeSamplesRemaining = 0;
            }
        }

    // Env Out and Gate Out cells, per sample.
    const int cellSamples = juce::jlimit (0, SourceValueBlock::maxSamples, numSamples);
    auto finishCells = [&] ()
    {
        for (auto* cell : { envCell, gateCell })
            if (cell != nullptr)
            {
                cell->numSamples = cellSamples;
                cell->extrapolate = false;
            }
    };

    // Gate is 1 while any voice is unreleased.
    auto computeGate = [this] () -> float
    {
        for (const auto& v : voices)
            if (v.active && v.phase != EnvelopePhase::Release)
                return 1.0f;
        return 0.0f;
    };

    // Idle fast path: only advance smoothers.
    // Engaged FM must still feed its upsampler.
    if (! fmEngaged && midi.isEmpty())
    {
        bool anyActive = false;
        for (const auto& v : voices)
            if (v.active) { anyActive = true; break; }

        if (! anyActive)
        {
            gain.skip (numSamples);
            pan.skip (numSamples);
            coarseTune.skip (numSamples);
            fineTune.skip (numSamples);
            pulseWidth.skip (numSamples);
            unisonDetuneCents.skip (numSamples);
            fmAmount.skip (numSamples);
            for (auto* p : { &unisonSpread, &unisonBlend, &bCoarseTune, &bFineTune, &abMix, &ringAmount, &subGain })
                p->skip (numSamples);
            for (auto* cell : { envCell, gateCell })
                if (cell != nullptr)
                    std::fill_n (cell->samples.begin(), cellSamples, 0.0f);
            finishCells();
            currentEnvelopeLevel.store (-1.0f, std::memory_order_relaxed);
            return;
        }
    }

    // Stages run while off their "off" value or moving.
    // All off keeps the original arithmetic.
    const bool weighted = voiceUnisonCount > 1 && (isEngaged (unisonSpread, 0.0f) || isEngaged (unisonBlend, 0.5f));
    const bool bOn = isEngaged (abMix, 0.0f) || isEngaged (ringAmount, 0.0f);
    const bool syncOn = bOn && bSync.load (std::memory_order_relaxed) != 0 && bWave != Waveform::Noise;
    const bool subOn = isEngaged (subGain, 0.0f);
    const bool layered = bOn || subOn;

    // Read stage values up front, so all paths agree.
    // Oversize blocks read smoothers directly.
    const bool rowsFilled = numSamples <= blockScratch.getNumSamples();
    float* const spreadRow = blockScratch.getWritePointer (RowSpread);
    float* const blendRow = blockScratch.getWritePointer (RowBlend);
    float* const mixRow = blockScratch.getWritePointer (RowAbMix);
    float* const ringRow = blockScratch.getWritePointer (RowRing);
    float* const subGainRow = blockScratch.getWritePointer (RowSubGain);
    float* const centreWRow = blockScratch.getWritePointer (RowCentreW);
    float* const outerWRow = blockScratch.getWritePointer (RowOuterW);
    float* const unisonGainRow = blockScratch.getWritePointer (RowUnisonGain);

    if (rowsFilled)
    {
        auto fill = [numSamples] (ModulatableParam& p, float* row, bool needed)
        {
            if (! needed)
            {
                p.skip (numSamples);
                return;
            }
            for (int i = 0; i < numSamples; ++i)
                row[i] = p.getNextValue();
        };
        fill (unisonSpread, spreadRow, weighted);
        fill (unisonBlend, blendRow, weighted);
        fill (abMix, mixRow, bOn);
        fill (ringAmount, ringRow, bOn);
        fill (subGain, subGainRow, subOn);

        if (weighted)
            for (int i = 0; i < numSamples; ++i)
                blendWeights (blendRow[i], layout.centreCount, layout.outerCount, centreWRow[i], outerWRow[i], unisonGainRow[i]);
    }

    // Drift, once per block.
    updateDrift (numSamples, voiceUnisonCount);
    const double driftDepth = (double) driftAmount.load (std::memory_order_relaxed) * maxDriftCents;
    std::array<std::array<double, (size_t) maxUnisonVoices>, (size_t) numVoices> driftCents {};
    std::array<std::array<double, (size_t) maxUnisonVoices>, (size_t) numVoices> driftRatio;
    for (auto& r : driftRatio)
        r.fill (1.0);
    if (driftDepth > 0.0)
        for (int voiceIdx = 0; voiceIdx < numVoices; ++voiceIdx)
        {
            const auto& v = voices[(size_t) voiceIdx];
            if (! v.active)
                continue;
            for (int u = 0; u < voiceUnisonCount; ++u)
            {
                const double cents = driftDepth * (double) v.drift[(size_t) u];
                driftCents[(size_t) voiceIdx][(size_t) u] = cents;
                driftRatio[(size_t) voiceIdx][(size_t) u] = std::exp2 (cents / 1200.0);
            }
        }

    // Pre-pass results per voice. None renders plain.
    std::array<FmRender, numVoices> fmRender {};
    std::array<const float*, numVoices> fmOutL {};
    std::array<const float*, numVoices> fmOutR {};
    std::array<int, numVoices> fmCrossfadeCount {};
    std::array<int, numVoices> fmCrossfadeElapsedBefore {};
    const auto chunkSlot = [this] (int voiceIdx, int u, int chunk)
    {
        return (size_t) (((voiceIdx * maxUnisonVoices) + u) * fmMaxChunks + chunk);
    };
    bool fmAmountConsumed = false;

    // Filled by the pre-pass, so chunks see future tunes.
    bool tuneRowsConsumed = false;
    const float* const coarseRow = blockScratch.getReadPointer (RowCoarse);
    const float* const fineRow = blockScratch.getReadPointer (RowFine);
    const float* const detuneRow = blockScratch.getReadPointer (RowDetune);

    // Runs until every fade-out ends. Skips oversize blocks:
    // their bounds checks are jassert-only.
    bool anyVoiceNeedsPrePass = fmEngaged;
    if (! anyVoiceNeedsPrePass && numSamples <= maxBlockSizeSeen)
        for (auto& v : voices)
            if (v.active && v.fmCrossfadeSamplesRemaining > 0) { anyVoiceNeedsPrePass = true; break; }

    if (anyVoiceNeedsPrePass)
    {
        const int factor = 1 << fmOversampleFactorExponent;
        const int osSamples = numSamples * factor;

        // Per sample, so depth sweeps don't jump.
        // Consumed here: don't advance it again.
        float* const fmAmountRun = blockScratch.getWritePointer (RowFmAmount);
        for (int i = 0; i < numSamples; ++i)
            fmAmountRun[i] = fmAmount.getNextValue();
        fmAmountConsumed = true;

        // Zero during fade-out, only feeding decimators.
        float* const pm = pmScratch.getWritePointer (0);
        if (fmEngaged)
        {
            // Stale from whenever FM was last on.
            if (fmJustEngaged)
                fmInUpsampler->reset();

            juce::dsp::AudioBlock<float> fmInBlock (fmInBusScratch);
            auto upsampled = fmInUpsampler->processSamplesUp (juce::dsp::AudioBlock<const float> (fmInBlock));
            const float* const fmUp = upsampled.getChannelPointer (0);
            for (int k = 0; k < osSamples; ++k)
                pm[k] = fmUp[k] * fmAmountRun[k >> fmOversampleFactorExponent];
        }
        else
        {
            std::fill (pm, pm + osSamples, 0.0f);
        }

        if (rowsFilled)
        {
            float* const coarseFill = blockScratch.getWritePointer (RowCoarse);
            float* const fineFill = blockScratch.getWritePointer (RowFine);
            float* const detuneFill = blockScratch.getWritePointer (RowDetune);
            for (int i = 0; i < numSamples; ++i)
            {
                coarseFill[i] = coarseTune.getNextValue();
                fineFill[i] = fineTune.getNextValue();
                detuneFill[i] = unisonDetuneCents.getNextValue();
            }
            tuneRowsConsumed = true;
        }

        const double blockPulseWidth = (double) pulseWidth.getCurrentValue();
        const int numChunks = (numSamples + fmChunkSamples - 1) / fmChunkSamples;

        for (int voiceIdx = 0; voiceIdx < numVoices; ++voiceIdx)
        {
            auto& v = voices[(size_t) voiceIdx];
            if (! v.active || ! (fmEngaged || v.fmCrossfadeSamplesRemaining > 0))
                continue;

            auto& os = *voiceOversamplers[(size_t) voiceIdx];

            juce::dsp::AudioBlock<float> silentBlock (silentUpsampleFeed);
            silentBlock = silentBlock.getSubBlock (0, (size_t) numSamples);
            auto genBlock = os.processSamplesUp (juce::dsp::AudioBlock<const float> (silentBlock));
            float* const genL = genBlock.getChannelPointer (0);
            float* const genR = genBlock.getChannelPointer (1);
            std::fill (genL, genL + osSamples, 0.0f);
            std::fill (genR, genR + osSamples, 0.0f);

            for (int u = 0; u < voiceUnisonCount; ++u)
            {
                const double spreadFraction = layout.fraction[(size_t) u];

                // Pitch at each chunk start. Glide is predicted
                // the way the per-sample loop steps it.
                for (int c = 0; c < numChunks; ++c)
                {
                    const int i0 = c * fmChunkSamples;
                    const double pitch = v.glideSamplesLeft <= 0 ? v.pitch
                                       : i0 + 1 >= v.glideSamplesLeft ? (double) v.note
                                                                      : v.pitch + v.glideStep * (double) (i0 + 1);
                    const double coarse = tuneRowsConsumed ? (double) coarseRow[i0] : (double) coarseTune.getCurrentValue();
                    const double fine = tuneRowsConsumed ? (double) fineRow[i0] : (double) fineTune.getCurrentValue();
                    const double detune = tuneRowsConsumed ? (double) detuneRow[i0] : (double) unisonDetuneCents.getCurrentValue();
                    const double semitones = (pitch - 69.0) + coarse + fine / 100.0 + pitchBendSemitones
                                           + spreadFraction * detune / 100.0 + driftCents[(size_t) voiceIdx][(size_t) u] / 100.0;
                    fmChunkIncrement[chunkSlot (voiceIdx, u, c)]
                        = clampIncrement (440.0 * std::exp2 (semitones / 12.0) / currentSampleRate);
                }

                // A copy: the real carrier advances elsewhere.
                double ph = v.unisonPhase[(size_t) u];
                double previousOffset = (double) lastPmOffset;
                double osIncrement = 0.0;
                const int osChunk = fmChunkSamples * factor;

                for (int k = 0; k < osSamples; ++k)
                {
                    if (k % osChunk == 0)
                        osIncrement = fmChunkIncrement[chunkSlot (voiceIdx, u, k / osChunk)] / (double) factor;

                    const double offset = (double) pm[k];
                    double rendered = ph + offset;
                    rendered -= std::floor (rendered);
                    if (rendered >= 1.0)
                        rendered = 0.0;   // tiny negatives can round to 1

                    // Window is the real step, kept positive and nonzero.
                    const double polyBlepDt = juce::jmax (1.0e-6, std::abs (osIncrement + offset - previousOffset));
                    previousOffset = offset;

                    const float s = renderWaveform (wave, rendered, polyBlepDt, blockPulseWidth, noiseRandom, customTable);

                    if (weighted)
                    {
                        const int j = k >> fmOversampleFactorExponent;
                        float wL, wR;
                        subWeights (spreadFraction, spreadRow[j],
                                    layout.centre[(size_t) u] ? centreWRow[j] : outerWRow[j], wL, wR);
                        genL[k] += s * wL;
                        genR[k] += s * wR;
                    }
                    else
                    {
                        genL[k] += s;
                    }

                    ph += osIncrement;
                    if (ph >= 1.0)
                        ph -= std::floor (ph);
                }
            }

            if (weighted)
            {
                for (int k = 0; k < osSamples; ++k)
                {
                    const float g = unisonGainRow[k >> fmOversampleFactorExponent];
                    genL[k] *= g;
                    genR[k] *= g;
                }
            }
            else
            {
                for (int k = 0; k < osSamples; ++k)
                    genL[k] *= unisonGain;
                std::copy (genL, genL + osSamples, genR);   // right decimator stays warm
            }

            // processSamplesDown needs an lvalue.
            auto downBlock = genBlock.getSubBlock (0, (size_t) numSamples);
            os.processSamplesDown (downBlock);
            fmOutL[(size_t) voiceIdx] = genBlock.getChannelPointer (0);
            fmOutR[(size_t) voiceIdx] = genBlock.getChannelPointer (1);

            if (fmEngaged && ! v.fmOversamplerWarm)
            {
                // Discarded; the fade-in starts next block.
                fmRender[(size_t) voiceIdx] = FmRender::Warming;
                v.fmCrossfadeSamplesRemaining = fmCrossfadeSamples;
                v.fmCrossfadeIsFadeIn = true;
            }
            else if (v.fmCrossfadeSamplesRemaining > 0)
            {
                const int count = juce::jmin (numSamples, v.fmCrossfadeSamplesRemaining);
                fmRender[(size_t) voiceIdx] = v.fmCrossfadeIsFadeIn ? FmRender::FadeIn : FmRender::FadeOut;
                fmCrossfadeCount[(size_t) voiceIdx] = count;
                fmCrossfadeElapsedBefore[(size_t) voiceIdx] = fmCrossfadeSamples - v.fmCrossfadeSamplesRemaining;
                v.fmCrossfadeSamplesRemaining -= count;
            }
            else
            {
                fmRender[(size_t) voiceIdx] = FmRender::Engaged;
            }

            v.fmOversamplerWarm = true;
        }

        lastPmOffset = pm[osSamples - 1];
    }
    else
    {
        lastPmOffset = 0.0f;
    }

    // Pitch cache, avoiding per-sample std::pow.
    // Recomputed when MIDI changes pitch mid-block.
    std::array<std::array<double, (size_t) maxUnisonVoices>, (size_t) numVoices> nonFmIncrement {};
    std::array<std::array<double, (size_t) maxUnisonVoices>, (size_t) numVoices> nonFmIncrementB {};
    std::array<double, (size_t) numVoices> nonFmIncrementSub {};
    auto recomputeNonFmIncrement = [&] ()
    {
        const double blockCoarse = (double) coarseTune.getCurrentValue();
        const double blockFine = (double) fineTune.getCurrentValue();
        const double blockDetuneCents = (double) unisonDetuneCents.getCurrentValue();
        const double bTune = bOn ? (double) bCoarseTune.getCurrentValue() + (double) bFineTune.getCurrentValue() / 100.0 : 0.0;

        for (int voiceIdx = 0; voiceIdx < numVoices; ++voiceIdx)
        {
            auto& v = voices[(size_t) voiceIdx];

            // Voices only activate via note-on, which recomputes.
            if (! v.active)
                continue;

            const double baseSemitones = (v.pitch - 69.0) + blockCoarse + blockFine / 100.0 + pitchBendSemitones;
            const auto& cents = driftCents[(size_t) voiceIdx];

            for (int u = 0; u < voiceUnisonCount; ++u)
            {
                const double spreadFraction = layout.fraction[(size_t) u];
                const double unisonCents = spreadFraction * blockDetuneCents;
                const double semitones = baseSemitones + unisonCents / 100.0 + cents[(size_t) u] / 100.0;
                const double freq = 440.0 * std::pow (2.0, semitones / 12.0);
                nonFmIncrement[(size_t) voiceIdx][(size_t) u] = clampIncrement (freq / currentSampleRate);

                if (bOn)
                    nonFmIncrementB[(size_t) voiceIdx][(size_t) u]
                        = clampIncrement (440.0 * std::pow (2.0, (semitones + bTune) / 12.0) / currentSampleRate);
            }

            if (subOn)
                nonFmIncrementSub[(size_t) voiceIdx] = clampIncrement (
                    440.0 * std::pow (2.0, (baseSemitones - 12.0 * subOctaves + cents[0] / 100.0) / 12.0) / currentSampleRate);
        }
    };
    recomputeNonFmIncrement();

    // DESIGN NOTE: moving pitch is recomputed per sample.
    // Static pitch uses the per-block cache.
    bool anyGliding = false;
    for (const auto& v : voices)
        if (v.active && v.glideSamplesLeft > 0) { anyGliding = true; break; }

    bool midiMayGlide = false;
    if (glideMs.load (std::memory_order_relaxed) > 0.0f)
        for (const auto m : midi)
            if (m.getMessage().isNoteOnOrOff()) { midiMayGlide = true; break; }

    const bool detuneMoving = isMoving (unisonDetuneCents);
    const bool bTuneMoving = bOn && (isMoving (bCoarseTune) || isMoving (bFineTune));
    const bool perSamplePitch = isMoving (coarseTune) || isMoving (fineTune) || detuneMoving || bTuneMoving
                              || anyGliding || midiMayGlide;

    std::array<double, (size_t) maxUnisonVoices> detuneRatio;
    detuneRatio.fill (1.0);
    double bRatio = 1.0;
    const double subRatio = std::exp2 (-subOctaves);
    if (perSamplePitch)
    {
        const double cents = (double) unisonDetuneCents.getCurrentValue();
        for (int u = 0; u < voiceUnisonCount; ++u)
            detuneRatio[(size_t) u] = std::exp2 (layout.fraction[(size_t) u] * cents / 1200.0);
        bRatio = std::exp2 (((double) bCoarseTune.getCurrentValue() + (double) bFineTune.getCurrentValue() / 100.0) / 12.0);
    }

    // One envelope sample. False once Release finishes.
    auto advanceEnvelope = [&] (Voice& v) -> bool
    {
        // Retrigger velocity glides in.
        if (v.velocityGain != v.velocityTarget)
        {
            const float delta = v.velocityTarget - v.velocityGain;
            if (std::abs (delta) <= sustainGlideInc)
                v.velocityGain = v.velocityTarget;
            else
                v.velocityGain += delta > 0.0f ? sustainGlideInc : -sustainGlideInc;
        }

        if (alwaysOn)
        {
            // Always On skips ADSR, using the declick rate.
            if (v.phase == EnvelopePhase::Release)
            {
                v.envelopeLevel -= alwaysOnRateInc;
                if (v.envelopeLevel <= 0.0f)
                {
                    v.active = false;
                    return false;
                }
            }
            else
            {
                v.envelopeLevel += alwaysOnRateInc;
                if (v.envelopeLevel >= 1.0f)
                {
                    v.envelopeLevel = 1.0f;
                    v.phase = EnvelopePhase::Sustain;
                }
            }
        }
        else if (v.phase == EnvelopePhase::Attack)
        {
            v.envelopeLevel += attackInc;
            if (v.envelopeLevel >= 1.0f)
            {
                v.envelopeLevel = 1.0f;
                v.phase = EnvelopePhase::Decay;
            }
        }
        else if (v.phase == EnvelopePhase::Decay)
        {
            if (v.envelopeLevel > sustain)
            {
                v.envelopeLevel -= decayInc;
                if (v.envelopeLevel <= sustain)
                {
                    v.envelopeLevel = sustain;
                    v.phase = EnvelopePhase::Sustain;
                }
            }
            else
            {
                // Sustain raised mid-Decay: glide, don't snap.
                v.phase = EnvelopePhase::Sustain;
            }
        }
        else if (v.phase == EnvelopePhase::Sustain)
        {
            // Glide to a changed Sustain, avoiding steps.
            const float delta = sustain - v.envelopeLevel;
            if (std::abs (delta) <= sustainGlideInc)
                v.envelopeLevel = sustain;
            else
                v.envelopeLevel += delta > 0.0f ? sustainGlideInc : -sustainGlideInc;
        }
        else if (v.phase == EnvelopePhase::Release)
        {
            v.envelopeLevel -= releaseInc;
            if (v.envelopeLevel <= 0.0f)
            {
                v.active = false;
                return false;
            }
        }

        return true;
    };

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();
    const bool monoMode = static_cast<VoiceMode> (voiceMode.load (std::memory_order_relaxed)) != VoiceMode::Poly;
    bool midiTouched = false;

    // Applies events due by sample `i`. True if pitch changed.
    auto handleMidiUpTo = [&] (int i) -> bool
    {
        bool pitchChanged = false;
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            midiTouched = true;
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
            {
                // Stopped Always On would only blip.
                if (! alwaysOn || isPlayingNow)
                {
                    handleNoteOn (msg.getNoteNumber(), msg.getFloatVelocity());
                    pitchChanged = true;
                }
            }
            else if (msg.isNoteOff())
            {
                handleNoteOff (msg.getNoteNumber());
                // Mono may fall back to a held key.
                pitchChanged = pitchChanged || monoMode;
            }
            else if (msg.isPitchWheel())
            {
                // 0..16383, centre 8192.
                pitchWheelNormalised = (double) (msg.getPitchWheelValue() - 8192) / 8192.0;
                pitchBendSemitones = pitchWheelNormalised * (double) bendRange.load (std::memory_order_relaxed);
                pitchChanged = true;
            }
            else if (msg.isSustainPedalOn())
            {
                if (! alwaysOn)
                    handleSustainPedal (true);
            }
            else if (msg.isSustainPedalOff())
                handleSustainPedal (false);
            else if (msg.isResetAllControllers())
            {
                handleSustainPedal (false);
                if (pitchBendSemitones != 0.0)
                {
                    pitchWheelNormalised = 0.0;
                    pitchBendSemitones = 0.0;
                    pitchChanged = true;
                }
            }
            else if (msg.isAllNotesOff())
            {
                // Always On ignores mass note-offs too.
                if (! alwaysOn)
                {
                    for (auto& v : voices)
                        if (v.active)
                        {
                            v.phase = EnvelopePhase::Release;
                            v.heldByPedal = false;
                        }
                    numHeldNotes = 0;
                }
            }
            else if (msg.isAllSoundOff())
            {
                // Panic cuts everything; the click is accepted.
                for (auto& v : voices)
                {
                    v.active = false;
                    v.heldByPedal = false;
                }
                numHeldNotes = 0;
            }
            ++midiIt;
        }
        return pitchChanged;
    };

    float gateNow = computeGate();

    // DESIGN NOTE: block path renders voice by voice.
    // Bit-identical to the per-sample loop, tested.
    // Excludes FM, moving pitch and oversize blocks.
    // Also Noise: voices share one Random. And B Sync.
    const bool noiseInBlock = wave == Waveform::Noise || (bOn && bWave == Waveform::Noise);
    const bool useBlockPath = ! anyVoiceNeedsPrePass && ! perSamplePitch && ! noiseInBlock && ! syncOn
                              && rowsFilled && ! forceGeneralRenderPath;

    if (useBlockPath)
    {
        float* const mix = blockScratch.getWritePointer (RowMixL);
        float* const mixR = blockScratch.getWritePointer (RowMixR);
        float* const voiceRun = blockScratch.getWritePointer (RowAL);
        float* const voiceRunR = blockScratch.getWritePointer (RowAR);
        float* const bRunL = blockScratch.getWritePointer (RowBL);
        float* const bRunR = blockScratch.getWritePointer (RowBR);
        float* const subRun = blockScratch.getWritePointer (RowSub);
        float* const tmpRun = blockScratch.getWritePointer (RowTmp);
        float* const envelopeRun = blockScratch.getWritePointer (RowEnv);
        float* const leftGains = blockScratch.getWritePointer (RowLeftGain);
        float* const rightGains = blockScratch.getWritePointer (RowRightGain);
        float* const pulseWidths = blockScratch.getWritePointer (RowPw);
        float* const velocityRun = blockScratch.getWritePointer (RowVel);
        const float* const halfRun = blockScratch.getReadPointer (RowHalf);

        // Smoothers advance every sample regardless.
        for (int i = 0; i < numSamples; ++i)
        {
            const auto g = gain.getNextValue();
            const auto p = pan.getNextValue();
            pulseWidths[i] = pulseWidth.getNextValue();
            leftGains[i] = g * (1.0f - juce::jmax (0.0f, p));
            rightGains[i] = g * (1.0f + juce::jmin (0.0f, p));
            mix[i] = 0.0f;
            mixR[i] = 0.0f;
        }
        fmAmount.skip (numSamples);

        // Sums one unison stack, un-normalised.
        auto renderStack = [&] (Waveform w, std::array<double, (size_t) maxUnisonVoices>& phases,
                                const std::array<double, (size_t) maxUnisonVoices>& increments,
                                float* dstL, float* dstR, int pos, int count)
        {
            const float* const pw = pulseWidths + pos;

            if (! weighted)
            {
                for (int u = 0; u < voiceUnisonCount; ++u)
                    renderRun (w, dstL, count, phases[(size_t) u], increments[(size_t) u], pw, noiseRandom, customTable);
                return;
            }

            for (int u = 0; u < voiceUnisonCount; ++u)
            {
                std::fill (tmpRun, tmpRun + count, 0.0f);
                renderRun (w, tmpRun, count, phases[(size_t) u], increments[(size_t) u], pw, noiseRandom, customTable);

                const double fraction = layout.fraction[(size_t) u];
                const float* const blendW = layout.centre[(size_t) u] ? centreWRow + pos : outerWRow + pos;
                for (int i = 0; i < count; ++i)
                {
                    float wL, wR;
                    subWeights (fraction, spreadRow[pos + i], blendW[i], wL, wR);
                    dstL[i] += tmpRun[i] * wL;
                    dstR[i] += tmpRun[i] * wR;
                }
            }
        };

        int pos = 0;
        while (pos < numSamples)
        {
            if (handleMidiUpTo (pos))
                recomputeNonFmIncrement();
            if (midiTouched)
            {
                gateNow = computeGate();
                midiTouched = false;
            }

            // The next event is strictly after `pos`.
            const int segmentEnd = midiIt != midiEnd ? juce::jmin (numSamples, (*midiIt).samplePosition)
                                                     : numSamples;

            const int cellEnd = juce::jmin (segmentEnd, cellSamples);
            if (gateCell != nullptr && pos < cellEnd)
                std::fill (gateCell->samples.begin() + pos, gateCell->samples.begin() + cellEnd, gateNow);
            if (envCell != nullptr && pos < cellEnd)
                std::fill (envCell->samples.begin() + pos, envCell->samples.begin() + cellEnd, 0.0f);
            const int envVoice = newestVoice;

            for (int voiceIdx = 0; voiceIdx < numVoices; ++voiceIdx)
            {
                auto& v = voices[(size_t) voiceIdx];
                if (! v.active)
                    continue;

                // Envelope first: it decides the voice's sample count.
                int count = 0;
                for (int i = pos; i < segmentEnd; ++i)
                {
                    if (! advanceEnvelope (v))
                        break;
                    envelopeRun[count] = v.envelopeLevel;
                    velocityRun[count] = v.velocityGain;
                    voiceRun[count] = 0.0f;
                    ++count;
                }

                if (count == 0)
                    continue;

                if (envCell != nullptr && voiceIdx == envVoice)
                    for (int i = 0; i < count && pos + i < cellSamples; ++i)
                        envCell->samples[(size_t) (pos + i)] = envelopeRun[i];

                if (weighted)
                    std::fill (voiceRunR, voiceRunR + count, 0.0f);
                renderStack (wave, v.unisonPhase, nonFmIncrement[(size_t) voiceIdx], voiceRun, voiceRunR, pos, count);

                float* const mixSegment = mix + pos;
                float* const mixSegmentR = mixR + pos;

                if (! weighted && ! layered)
                {
                    for (int i = 0; i < count; ++i)
                        mixSegment[i] += (voiceRun[i] * unisonGain) * velocityRun[i] * envelopeRun[i];
                    continue;
                }

                if (bOn)
                {
                    std::fill (bRunL, bRunL + count, 0.0f);
                    if (weighted)
                        std::fill (bRunR, bRunR + count, 0.0f);
                    renderStack (bWave, v.bPhase, nonFmIncrementB[(size_t) voiceIdx], bRunL, bRunR, pos, count);
                }

                if (subOn)
                {
                    std::fill (subRun, subRun + count, 0.0f);
                    renderRun (subWave, subRun, count, v.subPhase, nonFmIncrementSub[(size_t) voiceIdx],
                               halfRun + pos, noiseRandom, customTable);
                }

                for (int i = 0; i < count; ++i)
                {
                    const int j = pos + i;
                    const float ug = weighted ? unisonGainRow[j] : unisonGain;
                    float vL = voiceRun[i] * ug;
                    float vR = weighted ? voiceRunR[i] * ug : 0.0f;

                    if (layered)
                    {
                        const float m = bOn ? mixRow[j] : 0.0f;
                        const float r = bOn ? ringRow[j] : 0.0f;
                        const float sg = subOn ? subGainRow[j] : 0.0f;
                        const float s = subOn ? subRun[i] : 0.0f;
                        const float bL = bOn ? bRunL[i] * ug : 0.0f;
                        if (weighted)
                        {
                            const float bR = bOn ? bRunR[i] * ug : 0.0f;
                            vR = combineLayers (vR, bR, s, m, r, sg);
                        }
                        vL = combineLayers (vL, bL, s, m, r, sg);
                    }

                    mixSegment[i] += vL * velocityRun[i] * envelopeRun[i];
                    if (weighted)
                        mixSegmentR[i] += vR * velocityRun[i] * envelopeRun[i];
                }
            }

            // Skip per segment: note-ons read current values.
            coarseTune.skip (segmentEnd - pos);
            fineTune.skip (segmentEnd - pos);
            unisonDetuneCents.skip (segmentEnd - pos);
            bCoarseTune.skip (segmentEnd - pos);
            bFineTune.skip (segmentEnd - pos);

            pos = segmentEnd;
        }

        if (outChannels > 0)
        {
            auto* left = buffer.getWritePointer (0);
            for (int i = 0; i < numSamples; ++i)
                left[i] = mix[i] * leftGains[i];
        }
        if (outChannels > 1)
        {
            auto* right = buffer.getWritePointer (1);
            const float* const source = weighted ? mixR : mix;
            for (int i = 0; i < numSamples; ++i)
                right[i] = source[i] * rightGains[i];
        }
    }
    else
    {
        std::array<float, (size_t) maxUnisonVoices> weightL, weightR;
        weightL.fill (1.0f);
        weightR.fill (1.0f);

        // The general per-sample path.
        for (int i = 0; i < numSamples; ++i)
        {
            // Sample-accurate: batching would overlap same-pitch notes.
            // Pitch changes refresh the cache.
            if (handleMidiUpTo (i))
                recomputeNonFmIncrement();
            if (midiTouched)
            {
                gateNow = computeGate();
                midiTouched = false;
            }

            const auto g = gain.getNextValue();
            const auto p = pan.getNextValue();
            const auto coarse = tuneRowsConsumed ? coarseRow[i] : coarseTune.getNextValue();
            const auto fine = tuneRowsConsumed ? fineRow[i] : fineTune.getNextValue();
            const auto pw = pulseWidth.getNextValue();
            const auto detuneCents = tuneRowsConsumed ? detuneRow[i] : unisonDetuneCents.getNextValue();
            const auto bCoarse = bCoarseTune.getNextValue();
            const auto bFine = bFineTune.getNextValue();
            if (! fmAmountConsumed)
                fmAmount.getNextValue();

            float spreadV = 0.0f, blendV = 0.5f, mixV = 0.0f, ringV = 0.0f, subGV = 0.0f;
            if (rowsFilled)
            {
                if (weighted) { spreadV = spreadRow[i]; blendV = blendRow[i]; }
                if (bOn)      { mixV = mixRow[i]; ringV = ringRow[i]; }
                if (subOn)    subGV = subGainRow[i];
            }
            else
            {
                spreadV = unisonSpread.getNextValue();
                blendV = unisonBlend.getNextValue();
                mixV = abMix.getNextValue();
                ringV = ringAmount.getNextValue();
                subGV = subGain.getNextValue();
                if (! weighted) { spreadV = 0.0f; blendV = 0.5f; }
                if (! bOn)      { mixV = 0.0f; ringV = 0.0f; }
                if (! subOn)    subGV = 0.0f;
            }

            float ug = unisonGain;
            if (weighted)
            {
                float centreW, outerW;
                blendWeights (blendV, layout.centreCount, layout.outerCount, centreW, outerW, ug);
                for (int u = 0; u < voiceUnisonCount; ++u)
                    subWeights (layout.fraction[(size_t) u], spreadV,
                                layout.centre[(size_t) u] ? centreW : outerW, weightL[(size_t) u], weightR[(size_t) u]);
            }

            if (perSamplePitch)
            {
                if (detuneMoving)
                    for (int u = 0; u < voiceUnisonCount; ++u)
                        detuneRatio[(size_t) u] = std::exp2 (layout.fraction[(size_t) u] * (double) detuneCents / 1200.0);
                if (bTuneMoving)
                    bRatio = std::exp2 (((double) bCoarse + (double) bFine / 100.0) / 12.0);
            }

            // Same linear-balance formula PanProcessor/SamplerProcessor use.
            const auto leftGain = g * (1.0f - juce::jmax (0.0f, p));
            const auto rightGain = g * (1.0f + juce::jmin (0.0f, p));

            float mix = 0.0f;
            float mixRight = 0.0f;

            for (int voiceIdx = 0; voiceIdx < numVoices; ++voiceIdx)
            {
                auto& v = voices[(size_t) voiceIdx];
                if (! v.active)
                    continue;

                if (! advanceEnvelope (v))
                    continue;

                if (v.glideSamplesLeft > 0)
                {
                    if (--v.glideSamplesLeft == 0)
                        v.pitch = (double) v.note;
                    else
                        v.pitch += v.glideStep;
                }

                // A new trajectory since the pre-pass renders plain.
                const FmRender mode = v.fmOversamplerWarm ? fmRender[(size_t) voiceIdx] : FmRender::None;

                const double base = perSamplePitch
                    ? 440.0 * std::exp2 (((v.pitch - 69.0) + (double) coarse + (double) fine / 100.0 + pitchBendSemitones) / 12.0)
                          / currentSampleRate
                    : 0.0;
                const auto& drifts = driftRatio[(size_t) voiceIdx];

                // `render` false only advances phases.
                // `wraps`: step fraction past each sub's wrap.
                // -1 means no wrap.
                auto stack = [&] (Waveform w, std::array<double, (size_t) maxUnisonVoices>& phases,
                                  auto incrementForSub, bool render, float& outL, float& outR,
                                  double* wraps = nullptr)
                {
                    float sumL = 0.0f, sumR = 0.0f;
                    for (int u = 0; u < voiceUnisonCount; ++u)
                    {
                        const double increment = incrementForSub (u);
                        auto& ph = phases[(size_t) u];

                        if (render)
                        {
                            const float s = renderWaveform (w, ph, increment, (double) pw, noiseRandom, customTable);
                            if (weighted)
                            {
                                sumL += s * weightL[(size_t) u];
                                sumR += s * weightR[(size_t) u];
                            }
                            else
                            {
                                sumL += s;
                            }
                        }

                        ph += increment;
                        const bool wrapped = ph >= 1.0;
                        if (wrapped)
                            ph -= std::floor (ph);
                        if (wraps != nullptr)
                            wraps[u] = wrapped ? ph / increment : -1.0;
                    }
                    outL = sumL * ug;
                    outR = sumR * ug;
                };

                float aL = 0.0f, aR = 0.0f;
                std::array<double, (size_t) maxUnisonVoices> aWraps;
                double* const aWrapsOut = syncOn ? aWraps.data() : nullptr;

                if (mode == FmRender::None)
                {
                    // See recomputeNonFmIncrement for the spread.
                    stack (wave, v.unisonPhase,
                           [&] (int u) { return perSamplePitch ? clampIncrement (base * detuneRatio[(size_t) u] * drifts[(size_t) u])
                                                               : nonFmIncrement[(size_t) voiceIdx][(size_t) u]; },
                           true, aL, aR, aWrapsOut);
                }
                else
                {
                    // Carrier matches the pre-pass's chunk pitch.
                    const bool crossfading = i < fmCrossfadeCount[(size_t) voiceIdx];
                    const bool plainHeard = mode == FmRender::Warming || mode == FmRender::FadeOut || crossfading;

                    float plainL = 0.0f, plainR = 0.0f;
                    const int chunk = i / fmChunkSamples;
                    stack (wave, v.unisonPhase,
                           [&] (int u) { return fmChunkIncrement[chunkSlot (voiceIdx, u, chunk)]; },
                           plainHeard, plainL, plainR, aWrapsOut);

                    const float t = (float) (fmCrossfadeElapsedBefore[(size_t) voiceIdx] + i) / (float) fmCrossfadeSamples;
                    auto blendFm = [&] (float plain, float fm) -> float
                    {
                        switch (mode)
                        {
                            case FmRender::Warming: return plain;
                            case FmRender::Engaged: return fm;
                            case FmRender::FadeIn:  return crossfading ? plain * (1.0f - t) + fm * t : fm;
                            case FmRender::FadeOut: return crossfading ? fm * (1.0f - t) + plain * t : plain;
                            case FmRender::None:    break;
                        }
                        return plain;
                    };

                    aL = blendFm (plainL, fmOutL[(size_t) voiceIdx][i]);
                    if (weighted)
                        aR = blendFm (plainR, fmOutR[(size_t) voiceIdx][i]);
                }

                float vL = aL, vR = aR;

                if (layered)
                {
                    float bL = 0.0f, bR = 0.0f;
                    const auto bIncrementFor = [&] (int u)
                    {
                        return perSamplePitch ? clampIncrement (base * bRatio * detuneRatio[(size_t) u] * drifts[(size_t) u])
                                              : nonFmIncrementB[(size_t) voiceIdx][(size_t) u];
                    };
                    if (syncOn)
                    {
                        // Each A wrap resets B. PolyBLEP halves
                        // land on this sample and the next.
                        // renderWaveform's own phase-0 halves are undone.
                        const float naturalStep = naturalWrapStep (bWave);
                        float sumL = 0.0f, sumR = 0.0f;
                        for (int u = 0; u < voiceUnisonCount; ++u)
                        {
                            const double increment = bIncrementFor (u);
                            auto& ph = v.bPhase[(size_t) u];
                            float s = renderWaveform (bWave, ph, increment, (double) pw, noiseRandom, customTable)
                                    + v.bSyncBlep[(size_t) u];
                            v.bSyncBlep[(size_t) u] = 0.0f;

                            const double after = aWraps[(size_t) u];
                            if (after >= 0.0)
                            {
                                const double before = 1.0 - after;
                                const double toWrap = (1.0 - ph) / increment;
                                if (ph > 1.0 - increment && toWrap >= before)
                                    s -= naturalStep * 0.5f * (float) ((1.0 - toWrap) * (1.0 - toWrap));

                                const double atReset = wrapPhaseSum (ph + before * increment);
                                const float step = naiveWaveform (bWave, 0.0, increment, (double) pw, customTable)
                                                 - naiveWaveform (bWave, atReset, increment, (double) pw, customTable);
                                s += step * 0.5f * (float) (after * after);
                                v.bSyncBlep[(size_t) u] = -(step - naturalStep) * 0.5f * (float) (before * before);
                                ph = after * increment;
                            }
                            else
                            {
                                ph += increment;
                                if (ph >= 1.0)
                                    ph -= std::floor (ph);
                            }

                            if (weighted)
                            {
                                sumL += s * weightL[(size_t) u];
                                sumR += s * weightR[(size_t) u];
                            }
                            else
                            {
                                sumL += s;
                            }
                        }
                        bL = sumL * ug;
                        bR = sumR * ug;
                    }
                    else if (bOn)
                    {
                        stack (bWave, v.bPhase, bIncrementFor, true, bL, bR);
                    }

                    float s = 0.0f;
                    if (subOn)
                    {
                        const double increment = perSamplePitch ? clampIncrement (base * subRatio * drifts[0])
                                                                : nonFmIncrementSub[(size_t) voiceIdx];
                        s = renderWaveform (subWave, v.subPhase, increment, 0.5, noiseRandom, customTable);
                        v.subPhase += increment;
                        if (v.subPhase >= 1.0)
                            v.subPhase -= std::floor (v.subPhase);
                    }

                    if (weighted)
                        vR = combineLayers (aR, bR, s, mixV, ringV, subGV);
                    vL = combineLayers (aL, bL, s, mixV, ringV, subGV);
                }

                mix += vL * v.velocityGain * v.envelopeLevel;
                if (weighted)
                    mixRight += vR * v.velocityGain * v.envelopeLevel;
            }

            if (outChannels > 0) buffer.setSample (0, i, mix * leftGain);
            if (outChannels > 1) buffer.setSample (1, i, (weighted ? mixRight : mix) * rightGain);

            if (i < cellSamples)
            {
                if (envCell != nullptr)
                    envCell->samples[(size_t) i] = newestVoice >= 0 && voices[(size_t) newestVoice].active
                                                       ? voices[(size_t) newestVoice].envelopeLevel : 0.0f;
                if (gateCell != nullptr)
                    gateCell->samples[(size_t) i] = gateNow;
            }
        }
    }

    finishCells();

    // Envelope of the newest active voice, else -1.
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && (newest == nullptr || v.voiceOrder > newest->voiceOrder))
            newest = &v;

    currentEnvelopeLevel.store (newest != nullptr ? newest->envelopeLevel : -1.0f,
                                 std::memory_order_relaxed);
}

} // namespace loom
