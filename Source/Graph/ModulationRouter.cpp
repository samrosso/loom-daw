#include "ModulationRouter.h"

#include "../Nodes/FastDsp.h"
#include "../Nodes/ParameterizedNode.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    // Mirrors Knob.tsx's log math, -30 dB floor included.
    // Depth then reads as a fraction of knob sweep.
    // Precomputed: lazy static init could lock on audio.
    constexpr float logFloorRatio = 0.03162277660168379f;

    float logFloor (float min, float max)
    {
        return min > 0.0f ? min : max * logFloorRatio;
    }

    float valueToFraction (float value, float min, float max)
    {
        if (max <= min)
            return 0.0f;

        const float floor = logFloor (min, max);
        if (value <= floor)
            return 0.0f;

        return juce::jlimit (0.0f, 1.0f, std::log (value / floor) / std::log (max / floor));
    }

    float fractionToValue (float fraction, float min, float max)
    {
        if (fraction <= 0.0f)
            return min;

        const float floor = logFloor (min, max);
        return floor * std::pow (max / floor, fraction);
    }

    // Maps the source's own declared range to [0, 1].
    // Assuming [-1, 1] broke unipolar sources before.
    // Bipolar routes never call this.
    float applyUnipolar (float sample, bool unipolar, juce::Range<float> sourceRange)
    {
        if (! unipolar)
            return sample;

        const float length = sourceRange.getLength();
        if (length <= 0.0f)
            return 0.0f;   // degenerate range: inert, never divide by zero.

        return juce::jlimit (0.0f, 1.0f, (sample - sourceRange.getStart()) / length);
    }

    // Predicts the source's next block, since delivery lags.
    // Clamped to the source range against overshoot.
    // Raw value for MIDI routes and first blocks.
    float predictedSourceSample (const ModulationRoute& r, int sampleIndex)
    {
        const auto& sv = *r.sourceValue;

        // MIDI blocks hold one sample at any index.
        if (r.midiHeldValue != nullptr)
            return sv.samples[0];

        const float cur = sv.samples[(size_t) sampleIndex];

        if (! sv.extrapolate || sv.previousNumSamples <= 0 || sv.numSamples <= 0)
            return cur;

        // Only extrapolate sources moving within the block.
        // Holds and steps would overshoot.
        if (sv.samples[0] == sv.samples[(size_t) (sv.numSamples - 1)])
            return cur;

        const int prevIndex = juce::jmin (sampleIndex, sv.previousNumSamples - 1);
        const float prev = sv.previousSamples[(size_t) prevIndex];
        return juce::jlimit (r.sourceRange.getStart(), r.sourceRange.getEnd(), 2.0f * cur - prev);
    }
}

ResolvedParamTarget resolveParamTarget (juce::AudioProcessor& processor, uint32_t paramId)
{
    if (auto* parameterized = dynamic_cast<ParameterizedNode*> (&processor))
        return { parameterized, paramId, nullptr, parameterized->wantsRamp (paramId) };

    const auto& liveParams = processor.getParameters();
    if (paramId < static_cast<uint32_t> (liveParams.size()))
        return { nullptr, 0, liveParams.getUnchecked (static_cast<int> (paramId)), false };

    // Plugin param ids are persisted indices.
    // Changed param lists silently drop routes; log it.
    // Message thread, so logging is safe.
    juce::Logger::writeToLog ("resolveParamTarget: param id " + juce::String (paramId)
                              + " out of range for " + processor.getName()
                              + " (live processor exposes " + juce::String (liveParams.size())
                              + " parameters) - modulation/MIDI route silently dropped");
    return {};
}

