#include "SaturationProcessor.h"

#include "CurveLfoProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    constexpr float modeCrossfadeSeconds = 0.02f;
    constexpr float engineFadeSeconds = 0.002f;
    constexpr float dcBlockerHz = 5.0f;
    constexpr float sagAttackSeconds = 0.08f;
    constexpr float sagReleaseSeconds = 0.3f;
    constexpr float gateAttackSeconds = 0.001f;
    constexpr float gateHoldSeconds = 0.02f;
    constexpr float gateReleaseSeconds = 0.08f;
    constexpr float gateDetectorDecaySeconds = 0.01f;
    constexpr float autoGainSmoothSeconds = 0.05f;
    // Matches Compressor and LevelTap RMS integration.
    constexpr float rmsSmoothingSeconds = 0.3f;
    // +-24 dB, as linear gain.
    const float autoGainMax = juce::Decibels::decibelsToGain (24.0f);
    const float autoGainMin = 1.0f / autoGainMax;
    // -70 dBFS as mean square: Auto Gain freezes below.
    constexpr float autoGainFreezeMs = 1.0e-7f;
    constexpr float dynamicsMaxDb = 24.0f;
    constexpr float sagMaxDriveDropDb = 12.0f;
    constexpr float sagMaxBiasShift = 0.25f;

    // A one-pole coefficient for time constant `seconds`.
    float timeConstantCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;
        return 1.0f - (float) std::exp (-1.0 / (seconds * sampleRate));
    }

    // Reaches 0.1% after `seconds`, like the compressor.
    float windowCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;
        return 1.0f - (float) std::pow (0.001, 1.0 / juce::jmax (1.0, seconds * sampleRate));
    }

    float foldTriangle (float x) noexcept
    {
        // Period 4, identity on [-1, 1]: 0 -> 0, 1 -> 1, 3 -> -1.
        const float v = x + 1.0f;
        const float m = v - 4.0f * std::floor (v * 0.25f);
        return 1.0f - std::abs (m - 2.0f);
    }

    juce::dsp::Oversampling<float>::FilterType filterTypeFor (int osFilter) noexcept
    {
        return osFilter == (int) SaturationProcessor::OsFilter::Fir
                   ? juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple
                   : juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR;
    }
}

const SaturationProcessor::ParamSpec* SaturationProcessor::findParamSpec (uint32_t paramId) noexcept
{
    if (paramId < 1 || paramId > (uint32_t) paramCount)
        return nullptr;
    return &paramSpecs[(size_t) paramId - 1];   // paramSpecs is in id order
}

std::vector<CurveLfoPoint> SaturationProcessor::defaultCustomCurve()
{
    return { { 0.0f, -1.0f, -0.5f }, { 0.5f, 0.0f, 0.5f }, { 1.0f, 1.0f, 0.0f } };
}

void SaturationProcessor::rasterizeCustomCurve (const CurveLfoPoint* points, int count, CustomTable& table) noexcept
{
    for (int i = 0; i <= customTableSize; ++i)
        table[(size_t) i] = juce::jlimit (-1.0f, 1.0f,
                                          evaluateOneShotCurve (points, count, (float) i / (float) customTableSize));
}

namespace
{
template <SaturationProcessor::Mode M>
float shapeFor (float x, float shapeAmount, const float* customTable) noexcept
{
    using Mode = SaturationProcessor::Mode;
    if (! (x == x))
        return 0.0f;   // NaN

    // Keeps pow() and floor() inside float range.
    x = juce::jlimit (-1.0e4f, 1.0e4f, x);
    const float s = juce::jlimit (0.0f, 1.0f, shapeAmount);
    const float a = std::abs (x);
    float y = 0.0f;

    switch (M)
    {
        case Mode::Soft:
        {
            // `x / (1 + |x|^k)^(1/k)`: k 1 gentle, 8 hard.
            const float k = 1.0f + 7.0f * s;
            y = x / std::pow (1.0f + std::pow (a, k), 1.0f / k);
            break;
        }

        case Mode::Hard:
        {
            // Clip at 1 with a quadratic knee, half-width `s`.
            float m;
            if (a <= 1.0f - s)
                m = a;
            else if (a >= 1.0f + s)
                m = 1.0f;
            else
            {
                const float d = a - (1.0f - s);
                m = a - d * d / (4.0f * s);
            }
            y = std::copysign (m, x);
            break;
        }

        case Mode::Tube:
        {
            // Negative half saturates earlier, for even harmonics.
            const float k = 1.0f + 2.0f * s;
            y = x >= 0.0f ? std::tanh (x) : std::tanh (k * x) / k;
            break;
        }

        case Mode::Fuzz:
        {
            // Partial half-wave rectify, then a steep soft clip.
            const float u = x >= 0.0f ? x : x * (1.0f - s);
            y = std::tanh (2.5f * u);
            break;
        }

        case Mode::Fold:
        {
            // Wavefolder. Shape rounds the fold peaks.
            const float t = foldTriangle (x);
            y = t + s * (0.5f * t - 0.5f * t * t * t);
            break;
        }

        case Mode::SineFold:
            y = (1.0f - s) * std::tanh (x) + s * std::sin (juce::MathConstants<float>::halfPi * x);
            break;

        case Mode::Rectify:
        {
            // 0 = half-wave, 1 = full-wave, then a soft clip.
            const float u = x >= 0.0f ? x : -s * x;
            y = std::tanh (u);
            break;
        }

        case Mode::Crush:
        {
            const float bits = 16.0f - 15.0f * s;
            const float levels = std::exp2 (bits - 1.0f);
            y = std::round (juce::jlimit (-1.0f, 1.0f, x) * levels) / levels;
            break;
        }

        case Mode::Custom:
            y = customTable != nullptr ? sampleOneShotTable (customTable, SaturationProcessor::customTableSize,(x + 1.0f) * 0.5f)
                                       : juce::jlimit (-1.0f, 1.0f, x);
            break;
    }

    return juce::jlimit (-1.0f, 1.0f, y);
}
} // namespace

