#include "ModulationRouter.h"

#include "../Nodes/ParameterizedNode.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    // Ports ui/src/lib/knob/Knob.tsx's valueToFraction/fractionToValue/
    // logFloor exactly (same -30dB floor, same "min if positive, else a
    // ratio of max" fallback for a range that bottoms out at 0, e.g. a
    // Gain/Level param) - see that file's own comment for the reasoning.
    // Needed here, not just in the frontend, because deliverBlock() below
    // must reproduce the same logarithmic curve the knob visually sweeps in
    // order for a modulation depth to read as a consistent fraction of that
    // sweep rather than a consistent fraction of the raw linear range.
    // 10^(-30dB / 20) - precomputed rather than a runtime std::pow() call, so
    // no function-local "magic static" lazy-init (which would need a lock on
    // its very first call, a real risk since deliverBlock() runs on the
    // audio thread) is ever in the picture.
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

    // See Edge::unipolar's own comment. Remaps a route's raw source sample
    // to a [0, 1] fraction of `sourceRange` - the source's OWN declared
    // native range (ModulationRoute::sourceRange, mirroring the source
    // port's PortDescriptor::controlRangeMin/Max) - so the route only ever
    // pushes its target away from base in one direction, and does so across
    // the source's genuine minimum-to-maximum span regardless of which kind
    // of source is actually wired in.
    //
    // Bug this fixes: a first cut of this feature hardcoded the assumption
    // that every source publishes bipolar [-1, 1] (0.5f + sample * 0.5f) -
    // correct for Lfo/NoiseModulator, but wrong at the time for Macro, whose
    // knobs were then unipolar [0, 1]. Run back through that hardcoded
    // formula, a Macro knob's own [0, 1] output was compressed into
    // [0.5, 1] - the target never reached true "no modulation" even at the
    // knob's own literal zero (a spurious offset baked into the
    // resting/center value), and the knob's full 0..1 travel only ever
    // swept the top HALF of the edge's allocated depth. Normalizing against
    // the source's actual declared range instead fixes both: the source's
    // own minimum now always maps to exactly 0 (no contribution, target at
    // base) and its own maximum always maps to exactly 1 (full contribution
    // for the current amount), whatever that source's native scale is - a
    // guarantee that holds regardless of any one source's current range,
    // which is exactly why this stayed fixed even after a follow-up Macro
    // range unification pass made every current source's range identical
    // again (Macro is bipolar [-1, 1] too now - see MacroProcessor.h's own
    // DESIGN NOTE) and this function's normalization became a no-op for
    // every real source in practice.
    //
    // The bipolar (unipolar == false) path is deliberately UNCHANGED by any
    // of this - it never calls this function at all, using the raw source
    // sample directly exactly as this class always has.
    float applyUnipolar (float sample, bool unipolar, juce::Range<float> sourceRange)
    {
        if (! unipolar)
            return sample;

        const float length = sourceRange.getLength();
        if (length <= 0.0f)
            return 0.0f;   // degenerate/misconfigured range - inert rather than a NaN/divide-by-zero on the audio thread

        return juce::jlimit (0.0f, 1.0f, (sample - sourceRange.getStart()) / length);
    }

    // One-block-ahead linear extrapolation of a route's source signal, so
    // the route delivers an estimate of what the source WILL be next block
    // rather than the block-stale value deliverBlock() actually reads (it
    // runs AFTER graph.processBlock() has computed this block's source
    // curve, so what it reads only reaches the target on the block after).
    // Clamped to the source's own declared native range so a sharp corner
    // (an envelope's attack onset, a curve kink) can't overshoot past
    // anything the source could really output. Falls back to the raw
    // current value for a MIDI-mapping route (a doubled CC jump would
    // overshoot an audibly-mapped target) and for the first block a source
    // publishes (no history yet).
    float predictedSourceSample (const ModulationRoute& r, int sampleIndex)
    {
        const auto& sv = *r.sourceValue;
        const float cur = sv.samples[(size_t) sampleIndex];

        if (r.midiHeldValue != nullptr || ! sv.extrapolate || sv.previousNumSamples <= 0 || sv.numSamples <= 0)
            return cur;

        // Only extrapolate a source that is genuinely moving WITHIN this
        // block. A block that is flat end-to-end is either a static source
        // (Macro, an idle Envelope) or a sample-and-hold between steps -
        // linearly extrapolating that step is exactly the one-block
        // overshoot we want to avoid, and "same value" is the honest
        // estimate of its next block.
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
        return { parameterized, paramId, nullptr };

    const auto& liveParams = processor.getParameters();
    if (paramId < static_cast<uint32_t> (liveParams.size()))
        return { nullptr, 0, liveParams.getUnchecked (static_cast<int> (paramId)) };

    // Diagnostic for the "MIDI mapping/modulation edge onto a plugin param
    // still shows in the UI after reload but doesn't drive anything" report:
    // a plugin ParamDescriptor::id is a raw index into getParameters(),
    // captured once at instantiation time and persisted verbatim (see
    // ProjectController's plugin-descriptor builder) - never rebuilt against
    // the live instance on a later reload. If a plugin's own exposed
    // parameter count/order isn't identical between the original capture and
    // a reloaded instance (state-dependent parameter lists), the persisted
    // index silently lands out of range here and the route is dropped with
    // no other signal anywhere. Message-thread-only call site (see this
    // function's own header comment), so logging here is safe.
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
    // See deliverBlock()'s depthScale comment: bipolar halves, unipolar not.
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
    // Below this, a route's source is treated as "flat for this block" and
    // resolved with a single setParamValue() call (this class's original,
    // pre-per-sample behaviour) rather than a full per-sample ramp - see
    // deliverBlock()'s own comment for why this guard exists. Well below
    // the audible threshold for any bipolar [-1, 1] source (Lfo/
    // NoiseModulator both publish in that range).
    constexpr float flatnessEpsilon = 1e-4f;
}

