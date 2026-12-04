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
    NumRows
};

// The Custom mip level for a sub-oscillator stepping `increment` cycles per
// sample: the first level whose top harmonic, 1024 >> L, sits at or under
// Nyquist, 0.5 / increment. That is L >= 11 + log2 (increment), read off
// frexp so it costs no log. See the Custom band-limiting DESIGN NOTE.
forcedinline int mipLevelFor (double increment) noexcept
{
    int e = 0;
    const double m = std::frexp (increment, &e);
    const int level = m == 0.5 ? 10 + e : 11 + e;
    return juce::jlimit (0, OscillatorProcessor::kMipLevels - 1, level);
}

// PolyBLEP (polynomial band-limited step) correction, applied at each
// discontinuity a naive Square/Saw/Triangle waveform has - t is the phase
// position, normalized to [0, 1), of the sample nearest the discontinuity;
// dt is the oscillator's per-sample phase increment (cycles/sample), which
// also sets how many samples either side of the discontinuity get
// corrected. Reference: Valimaki & Huovilainen, "Antialiasing Oscillators
// in Subtractive Synthesis" (IEEE Signal Processing Magazine, 2007) - the
// standard, widely-used closed-form 2-sample correction, needing no extra
// state beyond phase/increment a naive oscillator already tracks.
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

// PolyBLAMP: the integral of polyBlep() above, the matching 2-sample
// correction for a corner (a slope change) instead of a step. Same t/dt
// convention. Scaled like polyBlep (a step of 2), so a slope change of
// s per cycle is corrected by (s / 2) * dt * polyBlamp. Peaks at 1/3 on the
// corner itself. Esqueda, Valimaki & Bilbao, "Rounding Corners with BLAMP"
// (DAFx-16).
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

// sin (2 pi phase) for a phase in [0, 1], as a polynomial instead of
// std::sin: the Sine waveform's whole per-sample cost was that one library
// call, and the 4x oversampled FM path pays it four times over. The phase is
// folded onto a quarter wave (sin (2 pi p) == -sin (2 pi t) for t = p - 0.5,
// and sin is symmetric about a quarter turn), then a degree-15 odd Taylor
// series runs on [-pi/2, pi/2], where its truncation error is below 1e-11:
// far inside float precision, so the result is std::sin to within one ulp
// (OscillatorProcessorTests' sine accuracy test holds it to 1e-6).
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

// (phase + offset) wrapped into [0, 1), for a phase in [0, 1] and an offset
// in [0, 1). Bit-identical to the std::fmod (x, 1.0) it replaces: for x in
// [1, 2) both are the exact x - 1.
forcedinline double wrapPhaseSum (double x) noexcept
{
    return x >= 1.0 ? x - 1.0 : x;
}

// The highest per-sample phase step any sub-oscillator may take: just under
// Nyquist. Nothing used to bound the pitch at all, and note 127 with Coarse
// Tune up asks for more than the sample rate itself. Above half the sample
// rate every waveform is pure aliasing.
constexpr double maxPhaseIncrement = 0.49;

forcedinline double clampIncrement (double increment) noexcept
{
    return increment < maxPhaseIncrement ? increment : maxPhaseIncrement;
}

// Where each unison sub-oscillator's phase starts on a fresh note, added to
// the Phase knob: the fractional parts of u times the golden ratio's
// conjugate. Irregular on purpose: an even 1/N spread would cancel every
// harmonic but multiples of N for a saw at zero detune, turning the stack
// into a saw at N times the pitch. Sub-oscillator 0 starts at offset 0, so a
// single-voice oscillator is unchanged.
constexpr std::array<double, (size_t) OscillatorProcessor::maxUnisonVoices> unisonStartPhase {
    0.0, 0.6180339887, 0.2360679775, 0.8541019662, 0.4721359550, 0.0901699437, 0.7082039325
};

// 1 / sqrt (N) for N unison sub-oscillators, see the class doc comment.
// How a voice renders this block once the FM pre-pass has run for it. See
// processBlock's FM DESIGN NOTE.
enum class FmRender : uint8_t
{
    None,      // the plain render alone; the pre-pass did not run for it
    Warming,   // plain audible while the decimator is fed for the first time
    Engaged,   // the decimated FM render alone
    FadeIn,    // crossfading plain -> FM, then FM
    FadeOut    // crossfading FM -> plain, then plain
};

forcedinline float unisonGainFor (int count) noexcept
{
    return 1.0f / std::sqrt ((float) count);
}

// One read of a single-cycle table: wrapped linear interpolation. Shared
// by renderWaveform and the Custom block run, so both stay bit-identical.
forcedinline float tableSample (const float* table, double phase) noexcept
{
    constexpr int mask = OscillatorProcessor::kWavetableSize - 1;
    const double pos = (phase - std::floor (phase)) * OscillatorProcessor::kWavetableSize;
    const int i0 = (int) pos;
    const double frac = pos - (double) i0;
    return (float) (table[i0 & mask] * (1.0 - frac)
                    + table[(i0 + 1) & mask] * frac);
}