SaturationProcessor::ShapeFn SaturationProcessor::shapeFnFor (Mode mode) noexcept
{
    switch (mode)
    {
        case Mode::Soft:     return &shapeFor<Mode::Soft>;
        case Mode::Hard:     return &shapeFor<Mode::Hard>;
        case Mode::Tube:     return &shapeFor<Mode::Tube>;
        case Mode::Fuzz:     return &shapeFor<Mode::Fuzz>;
        case Mode::Fold:     return &shapeFor<Mode::Fold>;
        case Mode::SineFold: return &shapeFor<Mode::SineFold>;
        case Mode::Rectify:  return &shapeFor<Mode::Rectify>;
        case Mode::Crush:    return &shapeFor<Mode::Crush>;
        case Mode::Custom:   return &shapeFor<Mode::Custom>;
    }
    return &shapeFor<Mode::Soft>;
}

float SaturationProcessor::shape (Mode mode, float x, float shapeAmount, const float* customTable) noexcept
{
    return shapeFnFor (mode) (x, shapeAmount, customTable);
}

int SaturationProcessor::engineIndexFor (int osIndex, int filter) noexcept
{
    if (osIndex <= 0)
        return -1;
    return (juce::jmin (osIndex, maxOversamplingIndex) - 1) * 2 + (filter == (int) OsFilter::Fir ? 1 : 0);
}

int SaturationProcessor::latencyFor (int osIndex, int filter)
{
    // Measured off a throwaway engine, so latency matches.
    static const std::array<int, (size_t) maxOversamplingIndex> firLatency = []
    {
        std::array<int, (size_t) maxOversamplingIndex> out {};
        for (int i = 0; i < maxOversamplingIndex; ++i)
        {
            juce::dsp::Oversampling<float> os (1, (size_t) i + 1, filterTypeFor ((int) OsFilter::Fir), true, true);
            os.initProcessing (1);
            out[(size_t) i] = (int) std::lround (os.getLatencyInSamples());
        }
        return out;
    }();

    if (osIndex <= 0 || filter != (int) OsFilter::Fir)
        return 0;
    return firLatency[(size_t) juce::jmin (osIndex, maxOversamplingIndex) - 1];
}

int SaturationProcessor::worstLatency()
{
    int worst = 0;
    for (int i = 1; i <= maxOversamplingIndex; ++i)
        worst = juce::jmax (worst, latencyFor (i, (int) OsFilter::Fir));
    return worst;
}

int SaturationProcessor::reportedLatency() const
{
    if (reserveLatency.load (std::memory_order_relaxed))
        return worstLatency();
    return latencyFor (oversamplingIndex.load (std::memory_order_relaxed), osFilter.load (std::memory_order_relaxed));
}

float SaturationProcessor::dcBlockerPole (double sampleRate) noexcept
{
    if (sampleRate <= 0.0)
        return 0.9995f;
    return (float) std::exp (-juce::MathConstants<double>::twoPi * dcBlockerHz / sampleRate);
}

SaturationProcessor::SaturationProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withInput ("Key", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    for (const auto& spec : paramSpecs)
        setParamValue (spec.id, spec.defaultValue);

    // Defaults land as the starting value. Not a ramp from 0.
    for (const auto& spec : paramSpecs)
    {
        if (spec.stepped)
            continue;
        auto& p = params[(size_t) spec.id];
        p.setCurrentAndTargetValue (p.getTargetValue());
    }

    const auto defaults = defaultCustomCurve();
    rasterizeCustomCurve (defaults.data(), (int) defaults.size(), lastCustomTable);
    customTables.writeBuffer() = lastCustomTable;
    customTables.publish();
}

void SaturationProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    maxBlock = juce::jmax (1, samplesPerBlock);

    for (const auto& spec : paramSpecs)
        if (! spec.stepped)
            params[(size_t) spec.id].prepare (currentSampleRate, maxBlock);

    int maxLatency = 0;
    for (int e = 0; e < engineCount; ++e)
    {
        const int filter = e % 2;
        auto engine = std::make_unique<juce::dsp::Oversampling<float>> (
            (size_t) numChannels, (size_t) (e / 2 + 1), filterTypeFor (filter), true, filter == (int) OsFilter::Fir);
        engine->initProcessing ((size_t) maxBlock);
        engine->reset();
        engineLatency[(size_t) e] = filter == (int) OsFilter::Fir ? (int) std::lround (engine->getLatencyInSamples()) : 0;
        maxLatency = juce::jmax (maxLatency, engineLatency[(size_t) e]);
        engines[(size_t) e] = std::move (engine);
    }

    work.setSize (numChannels, maxBlock, false, true, false);
    dryBuffer.setSize (numChannels, maxBlock, false, true, false);
    lowBuffer.setSize (numChannels, maxBlock, false, true, false);
    dynDb.assign ((size_t) maxBlock, 0.0f);
    gateGain.assign ((size_t) maxBlock, 1.0f);

    crossover.setType (juce::dsp::LinkwitzRileyFilterType::lowpass);
    crossover.prepare ({ currentSampleRate, (juce::uint32) maxBlock, (juce::uint32) numChannels });

    delayCapacity = maxLatency + 1;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        dryDelay[(size_t) ch].assign ((size_t) delayCapacity, 0.0f);
        lowDelay[(size_t) ch].assign ((size_t) delayCapacity, 0.0f);
    }

    reservedSamples = worstLatency();
    padCapacity = reservedSamples + 1;
    for (auto& ring : padRing)
        ring.assign ((size_t) padCapacity, 0.0f);
    padWrite = 0;
    inputPad = 0;
    activeReserve = false;

    dcPole = dcBlockerPole (currentSampleRate);
    sagAttack = timeConstantCoeff (currentSampleRate, sagAttackSeconds);
    sagRelease = timeConstantCoeff (currentSampleRate, sagReleaseSeconds);
    gateAttack = timeConstantCoeff (currentSampleRate, gateAttackSeconds);
    gateRelease = timeConstantCoeff (currentSampleRate, gateReleaseSeconds);
    gateEnvRelease = 1.0f - timeConstantCoeff (currentSampleRate, gateDetectorDecaySeconds);
    gateHoldSamples = (int) std::lround (gateHoldSeconds * currentSampleRate);
    rmsCoeff = windowCoeff (currentSampleRate, rmsSmoothingSeconds);
    autoGainSmooth = timeConstantCoeff (currentSampleRate, autoGainSmoothSeconds);
    modeFadeStep = 1.0f / juce::jmax (1.0f, modeCrossfadeSeconds * (float) currentSampleRate);
    engineFadeStep = 1.0f / juce::jmax (1.0f, engineFadeSeconds * (float) currentSampleRate);

    resetDspState();

    slotA = { (Mode) modeATarget.load (std::memory_order_relaxed), (Mode) modeATarget.load (std::memory_order_relaxed), 1.0f };
    slotB = { (Mode) modeBTarget.load (std::memory_order_relaxed), (Mode) modeBTarget.load (std::memory_order_relaxed), 1.0f };

    activeEngine = -2;
    activeLatency = 0;
    engineFade = EngineFade::None;
    engineGain = 1.0f;
    pendingEngine = -1;
    engineHold = 0;

    setLatencySamples (reportedLatency());
}

void SaturationProcessor::resetDspState() noexcept
{
    crossover.reset();
    emphasisPre.reset();
    emphasisPost.reset();
    toneFilter.reset();
    emphasisActive = false;
    toneActive = false;
    lowKeepActive = false;

    for (auto& line : dryDelay)
        std::fill (line.begin(), line.end(), 0.0f);
    for (auto& line : lowDelay)
        std::fill (line.begin(), line.end(), 0.0f);
    delayWrite = 0;

    dcX1.fill (0.0f);
    dcY1.fill (0.0f);
    crushHeld.fill (0.0f);
    crushPhase = 1.0;
    fbLp.fill (0.0f);
    fbOut.fill (0.0f);

    dynEnv = 0.0f;
    sagEnv = 0.0f;
    gateEnv = 0.0f;
    gateGainState = 1.0f;
    gateHoldCounter = 0;
    inMs = 0.0f;
    wetMs = 0.0f;
    autoGain = 1.0f;
}

void SaturationProcessor::releaseResources()
{
    for (auto& engine : engines)
        if (engine != nullptr)
            engine->reset();
}

bool SaturationProcessor::syncLatencyToSettings (bool reserve)
{
    reserveLatency.store (reserve, std::memory_order_relaxed);
    const auto samples = reportedLatency();
    if (samples == getLatencySamples())
        return false;

    setLatencySamples (samples);
    return true;
}

void SaturationProcessor::setCustomCurve (const std::vector<CurveLfoPoint>& points)
{
    if (points.empty())
        return;

    const int count = juce::jmin ((int) points.size(), CurveLfoProcessor::maxPoints);
    rasterizeCustomCurve (points.data(), count, lastCustomTable);
    customTables.writeBuffer() = lastCustomTable;
    customTables.publish();
}

SaturationProcessor::LiveReadout SaturationProcessor::takeLiveReadout() noexcept
{
    LiveReadout r;
    r.inputPeak = inputPeak.exchange (0.0f, std::memory_order_relaxed);
    r.outputPeak = outputPeak.exchange (0.0f, std::memory_order_relaxed);
    r.shaperPeak = shaperPeak.exchange (0.0f, std::memory_order_relaxed);
    r.autoGainDb = autoGainDbReadout.load (std::memory_order_relaxed);
    return r;
}

