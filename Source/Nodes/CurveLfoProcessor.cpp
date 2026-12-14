#include "CurveLfoProcessor.h"

#include "../Graph/AutomationCurve.h"
#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

float evaluateCurve (const CurveLfoPoint* points, int count, float phase) noexcept
{
    if (points == nullptr || count <= 0)
        return 0.0f;
    if (count == 1)
        return points[0].y;

    phase -= std::floor (phase);   // fold into [0, 1)

    // Phase before the first point is in the wrap segment.
    // Search it as phase + 1.
    const float firstX = points[0].x;
    const double phaseForSearch = phase < firstX ? (double) phase + 1.0 : (double) phase;

    for (int i = 0; i < count; ++i)
    {
        const auto& p0 = points[i];
        const bool isLast = (i == count - 1);
        const auto& p1 = isLast ? points[0] : points[i + 1];

        const double x0 = p0.x;
        // Closing segment ends one cycle later.
        const double x1 = isLast ? (double) p1.x + 1.0 : (double) p1.x;

        if (phaseForSearch < x1 || isLast)
        {
            // Same bend as automation lanes. Guard zero span.
            const double span = juce::jmax (1.0e-6, x1 - x0);
            const float t = (float) juce::jlimit (0.0, 1.0, (phaseForSearch - x0) / span);
            return p0.y + (p1.y - p0.y) * automationTensionShape (t, p0.curve);
        }
    }

    return points[count - 1].y;   // unreachable in practice: defensive fallback
}

float legacyCurveToTension (float y0, float y1, float legacyCurve) noexcept
{
    // Match the old Bezier midpoint: shape(0.5, k) = 1/(1 + e^(-k/2)).
    const float dy = y1 - y0;
    if (std::abs (dy) < 1.0e-4f || std::abs (legacyCurve) < 1.0e-6f)
        return 0.0f;   // a flat segment cannot bend with the new shape
    const float s = juce::jlimit (0.001f, 0.999f, 0.5f + legacyCurve / (2.0f * dy));
    const float k = -2.0f * std::log (1.0f / s - 1.0f);
    return juce::jlimit (-1.0f, 1.0f, k / 6.0f);
}

void migrateLegacyCurve (std::vector<CurveLfoPoint>& points)
{
    const auto n = points.size();
    if (n < 2)
    {
        for (auto& p : points)
            p.curve = 0.0f;
        return;
    }
    std::vector<float> converted (n);
    for (size_t i = 0; i < n; ++i)
        converted[i] = legacyCurveToTension (points[i].y, points[(i + 1) % n].y, points[i].curve);
    for (size_t i = 0; i < n; ++i)
        points[i].curve = converted[i];
}

float sampleCurveTable (const float* table, int tableSize, float phase) noexcept
{
    if (table == nullptr || tableSize <= 0)
        return 0.0f;

    // Masking wraps, so tableSize must be a power of two.
    const int mask = tableSize - 1;
    const double pos = ((double) phase - std::floor ((double) phase)) * (double) tableSize;
    const int i0 = (int) pos;
    const double frac = pos - (double) i0;
    return (float) (table[i0 & mask] * (1.0 - frac) + table[(i0 + 1) & mask] * frac);
}

float evaluateOneShotCurve (const CurveLfoPoint* points, int count, float phase) noexcept
{
    if (points == nullptr || count <= 0)
        return 0.0f;
    if (phase <= points[0].x)
        return points[0].y;
    if (phase >= points[count - 1].x)
        return points[count - 1].y;
    // Between end points: matches the looping evaluator.
    return evaluateCurve (points, count, phase);
}

float sampleOneShotTable (const float* table, int tableSize, float phase) noexcept
{
    if (table == nullptr || tableSize <= 0)
        return 0.0f;

    const double pos = juce::jlimit (0.0, 1.0, (double) phase) * (double) tableSize;
    const int i0 = juce::jmin ((int) pos, tableSize - 1);
    const double frac = pos - (double) i0;
    return (float) (table[i0] * (1.0 - frac) + table[i0 + 1] * frac);
}

namespace
{
    // Rasterizes into the loop and one-shot tables.
    void buildCurveTables (const CurveLfoPoint* points, int count,
                           std::array<float, (size_t) CurveLfoProcessor::tableSize>& table,
                           std::array<float, (size_t) CurveLfoProcessor::tableSize + 1>& oneShotTable) noexcept
    {
        for (int i = 0; i < CurveLfoProcessor::tableSize; ++i)
        {
            const float phase = (float) i / (float) CurveLfoProcessor::tableSize;
            table[(size_t) i] = evaluateCurve (points, count, phase);
        }
        for (int i = 0; i <= CurveLfoProcessor::tableSize; ++i)
        {
            const float phase = (float) i / (float) CurveLfoProcessor::tableSize;
            oneShotTable[(size_t) i] = evaluateOneShotCurve (points, count, phase);
        }
    }
}