// `polyBlepDt` is the MAGNITUDE of the real per-sample phase delta actually
// taken this sample - the nominal increment outside FM, but under FM
// routinely much larger, and for part of every modulator cycle the
// underlying step is negative (the pre-pass takes its absolute value before
// passing it here). The PolyBLEP/BLAMP correction window and magnitude are
// defined in terms of the actual step being corrected - see the FM
// pre-pass's own call site for why the sign is stripped there.
// `customTable` points at one cycle of OscillatorProcessor::kWavetableSize
// float samples - only read by the Waveform::Custom case, ignored by every
// other, but passed unconditionally by all three call sites so the block's
// published wavetable snapshot doesn't have to be re-loaded per sample.
// forcedinline so the block render path, which calls this with a constant
// `wave`, gets one tight loop per waveform with the switch folded away.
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
            // Naive triangle, sine-aligned: 0 at phase 0, +1 at a quarter,
            // -1 at three quarters. Its slope flips by 8 per cycle at each
            // corner, so each gets a 4 * dt PolyBLAMP rounding: down at the
            // peak, up at the trough. This replaced a leaky-integrated
            // square, which peaked at only +-0.76 with curved ramps, started
            // every note on a DC offset, and under FM integrated with the
            // nominal step so it was no longer a modulated triangle.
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
            // Wrapped linear interpolation into the pre-rendered single-cycle
            // table, from the mip level band-limited for this step (see the
            // Custom band-limiting DESIGN NOTE). `phase` is already [0, 1)
            // at every call site; the mask still guards the i0+1 read
            // wrapping the cycle.
            if (customTable == nullptr)
                return 0.0f;

            return tableSample (customTable + mipLevelFor (polyBlepDt) * OscillatorProcessor::kWavetableSize, phase);
        }

        case OscillatorProcessor::Waveform::Sine:
        default:
            return fastSine (phase);
    }
}

// One sub-oscillator's run of `count` plain (non-FM) samples, added into
// `dst`, for the block render path. Exactly the per-sample path's own
// arithmetic in its own order: render at the current phase, then advance and
// wrap. `pulseWidth` is per sample, only read by Square.
template <OscillatorProcessor::Waveform wave>
forcedinline void renderPlainRun (float* dst, int count, double& phaseInOut, double increment,
                                  const float* pulseWidth, juce::Random& noiseRandom,
                                  const float* customTable) noexcept
{
    double ph = phaseInOut;

    // Custom: the increment is fixed for the run, so its mip level is too.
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

// renderPlainRun with the waveform picked at run time. Noise falls back to
// Sine: every caller keeps Noise off the block render path.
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

// Unison Blend's two weights and the gain that normalises them: the centre
// sub(s) fade out above Blend 0.5, the outer ones below it. Blend 0.5 is
// weight 1 everywhere and gain 1/sqrt(N), today's sound. With no outer
// subs (1 or 2 voices) the centre weight stays 1, or Blend 1 would mute.
forcedinline void blendWeights (float blend, int centreCount, int outerCount,
                                float& centreW, float& outerW, float& gain) noexcept
{
    centreW = outerCount > 0 ? juce::jmin (1.0f, 2.0f * (1.0f - blend)) : 1.0f;
    outerW = juce::jmin (1.0f, 2.0f * blend);
    const float sumSq = (float) centreCount * centreW * centreW + (float) outerCount * outerW * outerW;
    gain = sumSq > 0.0f ? 1.0f / std::sqrt (sumSq) : 0.0f;
}

// One sub's left/right weight: its Blend weight, panned by Spread with the
// node's linear balance law, so the centre sub (spread fraction 0) is
// exactly its Blend weight on both sides.
forcedinline void subWeights (double spreadFraction, float spread, float blendW, float& wL, float& wR) noexcept
{
    const float x = (float) (2.0 * spreadFraction) * spread;
    wL = blendW * (1.0f - juce::jmax (0.0f, x));
    wR = blendW * (1.0f + juce::jmin (0.0f, x));
}

// A voice's layers on one channel: A/B Mix, then Ring toward A x B, then
// the Sub on top. `a` and `b` are the normalised unison sums.
forcedinline float combineLayers (float a, float b, float sub, float mix, float ring, float subG) noexcept
{
    float v = a + (b - a) * mix;
    v += (a * b - v) * ring;
    return v + sub * subG;
}

// Per block, how the unison subs spread: each sub's spread fraction in
// [-0.5, 0.5] after Detune Curve, and which form the centre group Blend
// keeps (the one or two closest to the voice's own pitch).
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
        // The linear fraction is exactly the expression every pitch site
        // used before the overhaul, so Linear stays bit-identical.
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

// A param is moving this block: a router ramp is pending or its smoother
// has not reached its target.
forcedinline bool isMoving (const ModulatableParam& p) noexcept
{
    return p.rampSamplesThisBlock() > 0 || p.getCurrentValue() != p.getTargetValue();
}

// Away from its `off` value, or moving: the feature it drives is engaged.
forcedinline bool isEngaged (const ModulatableParam& p, float off) noexcept
{
    return isMoving (p) || p.getCurrentValue() != off;
}

} // namespace

std::vector<CurveLfoPoint> OscillatorProcessor::defaultWaveformCurve()
{
    // A bipolar, DC-free triangle: 0 -> +1 -> 0 -> -1 across the cycle, with
    // the closing segment carrying -1 back to 0. Zero tension everywhere, so
    // it reads as a plain connect-the-dots shape the moment the editor opens.
    return { { 0.0f, 0.0f, 0.0f }, { 0.25f, 1.0f, 0.0f },
             { 0.5f, 0.0f, 0.0f }, { 0.75f, -1.0f, 0.0f } };
}