void SaturationProcessor::computeTransferCurve (TransferCurve& out) const
{
    const auto modeA = (Mode) liveModeA.load (std::memory_order_relaxed);
    const auto modeB = (Mode) liveModeB.load (std::memory_order_relaxed);
    const float drive = juce::Decibels::decibelsToGain (liveDriveDb.load (std::memory_order_relaxed));
    const float bias = liveBias.load (std::memory_order_relaxed);
    const float shapeA = liveShapeA.load (std::memory_order_relaxed);
    const float shapeB = liveShapeB.load (std::memory_order_relaxed);
    const float morph = liveMorph.load (std::memory_order_relaxed);
    // Message thread: the writer's own copy, never a TripleBuffer slot.
    const float* table = lastCustomTable.data();

    const auto blend = [&] (float x)
    {
        float y = 0.0f;
        if (morph < 1.0f)
            y += (1.0f - morph) * shape (modeA, x, shapeA, table);
        if (morph > 0.0f)
            y += morph * shape (modeB, x, shapeB, table);
        return y;
    };

    const float dc = blend (drive * bias);
    for (int i = 0; i < transferPointCount; ++i)
    {
        const float in = -1.0f + 2.0f * (float) i / (float) (transferPointCount - 1);
        out[(size_t) i] = juce::jlimit (-2.0f, 2.0f, blend (drive * (in + bias)) - dc);
    }
}

std::vector<float> SaturationProcessor::sampleModeA (int count) const
{
    const auto mode = (Mode) modeATarget.load (std::memory_order_relaxed);
    const float shapeA = liveShapeA.load (std::memory_order_relaxed);
    const float* table = lastCustomTable.data();   // message thread, the writer's own copy

    std::vector<float> out ((size_t) juce::jmax (2, count));
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = shape (mode, -1.0f + 2.0f * (float) i / (float) (out.size() - 1), shapeA, table);
    return out;
}

void SaturationProcessor::swapEngine (int newEngine, bool reserve) noexcept
{
    activeEngine = newEngine;
    if (newEngine >= 0)
        engines[(size_t) newEngine]->reset();
    activeLatency = newEngine >= 0 ? engineLatency[(size_t) newEngine] : 0;
    activeReserve = reserve;
    inputPad = reserve ? juce::jlimit (0, padCapacity - 1, reservedSamples - activeLatency) : 0;
    // A loop tuned for the old rate would ring.
    fbLp.fill (0.0f);
    fbOut.fill (0.0f);
}

void SaturationProcessor::padInput (float* const* data, int numSamples) noexcept
{
    // Always fed, so a new pad reads real input.
    for (int i = 0; i < numSamples; ++i)
    {
        auto readPos = padWrite - inputPad;
        if (readPos < 0)
            readPos += padCapacity;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto& ring = padRing[(size_t) ch];
            ring[(size_t) padWrite] = data[ch][i];
            data[ch][i] = ring[(size_t) readPos];
        }
        if (++padWrite >= padCapacity)
            padWrite = 0;
    }
}

void SaturationProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (maxBlock <= 0 || numSamples <= 0)
        return;

    auto mainBus = getBusBuffer (buffer, true, 0);
    auto keyBus = getBusBuffer (buffer, true, 1);
    if (mainBus.getNumChannels() < numChannels)
        return;

    for (const auto& spec : paramSpecs)
        if (! spec.stepped)
            params[(size_t) spec.id].beginBlock();

    customTables.acquireLatest();
    activeCustomTable = customTables.readBuffer().data();

    // Key In detects while wired, silent or not.
    const int keyChannels = juce::jmin (numChannels, keyBus.getNumChannels());
    const bool hasKey = keyChannels > 0 && isKeyInputWired();

    int done = 0;
    while (done < numSamples)
    {
        const int requested = engineIndexFor (oversamplingIndex.load (std::memory_order_relaxed),
                                              osFilter.load (std::memory_order_relaxed));
        const bool reserve = reserveLatency.load (std::memory_order_relaxed);
        const bool settled = requested == activeEngine && reserve == activeReserve;

        if (activeEngine == -2)
        {
            swapEngine (requested, reserve);   // first block after prepare: no fade
        }
        else if (engineFade == EngineFade::Out)
        {
            pendingEngine = requested;
            if (settled)
                engineFade = EngineFade::In;   // changed back mid-fade
            else if (engineGain <= 0.0f)
            {
                // The pad's jump reaches the output inside the hold.
                swapEngine (pendingEngine, reserve);
                engineHold = activeLatency + (activeEngine >= 0 ? 16 : 0);
                engineFade = EngineFade::In;
            }
        }
        else if (! settled)
        {
            pendingEngine = requested;
            engineFade = EngineFade::Out;
        }

        int length = juce::jmin (numSamples - done, maxBlock);
        // Split the block so the swap is sample-exact.
        if (engineFade == EngineFade::Out)
            length = juce::jmin (length, juce::jmax (1, (int) std::lround (engineGain / engineFadeStep)));

        const float* in[numChannels];
        float* out[numChannels];
        const float* key[numChannels] {};
        for (int ch = 0; ch < numChannels; ++ch)
        {
            in[ch] = mainBus.getReadPointer (ch, done);
            out[ch] = mainBus.getWritePointer (ch, done);
        }
        for (int ch = 0; ch < keyChannels; ++ch)
            key[ch] = keyBus.getReadPointer (ch, done);

        padInput (out, length);
        processChunk (in, key, hasKey ? keyChannels : 0, out, length);
        done += length;
    }
}

