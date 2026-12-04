#include "NoiseModulatorProcessor.h"
#include "SeededHash.h"

#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

namespace
{
using Noise = NoiseModulatorProcessor;

// Independent hash streams over the same (seed, cycle) pair. A branch and
// layer offset is added to each, see the "chain" DESIGN NOTE.
constexpr uint32_t valueStream = 0x243f6a88u;
constexpr uint32_t chanceStream = 0x85a308d3u;
constexpr uint32_t baseStream = 0x13198a2eu;
constexpr uint32_t mutateStream = 0x7a1c3e55u;
constexpr uint32_t loopBaseStream = 0x4b7f1d29u;
constexpr uint32_t jitterStream = 0x9e3779b9u;

constexpr int gateChannel = 1;
constexpr juce::uint8 gateVelocity = 100;
constexpr int64_t noCycle = std::numeric_limits<int64_t>::min();

// See the "deterministic noise" DESIGN NOTE.
using seededhash::mix32;
using seededhash::hash01;

int64_t floorDiv (int64_t a, int64_t b) noexcept
{
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

int64_t floorMod (int64_t a, int64_t b) noexcept
{
    return a - floorDiv (a, b) * b;
}

// Stage 3: the u cycle j plays. Off, it is j's own draw.
double loopU (const Noise::Shape& shape, uint32_t stream, int64_t j) noexcept
{
    if (shape.loopLength < 2)
        return hash01 (shape.seed, j, valueStream + stream);

    const int64_t length = shape.loopLength;
    if (shape.frozen)
        j = shape.freezePass * length + floorMod (j, length);

    // Walk back one pass at a time to the latest cycle on this step that
    // fired Mutate. Bounded; past it, a fixed per-step value stands in.
    const double threshold = (double) shape.mutate;
    for (int pass = 0; pass < Noise::loopLookbackPasses; ++pass)
    {
        const int64_t i = j - (int64_t) pass * length;
        if (hash01 (shape.seed, i, mutateStream + stream) < threshold)
            return hash01 (shape.seed, i, valueStream + stream);
    }
    return hash01 (shape.seed, floorMod (j, length), loopBaseStream + stream);
}

double layerWeightSum (const Noise::Shape& shape) noexcept
{
    double sum = 0.0, w = 1.0;
    for (int layer = 0; layer < juce::jlimit (1, Noise::maxOctaves, shape.octaves); ++layer)
    {
        sum += w;
        w *= (double) shape.rough;
    }
    return sum;
}
} // namespace

float NoiseModulatorProcessor::targetValue (const Shape& shape, uint32_t stream, int64_t cycle) noexcept
{
    double u = -1.0;

    if (shape.chance >= 1.0f)
    {
        u = loopU (shape, stream, cycle);
    }
    else if (shape.chance <= 0.0f)
    {
        // Nothing ever fires, so skip the full-length walk.
        u = hash01 (shape.seed, 0, baseStream + stream);
    }
    else
    {
        // The latest cycle at or before this one that fired Chance holds
        // the target. Bounded walk, see the "chain" DESIGN NOTE.
        const double threshold = juce::jmax (0.0, (double) shape.chance);
        for (int back = 0; back < chanceLookbackCycles; ++back)
        {
            const int64_t j = cycle - back;
            if (hash01 (shape.seed, j, chanceStream + stream) < threshold)
            {
                u = loopU (shape, stream, j);
                break;
            }
        }
        if (u < 0.0)
            u = hash01 (shape.seed, 0, baseStream + stream);
    }

    return distribute (shape, u);
}

float NoiseModulatorProcessor::distribute (const Shape& shape, double u) noexcept
{
    if (shape.spread != 0.5f)
    {
        // A power curve around the centre: under 50% pulls values in (0%
        // is a flat centre), over 50% pushes them out to the extremes.
        const double x = 2.0 * u - 1.0;
        const double exponent = std::exp2 ((0.5 - (double) shape.spread) * 4.0);
        const double gain = juce::jmin (1.0, (double) shape.spread * 4.0);
        const double shaped = (x < 0.0 ? -1.0 : 1.0) * std::pow (std::abs (x), exponent) * gain;
        u = (shaped + 1.0) * 0.5;
    }

    if (shape.bias != 0.0f)
        u = std::pow (u, std::exp2 (-2.0 * (double) shape.bias));

    if (shape.steps >= 2)
    {
        // Equal-width bins, so every level is equally likely, endpoints
        // included. Level 0 is -1, the top level is +1.
        const int n = shape.steps;
        const int level = juce::jlimit (0, n - 1, (int) std::floor (u * n));
        return (float) (2.0 * level / (double) (n - 1) - 1.0);
    }

    return (float) (2.0 * u - 1.0);
}

double NoiseModulatorProcessor::boundaryOffset (const Shape& shape, uint32_t stream, int64_t cycle) noexcept
{
    if (shape.jitter <= 0.0f)
        return 0.0;
    return (double) shape.jitter * (hash01 (shape.seed, cycle, jitterStream + stream) - 0.5);
}

int64_t NoiseModulatorProcessor::locateCycle (const Shape& shape, uint32_t stream, int64_t whole, double frac) noexcept
{
    if (shape.jitter <= 0.0f)
        return whole;

    // Jitter <= 0.9 moves a boundary by under half a cycle, so the cycle is
    // whole - 1, whole or whole + 1.
    if (frac < boundaryOffset (shape, stream, whole))
        return whole - 1;
    if (frac >= 1.0 + boundaryOffset (shape, stream, whole + 1))
        return whole + 1;
    return whole;
}

bool NoiseModulatorProcessor::firesChance (const Shape& shape, uint32_t stream, int64_t cycle) noexcept
{
    return shape.chance >= 1.0f
        || hash01 (shape.seed, cycle, chanceStream + stream) < juce::jmax (0.0, (double) shape.chance);
}

float NoiseModulatorProcessor::glide (const Shape& shape, float start, float end, double t, bool leading) noexcept
{
    double s = (double) shape.smooth;
    if (shape.riseFall < 0.0f && end > start)
        s *= 1.0 + (double) shape.riseFall;
    else if (shape.riseFall > 0.0f && end < start)
        s *= 1.0 - (double) shape.riseFall;

    double u;
    if (leading)
    {
        if (s <= 0.0)
            return end;
        u = juce::jlimit (0.0, 1.0, t / s);
    }
    else
    {
        const double holdEnd = 1.0 - s;
        if (s <= 0.0 || t < holdEnd)
            return start;
        u = juce::jlimit (0.0, 1.0, (t - holdEnd) / s);
    }

    double e;
    switch (shape.curve)
    {
        case Curve::Linear: e = u; break;
        case Curve::Exp:    e = (1.0 - std::exp (-5.0 * u)) / (1.0 - std::exp (-5.0)); break;
        // Smoothstep (3u^2 - 2u^3) so consecutive cycles join with zero
        // slope instead of a corner at every target.
        case Curve::Ease:
        default:            e = u * u * (3.0 - 2.0 * u); break;
    }
    return (float) (start + (end - start) * e);
}

float NoiseModulatorProcessor::rawCurve (float start, float end, float smoothAmount, double t) noexcept
{
    Shape shape;
    shape.smooth = smoothAmount;
    return glide (shape, start, end, t);
}

float NoiseModulatorProcessor::outputStage (const Shape& shape, float raw) noexcept
{
    const float v = shape.unipolar ? (raw + 1.0f) * 0.5f : raw;
    return juce::jlimit (-1.0f, 1.0f, v * shape.amount + shape.offset);
}

float NoiseModulatorProcessor::mixB (const Shape& shape, float a, float independent) noexcept
{
    const float c = shape.corrB;
    return c >= 0.0f ? independent + (a - independent) * c
                     : independent + (-a - independent) * -c;
}

int NoiseModulatorProcessor::gatePitch (const Shape& shape, float value) noexcept
{
    const double u = juce::jlimit (0.0, 1.0, ((double) value + 1.0) * 0.5);
    return juce::jlimit (0, 127, shape.root + (int) std::lround (u * shape.range));
}

int NoiseModulatorProcessor::defaultSeedForNode (uint32_t nodeId) noexcept
{
    return (int) (mix32 (nodeId ^ 0x5bd1e995u) % (uint32_t) (maxSeed + 1));
}

// --- Evaluator ---------------------------------------------------------------

void NoiseModulatorProcessor::Evaluator::invalidate() noexcept
{
    for (auto& c : a)
        c.valid = false;
    for (auto& c : b)
        c.valid = false;
}

float NoiseModulatorProcessor::Evaluator::target (uint32_t stream, bool sampled, int64_t k) const noexcept
{
    if (! sampled)
        return targetValue (shape, stream, k);

    // Sample In leads by one cycle: cycle k glides from k - 1's sample to
    // its own, see the "Sample In" DESIGN NOTE.
    float u = 0.5f;
    (void) sampler->historyValue (k - 1, u);
    return distribute (shape, u);
}

void NoiseModulatorProcessor::Evaluator::place (Cursor& c, uint32_t stream, bool sampled, int64_t whole, double frac) noexcept
{
    if (c.valid)
    {
        const double rel = (double) (whole - c.k) + frac;
        if (rel >= c.off0 && rel < 1.0 + c.off1)
            return;
    }

    const int64_t k = locateCycle (shape, stream, whole, frac);
    // Consecutive cycles share a target, so reuse the last end.
    const bool next = c.valid && k == c.k + 1;
    c.start = next ? c.end : target (stream, sampled, k);
    c.off0 = next ? c.off1 : boundaryOffset (shape, stream, k);
    c.end = target (stream, sampled, k + 1);
    c.off1 = boundaryOffset (shape, stream, k + 1);
    c.k = k;
    c.valid = true;
}

float NoiseModulatorProcessor::Evaluator::layerSum (std::array<Cursor, maxOctaves>& cursors, uint32_t branch,
                                                    int64_t whole, double frac, const Override* ov, Eval* base) noexcept
{
    const int layers = juce::jlimit (1, maxOctaves, shape.octaves);
    double sum = 0.0, weights = 0.0, w = 1.0;

    for (int layer = 0; layer < layers; ++layer)
    {
        // Layer n runs 2^n times faster: the same position, scaled.
        int64_t lw = whole;
        double lf = frac;
        if (layer > 0)
        {
            const int64_t scale = int64_t { 1 } << layer;
            const double f = frac * (double) scale;
            const double fl = std::floor (f);
            lw = whole * scale + (int64_t) fl;
            lf = f - fl;
        }

        const uint32_t stream = branch + (uint32_t) layer * layerStride;
        const bool sampled = layer == 0 && branch == branchA && sampler != nullptr;
        Cursor& c = cursors[(size_t) layer];
        place (c, stream, sampled, lw, lf);

        const double rel = (double) (lw - c.k) + lf;
        const double t = juce::jlimit (0.0, 1.0, (rel - c.off0) / (1.0 + c.off1 - c.off0));
        const float start = (layer == 0 && ov != nullptr && ov->active && ov->cycle == c.k) ? ov->start : c.start;
        const float v = glide (shape, start, c.end, t, sampled);

        if (layer == 0 && base != nullptr)
        {
            base->baseCycle = c.k;
            base->baseT = t;
            base->baseStart = c.start;
            base->baseValue = sampled ? c.end : c.start;
        }

        if (layers == 1)
            return v;

        sum += w * (double) v;
        weights += w;
        w *= (double) shape.rough;
    }

    return (float) (sum / weights);
}

NoiseModulatorProcessor::Eval NoiseModulatorProcessor::Evaluator::evaluate (int64_t whole, double frac,
                                                                            const Override& ov, bool wantB) noexcept
{
    Eval e;
    e.a = layerSum (a, branchA, whole, frac, &ov, &e);
    if (wantB)
        e.b = shape.corrB >= 1.0f ? e.a : mixB (shape, e.a, layerSum (b, branchB, whole, frac, nullptr, nullptr));
    return e;
}

// --- Processor ---------------------------------------------------------------

NoiseModulatorProcessor::NoiseModulatorProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see LfoProcessor.cpp's identical constructor
{
}

NoiseModulatorProcessor::Shape NoiseModulatorProcessor::currentShape() const noexcept
{
    constexpr auto r = std::memory_order_relaxed;
    Shape s;
    s.seed = (uint32_t) seed.load (r);
    s.smooth = smooth.load (r);
    s.chance = chance.load (r);
    s.steps = steps.load (r);
    s.bias = bias.load (r);
    s.unipolar = unipolar.load (r) != 0;
    s.amount = amount.load (r);
    s.offset = offset.load (r);
    s.loopLength = loopLength.load (r);
    s.mutate = mutate.load (r);
    s.frozen = freeze.load (r) != 0;
    s.freezePass = freezePass.load (r);
    s.spread = spread.load (r);
    s.jitter = jitter.load (r);
    s.curve = (Curve) juce::jlimit (0, 2, curve.load (r));
    s.riseFall = riseFall.load (r);
    s.octaves = octaves.load (r);
    s.rough = rough.load (r);
    s.corrB = corrB.load (r);
    s.gateLength = gateLength.load (r);
    s.root = root.load (r);
    s.range = range.load (r);
    return s;
}

void NoiseModulatorProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    phase = 0.0;
    cycleIndex = 0;
    phaseLockedToTransport = false;
    lockedWhileStopped = false;
    retrigOverride = {};
    sampleIn.prepare (currentSampleRate, samplesPerBlock);
    scratchOutput.ensureSize (1024);
    heldNotes = 0;
    gateCycle = noCycle;
    gateOn = false;
    evaluatorPrimed = false;
    wasSampling = isSampling();
    lastRecordedCycle = noCycle;
    clearHistory();
    lastRaw = targetValue (currentShape(), 0);
    syncRelock.reset();
    relockDeclickA.prepare (currentSampleRate);
    relockDeclickB.prepare (currentSampleRate);
}