void applyResolvedValue (const ResolvedParamTarget& target, float value)
{
    if (target.nativeTarget != nullptr)
        target.nativeTarget->setParamValue (target.nativeParamId, value);
    else if (target.pluginTarget != nullptr)
        target.pluginTarget->setValue (value);
}
float paramValueToFraction (float value, juce::Range<float> range, bool logarithmic) noexcept
{
    if (logarithmic)
        return valueToFraction (value, range.getStart(), range.getEnd());
    if (range.getLength() <= 0.0f)
        return 0.0f;
    return juce::jlimit (0.0f, 1.0f, (value - range.getStart()) / range.getLength());
}

float paramFractionToValue (float fraction, juce::Range<float> range, bool logarithmic) noexcept
{
    fraction = juce::jlimit (0.0f, 1.0f, fraction);
    if (logarithmic)
        return range.clipValue (fractionToValue (fraction, range.getStart(), range.getEnd()));
    return range.getStart() + fraction * range.getLength();
}

float modulationContribution (float sourceSample, float amount, bool unipolar, juce::Range<float> sourceRange,
                              juce::Range<float> targetRange, bool logarithmic) noexcept
{
    // Bipolar halves, unipolar not, see deliverBlock().
    const float depthScale = unipolar ? 1.0f : 0.5f;
    const float normalized = amount * applyUnipolar (sourceSample, unipolar, sourceRange) * depthScale;
    return logarithmic ? normalized : normalized * targetRange.getLength();
}

float applyModulationSum (float base, float sum, juce::Range<float> range, bool logarithmic) noexcept
{
    float value;
    if (logarithmic)
    {
        const float baseFraction = valueToFraction (base, range.getStart(), range.getEnd());
        const float newFraction = juce::jlimit (0.0f, 1.0f, baseFraction + sum);
        value = fractionToValue (newFraction, range.getStart(), range.getEnd());
    }
    else
    {
        value = base + sum;
    }
    return range.clipValue (value);
}

namespace
{
    // Below this, a source counts as flat this block.
    constexpr float flatnessEpsilon = 1e-4f;
}

void ModulationRouter::publish (ModulationSnapshot next)
{
    // This thread owns the write buffer, so no sync.
    slots[(size_t) writeSlot] = std::move (next);

    // Swap with the spare, marked unread.
    // The returned slot is never the reader's.
    const auto newState = (uint8_t) ((writeSlot << indexShift) | dirtyBit);
    const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
    writeSlot = oldState >> indexShift;
}