void SaturationProcessor::updateBlockFilters (int numSamples) noexcept
{
    // Block-rate params, see the DESIGN NOTE.
    const auto blockValue = [this, numSamples] (uint32_t id)
    {
        auto& p = params[(size_t) id];
        const float v = p.getNextValue();
        p.skip (numSamples - 1);
        return v;
    };

    const double sr = currentSampleRate;
    const double nyquistGuard = sr * 0.45;

    // Tone: 2-pole Butterworth low-pass, bypassed at its 20 kHz end.
    const float tone = blockValue (toneParamId);
    const bool toneOn = tone < toneOffHz - 0.5f;
    if (toneOn)
    {
        const double w0 = juce::MathConstants<double>::twoPi * juce::jmin ((double) tone, nyquistGuard) / sr;
        const double cosw = std::cos (w0);
        const double alpha = std::sin (w0) / juce::MathConstants<double>::sqrt2;   // sin / 2Q, Q = 1/sqrt2
        const double a0 = 1.0 + alpha;
        toneFilter.b0 = (float) ((1.0 - cosw) * 0.5 / a0);
        toneFilter.b1 = (float) ((1.0 - cosw) / a0);
        toneFilter.b2 = toneFilter.b0;
        toneFilter.a1 = (float) (-2.0 * cosw / a0);
        toneFilter.a2 = (float) ((1.0 - alpha) / a0);
        if (! toneActive)
            toneFilter.reset();
    }
    toneActive = toneOn;

    // High shelf, inverted after the shaper.
    // Both are minimum phase, so they cancel.
    const float emphasisDb = blockValue (emphasisParamId);
    const float emphasisFreq = blockValue (emphasisFreqParamId);
    const bool emphasisOn = std::abs (emphasisDb) > 1.0e-3f;
    if (emphasisOn)
    {
        const double A = std::pow (10.0, (double) emphasisDb / 40.0);
        const double w0 = juce::MathConstants<double>::twoPi * juce::jmin ((double) emphasisFreq, nyquistGuard) / sr;
        const double cosw = std::cos (w0);
        const double alpha = std::sin (w0) / 2.0 * juce::MathConstants<double>::sqrt2;
        const double sqrtA2alpha = 2.0 * std::sqrt (A) * alpha;
        const double b0 = A * ((A + 1.0) + (A - 1.0) * cosw + sqrtA2alpha);
        const double b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw);
        const double b2 = A * ((A + 1.0) + (A - 1.0) * cosw - sqrtA2alpha);
        const double a0 = (A + 1.0) - (A - 1.0) * cosw + sqrtA2alpha;
        const double a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw);
        const double a2 = (A + 1.0) - (A - 1.0) * cosw - sqrtA2alpha;

        emphasisPre.b0 = (float) (b0 / a0);
        emphasisPre.b1 = (float) (b1 / a0);
        emphasisPre.b2 = (float) (b2 / a0);
        emphasisPre.a1 = (float) (a1 / a0);
        emphasisPre.a2 = (float) (a2 / a0);

        emphasisPost.b0 = (float) (a0 / b0);
        emphasisPost.b1 = (float) (a1 / b0);
        emphasisPost.b2 = (float) (a2 / b0);
        emphasisPost.a1 = (float) (b1 / b0);
        emphasisPost.a2 = (float) (b2 / b0);

        if (! emphasisActive)
        {
            emphasisPre.reset();
            emphasisPost.reset();
        }
    }
    emphasisActive = emphasisOn;

    // Low Keep: the crossover only runs while engaged, from clean state.
    const float lowKeep = blockValue (lowKeepParamId);
    const bool lowKeepOn = lowKeep > lowKeepOffHz + 1.0e-3f;
    if (lowKeepOn)
    {
        crossover.setCutoffFrequency (juce::jlimit (lowKeepOffHz, 500.0f, lowKeep));
        if (! lowKeepActive)
            crossover.reset();
    }
    lowKeepActive = lowKeepOn;

    const int factor = activeEngine >= 0 ? (int) engines[(size_t) activeEngine]->getOversamplingFactor() : 1;
    const float feedbackTone = blockValue (feedbackToneParamId);
    const double osRate = sr * (double) factor;
    fbCoeff = (float) (1.0 - std::exp (-juce::MathConstants<double>::twoPi
                                       * juce::jmin ((double) feedbackTone, osRate * 0.45) / osRate));

    const float crushRate = blockValue (crushRateParamId);
    crushActive = crushRate < crushRateOffHz - 0.5f && (double) crushRate < sr;
    crushIncrement = (double) crushRate / sr;

    const float response = blockValue (responseParamId);
    dynCoeff = timeConstantCoeff (sr, response * 0.001f);
}