void ModulationRouter::publish (ModulationSnapshot next)
{
    // Write into the buffer this thread already exclusively owns - the
    // reader can't be touching it (see this file's class comment), so a
    // plain move-assignment is safe here with no synchronization at all.
    slots[(size_t) writeSlot] = std::move (next);

    // Atomically swap it for the shared spare, marking it dirty (unread).
    // Whatever the exchange hands back becomes this thread's buffer to
    // write into next call - guaranteed to be a slot the reader doesn't
    // currently own, since the reader only ever gives up a slot it owns
    // via the mirror-image exchange in deliverBlock(), and there are only
    // ever 3 slots total split 1/1/1 across write-owned/read-owned/spare.
    const auto newState = (uint8_t) ((writeSlot << indexShift) | dirtyBit);
    const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
    writeSlot = oldState >> indexShift;
}

void ModulationRouter::deliverBlock (const AutomationClock& clock) noexcept
{
    // Claim the spare if there's unread data in it - same exchange
    // protocol as publish(), mirrored: give away the buffer this thread
    // currently owns (marked not-dirty, since a read is about to consume
    // whatever's in it), take back whatever the exchange returns. Skipped
    // when nothing's been published since the last call (dirtyBit unset)
    // purely as a fast path - an unconditional exchange every call would
    // still be correct, just pointlessly churns the atomic when nothing's
    // changed (e.g. no LFO/no modulation wired up yet, most blocks in a
    // typical session).
    if ((spareSlotState.load (std::memory_order_acquire) & dirtyBit) != 0)
    {
        const auto newState = (uint8_t) (readSlot << indexShift);
        const auto oldState = spareSlotState.exchange (newState, std::memory_order_acq_rel);
        readSlot = oldState >> indexShift;
    }

    const auto& snap = slots[(size_t) readSlot];

    // Stack-only accumulator, bounded by the same maxRoutes the published
    // snapshot itself is bounded by - no allocation on this thread.
    // `lastSum`/`srcMin`/`srcMax` are computed from each contributing
    // route's FINAL sample only, in one pass over `snap.routes` below -
    // cheap, and enough on their own both to reproduce this class's
    // original block-final behaviour (the fallback path) and to decide
    // whether a second, full per-sample pass is even worth doing.
    struct Accum
    {
        ResolvedParamTarget target;
        float base = 0.0f;
        float lastSum = 0.0f;   // sum of each contributing route's final-sample-only contribution
        juce::Range<float> range;
        bool logarithmic = false;
        std::atomic<float>* liveValue = nullptr;   // UI-display-only, see ModulationRoute::liveValue
        int numSamples = 0;     // min across contributing routes' sourceValue->numSamples; 0 = no source has published yet
        float srcMin = 0.0f;
        float srcMax = 0.0f;
        bool srcRangeSet = false;
        bool forcePerSample = false;   // any contributing route's source is Quality = High
        bool hasRoutes = false;        // false for a target only an automation lane drives
        const AutomationRoute* automation = nullptr;

        // MIDI Learn routes, kept apart: while the target's automation lane
        // is attached and the transport plays, a mapped CC is a hand on the
        // knob and adds nothing (automation record spec, "A mapped CC is a
        // hand on the knob"). Moving it detaches the lane on the message
        // thread, and from then on it adds as before.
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

        // M-MIDI.5: this route's source is a MIDI Learn mapping, not a real
        // Control-edge-connected node's processBlock() - refresh its single
        // sample from the message-thread-written held-value cell here, on
        // the audio thread, before it's read just below. See
        // ModulationRoute::midiHeldValue's own comment.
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
                continue;   // unreachable given the published snapshot's own bound - defensive only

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

        // Track this source's own min/max across the block - used below to
        // decide whether the block is "flat enough" to skip full per-sample
        // resolution. A route contributing amount == 0 still has its raw
        // source range tracked here (harmless: it would add nothing to the
        // sum either way, so it can't spuriously trip the per-sample path).
        for (int s = 0; s < r.sourceValue->numSamples; ++s)
        {
            const float v = r.sourceValue->samples[(size_t) s];
            if (! a.srcRangeSet) { a.srcMin = a.srcMax = v; a.srcRangeSet = true; }
            else { a.srcMin = juce::jmin (a.srcMin, v); a.srcMax = juce::jmax (a.srcMax, v); }
        }

        // Final-sample-only contribution - same formula this class always
        // used, kept as the fallback/UI-readout value regardless of which
        // path below actually gets taken.
        //
        // depthScale: a bipolar mod is in [-1, 1] - a full swing end-to-end
        // is a delta of 2 - so it's halved here to make a full amount=1
        // swing land on exactly +/-1 range-unit (a delta of 1) either side
        // of base, the "full depth sweeps half the knob's travel" contract.
        // A unipolar mod is already normalized to [0, 1] by applyUnipolar()
        // above - a full swing end-to-end is a delta of only 1 to begin
        // with - so it must NOT be halved again, or a unipolar route could
        // only ever reach half of its target's actual range even at full
        // amount and full source excursion (the bug this comment is fixing:
        // unipolar capped out at +0.5 instead of reaching +1.0/the range's
        // real top). Bipolar's own scale is completely unchanged.
        const int lastIndex = r.sourceValue->numSamples - 1;
        const float rawLast = lastIndex >= 0 ? predictedSourceSample (r, lastIndex) : 0.0f;
        const float modLast = applyUnipolar (rawLast, r.unipolar, r.sourceRange);
        const float depthScale = r.unipolar ? 1.0f : 0.5f;
        const float liveAmount = r.amountCell != nullptr ? r.amountCell->load (std::memory_order_acquire) : r.amount;

        // Fraction-space contribution - unitless regardless of the target's
        // own range, unlike `contribution` just below. This is what
        // contributionCell publishes (see its own doc comment for why a
        // visualizer needs THIS, not raw target-range units it has no way
        // to normalize by).
        const float normalizedContribution = liveAmount * modLast * depthScale;
        const float contribution = modulationContribution (rawLast, liveAmount, r.unipolar, r.sourceRange,
                                                           r.targetRange, r.logarithmic);
        if (r.midiHeldValue != nullptr)
            a.midiLastSum += contribution;
        else
            a.lastSum += contribution;

        // Signal Field readout - see ModulationRoute::contributionCell's own
        // comment. Final-sample-only, same as `contribution` itself; a
        // visualizer has no need for the expensive per-sample path below.
        if (r.contributionCell != nullptr)
            r.contributionCell->store (normalizedContribution, std::memory_order_relaxed);
    }

    // Arrangement automation: join each automated param to the target's
    // slot (or open one for a param nothing else modulates). The curve is
    // evaluated per target in the pass below.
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
    }

    // Scratch per-sample buffers for the "expensive path" below, reused
    // across targets - stack-only, sized to the largest possible block, no
    // allocation on this thread. `autoBase` holds an automated target's
    // per-sample base, in the space the sum happens in: a fraction of the
    // sweep for a logarithmic target, the value itself otherwise.
    std::array<float, SourceValueBlock::maxSamples> perSample;
    std::array<float, SourceValueBlock::maxSamples> autoBase;

    for (int i = 0; i < accumCount; ++i)
    {
        auto& a = accum[(size_t) i];

        // Automation: active only while playing and attached. A target
        // with routes keeps the routes' sample count; one driven by the
        // lane alone renders the next pass's length.
        const bool automationActive = a.automation != nullptr && a.automation->attached && clock.playing
                                      && clock.numSamples > 0;

        // Hand on the knob: an attached lane while playing mutes the
        // target's MIDI routes. A target left with no other route renders
        // like one the lane alone drives.
        const bool muteMidi = a.automation != nullptr && a.automation->attached && clock.playing;
        if (! muteMidi)
            a.lastSum += a.midiLastSum;
        else if (! a.hasNonMidiRoutes)
            a.hasRoutes = false;
        else
            a.numSamples = a.nonMidiNumSamples;

        if (! a.hasRoutes)
            a.numSamples = automationActive ? juce::jmin (clock.numSamples, SourceValueBlock::maxSamples) : 0;

        const float knobBase = a.logarithmic ? valueToFraction (a.base, a.range.getStart(), a.range.getEnd()) : a.base;
        bool automationVaried = false;
        float automationFirst = knobBase;

        if (automationActive && a.numSamples > 0)
        {
            const auto& curve = *a.automation->curve;
            const int n = juce::jmin (a.numSamples, SourceValueBlock::maxSamples);
            float lo = 0.0f, hi = 0.0f;
            for (int s = 0; s < n; ++s)
            {
                const float fraction = curve.valueAt (clock.ppq + clock.beatsPerSample * s);
                float v = knobBase;
                if (fraction >= 0.0f)
                    v = a.logarithmic ? fraction : a.range.getStart() + fraction * a.range.getLength();
                autoBase[(size_t) s] = v;
                lo = s == 0 ? v : juce::jmin (lo, v);
                hi = s == 0 ? v : juce::jmax (hi, v);
            }
            automationFirst = autoBase[0];
            const float span = a.logarithmic ? 1.0f : juce::jmax (1.0e-6f, a.range.getLength());
            automationVaried = (hi - lo) / span > flatnessEpsilon;
        }

        // The base the cheap path uses, back in value units.
        if (automationActive && a.numSamples > 0)
            a.base = a.logarithmic ? fractionToValue (automationFirst, a.range.getStart(), a.range.getEnd()) : automationFirst;

        const bool sourceGenuinelyVaried = a.numSamples > 0 && a.srcRangeSet
                                              && (a.srcMax - a.srcMin) > flatnessEpsilon;

        // Quality = High on a contributing source forces the per-sample
        // path even when the source barely moved this block - "update the
        // target every sample" is the explicit contract of that switch.
        const bool doPerSample = a.numSamples > 0 && (sourceGenuinelyVaried || a.forcePerSample || automationVaried);

        if (! doPerSample)
        {
            // Cheap path: this class's original one-value-per-block
            // behaviour, unchanged - either the source hasn't published
            // real per-sample data yet, or it did but barely moved within
            // the block (not worth a full per-sample resolve).
            const float value = applyModulationSum (a.base, a.lastSum, a.range, a.logarithmic);

            // A param only a lane drives, sitting on its knob value: write
            // only on a change, so an idle automated plugin param is not
            // poked every block while stopped.
            const bool unchanged = ! a.hasRoutes && a.liveValue != nullptr
                                   && a.liveValue->load (std::memory_order_relaxed) == value;
            if (! unchanged)
                applyResolvedValue (a.target, value);

            if (a.liveValue != nullptr)
                a.liveValue->store (value, std::memory_order_relaxed);

            continue;
        }

        // Expensive path: the source genuinely varied within the block -
        // resolve a real per-sample curve so a target whose own DSP loop
        // is per-sample-hot (FilterProcessor's TPT path, e.g.) can
        // reproduce the source's actual shape rather than one step per
        // block - see SourceValueBlock's own comment for why this matters.
        const int numSamples = juce::jmin (a.numSamples, SourceValueBlock::maxSamples);
        const float baseFraction = a.logarithmic ? valueToFraction (a.base, a.range.getStart(), a.range.getEnd()) : 0.0f;
        const bool perSampleBase = automationActive;

        for (int s = 0; s < numSamples; ++s)
            perSample[(size_t) s] = 0.0f;   // per-sample sum accumulator, reset for this target

        for (int r = 0; r < snap.count; ++r)
        {
            if (slotOfRoute[(size_t) r] != i)
                continue;

            const auto& route = snap.routes[(size_t) r];
            if (muteMidi && route.midiHeldValue != nullptr)
                continue;   // hand on the knob, see above

            // Same depthScale reasoning as the final-sample-only fallback
            // above - a unipolar route's mod is already [0, 1], so it must
            // not also be halved the way a bipolar route's [-1, 1] mod is.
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

        for (int s = 0; s < numSamples; ++s)
        {
            float value;
            if (a.logarithmic)
            {
                const float base = perSampleBase ? autoBase[(size_t) s] : baseFraction;
                const float newFraction = juce::jlimit (0.0f, 1.0f, base + perSample[(size_t) s]);
                value = fractionToValue (newFraction, a.range.getStart(), a.range.getEnd());
            }
            else
            {
                value = (perSampleBase ? autoBase[(size_t) s] : a.base) + perSample[(size_t) s];
            }

            perSample[(size_t) s] = a.range.clipValue (value);
        }

        if (a.target.nativeTarget != nullptr)
            a.target.nativeTarget->setParamValueRamp (a.target.nativeParamId, perSample.data(), numSamples);
        else if (a.target.pluginTarget != nullptr)
            a.target.pluginTarget->setValue (perSample[(size_t) numSamples - 1]);   // plugin per-sample events: not yet wired

        if (a.liveValue != nullptr)
            a.liveValue->store (perSample[(size_t) numSamples - 1], std::memory_order_relaxed);
    }

    // Roll this block's source curves into `previousSamples` so the next
    // callback can extrapolate one block ahead (see predictedSourceSample).
    // Deduped by source-cell pointer across routes - a source fanning out to
    // several edges has one cell, and it must be rolled exactly once, AFTER
    // every route above has read both the current and previous block. Bounded
    // by the snapshot's own maxRoutes, so no allocation here.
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