void NoiseModulatorProcessor::releaseResources() {}

void NoiseModulatorProcessor::lockToPosition (bool synced, double lengthBeats, double hz,
                                              double ppq, double seconds) noexcept
{
    const double base = synced ? (ppq / lengthBeats) : (seconds * hz);
    if (! std::isfinite (base))
        return;

    const double whole = std::floor (base);
    cycleIndex = static_cast<int64_t> (whole);
    phase = base - whole;
    retrigOverride.active = false;

    // A seek or loop wrap can land back in the cycle just played. It is a
    // new pass through that cycle: its gate fires again and Sample In
    // samples again, so the cached cursors must be dropped too.
    gateCycle = noCycle;
    lastRecordedCycle = noCycle;
    evaluator.invalidate();
}

void NoiseModulatorProcessor::jumpToCycle (const Shape& shape, int64_t cycle) noexcept
{
    // Cycle `cycle` starts at cycle + its Jitter offset, possibly in the
    // previous whole cycle.
    const double off = boundaryOffset (shape, branchA, cycle);
    if (off < 0.0)
    {
        cycleIndex = cycle - 1;
        phase = 1.0 + off;
    }
    else
    {
        cycleIndex = cycle;
        phase = off;
    }
}

void NoiseModulatorProcessor::clearHistory() noexcept
{
    for (auto& e : history)
        e.cycle.store (noCycle, std::memory_order_relaxed);
}