void SaturationProcessor::runShaper (float* const* data, int numBaseSamples, int factor) noexcept
{
    auto& morphP = params[morphParamId];
    auto& driveP = params[driveParamId];
    auto& shapeAP = params[shapeAParamId];
    auto& shapeBP = params[shapeBParamId];
    auto& biasP = params[biasParamId];
    auto& spreadP = params[spreadParamId];
    auto& feedbackP = params[feedbackParamId];
    auto& sagP = params[sagParamId];

    // A mode change crossfades only from settled slots.
    const auto pickUp = [] (ModeSlot& slot, const std::atomic<int>& target)
    {
        const auto wanted = (Mode) target.load (std::memory_order_relaxed);
        if (slot.fade >= 1.0f && wanted != slot.current)
        {
            slot.previous = slot.current;
            slot.current = wanted;
            slot.fade = 0.0f;
        }
    };
    pickUp (slotA, modeATarget);
    pickUp (slotB, modeBTarget);
    slotA.bindShapers();
    slotB.bindShapers();

    const float* table = activeCustomTable;
    const float subSampleNorm = 1.0f / (float) (factor * numChannels);
    float peak = 0.0f;
    float morph = 0.0f, driveDb = 0.0f, shapeA = 0.0f, shapeB = 0.0f, biasOut = 0.0f;

    for (int i = 0; i < numBaseSamples; ++i)
    {
        morph = morphP.getNextValue();
        driveDb = driveP.getNextValue();
        shapeA = shapeAP.getNextValue();
        shapeB = shapeBP.getNextValue();
        const float bias = biasP.getNextValue();
        const float spread = spreadP.getNextValue();
        const float feedback = feedbackP.getNextValue();
        const float sag = sagP.getNextValue();

        // Sag pulls drive and bias down under load.
        const float sagLevel = sag > 0.0f ? juce::jmin (1.0f, std::sqrt (sagEnv)) * sag : 0.0f;
        // Convert only when the total moved.
        const float totalDb = driveDb + dynDb[(size_t) i] - sagMaxDriveDropDb * sagLevel;
        if (totalDb != cachedDriveDb)
        {
            cachedDriveDb = totalDb;
            cachedDriveGain = juce::Decibels::decibelsToGain (totalDb);
        }
        const float drive = cachedDriveGain;
        const float b = bias - sagMaxBiasShift * sagLevel;
        biasOut = b;

        const float channelDrive[numChannels] = { drive * (1.0f + 0.5f * spread), drive * (1.0f - 0.5f * spread) };

        if (slotA.fade < 1.0f)
            slotA.fade = juce::jmin (1.0f, slotA.fade + modeFadeStep);
        if (slotB.fade < 1.0f)
            slotB.fade = juce::jmin (1.0f, slotB.fade + modeFadeStep);

        const bool useA = morph < 1.0f;
        const bool useB = morph > 0.0f;
        const float wA = 1.0f - morph;

        const auto blend = [&] (float x)
        {
            float y = 0.0f;
            if (useA)
                y += wA * slotA.evaluate (x, shapeA, table);
            if (useB)
                y += morph * slotB.evaluate (x, shapeB, table);
            return y;
        };

        float dc[numChannels];
        for (int ch = 0; ch < numChannels; ++ch)
            dc[ch] = blend (channelDrive[ch] * b);

        float power = 0.0f;
        for (int k = 0; k < factor; ++k)
        {
            const int idx = i * factor + k;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const float x = channelDrive[ch] * (data[ch][idx] + fbOut[(size_t) ch] + b);
                peak = juce::jmax (peak, std::abs (x));
                const float y = blend (x) - dc[ch];
                fbLp[(size_t) ch] += (y - fbLp[(size_t) ch]) * fbCoeff;
                fbOut[(size_t) ch] = fbLp[(size_t) ch] * feedback;
                data[ch][idx] = y;
                power += y * y;
            }
        }

        const float ms = power * subSampleNorm;
        sagEnv += (ms - sagEnv) * (ms > sagEnv ? sagAttack : sagRelease);
    }

    liveMorph.store (morph, std::memory_order_relaxed);
    liveDriveDb.store (driveDb, std::memory_order_relaxed);
    liveShapeA.store (shapeA, std::memory_order_relaxed);
    liveShapeB.store (shapeB, std::memory_order_relaxed);
    liveBias.store (biasOut, std::memory_order_relaxed);
    liveModeA.store ((int) slotA.current, std::memory_order_relaxed);
    liveModeB.store ((int) slotB.current, std::memory_order_relaxed);

    const float clampedPeak = juce::jmin (peak, 1.0e4f);
    if (clampedPeak > shaperPeak.load (std::memory_order_relaxed))
        shaperPeak.store (clampedPeak, std::memory_order_relaxed);
}