std::vector<ParamDescriptor> CurveLfoProcessor::makeOneShotParams()
{
    return {
        { oneShotParamId, "One Shot", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true },
        { delayMsParamId, "Delay", 0.0f, { 0.0f, maxTimeMs }, true },
        { riseMsParamId, "Rise", 0.0f, { 0.0f, maxTimeMs }, true },
        { delayBeatsParamId, "Delay", 0.0f, { 0.0f, maxTimeBeats }, true, std::nullopt, false },
        { riseBeatsParamId, "Rise", 0.0f, { 0.0f, maxTimeBeats }, true, std::nullopt, false },
    };
}

std::vector<ParamDescriptor> CurveLfoProcessor::makeOutputParams()
{
    std::vector<ParamDescriptor> params {
        { amountParamId, "Amount", 1.0f, { -1.0f, 1.0f }, true },
        { offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f }, true },
        { slewMsParamId, "Slew", 0.0f, { 0.0f, maxSlewMs }, true },
        { unipolarParamId, "Unipolar", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true },
    };
    // Amount's resetValue isn't 0, so don't assume it.
    for (auto& p : params)
        p.resetValue = p.defaultValue;
    return params;
}

std::vector<ParamDescriptor> CurveLfoProcessor::makeAddedParams()
{
    auto params = makeOneShotParams();
    for (auto& p : makeOutputParams())
        params.push_back (p);
    return params;
}

CurveLfoProcessor::CurveLfoProcessor()
    : NodeProcessorBase (BusesProperties())   // no audio buses
{
    // Default: a triangle, so there's something to edit.
    static constexpr std::array<CurveLfoPoint, 2> defaultPoints
        { { { 0.0f, 0.0f, 0.0f }, { 0.5f, 1.0f, 0.0f } } };
    auto& slot = curves.writeBuffer();
    buildCurveTables (defaultPoints.data(), 2, slot.table, slot.oneShotTable);
    curves.publish();
}

void CurveLfoProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    phase = 0.0;
    samplesSinceTrigger = 0.0;
    phaseLockedToTransport = false;
    slewPrimed = false;
    syncRelock.reset();
    relockDeclick.prepare (currentSampleRate);
}

void CurveLfoProcessor::releaseResources() {}

void CurveLfoProcessor::setCurve (const std::vector<CurveLfoPoint>& points)
{
    if (points.empty())
        return;   // a curve needs at least one point

    const int count = juce::jmin (static_cast<int> (points.size()), maxPoints);
    auto& slot = curves.writeBuffer();
    buildCurveTables (points.data(), count, slot.table, slot.oneShotTable);
    curves.publish();
}

void CurveLfoProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    // No host position: free-run at 120 BPM.
    double bpm = 120.0;
    bool havePosition = false;
    bool isPlayingNow = true;
    bool jumped = false;
    double ppqPosition = 0.0;
    double timeInSeconds = 0.0;

    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition(); position.hasValue())
        {
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;

            const auto ppqOpt = position->getPpqPosition();
            const auto timeOpt = position->getTimeInSeconds();
            if (ppqOpt.hasValue() && timeOpt.hasValue())
            {
                havePosition = true;
                isPlayingNow = position->getIsPlaying();
                jumped = jumpDetector.update (position, numSamples);
                ppqPosition = *ppqOpt;
                timeInSeconds = *timeOpt;
            }
        }
    }

    const bool synced = syncEnabled.load (std::memory_order_relaxed) != 0;
    double hz;
    double lengthBeats = 1.0;

    if (synced)
    {
        lengthBeats = juce::jmax (0.0625, (double) syncLengthBeats.load (std::memory_order_relaxed));
        hz = (bpm / 60.0) / lengthBeats;
    }
    else
    {
        hz = rateHz.load (std::memory_order_relaxed);
    }

    hz = juce::jlimit (0.001, 100.0, hz);
    const double increment = hz / currentSampleRate;
    const double phaseOffsetNow = (double) phaseOffset.load (std::memory_order_relaxed);
    const bool isOneShot = oneShot.load (std::memory_order_relaxed) != 0;

    // Re-derived every block, so tempo changes apply.
    const double samplesPerBeat = currentSampleRate * 60.0 / bpm;
    const double delaySamples = synced ? (double) delayBeats.load (std::memory_order_relaxed) * samplesPerBeat
                                       : (double) delayMs.load (std::memory_order_relaxed) * 0.001 * currentSampleRate;
    const double riseSamples = synced ? (double) riseBeats.load (std::memory_order_relaxed) * samplesPerBeat
                                      : (double) riseMs.load (std::memory_order_relaxed) * 0.001 * currentSampleRate;

    // See the "output stage" DESIGN NOTE.
    const bool isUnipolar = unipolar.load (std::memory_order_relaxed) != 0;
    const float amountNow = amount.load (std::memory_order_relaxed);
    const float offsetNow = offset.load (std::memory_order_relaxed);
    const double slewSamples = (double) slewMs.load (std::memory_order_relaxed) * 0.001 * currentSampleRate;
    // One-pole. Under one sample passes through.
    const float slewCoeff = slewSamples >= 1.0 ? (float) (1.0 - std::exp (-1.0 / slewSamples)) : 1.0f;

    // See LfoProcessor.cpp's identical "tempo sync" gating.
    const bool transportStopped = havePosition && ! isPlayingNow;

    // Rate or Sync edits re-lock loops only.
    // For One Shot that would be a retrigger.
    const bool rateEdited = syncRelock.update (synced, lengthBeats);
    const bool relockForEdit = rateEdited && havePosition && ! transportStopped && phaseLockedToTransport
                               && ! jumped && ! isOneShot;

    if (relockForEdit)
    {
        const double basePhase = synced ? (ppqPosition / lengthBeats) : (timeInSeconds * hz);
        phase = basePhase - std::floor (basePhase);
        relockDeclick.trigger();
    }

    if (transportStopped)
    {
        phase = 0.0;
        samplesSinceTrigger = 0.0;
        phaseLockedToTransport = false;
        slewPrimed = false;
    }
    // DESIGN NOTE: a jump re-locks and retriggers.
    // Integrated phase would otherwise run on.
    else if (havePosition && (! phaseLockedToTransport || jumped))
    {
        if (isOneShot)
        {
            phase = 0.0;
        }
        else
        {
            const double basePhase = synced ? (ppqPosition / lengthBeats)
                                             : (timeInSeconds * hz);
            phase = basePhase - std::floor (basePhase);
        }
        samplesSinceTrigger = 0.0;
        phaseLockedToTransport = true;
    }

    curves.acquireLatest();
    const auto& pattern = curves.readBuffer();

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    // Publish every sample, see LfoProcessor.cpp.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;

    double effectivePhase = 0.0;

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate retrigger.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            if ((*midiIt).getMessage().isNoteOn())
            {
                phase = 0.0;
                samplesSinceTrigger = 0.0;
            }
            ++midiIt;
        }

        if (! transportStopped)
        {
            // One Shot waits out the Delay before its pass.
            const bool holdForDelay = isOneShot && samplesSinceTrigger < delaySamples;
            if (! holdForDelay)
            {
                phase += increment;
                if (isOneShot)
                    phase = juce::jmin (phase, 1.0);
                else if (phase >= 1.0)
                    phase -= std::floor (phase);
            }
            samplesSinceTrigger += 1.0;
        }

        float raw;
        if (isOneShot)
        {
            effectivePhase = juce::jmin (1.0, phase + phaseOffsetNow);
            raw = sampleOneShotTable (pattern.oneShotTable.data(), tableSize, (float) effectivePhase);
        }
        else
        {
            effectivePhase = phase + phaseOffsetNow;
            effectivePhase -= std::floor (effectivePhase);
            raw = sampleCurveTable (pattern.table.data(), tableSize, (float) effectivePhase);
        }

        // Delay/Rise envelope.
        float gain = 1.0f;
        if (samplesSinceTrigger <= delaySamples && delaySamples > 0.0)
            gain = 0.0f;
        else if (riseSamples > 0.0)
            gain = (float) juce::jmin (1.0, (samplesSinceTrigger - delaySamples) / riseSamples);

        if (isUnipolar)
            raw = (raw + 1.0f) * 0.5f;

        float value = relockDeclick.process (juce::jlimit (-1.0f, 1.0f, raw * gain * amountNow + offsetNow));

        // Explicit pass-through: `a + (b - a)` may differ from `b`.
        if (! slewPrimed || slewCoeff >= 1.0f)
        {
            slewState = value;
            slewPrimed = true;
        }
        else
        {
            slewState += (value - slewState) * slewCoeff;
            value = slewState;
        }

        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = value;
    }

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
    // Raw phase, NOT effectivePhase, see LfoProcessor.h.
    currentPhase.store ((float) phase, std::memory_order_relaxed);
}

void CurveLfoProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == syncDivisionParamId)
        syncRelock.setRateModulated (mode);
}

void CurveLfoProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case rateHzParamId:       rateHz.store (juce::jlimit (minModRateHz, 20.0f, value)); break;
        case syncEnabledParamId:  syncEnabled.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case syncDivisionParamId: syncLengthBeats.store (juce::jmax (0.0625f, value)); break;
        case phaseOffsetParamId:  phaseOffset.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case oneShotParamId:      oneShot.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        case delayMsParamId:      delayMs.store (juce::jlimit (0.0f, maxTimeMs, value)); break;
        case riseMsParamId:       riseMs.store (juce::jlimit (0.0f, maxTimeMs, value)); break;
        case delayBeatsParamId:   delayBeats.store (juce::jlimit (0.0f, maxTimeBeats, value)); break;
        case riseBeatsParamId:    riseBeats.store (juce::jlimit (0.0f, maxTimeBeats, value)); break;
        case amountParamId:       amount.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case offsetParamId:       offset.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case slewMsParamId:       slewMs.store (juce::jlimit (0.0f, maxSlewMs, value)); break;
        case unipolarParamId:     unipolar.store (juce::jlimit (0, 1, (int) std::round (value))); break;
        default: break;
    }
}

} // namespace loom