bool NoiseModulatorProcessor::historyValue (int64_t cycle, float& u) const noexcept
{
    const auto& e = history[(size_t) floorMod (cycle, historySize)];
    if (e.cycle.load (std::memory_order_acquire) != cycle)
        return false;
    u = e.value.load (std::memory_order_relaxed);
    return true;
}

bool NoiseModulatorProcessor::historyReg (int64_t cycle, float& reg) const noexcept
{
    const auto& e = history[(size_t) floorMod (cycle, historySize)];
    if (e.cycle.load (std::memory_order_acquire) != cycle)
        return false;
    reg = e.reg.load (std::memory_order_relaxed);
    return true;
}

void NoiseModulatorProcessor::recordSample (const Shape& shape, int64_t cycle, float input) noexcept
{
    // See the "Sample In" DESIGN NOTE: the loop register takes the input
    // unless it replays the cycle one Length back, then Chance decides
    // whether the cycle takes the register or holds.
    const float fresh = juce::jlimit (0.0f, 1.0f, (input + 1.0f) * 0.5f);
    float reg = fresh;
    if (shape.loopLength >= 2)
    {
        float previous = 0.0f;
        if (historyReg (cycle - shape.loopLength, previous)
            && (shape.frozen || hash01 (shape.seed, cycle, mutateStream) >= (double) shape.mutate))
            reg = previous;
    }

    float value = reg;
    if (! firesChance (shape, branchA, cycle))
    {
        float held = 0.0f;
        if (historyValue (cycle - 1, held))
            value = held;
    }

    auto& e = history[(size_t) floorMod (cycle, historySize)];
    e.cycle.store (noCycle, std::memory_order_relaxed);
    e.reg.store (reg, std::memory_order_relaxed);
    e.value.store (value, std::memory_order_relaxed);
    e.cycle.store (cycle, std::memory_order_release);
}

void NoiseModulatorProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    // Falls back to 120 BPM with no host position - see LfoProcessor.cpp's
    // identical rationale.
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

    // Sampled once per block, like Lfo's own params. The evaluator's cached
    // cycles stay valid until a param moves.
    const Shape shape = currentShape();
    const bool sampling = isSampling();
    if (sampling != wasSampling)
    {
        clearHistory();
        lastRecordedCycle = noCycle;
        wasSampling = sampling;
        evaluatorPrimed = false;
    }
    if (! evaluatorPrimed || ! (evaluator.shape == shape))
    {
        evaluator.shape = shape;
        evaluator.sampler = sampling ? this : nullptr;
        evaluator.invalidate();
        evaluatorPrimed = true;
    }
    sampleIn.beginBlock();

    const auto retrigMode = (Retrig) juce::jlimit (0, 2, retrig.load (std::memory_order_relaxed));

    // See the "transport" DESIGN NOTE: stopped locks the cycle index onto
    // the stop position and pins phase to 0, so Play resumes without a
    // jump. It locks again whenever that position moves, a seek while
    // stopped or a Rate change. Between locks a Note On may move the clock,
    // and that move stays. Playing locks on the first block and after a
    // jump.
    const bool transportStopped = havePosition && ! isPlayingNow;
    const bool rateEdited = syncRelock.update (synced, lengthBeats);

    if (transportStopped)
    {
        const double stopBase = synced ? ppqPosition / lengthBeats : timeInSeconds * hz;
        if (! lockedWhileStopped || stopBase != stoppedLockBase)
        {
            lockToPosition (synced, lengthBeats, hz, ppqPosition, timeInSeconds);
            phase = 0.0;
            lockedWhileStopped = true;
            stoppedLockBase = stopBase;
        }
        phaseLockedToTransport = false;
    }
    else
    {
        lockedWhileStopped = false;
        // A user edit of the synced Rate or Sync re-locks like a jump, with a
        // short crossfade on both outputs. See SyncRelock.h.
        const bool relockForEdit = rateEdited && havePosition && phaseLockedToTransport && ! jumped;
        if (havePosition && (! phaseLockedToTransport || jumped || relockForEdit))
        {
            lockToPosition (synced, lengthBeats, hz, ppqPosition, timeInSeconds);
            phaseLockedToTransport = true;
            if (relockForEdit)
            {
                relockDeclickA.trigger();
                relockDeclickB.trigger();
            }
        }
    }

    scratchOutput.clear();
    if (transportStopped)
    {
        if (gateOn)
            scratchOutput.addEvent (juce::MidiMessage::noteOff (gateChannel, gateSoundingPitch), 0);
        gateOn = false;
        gateCycle = noCycle;
    }

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    // Every sample's value is published, not just the block's final one -
    // see LfoProcessor.cpp's identical comment.
    const int cellCapacity = outputCell != nullptr ? SourceValueBlock::maxSamples : 0;
    const int cellCapacityB = outputCellB != nullptr ? SourceValueBlock::maxSamples : 0;
    const bool wantB = outputCellB != nullptr;

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate retrigger, see the "retrigger" DESIGN NOTE.
        bool retriggered = false;
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto message = (*midiIt).getMessage();
            if (message.isNoteOn())
            {
                ++heldNotes;
                // A chord is one retrigger, not one cycle per note.
                if (retrigMode != Retrig::Hold && ! retriggered)
                {
                    const int64_t k = locateCycle (shape, branchA, cycleIndex, phase);
                    int64_t next = k + 1;
                    if (retrigMode == Retrig::Reset && shape.loopLength >= 2)
                        next = k - floorMod (k, shape.loopLength) + shape.loopLength;
                    jumpToCycle (shape, next);
                    retriggered = true;
                }
            }
            else if (message.isNoteOff())
            {
                heldNotes = juce::jmax (0, heldNotes - 1);
            }
            else if (message.isAllNotesOff() || message.isAllSoundOff())
            {
                heldNotes = 0;
            }
            ++midiIt;
        }

        // Read every sample, so the ramp cursor stays in step.
        const float input = sampleIn.getNextValue();

        if (! transportStopped && ! (retrigMode == Retrig::Hold && heldNotes > 0))
        {
            phase += increment;
            if (phase >= 1.0)
            {
                const double wraps = std::floor (phase);
                phase -= wraps;
                cycleIndex += static_cast<int64_t> (wraps);
            }
        }

        if (sampling)
        {
            const int64_t k = locateCycle (shape, branchA, cycleIndex, phase);
            if (k != lastRecordedCycle)
            {
                recordSample (shape, k, input);
                lastRecordedCycle = k;
            }
        }

        if (retriggered)
        {
            // Blend layer 0's start toward the last output by Smooth. With
            // layers, the shift is scaled so the sum starts from there.
            const Eval pure = evaluator.evaluate (cycleIndex, phase, Override {}, false);
            float start;
            if (shape.octaves <= 1)
                start = pure.baseStart + (lastRaw - pure.baseStart) * shape.smooth;
            else
                start = pure.baseStart + (float) ((double) (lastRaw - pure.a) * shape.smooth * layerWeightSum (shape));
            retrigOverride = { true, pure.baseCycle, start };
        }

        const Eval e = evaluator.evaluate (cycleIndex, phase, retrigOverride, wantB);
        if (retrigOverride.active && e.baseCycle != retrigOverride.cycle)
            retrigOverride.active = false;
        lastRaw = e.a;

        const float outA = relockDeclickA.process (outputStage (shape, e.a));
        const float outB = relockDeclickB.process (outputStage (shape, e.b));
        if (i < cellCapacity)
            outputCell->samples[(size_t) i] = outA;
        if (i < cellCapacityB)
            outputCellB->samples[(size_t) i] = outB;

        // Gate Out: a note at the start of every cycle that fired Chance,
        // for Gate Len of it. A cycle entered past its gate stays silent.
        if (! transportStopped)
        {
            if (e.baseCycle != gateCycle)
            {
                if (gateOn)
                    scratchOutput.addEvent (juce::MidiMessage::noteOff (gateChannel, gateSoundingPitch), i);
                gateOn = false;
                gateCycle = e.baseCycle;
                if (e.baseT < (double) shape.gateLength && firesChance (shape, branchA, gateCycle))
                {
                    gateSoundingPitch = gatePitch (shape, e.baseValue);
                    scratchOutput.addEvent (juce::MidiMessage::noteOn (gateChannel, gateSoundingPitch, gateVelocity), i);
                    gateOn = true;
                }
            }
            else if (gateOn && e.baseT >= (double) shape.gateLength)
            {
                scratchOutput.addEvent (juce::MidiMessage::noteOff (gateChannel, gateSoundingPitch), i);
                gateOn = false;
            }
        }
    }

    if (outputCell != nullptr)
        outputCell->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);
    if (outputCellB != nullptr)
        outputCellB->numSamples = juce::jmin (numSamples, SourceValueBlock::maxSamples);

    currentPhase.store ((float) phase, std::memory_order_relaxed);
    currentPosition.store ((double) cycleIndex + phase, std::memory_order_relaxed);
    liveOverrideCycle.store (retrigOverride.cycle, std::memory_order_relaxed);
    liveOverrideStart.store (retrigOverride.start, std::memory_order_relaxed);
    liveOverrideActive.store (retrigOverride.active, std::memory_order_relaxed);

    // Retrigger input is consumed, never passed through. Copy rather than
    // swapWith(): see ScaleFitProcessor::processBlock.
    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void NoiseModulatorProcessor::computeScope (Scope& scope) const
{
    const Shape shape = currentShape();
    const bool sampling = isSampling();
    const double position = currentPosition.load (std::memory_order_relaxed);
    Override live;
    live.active = liveOverrideActive.load (std::memory_order_relaxed);
    live.cycle = liveOverrideCycle.load (std::memory_order_relaxed);
    live.start = liveOverrideStart.load (std::memory_order_relaxed);

    // Fast layers need a finer grid to read as more than aliasing.
    const int64_t perCycle = shape.octaves >= 3 ? 2 * scopeSamplesPerCycle : scopeSamplesPerCycle;
    const auto first = static_cast<int64_t> (std::floor ((position - scopeCyclesBefore) * (double) perCycle));
    const auto last = sampling ? static_cast<int64_t> (std::floor (position * (double) perCycle))
                               : static_cast<int64_t> (std::ceil ((position + scopeCyclesAfter) * (double) perCycle));

    scope.first = first;
    scope.samplesPerCycle = (int) perCycle;
    scope.pastOnly = sampling;
    scope.a.clear();
    scope.b.clear();
    scope.gates.clear();
    scope.loopStarts.clear();
    scope.a.reserve ((size_t) (last - first + 1));
    scope.b.reserve ((size_t) (last - first + 1));

    Evaluator ev (shape, sampling ? this : nullptr);
    for (int64_t g = first; g <= last; ++g)
    {
        const int64_t whole = floorDiv (g, perCycle);
        const double frac = (double) (g - whole * perCycle) / (double) perCycle;
        const Eval e = ev.evaluate (whole, frac, live, true);
        scope.a.push_back (outputStage (shape, e.a));
        scope.b.push_back (outputStage (shape, e.b));
    }

    // Gates and loop pass starts, exact rather than sampled.
    const int64_t kFirst = floorDiv (first, perCycle) - 1;
    const int64_t kLast = floorDiv (last, perCycle) + 1;
    for (int64_t k = kFirst; k <= kLast; ++k)
    {
        const double off0 = boundaryOffset (shape, branchA, k);
        const double start = (double) k + off0;
        if (shape.loopLength >= 2 && floorMod (k, shape.loopLength) == 0)
            scope.loopStarts.push_back (start);
        if (sampling && start > position)
            continue;
        if (firesChance (shape, branchA, k))
        {
            const double length = 1.0 + boundaryOffset (shape, branchA, k + 1) - off0;
            scope.gates.push_back (start);
            scope.gates.push_back (start + length * (double) shape.gateLength);
        }
    }
}