void SaturationProcessor::processChunk (const float* const* in, const float* const* key, int keyChannels,
                                        float* const* out, int numSamples) noexcept
{
    updateBlockFilters (numSamples);

    auto& inputGainP = params[inputGainParamId];
    auto& dynamicsP = params[dynamicsParamId];
    auto& gateP = params[gateParamId];
    auto& mixP = params[mixParamId];
    auto& outputGainP = params[outputGainParamId];

    float* dry[numChannels];
    float* low[numChannels];
    float* wet[numChannels];
    for (int ch = 0; ch < numChannels; ++ch)
    {
        dry[ch] = dryBuffer.getWritePointer (ch);
        low[ch] = lowBuffer.getWritePointer (ch);
        wet[ch] = work.getWritePointer (ch);
    }

    // --- Input gain, base-rate detectors --------------------------------
    float peakIn = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        const float ig = inputGainP.getNextValue();
        float mainLevel = 0.0f;
        float sumSquares = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            // NaN fails the test too, sparing filter state.
            const float raw = in[ch][i] * ig;
            const float d = std::abs (raw) < 1.0e9f ? raw : 0.0f;
            dry[ch][i] = d;
            mainLevel = juce::jmax (mainLevel, std::abs (d));
            sumSquares += d * d;
        }
        inMs += (sumSquares / (float) numChannels - inMs) * rmsCoeff;
        peakIn = juce::jmax (peakIn, mainLevel);

        float detector = mainLevel;
        if (keyChannels > 0)
        {
            detector = 0.0f;
            for (int ch = 0; ch < keyChannels; ++ch)
                detector = juce::jmax (detector, std::abs (key[ch][i]));
            if (! std::isfinite (detector))
                detector = 0.0f;
        }

        dynEnv += (detector - dynEnv) * dynCoeff;
        const float dynamics = dynamicsP.getNextValue();
        if (dynamics != 0.0f)
        {
            const float envDb = juce::Decibels::gainToDecibels (dynEnv, -100.0f);
            dynDb[(size_t) i] = dynamics * dynamicsMaxDb * juce::jlimit (0.0f, 1.0f, (envDb + 60.0f) / 60.0f);
        }
        else
        {
            dynDb[(size_t) i] = 0.0f;
        }

        const float gateDb = gateP.getNextValue();
        gateEnv = juce::jmax (detector, gateEnv * gateEnvRelease);
        if (gateDb <= gateOffDb + 1.0e-3f)
        {
            gateGainState = 1.0f;
            gateHoldCounter = 0;
        }
        else if (gateEnv >= gateThresholdFor (gateDb))
        {
            gateHoldCounter = gateHoldSamples;
            gateGainState += (1.0f - gateGainState) * gateAttack;
        }
        else if (gateHoldCounter > 0)
        {
            --gateHoldCounter;
        }
        else
        {
            gateGainState -= gateGainState * gateRelease;
        }
        gateGain[(size_t) i] = gateGainState;
    }
    if (peakIn > inputPeak.load (std::memory_order_relaxed))
        inputPeak.store (peakIn, std::memory_order_relaxed);

    // --- Low Keep split ------------------------------------------------------
    if (lowKeepActive)
    {
        for (int ch = 0; ch < numChannels; ++ch)
            for (int i = 0; i < numSamples; ++i)
                crossover.processSample (ch, dry[ch][i], low[ch][i], wet[ch][i]);
        crossover.snapToZero();
    }
    else
    {
        for (int ch = 0; ch < numChannels; ++ch)
        {
            std::copy (dry[ch], dry[ch] + numSamples, wet[ch]);
            std::fill (low[ch], low[ch] + numSamples, 0.0f);
        }
    }

    const bool midSide = stereoMode.load (std::memory_order_relaxed) == (int) StereoMode::MidSide;
    if (midSide)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float l = wet[0][i];
            const float r = wet[1][i];
            wet[0][i] = 0.5f * (l + r);
            wet[1][i] = 0.5f * (l - r);
        }
    }

    if (emphasisActive)
        for (int ch = 0; ch < numChannels; ++ch)
            for (int i = 0; i < numSamples; ++i)
                wet[ch][i] = emphasisPre.process (ch, wet[ch][i]);

    // --- Shaper, oversampled ----------------------------------------------------
    if (activeEngine >= 0)
    {
        auto& engine = *engines[(size_t) activeEngine];
        juce::dsp::AudioBlock<float> block (work.getArrayOfWritePointers(), (size_t) numChannels, (size_t) numSamples);
        auto osBlock = engine.processSamplesUp (juce::dsp::AudioBlock<const float> (block));
        float* os[numChannels] = { osBlock.getChannelPointer (0), osBlock.getChannelPointer (1) };
        runShaper (os, numSamples, (int) engine.getOversamplingFactor());
        engine.processSamplesDown (block);
    }
    else
    {
        runShaper (wet, numSamples, 1);
    }

    // --- Post chain, mix, output -------------------------------------------------
    const bool autoGainOn = autoGainEnabled.load (std::memory_order_relaxed);
    float peakOut = 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        if (crushActive)
        {
            crushPhase += crushIncrement;
        }
        const bool latch = crushActive && crushPhase >= 1.0;
        if (latch)
            crushPhase -= std::floor (crushPhase);

        float v[numChannels];
        for (int ch = 0; ch < numChannels; ++ch)
        {
            float s = wet[ch][i];
            if (emphasisActive)
                s = emphasisPost.process (ch, s);

            const float blocked = s - dcX1[(size_t) ch] + dcPole * dcY1[(size_t) ch];
            dcX1[(size_t) ch] = s;
            dcY1[(size_t) ch] = blocked;
            s = blocked;

            if (toneActive)
                s = toneFilter.process (ch, s);

            if (crushActive)
            {
                if (latch)
                    crushHeld[(size_t) ch] = s;
                s = crushHeld[(size_t) ch];
            }

            v[ch] = s * gateGain[(size_t) i];
        }

        if (midSide)
        {
            const float m = v[0];
            const float s = v[1];
            v[0] = m + s;
            v[1] = m - s;
        }

        // Dry and low band through the same latency-matched delay.
        int readPos = delayWrite - activeLatency;
        if (readPos < 0)
            readPos += delayCapacity;
        float dryDelayed[numChannels];
        float wetSquares = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            dryDelay[(size_t) ch][(size_t) delayWrite] = dry[ch][i];
            lowDelay[(size_t) ch][(size_t) delayWrite] = low[ch][i];
            dryDelayed[ch] = dryDelay[(size_t) ch][(size_t) readPos];
            v[ch] += lowDelay[(size_t) ch][(size_t) readPos];
            wetSquares += v[ch] * v[ch];
        }
        if (++delayWrite >= delayCapacity)
            delayWrite = 0;

        // Auto Gain: wet RMS chases input RMS, frozen in silence.
        wetMs += (wetSquares / (float) numChannels - wetMs) * rmsCoeff;
        float target = 1.0f;
        if (autoGainOn)
        {
            target = autoGain;
            if (inMs > autoGainFreezeMs && wetMs > autoGainFreezeMs)
                target = juce::jlimit (autoGainMin, autoGainMax, std::sqrt (inMs / wetMs));
        }
        autoGain += (target - autoGain) * autoGainSmooth;
        const float wetGain = autoGain;

        if (engineFade == EngineFade::Out)
        {
            engineGain -= engineFadeStep;
            if (engineGain < 0.5f * engineFadeStep)
                engineGain = 0.0f;   // true silence, not float dust
        }
        else if (engineFade == EngineFade::In)
        {
            if (engineHold > 0)
                --engineHold;
            else
            {
                engineGain = juce::jmin (1.0f, engineGain + engineFadeStep);
                if (engineGain >= 1.0f)
                    engineFade = EngineFade::None;
            }
        }

        const float mix = mixP.getNextValue();
        const float outGain = outputGainP.getNextValue() * engineGain;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float o = (dryDelayed[ch] * (1.0f - mix) + v[ch] * wetGain * mix) * outGain;
            out[ch][i] = o;
            peakOut = juce::jmax (peakOut, std::abs (o));
        }
    }

    autoGainDbReadout.store (juce::Decibels::gainToDecibels (autoGain, -100.0f), std::memory_order_relaxed);
    if (peakOut > outputPeak.load (std::memory_order_relaxed))
        outputPeak.store (peakOut, std::memory_order_relaxed);
}