OscillatorProcessor::OscillatorProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("FM In", juce::AudioChannelSet::mono())
                           .withOutput ("Out", juce::AudioChannelSet::stereo())),
      mipFft (std::make_unique<juce::dsp::FFT> (11)),   // 2^11 = kWavetableSize
      mipSpectrum ((size_t) kWavetableSize * 2),
      mipWork ((size_t) kWavetableSize * 2)
{
    static_assert (kWavetableSize == 2048, "mipFft's order and mipLevelFor assume a 2048 table");
    // Publish the default shape so the first block already has a real
    // Custom wavetable to read - GraphModel::addLiveNode overwrites it with
    // the descriptor's own oscillatorWaveform right after construction, but a
    // bare processor in a test never gets that call.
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
    lastPmOffset = 0.0f;
    fmEngagedLastBlock = false;

    // No latency is reported, though the FM path's decimation filter delays
    // that path by roughly half the Oversampling round-trip figure (only
    // the DOWN half of each per-voice instance is in the signal path). See
    // the latency DESIGN NOTE in the header.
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
        default: break;
    }
}

void OscillatorProcessor::setWaveformCurve (const std::vector<CurveLfoPoint>& points)
{
    if (points.empty())
        return;   // a curve can never have zero points to evaluate - see CurveLfoProcessor::setCurve's own contract

    const int count = juce::jmin (static_cast<int> (points.size()), CurveLfoProcessor::maxPoints);

    auto& target = waveformTables.writeBuffer();
    for (int i = 0; i < kWavetableSize; ++i)
    {
        const float phase = (float) i / (float) kWavetableSize;
        target.table[(size_t) i] = juce::jlimit (-1.0f, 1.0f,
            evaluateCurve (points.data(), count, phase));
    }

    // The mip set, see the Custom band-limiting DESIGN NOTE. Bins come out
    // interleaved re/im, 0 to N/2; the inverse reads only those and scales
    // by 1/N itself, in every JUCE FFT engine.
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

// Points `v` at `note`, sliding there from `fromPitch` over the Glide time,
// or landing at once when Glide is 0 or there is nowhere to slide.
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

// Drift's wander, once per block: each sub eases toward its target with a
// 250 ms time constant, and the targets are redrawn every 0.4-1 s.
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

// Mono and Legato: one held voice moves from key to key, last note
// priority. With nothing held the note starts a voice the Poly way, so
// released tails ring out on their own slots.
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
        // Retrigger from the current level, like a Reset Phase off retrigger.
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
    // Velocity amount 1 passes the note's velocity through unchanged.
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

    // Glide source: the newest voice's sounding pitch while it still plays,
    // else the last note played. Legato glide mode slides only while some
    // other key is still held.
    bool otherHeld = false;
    for (const auto& v : voices)
        if (v.active && v.phase != EnvelopePhase::Release && v.note != note) { otherHeld = true; break; }

    const bool glideOn = glideMs.load (std::memory_order_relaxed) > 0.0f && lastNoteOn >= 0
                         && (static_cast<GlideMode> (glideMode.load (std::memory_order_relaxed)) == GlideMode::Always || otherHeld);
    const double glideFrom = newestVoice >= 0 && voices[(size_t) newestVoice].active ? voices[(size_t) newestVoice].pitch
                                                                                     : (double) lastNoteOn;

    // Voices caps how many slots a new note may take.
    const int limit = juce::jlimit (1, numVoices, polyphony.load (std::memory_order_relaxed));

    // Same retrigger-in-place / free-voice / oldest-steal priority as
    // SamplerProcessor::handleNoteOn - see that function's own comment for
    // the rationale - EXCEPT when Reset Phase is on (see below).
    const bool resetPhaseOn = resetPhaseEnabled.load (std::memory_order_relaxed) != 0;

    Voice* target = nullptr;

    // Always On is monophonic, last note wins. handleNoteOff swallows every
    // note-off while it is set, so without this each played note would hold
    // forever and stack on top of the previous ones. Every other still-
    // sounding voice is released here on Always On's fixed declick fade (see
    // processBlock), crossfading into the new note. A same-pitch voice is
    // left alone: the paths below retrigger or release it themselves.
    if (alwaysOnEnabled.load (std::memory_order_relaxed) != 0)
        for (auto& v : voices)
            if (v.active && v.note != note && v.phase != EnvelopePhase::Release)
                v.phase = EnvelopePhase::Release;

    if (resetPhaseOn)
    {
        // Reset Phase on: never retrigger a still-sounding voice in place.
        // Any voice already sounding this pitch is sent to Release so its
        // tail rings out naturally on its own slot, and the new note always
        // starts on a fresh (or, only when every voice is busy, a stolen)
        // voice via the freshStart path below. That makes the note-on onset
        // identical every time - unisonPhase snaps to the Phase knob with
        // the envelope masking the snap from 0. The previous approach
        // (retrigger in place, then crossfade the new phase in over ~0.7ms)
        // could not: it blended the reset phase against wherever the old
        // note's free-running phase happened to be - unpredictable, and
        // partially cancelling mid-crossfade, so the onset clicked by a
        // different amount on every note.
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

    // Every voice busy: steal the quietest releasing voice first, since it
    // is already on its way out, and only then the oldest held one.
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

    // freshStart: this voice begins from scratch - unisonPhase snapped to
    // the Phase knob, envelope from 0. True for a genuinely idle voice
    // always, and for EVERY Reset-Phase note-on (including the rare
    // all-voices-busy steal), which is what gives Reset Phase its
    // identical-every-time onset.
    //
    // A Reset Phase OFF retrigger-in-place or steal is NOT a fresh start:
    // it deliberately leaves unisonPhase running for waveform continuity
    // (LfoProcessor's MIDI retrigger is the only precedent that resets
    // phase - a different musical choice there) and keeps its current
    // envelopeLevel as the Attack stage's starting point. Forcing the
    // envelope to 0 there is a one-sample amplitude jump the Attack knob
    // can never mask - a click; starting Attack from wherever the envelope
    // already sits makes it a slope change instead, the way Serum's
    // envelope avoids the same click on retrigger.
    const bool freshStart = ! wasActive || resetPhaseOn;

    if (freshStart)
    {
        // Each sub-oscillator at the Phase knob plus its own fixed spread
        // offset - see unisonStartPhase.
        const double startPhase = (double) phaseOffset.load (std::memory_order_relaxed);
        for (size_t u = 0; u < target->unisonPhase.size(); ++u)
        {
            target->unisonPhase[u] = wrapPhaseSum (startPhase + unisonStartPhase[u]);
            target->bPhase[u] = target->unisonPhase[u];
        }
        target->subPhase = startPhase;
        seedDrift (*target);

        // Envelope from 0 so snapping unisonPhase is silent at the instant
        // it happens (the raw waveform value there is multiplied by 0). For
        // an idle voice this is just prior behavior; for a Reset-Phase
        // steal of a still-sounding voice it briefly cuts that voice's tail
        // - the accepted cost of an identical onset when every voice is
        // busy. An idle voice can still arrive here with a tiny non-zero
        // level from floating-point Release overshoot; this pins it to 0.
        // The velocity can jump with it, the level being 0.
        target->envelopeLevel = 0.0f;
        target->velocityGain = velocity;
    }

    // A new phase trajectory: a fresh start, or a steal by a different
    // note. Its FM decimator must not carry the old trajectory's history,
    // and any crossfade in flight belonged to the old one. The voice
    // renders plain until the FM pre-pass has warmed it again. A same-pitch
    // retrigger in place keeps both: the same tone continues.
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
    // Always On: note-off no longer gates volume - the voice keeps sounding
    // until the transport itself stops (see processBlock's own alwaysOn
    // handling). See alwaysOnEnabled's own doc comment in the header.
    if (alwaysOnEnabled.load (std::memory_order_relaxed) != 0)
        return;

    // Mono and Legato: releasing the sounding key falls back to the newest
    // key still held, gliding there; Mono retriggers on the way.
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

// DESIGN NOTE, FM render: with FM off, every voice renders inline in the
// per-sample loop (or the block render path), exactly as before FM existed.
// With FM on, a pre-pass renders each active voice's own carrier at 4x the
// sample rate, phase-modulated by the shared upsampled FM In, and decimates
// it through that voice's own persistent Oversampling instance (decimating
// the unison sum equals decimating each sub-oscillator, the filter being
// linear). juce::dsp::Oversampling has no "decimate this" entry point, so
// each voice's instance is fed a silent block through processSamplesUp() to
// get the oversampled buffer to write into. See the removed spec
// 2026-08-24-oscillator-fm-design (git history) for why the factor is fixed
// and why FM In and each voice have separate Oversampling instances.
//
// The carrier phase (Voice::unisonPhase) only ever advances at the plain
// rate, in the per-sample loop. The pre-pass renders from a copy of it. So
// a voice's plain and FM renders share one carrier at all times, and moving
// between them needs no phase bookkeeping, only two things:
//   - warming: a cold decimator outputs near silence for its own length,
//     so a voice that is not warm (Voice::fmOversamplerWarm) spends one
//     block feeding it while the plain render stays audible;
//   - crossfading: the decimator delays its output by ~30 samples, so even
//     warm, switching paths outright is a jump. Both directions crossfade
//     over fmCrossfadeSamples, spanning blocks when they are shorter
//     (Voice::fmCrossfadeSamplesRemaining).
// While FM is on, a voice's pitch is its pitch at the start of the block.
void OscillatorProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    const int outChannels = buffer.getNumChannels();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
    {
        buffer.clear();
        return;
    }

    // Reconcile any de-smooth mode change and reset each param's per-block
    // ramp cursor before anything reads a value this block.
    gain.beginBlock();
    pan.beginBlock();
    coarseTune.beginBlock();
    fineTune.beginBlock();
    pulseWidth.beginBlock();
    unisonDetuneCents.beginBlock();
    fmAmount.beginBlock();
    for (auto* p : { &unisonSpread, &unisonBlend, &bCoarseTune, &bFineTune, &abMix, &ringAmount, &subGain })
        p->beginBlock();

    // FM engagement is FM Amount alone, not bus-connected state - see the
    // spec's DSP design section for why: Bus::isEnabled() reflects static
    // bus layout, not whether an AudioProcessorGraph connection actually
    // feeds it, so it can't tell "wired" from "not," and a
    // silence-sniffing alternative risks its own audible click. FM Amount
    // > 0 with nothing wired in deliberately still takes this path -
    // silently un-modulated, not a bug.
    const float fmAmountTarget = fmAmount.getCurrentValue();
    const bool fmEngaged = fmAmountTarget != 0.0f && numSamples <= maxBlockSizeSeen;

    // See processBlock's own DESIGN NOTEs above: fmJustEngaged catches the
    // exact block FM Amount's ramp first leaves zero (rather than a
    // note-on, which handleNoteOn already catches on its own), e.g. a
    // user turning FM Amount up while notes are already held.
    // fmJustDisengaged is its mirror image, catching the exact block FM
    // Amount's ramp settles back to exactly zero on an already-engaged
    // voice - what kicks off the fade-out crossfade below.
    const bool fmJustEngaged = fmEngaged && ! fmEngagedLastBlock;
    const bool fmJustDisengaged = ! fmEngaged && fmEngagedLastBlock;
    fmEngagedLastBlock = fmEngaged;

    // The processBlock buffer is shared in-place between input and output
    // channels (JUCE convention: channel 0 starts as FM In's mono input,
    // and must become the Left output by the time this function returns) -
    // FM In MUST be read before anything clears/overwrites the buffer.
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

    // The wheel is stored normalised, so a Bend Range change re-scales a
    // bend already held.
    pitchBendSemitones = pitchWheelNormalised * (double) bendRange.load (std::memory_order_relaxed);

    // Waveform::Custom's mip set for this whole block - one claim of the
    // latest snapshot, then read-only. Passed to every renderWaveform call
    // unconditionally; only the Custom case dereferences it (see that
    // function's own comment).
    waveformTables.acquireLatest();
    const float* const customTable = waveformTables.readBuffer().table.data();

    const float attackSec = attackMs.load (std::memory_order_relaxed) / 1000.0f;
    const float decaySec = decayMs.load (std::memory_order_relaxed) / 1000.0f;
    const float sustain = juce::jlimit (0.0f, 1.0f, sustainLevel.load (std::memory_order_relaxed));
    const float releaseSec = releaseMs.load (std::memory_order_relaxed) / 1000.0f;
    const float attackInc = attackSec > 0.0f ? (float) (1.0 / (attackSec * currentSampleRate)) : 1.0f;
    // Same "size the decrement to Decay's own (1 - sustain) range" trick as
    // SamplerProcessor::processBlock - see its own comment.
    const float decayRange = juce::jmax (0.0f, 1.0f - sustain);
    const float decayInc = decaySec > 0.0f && decayRange > 0.0f ? (float) (decayRange / (decaySec * currentSampleRate)) : decayRange;
    const float releaseInc = releaseSec > 0.0f ? (float) (1.0 / (releaseSec * currentSampleRate)) : 1.0f;
    // A full-scale Sustain change glides over 5 ms - see the Sustain stage.
    const float sustainGlideInc = (float) (1.0 / (0.005 * currentSampleRate));

    // Always On (see alwaysOnEnabled's own doc comment in the header): reads
    // the transport's own isPlaying state - same getPlayHead()/getPosition()
    // pattern LfoProcessor::processBlock already establishes, defaulting to
    // "playing" when no host position is available at all (a bare processor
    // outside the live graph, e.g. most of this file's own unit tests) so
    // that default matches TransportState's own class-level default instead
    // of silently never sounding.
    const bool alwaysOn = alwaysOnEnabled.load (std::memory_order_relaxed) != 0;
    bool isPlayingNow = true;
    if (auto* transportPlayHead = getPlayHead())
        if (const auto position = transportPlayHead->getPosition(); position.hasValue())
            isPlayingNow = position->getIsPlaying();

    // A small, fixed (not user-adjustable) declick fade Always On uses in
    // place of the bypassed Attack/Release knobs - see the per-sample
    // envelope stage below and the two blocks just below this one.
    constexpr float alwaysOnFadeSeconds = 0.01f;
    const float alwaysOnRateInc = (float) (1.0 / (alwaysOnFadeSeconds * currentSampleRate));

    // Always On was just switched off. Every note-off that arrived while it
    // was on got swallowed (handleNoteOff), and the free-triggered drone
    // never had one coming at all, so nothing would ever release these
    // voices again: they sat in Sustain forever, a stuck note. Release them
    // here, on the user's own Release knob now that the ADSR is back in
    // charge. A key genuinely still held at this instant is released too;
    // its swallowed note-off cannot be told apart from one still to come.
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
            // Transport stopped: every currently-sounding voice fades out on
            // the fixed declick rate above, regardless of how it got
            // triggered (MIDI or the free-trigger below) - see
            // alwaysOnEnabled's own doc comment.
            for (auto& v : voices)
                if (v.active && v.phase != EnvelopePhase::Release)
                    v.phase = EnvelopePhase::Release;
            numHeldNotes = 0;
        }
        else
        {
            // Transport running and nothing is currently ramping up or
            // holding (every active voice, if any, is already fading out) -
            // free-trigger a voice at a fixed default pitch so this node
            // plays with no MIDI input at all, same as a real note-on would
            // (including the FM pre-pass below picking it up from the start).
            bool anySustaining = false;
            for (auto& v : voices)
                if (v.active && v.phase != EnvelopePhase::Release) { anySustaining = true; break; }
            if (! anySustaining)
                handleNoteOn (60, 1.0f);   // middle C - an arbitrary but fixed drone pitch
        }
    }

    // FM's engage and disengage edges. Done before anyVoiceNeedsPrePass is
    // computed, since a fade-out is what keeps the pre-pass running once FM
    // is off. Either edge can land while the opposite crossfade is still in
    // flight (FM Amount is a modulation target, so an LFO can sweep it
    // through zero). The crossfade then reverses in place: the new countdown
    // is the complement of the old one, so the blend weight carries on from
    // where it was. One that has not blended anything yet reverses into none.
    if (fmJustEngaged || fmJustDisengaged)
        for (size_t voiceIdx = 0; voiceIdx < voices.size(); ++voiceIdx)
        {
            auto& v = voices[voiceIdx];
            if (! v.active)
                continue;

            const int remaining = v.fmCrossfadeSamplesRemaining;

            if (fmJustDisengaged)
            {
                // Only a warm voice had FM output on the air. A crossfade in
                // flight here is a fade-in, since FM was on.
                if (v.fmOversamplerWarm)
                {
                    v.fmCrossfadeSamplesRemaining = fmCrossfadeSamples - remaining;
                    v.fmCrossfadeIsFadeIn = false;
                }
            }
            else if (remaining > 0 && ! v.fmCrossfadeIsFadeIn)
            {
                // Mid fade-out: its decimator was fed last block, still warm.
                v.fmCrossfadeSamplesRemaining = fmCrossfadeSamples - remaining;
                v.fmCrossfadeIsFadeIn = true;
            }
            else
            {
                // Its decimator sat idle while FM was off, holding stale history.
                voiceOversamplers[voiceIdx]->reset();
                v.fmOversamplerWarm = false;
                v.fmCrossfadeSamplesRemaining = 0;
            }
        }

    // Env Out and Gate Out, written per sample into router-owned cells.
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

    // Gate Out: 1 while any voice is held, i.e. not yet released. It only
    // moves on MIDI and at the block start, never inside the envelope.
    auto computeGate = [this] () -> float
    {
        for (const auto& v : voices)
            if (v.active && v.phase != EnvelopePhase::Release)
                return 1.0f;
        return 0.0f;
    };

    // Idle fast path: nothing sounding, no MIDI to start anything, and FM
    // not engaged (an engaged block still has to keep the shared FM In
    // upsampler's filter fed). The buffer is already cleared; all that is
    // left of the general path is advancing each param's smoother exactly
    // as its per-sample loop would have.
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

    // Which overhaul stages run this block. Each is engaged while its param
    // sits away from its "off" value or is still moving there, so a stage
    // switching off has always faded to a no-op first. With all three off,
    // both render paths run exactly their pre-overhaul arithmetic.
    //   weighted: Unison Spread or Blend, so the A (and B) sums are stereo;
    //   bOn:      A/B Mix or Ring, so Osc B renders;
    //   subOn:    Sub Level.
    const bool weighted = voiceUnisonCount > 1 && (isEngaged (unisonSpread, 0.0f) || isEngaged (unisonBlend, 0.5f));
    const bool bOn = isEngaged (abMix, 0.0f) || isEngaged (ringAmount, 0.0f);
    const bool subOn = isEngaged (subGain, 0.0f);
    const bool layered = bOn || subOn;

    // The stages' per-sample values, read off their smoothers up front so the
    // FM pre-pass and both render paths see one sequence. A stage that is
    // off only advances its smoothers. An oversize block cannot hold rows:
    // the per-sample loop reads the smoothers directly instead.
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

    // Drift, once per block. Its cents feed the per-block pitch cache and
    // the FM pre-pass; its ratios feed per-sample pitch.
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

    // What the FM pre-pass below produced for each voice this block. None
    // means the voice takes the plain render. fmOut is the decimated FM
    // render per channel, fmIncrement the block-start carrier increments it
    // used, and the crossfade pair places this block's samples within a
    // crossfade.
    std::array<FmRender, numVoices> fmRender {};
    std::array<const float*, numVoices> fmOutL {};
    std::array<const float*, numVoices> fmOutR {};
    std::array<int, numVoices> fmCrossfadeCount {};
    std::array<int, numVoices> fmCrossfadeElapsedBefore {};
    std::array<std::array<double, (size_t) maxUnisonVoices>, (size_t) numVoices> fmIncrement {};
    bool fmAmountConsumed = false;

    // The pre-pass runs while FM is engaged, and after it disengages until
    // every fade-out is done. An oversize block skips it: the scratch and
    // the Oversampling instances are sized to maxBlockSizeSeen, and their
    // bounds checks are jassert-only.
    bool anyVoiceNeedsPrePass = fmEngaged;
    if (! anyVoiceNeedsPrePass && numSamples <= maxBlockSizeSeen)
        for (auto& v : voices)
            if (v.active && v.fmCrossfadeSamplesRemaining > 0) { anyVoiceNeedsPrePass = true; break; }

    if (anyVoiceNeedsPrePass)
    {
        const int factor = 1 << fmOversampleFactorExponent;
        const int osSamples = numSamples * factor;

        // FM Amount per sample, so a drag or a modulation route sweeps the
        // depth instead of stepping it at each block, which phase modulation
        // would turn into a jump in the waveform. Consumed here, so the
        // per-sample loop must not advance it again.
        float* const fmAmountRun = blockScratch.getWritePointer (RowFmAmount);
        for (int i = 0; i < numSamples; ++i)
            fmAmountRun[i] = fmAmount.getNextValue();
        fmAmountConsumed = true;

        // The phase offset every voice reads, in cycles. Zero through a
        // fade-out, where the pre-pass only keeps the decimators fed.
        float* const pm = pmScratch.getWritePointer (0);
        if (fmEngaged)
        {
            // Its history is stale from whenever FM was last on.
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

        // 12-TET, A4=440Hz, plus Coarse/Fine Tune and the wheel, one
        // block-level snapshot for the whole pre-pass.
        const double tuneSemitones = (double) coarseTune.getCurrentValue()
                                   + (double) fineTune.getCurrentValue() / 100.0 + pitchBendSemitones;
        const double detuneCents = (double) unisonDetuneCents.getCurrentValue();
        const double blockPulseWidth = (double) pulseWidth.getCurrentValue();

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
                const double semitones = (v.pitch - 69.0) + tuneSemitones + spreadFraction * detuneCents / 100.0
                                       + driftCents[(size_t) voiceIdx][(size_t) u] / 100.0;
                const double increment = clampIncrement (440.0 * std::pow (2.0, semitones / 12.0) / currentSampleRate);
                fmIncrement[(size_t) voiceIdx][(size_t) u] = increment;
                const double osIncrement = increment / (double) factor;

                // A copy: the per-sample loop advances the real carrier.
                double ph = v.unisonPhase[(size_t) u];
                double previousOffset = (double) lastPmOffset;

                for (int k = 0; k < osSamples; ++k)
                {
                    const double offset = (double) pm[k];
                    double rendered = ph + offset;
                    rendered -= std::floor (rendered);
                    if (rendered >= 1.0)
                        rendered = 0.0;   // a tiny negative sum rounds up to exactly 1

                    // PolyBLEP's window is the real phase step into this
                    // sample, which the modulation can widen, shrink or
                    // reverse. abs() keeps the window positive, and the
                    // floor avoids dividing by ~0 where it cancels the
                    // carrier's own step.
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
                std::copy (genL, genL + osSamples, genR);   // keeps the right decimator warm
            }

            // processSamplesDown takes a non-const lvalue reference, so the
            // sub-block view needs a name.
            auto downBlock = genBlock.getSubBlock (0, (size_t) numSamples);
            os.processSamplesDown (downBlock);
            fmOutL[(size_t) voiceIdx] = genBlock.getChannelPointer (0);
            fmOutR[(size_t) voiceIdx] = genBlock.getChannelPointer (1);

            if (fmEngaged && ! v.fmOversamplerWarm)
            {
                // Its output is discarded this block; the fade-in starts next.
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

    // Plain path pitch cache: coarse/fine/detune are smoothed and static
    // most blocks, so std::pow runs once per voice and sub-oscillator here
    // instead of every sample. Recomputed again whenever a note-on or the
    // wheel changes a voice's pitch mid-block (handleMidiUpTo), since a
    // freshly triggered voice must not play its previous note's pitch. A
    // voice whose FM trajectory a note-on just replaced falls back to this
    // path too. Osc B and the Sub get theirs only while they render.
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

            // Only a sounding voice ever reads its entry, and a voice can
            // only become active through a note-on, which re-runs this.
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

    // DESIGN NOTE, per-sample pitch: whenever pitch moves inside this block
    // - a router ramp or a smoother still gliding on Coarse/Fine/Detune or
    // B's tuning, a voice mid-glide, or MIDI that may start a glide - every
    // plain increment is recomputed per sample on the general loop. One
    // exp2 per voice and sample gives the base increment; unison detune,
    // drift and B's offset are ratios on top, the detune and B ones per
    // sample only while they move. This closes status.md's old known gap:
    // a knob drag or a Low quality route used to step pitch once per block.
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

    // One sample of a voice's envelope. Returns false when the voice just
    // finished its Release: it is now inactive and renders nothing for this
    // sample or any later one. Shared by both render paths below.
    auto advanceEnvelope = [&] (Voice& v) -> bool
    {
        // A retrigger's new velocity glides in at the Sustain glide rate.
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
            // The Attack/Decay/Sustain knobs are bypassed entirely - a
            // voice just ramps to full level on the fixed declick rate
            // and holds there (Attack/Decay/Sustain all collapse into
            // this one branch; a voice already at 1.0 just stays
            // there). Release still runs, on the same fixed rate rather
            // than the user's Release knob - see alwaysOnRateInc's own
            // comment above.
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
                // Sustain was raised above the level mid-Decay. The Sustain
                // stage glides up to it rather than this snapping there.
                v.phase = EnvelopePhase::Sustain;
            }
        }
        else if (v.phase == EnvelopePhase::Sustain)
        {
            // Glides to a changed Sustain instead of jumping: the knob is a
            // plain atomic read once per block, so a drag or a modulation
            // route used to step the level at every block boundary.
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

    // Applies every MIDI event due at or before sample `i`. Returns true if
    // a note-on or the pitch wheel changed some voice's pitch. Shared by
    // both render paths. See the MIDI DESIGN NOTE in the header.
    auto handleMidiUpTo = [&] (int i) -> bool
    {
        bool pitchChanged = false;
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            midiTouched = true;
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn())
            {
                // Always On with the transport stopped would release this
                // voice again on the next block: a ~10 ms blip, never useful.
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
                // 0..16383, centre 8192. Up and down reach the same range.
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
                // Always On: see handleNoteOff's own comment - a mass
                // note-off is still a note-off, so it doesn't gate the
                // always-on voice either.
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
                // A panic: every voice cut on the spot, Always On included.
                // The click is the accepted cost of a hard stop.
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

    // DESIGN NOTE, block render path: the per-sample loop further below
    // walks every voice and every unison sub-oscillator once per SAMPLE,
    // through a waveform switch and the FM blend bookkeeping. With no FM
    // pre-pass this block, that is all overhead: each sub-oscillator is an
    // independent recurrence. This path renders the same block voice by
    // voice instead, one tight loop per sub-oscillator (renderPlainRun),
    // cutting the block only where a MIDI event lands so events stay
    // sample-accurate.
    //
    // It is bit-identical to the per-sample loop, by construction and by
    // test (OscillatorProcessorTests' render path parity test, which
    // forces the per-sample loop through forceGeneralRenderPath and
    // compares every sample). Each float is produced by the same
    // operations in the same order: sub-oscillators summed in index order,
    // each through its Spread/Blend weights when weighted, then the unison
    // gain, the layer mix, velocity and envelope, voices summed into the
    // mix in index order, then gain/pan. Only the loop nesting changed.
    //
    // Excluded, and left on the per-sample loop:
    //   - any block with an FM pre-pass (engaged, warming or crossfading);
    //   - per-sample pitch (see its DESIGN NOTE above);
    //   - Noise on A, or on a rendering B, whose voices share one
    //     juce::Random, so its output depends on the order the voices draw
    //     from it;
    //   - a block larger than prepareToPlay() sized the scratch for.
    const bool noiseInBlock = wave == Waveform::Noise || (bOn && bWave == Waveform::Noise);
    const bool useBlockPath = ! anyVoiceNeedsPrePass && ! perSamplePitch && ! noiseInBlock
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

        // The smoothers advance once per sample whatever the voices do.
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

        // One oscillator's unison subs (A, or B) for `count` samples from
        // `pos`, summed into dstL (and dstR when weighted) un-normalised.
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

            // The next event is strictly after `pos` now.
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

                // The envelope first: it decides how many samples of this
                // segment the voice lives for.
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

            // The pitch smoothers advance segment by segment, not up front:
            // a note-on's recomputeNonFmIncrement() reads their current
            // value, which has to be the value as of that note-on's sample.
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
            // Sample-accurate MIDI, the same merged shape SamplerProcessor
            // and LfoProcessor use: batching a block's events to sample 0
            // would collapse a note-off and a same-pitch note-on into one
            // instant, the new note doubling up over the old one's tail.
            //
            // A note-on or a wheel move changes some voice's pitch, so the
            // plain pitch cache is refreshed before this sample reads it.
            if (handleMidiUpTo (i))
                recomputeNonFmIncrement();
            if (midiTouched)
            {
                gateNow = computeGate();
                midiTouched = false;
            }

            const auto g = gain.getNextValue();
            const auto p = pan.getNextValue();
            const auto coarse = coarseTune.getNextValue();
            const auto fine = fineTune.getNextValue();
            const auto pw = pulseWidth.getNextValue();
            const auto detuneCents = unisonDetuneCents.getNextValue();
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

                // A note-on since the pre-pass that gave this voice a new
                // trajectory cleared fmOversamplerWarm (handleNoteOn), so
                // the voice drops back to the plain render.
                const FmRender mode = v.fmOversamplerWarm ? fmRender[(size_t) voiceIdx] : FmRender::None;

                const double base = perSamplePitch
                    ? 440.0 * std::exp2 (((v.pitch - 69.0) + (double) coarse + (double) fine / 100.0 + pitchBendSemitones) / 12.0)
                          / currentSampleRate
                    : 0.0;
                const auto& drifts = driftRatio[(size_t) voiceIdx];

                // One oscillator's unison stack this sample, normalised,
                // into outL (and outR when weighted). `render` false only
                // advances the phases.
                auto stack = [&] (Waveform w, std::array<double, (size_t) maxUnisonVoices>& phases,
                                  auto incrementForSub, bool render, float& outL, float& outR)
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
                        if (ph >= 1.0)
                            ph -= std::floor (ph);
                    }
                    outL = sumL * ug;
                    outR = sumR * ug;
                };

                float aL = 0.0f, aR = 0.0f;

                if (mode == FmRender::None)
                {
                    // Symmetric unison spread around the voice's pitch, see
                    // recomputeNonFmIncrement.
                    stack (wave, v.unisonPhase,
                           [&] (int u) { return perSamplePitch ? clampIncrement (base * detuneRatio[(size_t) u] * drifts[(size_t) u])
                                                               : nonFmIncrement[(size_t) voiceIdx][(size_t) u]; },
                           true, aL, aR);
                }
                else
                {
                    // The pre-pass rendered the FM side from this carrier at
                    // its block-start pitch, so the carrier advances at that
                    // pitch here too. The plain side renders only where it
                    // is heard.
                    const bool crossfading = i < fmCrossfadeCount[(size_t) voiceIdx];
                    const bool plainHeard = mode == FmRender::Warming || mode == FmRender::FadeOut || crossfading;

                    float plainL = 0.0f, plainR = 0.0f;
                    stack (wave, v.unisonPhase,
                           [&] (int u) { return fmIncrement[(size_t) voiceIdx][(size_t) u]; },
                           plainHeard, plainL, plainR);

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
                    if (bOn)
                        stack (bWave, v.bPhase,
                               [&] (int u) { return perSamplePitch ? clampIncrement (base * bRatio * detuneRatio[(size_t) u] * drifts[(size_t) u])
                                                                   : nonFmIncrementB[(size_t) voiceIdx][(size_t) u]; },
                               true, bL, bR);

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

    // UI envelope readout - see getCurrentEnvelopeLevel()'s doc comment.
    // Picks the newest-triggered still-active voice by voiceOrder; -1 when
    // none is active.
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && (newest == nullptr || v.voiceOrder > newest->voiceOrder))
            newest = &v;

    currentEnvelopeLevel.store (newest != nullptr ? newest->envelopeLevel : -1.0f,
                                 std::memory_order_relaxed);
}

} // namespace loom