void NoiseModulatorProcessor::setParamValue (uint32_t paramId, float value)
{
    const auto whole = [value] (int lo, int hi) { return juce::jlimit (lo, hi, (int) std::round (value)); };

    switch (paramId)
    {
        case rateHzParamId:       rateHz.store (juce::jlimit (0.01f, 20.0f, value)); break;
        case syncEnabledParamId:  syncEnabled.store (whole (0, 1)); break;
        case syncDivisionParamId: syncLengthBeats.store (juce::jmax (0.0625f, value)); break;
        case smoothParamId:       smooth.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case seedParamId:         seed.store (whole (0, maxSeed)); break;
        case amountParamId:       amount.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case offsetParamId:       offset.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case unipolarParamId:     unipolar.store (whole (0, 1)); break;
        case chanceParamId:       chance.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case stepsParamId:        steps.store (whole (1, maxSteps)); break;
        case biasParamId:         bias.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case loopLengthParamId:   loopLength.store (whole (1, maxLoopLength)); break;
        case mutateParamId:       mutate.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case freezeParamId:       freeze.store (whole (0, 1)); break;
        case freezePassParamId:   freezePass.store (whole (0, maxFreezePass)); break;
        case spreadParamId:       spread.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case jitterParamId:       jitter.store (juce::jlimit (0.0f, maxJitter, value)); break;
        case curveParamId:        curve.store (whole (0, 2)); break;
        case riseFallParamId:     riseFall.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case octavesParamId:      octaves.store (whole (1, maxOctaves)); break;
        case roughParamId:        rough.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case retrigParamId:       retrig.store (whole (0, 2)); break;
        case corrBParamId:        corrB.store (juce::jlimit (-1.0f, 1.0f, value)); break;
        case gateLengthParamId:   gateLength.store (juce::jlimit (minGateLength, 1.0f, value)); break;
        case rootParamId:         root.store (whole (0, 127)); break;
        case rangeParamId:        range.store (whole (0, maxRange)); break;
        case sampleInParamId:     sampleIn.setTargetValue (juce::jlimit (-1.0f, 1.0f, value)); break;
        default: break;
    }
}

void NoiseModulatorProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == sampleInParamId)
        sampleIn.pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void NoiseModulatorProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == sampleInParamId)
        sampleIn.setModulationMode (mode);
    else if (paramId == syncDivisionParamId)
        syncRelock.setRateModulated (mode);
}

} // namespace loom