void ModulationRouter::deliverBlock (const AutomationClock& clock) noexcept
{
    // Claim the spare only if it holds unread data.
    if ((spareSlotState.load (std::memory_order_acquire) & dirtyBit) != 0)
    {
        const auto newState = (uint8_t) (readSlot << indexShift);
        const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
        readSlot = oldState >> indexShift;
    }

    const auto& snap = slots[(size_t) readSlot];

    // Stack accumulator bounded by maxRoutes. No allocation.
    struct Accum
    {
        ResolvedParamTarget target;
        float base = 0.0f;
        float lastSum = 0.0f;   // final-sample contributions summed.
        juce::Range<float> range;
        bool logarithmic = false;
        std::atomic<float>* liveValue = nullptr;   // UI-display-only, see ModulationRoute::liveValue.
        int numSamples = 0;     // min across route sources; 0 = nothing published yet.
        float srcMin = 0.0f;
        float srcMax = 0.0f;
        bool srcRangeSet = false;
        bool forcePerSample = false;   // a source is Quality = High.
        bool hasRoutes = false;        // false when only automation drives it.
        const AutomationRoute* automation = nullptr;
        bool stepped = false;   // never per-sample, see AutomationRoute::stepped.

        // MIDI routes kept apart: automation playback mutes them.
        // A mapped CC counts as a hand on the knob.
        float midiLastSum = 0.0f;
        bool hasNonMidiRoutes = false;
        int nonMidiNumSamples = SourceValueBlock::maxSamples;
    };

    std::array<Accum, ModulationSnapshot::maxRoutes> accum;
    std::array<int, ModulationSnapshot::maxRoutes> slotOfRoute;
    int accumCount = 0;

    for (int i = 0; i < snap.count; ++i)
    {
        slotOfRoute[(size_t) i] = -1;

        const auto& r = snap.routes[(size_t) i];
        if (r.sourceValue == nullptr || r.baseValue == nullptr)
            continue;

        // MIDI routes: refresh the sample from the held cell.
        if (r.midiHeldValue != nullptr && r.midiSourceValueBlockForRefresh != nullptr)
        {
            r.midiSourceValueBlockForRefresh->samples[0] = r.midiHeldValue->load (std::memory_order_acquire);
            r.midiSourceValueBlockForRefresh->numSamples = 1;
        }

        const void* identity = r.target.nativeTarget != nullptr
                                  ? static_cast<const void*> (r.target.nativeTarget)
                                  : static_cast<const void*> (r.target.pluginTarget);
        if (identity == nullptr)
            continue;

        int slot = -1;
        for (int k = 0; k < accumCount; ++k)
        {
            const auto& a = accum[(size_t) k];
            const void* aIdentity = a.target.nativeTarget != nullptr
                                       ? static_cast<const void*> (a.target.nativeTarget)
                                       : static_cast<const void*> (a.target.pluginTarget);

            if (aIdentity == identity && a.target.nativeParamId == r.target.nativeParamId)
            {
                slot = k;
                break;
            }
        }

        if (slot < 0)
        {
            if (accumCount >= (int) accum.size())
                continue;   // unreachable given the snapshot bound.

            slot = accumCount++;
            accum[(size_t) slot] = Accum {};
            accum[(size_t) slot].target = r.target;
            accum[(size_t) slot].base = r.baseValue->load (std::memory_order_relaxed);
            accum[(size_t) slot].range = r.targetRange;
            accum[(size_t) slot].logarithmic = r.logarithmic;
            accum[(size_t) slot].liveValue = r.liveValue;
            accum[(size_t) slot].numSamples = r.sourceValue->numSamples;
        }

        slotOfRoute[(size_t) i] = slot;
        auto& a = accum[(size_t) slot];
        a.hasRoutes = true;
        a.numSamples = juce::jmin (a.numSamples, r.sourceValue->numSamples);
        if (r.midiHeldValue == nullptr)
        {
            a.hasNonMidiRoutes = true;
            a.nonMidiNumSamples = juce::jmin (a.nonMidiNumSamples, r.sourceValue->numSamples);
        }
        a.forcePerSample = a.forcePerSample || r.forcePerSample;

        // Track min/max to decide whether it's flat.
        // Only ramp targets read the result.
        for (int s = 0; r.target.wantsRamp && s < r.sourceValue->numSamples; ++s)
        {
            const float v = r.sourceValue->samples[(size_t) s];
            if (! a.srcRangeSet) { a.srcMin = a.srcMax = v; a.srcRangeSet = true; }
            else { a.srcMin = juce::jmin (a.srcMin, v); a.srcMax = juce::jmax (a.srcMax, v); }
        }

        // Final-sample contribution, the fallback and UI value.
        //
        // Bipolar is halved: full depth sweeps half the travel.
        // Unipolar is already [0, 1], so never halve it.
        const int lastIndex = r.sourceValue->numSamples - 1;
        const float rawLast = lastIndex >= 0 ? predictedSourceSample (r, lastIndex) : 0.0f;
        const float modLast = applyUnipolar (rawLast, r.unipolar, r.sourceRange);
        const float depthScale = r.unipolar ? 1.0f : 0.5f;
        const float liveAmount = r.amountCell != nullptr ? r.amountCell->load (std::memory_order_acquire) : r.amount;

        // Unitless fraction for contributionCell and visualizers.
        const float normalizedContribution = liveAmount * modLast * depthScale;
        const float contribution = modulationContribution (rawLast, liveAmount, r.unipolar, r.sourceRange,
                                                           r.targetRange, r.logarithmic);
        if (r.midiHeldValue != nullptr)
            a.midiLastSum += contribution;
        else
            a.lastSum += contribution;

        // Signal Field readout, final sample only.
        if (r.contributionCell != nullptr)
            r.contributionCell->store (normalizedContribution, std::memory_order_relaxed);
    }

    // Join automated params to their target slots.
    for (int i = 0; i < snap.automationCount; ++i)
    {
        const auto& r = snap.automations[(size_t) i];
        if (r.baseValue == nullptr || r.curve == nullptr)
            continue;

        const void* identity = r.target.nativeTarget != nullptr
                                  ? static_cast<const void*> (r.target.nativeTarget)
                                  : static_cast<const void*> (r.target.pluginTarget);
        if (identity == nullptr)
            continue;

        int slot = -1;
        for (int k = 0; k < accumCount; ++k)
        {
            const auto& a = accum[(size_t) k];
            const void* aIdentity = a.target.nativeTarget != nullptr
                                       ? static_cast<const void*> (a.target.nativeTarget)
                                       : static_cast<const void*> (a.target.pluginTarget);
            if (aIdentity == identity && a.target.nativeParamId == r.target.nativeParamId)
            {
                slot = k;
                break;
            }
        }

        if (slot < 0)
        {
            if (accumCount >= (int) accum.size())
                continue;

            slot = accumCount++;
            accum[(size_t) slot] = Accum {};
            accum[(size_t) slot].target = r.target;
            accum[(size_t) slot].base = r.baseValue->load (std::memory_order_relaxed);
            accum[(size_t) slot].range = r.targetRange;
            accum[(size_t) slot].logarithmic = r.logarithmic;
            accum[(size_t) slot].liveValue = r.liveValue;
        }

        accum[(size_t) slot].automation = &r;
        accum[(size_t) slot].stepped = r.stepped;
    }

    // Stack scratch for the per-sample path.
    // autoBase holds knob fractions for log targets.
    std::array<float, SourceValueBlock::maxSamples> perSample;
    std::array<float, SourceValueBlock::maxSamples> autoBase;

    for (int i = 0; i < accumCount; ++i)
    {
        auto& a = accum[(size_t) i];

        // Active only while playing and attached.
        // Lane-only targets use the next pass length.
        const bool automationActive = a.automation != nullptr && a.automation->attached && clock.playing
                                      && clock.numSamples > 0;

        // One-sample MIDI blocks must not shorten other sources.
        if (a.hasNonMidiRoutes)
            a.numSamples = a.nonMidiNumSamples;

        // Attached lanes mute the target's MIDI routes.
        const bool muteMidi = a.automation != nullptr && a.automation->attached && clock.playing;
        if (! muteMidi)
            a.lastSum += a.midiLastSum;
        else if (! a.hasNonMidiRoutes)
            a.hasRoutes = false;

        if (! a.hasRoutes)
            a.numSamples = automationActive ? juce::jmin (clock.numSamples, SourceValueBlock::maxSamples) : 0;

        const float knobBase = a.logarithmic ? valueToFraction (a.base, a.range.getStart(), a.range.getEnd()) : a.base;
        bool automationVaried = false;
        float automationFirst = knobBase;

        const bool needCurve = a.target.wantsRamp && ! a.stepped;
        float automationLast = knobBase;

        if (automationActive && a.numSamples > 0)
        {
            const auto& curve = *a.automation->curve;
            const int n = juce::jmin (a.numSamples, SourceValueBlock::maxSamples);
            const auto laneValue = [&] (float fraction)
            {
                if (fraction < 0.0f)
                    return knobBase;
                return a.logarithmic ? fraction : a.range.getStart() + fraction * a.range.getLength();
            };

            if (needCurve)
            {
                AutomationCurve::Cursor cursor;
                float lo = 0.0f, hi = 0.0f;
                for (int s = 0; s < n; ++s)
                {
                    const float v = laneValue (curve.valueAtWalked (clock.ppq + clock.beatsPerSample * s, cursor));
                    autoBase[(size_t) s] = v;
                    lo = s == 0 ? v : juce::jmin (lo, v);
                    hi = s == 0 ? v : juce::jmax (hi, v);
                }
                automationFirst = autoBase[0];
                automationLast = autoBase[(size_t) n - 1];
                const float span = a.logarithmic ? 1.0f : juce::jmax (1.0e-6f, a.range.getLength());
                automationVaried = (hi - lo) / span > flatnessEpsilon;
            }
            else
            {
                automationFirst = laneValue (curve.valueAt (clock.ppq));
                automationLast = n > 1 ? laneValue (curve.valueAt (clock.ppq + clock.beatsPerSample * (n - 1)))
                                       : automationFirst;
            }
        }

        // The cheap path's base, in value units.
        if (automationActive && a.numSamples > 0)
            a.base = a.logarithmic ? fractionToValue (automationFirst, a.range.getStart(), a.range.getEnd()) : automationFirst;

        if (! needCurve && ! a.stepped && a.numSamples > 0)
        {
            // Block-end value only, matching what the ramp path ends on.
            const int lastSample = juce::jmin (a.numSamples, SourceValueBlock::maxSamples) - 1;
            float sum = 0.0f;

            for (int r = 0; r < snap.count; ++r)
            {
                if (slotOfRoute[(size_t) r] != i)
                    continue;

                const auto& route = snap.routes[(size_t) r];
                if (muteMidi && route.midiHeldValue != nullptr)
                    continue;

                const float depthScale = route.unipolar ? 1.0f : 0.5f;
                const float liveAmount = route.amountCell != nullptr ? route.amountCell->load (std::memory_order_acquire)
                                                                      : route.amount;
                const float mod = applyUnipolar (predictedSourceSample (route, lastSample), route.unipolar, route.sourceRange);
                sum += route.logarithmic
                           ? liveAmount * mod * depthScale
                           : liveAmount * mod * (route.targetRange.getLength() * depthScale);
            }

            const float base = automationActive ? automationLast : knobBase;
            float value;
            if (a.logarithmic)
                value = fractionToValue (juce::jlimit (0.0f, 1.0f, base + sum), a.range.getStart(), a.range.getEnd());
            else
                value = base + sum;
            value = a.range.clipValue (value);

            const bool unchanged = ! a.hasRoutes && a.liveValue != nullptr
                                   && a.liveValue->load (std::memory_order_relaxed) == value;
            if (! unchanged)
                applyResolvedValue (a.target, value);

            if (a.liveValue != nullptr)
                a.liveValue->store (value, std::memory_order_relaxed);

            continue;
        }

        const bool sourceGenuinelyVaried = a.numSamples > 0 && a.srcRangeSet
                                              && (a.srcMax - a.srcMin) > flatnessEpsilon;

        // Quality = High forces per-sample delivery.
        const bool doPerSample = ! a.stepped && a.numSamples > 0
                                 && (sourceGenuinelyVaried || a.forcePerSample || automationVaried);

        if (! doPerSample)
        {
            // Cheap path: one value per block.
            float value = applyModulationSum (a.base, a.lastSum, a.range, a.logarithmic);
            if (a.stepped)
                value = a.range.clipValue (std::round (value));

            // Lane-only params write only on change.
            const bool unchanged = ! a.hasRoutes && a.liveValue != nullptr
                                   && a.liveValue->load (std::memory_order_relaxed) == value;
            if (! unchanged)
                applyResolvedValue (a.target, value);

            if (a.liveValue != nullptr)
                a.liveValue->store (value, std::memory_order_relaxed);

            continue;
        }

        // Source varied: resolve a real per-sample curve.
        const int numSamples = juce::jmin (a.numSamples, SourceValueBlock::maxSamples);
        const float baseFraction = a.logarithmic ? valueToFraction (a.base, a.range.getStart(), a.range.getEnd()) : 0.0f;
        const bool perSampleBase = automationActive;

        for (int s = 0; s < numSamples; ++s)
            perSample[(size_t) s] = 0.0f;   // per-sample sum, reset per target.

        for (int r = 0; r < snap.count; ++r)
        {
            if (slotOfRoute[(size_t) r] != i)
                continue;

            const auto& route = snap.routes[(size_t) r];
            if (muteMidi && route.midiHeldValue != nullptr)
                continue;   // hand on the knob, see above.

            // Same depthScale rule as the fallback above.
            const float depthScale = route.unipolar ? 1.0f : 0.5f;
            const float liveAmount = route.amountCell != nullptr ? route.amountCell->load (std::memory_order_acquire)
                                                                  : route.amount;

            for (int s = 0; s < numSamples; ++s)
            {
                const float mod = applyUnipolar (predictedSourceSample (route, s), route.unipolar, route.sourceRange);
                perSample[(size_t) s] += route.logarithmic
                                            ? liveAmount * mod * depthScale
                                            : liveAmount * mod * (route.targetRange.getLength() * depthScale);
            }
        }

        const float rangeMin = a.range.getStart();
        const float rangeMax = a.range.getEnd();
        const float* const baseRow = perSampleBase ? autoBase.data() : nullptr;
        const float constantBase = a.logarithmic ? baseFraction : a.base;
        int s = 0;

        if (a.logarithmic)
        {
            // MSVC won't vectorize the log curve, so SSE2 by hand.
            // Within about 1e-6 of fractionToValue's std::pow.
            // Last sample stays scalar, matching the no-ramp path exactly.
            const float floor = logFloor (rangeMin, rangeMax);
            const __m128 log2Ratio = _mm_set1_ps (std::log2 (rangeMax / floor));
            const __m128 floor4 = _mm_set1_ps (floor), min4 = _mm_set1_ps (rangeMin), max4 = _mm_set1_ps (rangeMax);
            const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps (1.0f), constant4 = _mm_set1_ps (constantBase);

            for (; s + 4 < numSamples; s += 4)
            {
                const __m128 base = baseRow != nullptr ? _mm_loadu_ps (baseRow + s) : constant4;
                const __m128 fraction = _mm_min_ps (one, _mm_max_ps (zero, _mm_add_ps (base, _mm_loadu_ps (perSample.data() + s))));
                const __m128 curve = _mm_mul_ps (floor4, fastdsp::fastExp2x4 (_mm_mul_ps (fraction, log2Ratio)));
                const __m128 atZero = _mm_cmple_ps (fraction, zero);
                const __m128 value = _mm_or_ps (_mm_and_ps (atZero, min4), _mm_andnot_ps (atZero, curve));
                _mm_storeu_ps (perSample.data() + s, _mm_min_ps (max4, _mm_max_ps (min4, value)));
            }
        }

        for (; s < numSamples; ++s)
        {
            const float base = baseRow != nullptr ? baseRow[s] : constantBase;
            float value;
            if (a.logarithmic)
                value = fractionToValue (juce::jlimit (0.0f, 1.0f, base + perSample[(size_t) s]), rangeMin, rangeMax);
            else
                value = base + perSample[(size_t) s];

            perSample[(size_t) s] = a.range.clipValue (value);
        }

        if (a.target.nativeTarget != nullptr)
            a.target.nativeTarget->setParamValueRamp (a.target.nativeParamId, perSample.data(), numSamples);
        else if (a.target.pluginTarget != nullptr)
            a.target.pluginTarget->setValue (perSample[(size_t) numSamples - 1]);   // plugin per-sample events not yet wired.

        if (a.liveValue != nullptr)
            a.liveValue->store (perSample[(size_t) numSamples - 1], std::memory_order_relaxed);
    }

    // Keep this block's curves for next callback's extrapolation.
    // Roll each source cell once, after all reads.
    std::array<const SourceValueBlock*, ModulationSnapshot::maxRoutes> rolled {};
    int rolledCount = 0;
    for (int i = 0; i < snap.count; ++i)
    {
        auto* src = const_cast<SourceValueBlock*> (snap.routes[(size_t) i].sourceValue);
        if (src == nullptr || src->numSamples <= 0)
            continue;

        bool already = false;
        for (int k = 0; k < rolledCount; ++k)
            if (rolled[(size_t) k] == src) { already = true; break; }
        if (already)
            continue;

        rolled[(size_t) rolledCount++] = src;

        const int n = juce::jmin (src->numSamples, SourceValueBlock::maxSamples);
        std::copy (src->samples.begin(), src->samples.begin() + n, src->previousSamples.begin());
        src->previousNumSamples = n;
    }
}