void SaturationProcessor::setParamValue (uint32_t paramId, float value)
{
    const auto* spec = findParamSpec (paramId);
    if (spec == nullptr)
        return;

    const float v = juce::jlimit (spec->minValue, spec->maxValue, value);
    const int step = juce::roundToInt (v);

    switch (paramId)
    {
        case modeAParamId:
            modeATarget.store (step, std::memory_order_relaxed);
            liveModeA.store (step, std::memory_order_relaxed);
            break;
        case modeBParamId:
            modeBTarget.store (step, std::memory_order_relaxed);
            liveModeB.store (step, std::memory_order_relaxed);
            break;
        case autoGainParamId:     autoGainEnabled.store (step != 0, std::memory_order_relaxed); break;
        case stereoModeParamId:   stereoMode.store (step, std::memory_order_relaxed); break;
        case oversamplingParamId: oversamplingIndex.store (step, std::memory_order_relaxed); break;
        case osFilterParamId:     osFilter.store (step, std::memory_order_relaxed); break;

        case inputGainParamId:
        case outputGainParamId:
            params[(size_t) paramId].setTargetDecibels (v, { spec->minValue, spec->maxValue, false });
            break;

        default:
            params[(size_t) paramId].setTargetValue (v);
            // Updates the display with no audio running.
            if (paramId == driveParamId)       liveDriveDb.store (v, std::memory_order_relaxed);
            else if (paramId == biasParamId)   liveBias.store (v, std::memory_order_relaxed);
            else if (paramId == shapeAParamId) liveShapeA.store (v, std::memory_order_relaxed);
            else if (paramId == shapeBParamId) liveShapeB.store (v, std::memory_order_relaxed);
            else if (paramId == morphParamId)  liveMorph.store (v, std::memory_order_relaxed);
            break;
    }
}

void SaturationProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    const auto* spec = findParamSpec (paramId);
    if (spec == nullptr || spec->stepped)
    {
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
        return;
    }

    if (paramId == inputGainParamId || paramId == outputGainParamId)
        params[(size_t) paramId].pushRampDecibels (values, numSamples, { spec->minValue, spec->maxValue, false });
    else
        params[(size_t) paramId].pushRamp (values, numSamples);
}

void SaturationProcessor::setParamModulated (uint32_t paramId, int mode)
{
    const auto* spec = findParamSpec (paramId);
    if (spec != nullptr && ! spec->stepped)
        params[(size_t) paramId].setModulationMode (mode);
}

} // namespace loom