std::atomic<float>* ModulationRouter::getOrCreateBaseValueCell (NodeId nodeId, uint32_t paramId)
{
    const ParamKey key { nodeId, paramId };
    auto it = baseValueCells.find (key);
    if (it == baseValueCells.end())
        it = baseValueCells.emplace (key, std::make_unique<std::atomic<float>> (0.0f)).first;

    return it->second.get();
}

std::atomic<float>* ModulationRouter::getOrCreateEdgeAmountCell (EdgeId edgeId)
{
    auto it = edgeAmountCells.find (edgeId);
    if (it == edgeAmountCells.end())
        it = edgeAmountCells.emplace (edgeId, std::make_unique<std::atomic<float>> (0.0f)).first;

    return it->second.get();
}

std::atomic<float>* ModulationRouter::getOrCreateEdgeContributionCell (EdgeId edgeId)
{
    auto it = edgeContributionCells.find (edgeId);
    if (it == edgeContributionCells.end())
        it = edgeContributionCells.emplace (edgeId, std::make_unique<std::atomic<float>> (0.0f)).first;

    return it->second.get();
}

SourceValueBlock* ModulationRouter::getOrCreateSourceValueCell (NodeId nodeId, PortId portId)
{
    const ParamKey key { nodeId, portId };
    auto it = sourceValueCells.find (key);
    if (it == sourceValueCells.end())
        it = sourceValueCells.emplace (key, std::make_unique<SourceValueBlock>()).first;

    return it->second.get();
}

std::atomic<float>* ModulationRouter::getOrCreateLiveValueCell (NodeId nodeId, uint32_t paramId)
{
    const ParamKey key { nodeId, paramId };
    auto it = liveValueCells.find (key);
    if (it == liveValueCells.end())
        it = liveValueCells.emplace (key, std::make_unique<std::atomic<float>> (0.0f)).first;

    return it->second.get();
}

std::optional<float> ModulationRouter::tryGetLiveValue (NodeId nodeId, uint32_t paramId) const
{
    const auto it = liveValueCells.find ({ nodeId, paramId });
    if (it == liveValueCells.end())
        return std::nullopt;

    return it->second->load (std::memory_order_relaxed);
}

std::optional<float> ModulationRouter::tryGetEdgeContribution (EdgeId edgeId) const
{
    const auto it = edgeContributionCells.find (edgeId);
    if (it == edgeContributionCells.end())
        return std::nullopt;

    return it->second->load (std::memory_order_relaxed);
}

ModulationRouter::MidiSourceCell& ModulationRouter::getOrCreateMidiSourceCell (uint32_t mappingId)
{
    auto it = midiSourceCells.find (mappingId);
    if (it == midiSourceCells.end())
        it = midiSourceCells.emplace (mappingId, std::make_unique<MidiSourceCell>()).first;

    return *it->second;
}

std::atomic<float>* ModulationRouter::getOrCreateMidiHeldValueCell (uint32_t mappingId)
{
    return &getOrCreateMidiSourceCell (mappingId).heldValue;
}

SourceValueBlock* ModulationRouter::getOrCreateMidiSourceValueBlock (uint32_t mappingId)
{
    return &getOrCreateMidiSourceCell (mappingId).block;
}

} // namespace loom
