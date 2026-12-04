#include "SequencerProcessor.h"
#include "BlockPpq.h"
#include "ScaleFitProcessor.h"
#include "SeededHash.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
constexpr uint32_t chanceStream = 0xa4093822u;
constexpr uint32_t directionStream = 0x5bd1e995u;

// The anchor joins a hash stream, so each Trigger or One-Shot re-arm rolls
// fresh instead of replaying pass 0's rolls every time. 960 ticks per beat
// is far finer than any two distinct anchors can be.
uint32_t anchoredStream (uint32_t base, double anchorPpq) noexcept
{
    const auto anchorTicks = static_cast<uint64_t> (std::llround (anchorPpq * 960.0));
    return base ^ seededhash::mix32 (static_cast<uint32_t> (anchorTicks)
                                     ^ seededhash::mix32 (static_cast<uint32_t> (anchorTicks >> 32)));
}

// Sequencer Scale choice -> ScaleFitProcessor::Scale value, -1 = Off.
// ScaleFit's Custom (11) is left out: it needs a note mask this node has
// no control for.
constexpr int scaleChoiceTable[SequencerProcessor::numScaleChoices] = {
    -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21
};

int64_t positiveMod (int64_t value, int64_t divisor) noexcept
{
    return ((value % divisor) + divisor) % divisor;
}
} // namespace

int SequencerProcessor::defaultSeedForNode (uint32_t nodeId) noexcept
{
    return (int) (seededhash::mix32 (nodeId ^ 0x299f31d0u) % (uint32_t) (maxSeed + 1));
}

bool SequencerProcessor::stepPlays (float chance, uint32_t seedValue, int stepIndex,
                                    int64_t passIndex, double anchorPpq) noexcept
{
    if (chance >= 1.0f)
        return true;
    if (chance <= 0.0f)
        return false;

    const uint32_t stream = anchoredStream (chanceStream, anchorPpq);
    const int64_t counter = passIndex * 1024 + (stepIndex & 1023);
    return seededhash::hash01 (seedValue, counter, stream) < (double) chance;
}

int SequencerProcessor::scaleMaskForChoice (int choice) noexcept
{
    if (choice <= 0 || choice >= numScaleChoices)
        return 0;
    return ScaleFitProcessor::scaleMask (static_cast<ScaleFitProcessor::Scale> (scaleChoiceTable[choice]));
}

int SequencerProcessor::sourceStep (Direction dir, int slot, int64_t pass, int numSlots,
                                    uint32_t seedValue, double anchorPpq) noexcept
{
    if (numSlots <= 1)
        return 0;
    slot = juce::jlimit (0, numSlots - 1, slot);

    switch (dir)
    {
        case Direction::reverse:
            return numSlots - 1 - slot;

        case Direction::pingPong:
        {
            // One cycle is up then down without repeating either end:
            // 0 1 2 3 2 1 | 0 1 2 3 2 1 for four steps.
            const int64_t period = 2 * (int64_t) numSlots - 2;
            const auto g = (int) positiveMod (pass * numSlots + slot, period);
            return g < numSlots ? g : (int) period - g;
        }

        case Direction::random:
        {
            const double u = seededhash::hash01 (seedValue, pass * 1024 + (slot & 1023),
                                                 anchoredStream (directionStream, anchorPpq));
            return juce::jlimit (0, numSlots - 1, (int) (u * numSlots));
        }

        case Direction::forward:
        default:
            return slot;
    }
}

bool SequencerProcessor::conditionPlays (int condition, int64_t pass, int64_t firstPass) noexcept
{
    switch (static_cast<Condition> (condition))
    {
        case Condition::oneOfTwo:    return positiveMod (pass, 2) == 0;
        case Condition::twoOfTwo:    return positiveMod (pass, 2) == 1;
        case Condition::oneOfFour:   return positiveMod (pass, 4) == 0;
        case Condition::twoOfFour:   return positiveMod (pass, 4) == 1;
        case Condition::threeOfFour: return positiveMod (pass, 4) == 2;
        case Condition::fourOfFour:  return positiveMod (pass, 4) == 3;
        case Condition::first:       return pass == firstPass;
        case Condition::notFirst:    return pass != firstPass;
        case Condition::always:
        default:                     return true;
    }
}

SequencerProcessor::SequencerProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see this class's header comment
{
}

void SequencerProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    releaseOnNextBlock = true;
    soundingNoteIndex = -1;
    soundingHit = -1;

    // This node only ever sounds one voice at a time (see
    // soundingNoteIndex's own comment), so a block can carry at most one
    // steal (off+on) per hit plus a handful of note events - generous
    // headroom even at four ratchet hits per step.
    scratchOutput.ensureSize (8192);
}

void SequencerProcessor::releaseResources() {}

void SequencerProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == keyParamId)
        key.store (juce::jlimit (0, numKeys - 1, (int) std::round (value)));
    else if (paramId == octaveParamId)
        octave.store (juce::jlimit (minOctave, maxOctave, (int) std::round (value)));
    else if (paramId == velocityModParamId)
        velocityModOffset.store (value, std::memory_order_relaxed);
    else if (paramId == decayModParamId)
        decayModOffset.store (value, std::memory_order_relaxed);
    else if (paramId == rateParamId)
        rateDivisionIndex.store (juce::jlimit (0, 9, (int) std::round (value)));
    else if (paramId == oneShotParamId)
        oneShot.store (value >= 0.5f ? 1 : 0);
    else if (paramId == pitchModParamId)
        pitchModOffset.store (value, std::memory_order_relaxed);
    else if (paramId == chanceModParamId)
        chanceModOffset.store (value, std::memory_order_relaxed);
    else if (paramId == seedParamId)
        seed.store (juce::jlimit (0, maxSeed, (int) std::round (value)));
    else if (paramId == swingParamId)
        swing.store (juce::jlimit (0.0f, 1.0f, value), std::memory_order_relaxed);
    else if (paramId == directionParamId)
        direction.store (juce::jlimit (0, numDirections - 1, (int) std::round (value)));
    else if (paramId == scaleParamId)
        scaleMask.store (scaleMaskForChoice ((int) std::round (value)));
}

void SequencerProcessor::setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats)
{
    auto& target = patterns.writeBuffer();
    target.count = juce::jmin (static_cast<int> (notes.size()), PatternSnapshot::maxNotes);

    for (int i = 0; i < target.count; ++i)
        target.notes[(size_t) i] = notes[(size_t) i];

    // Guards processBlock()'s std::fmod below against a zero/negative
    // length - a malformed call (e.g. a stale UI value) shouldn't be able to
    // divide by zero on the audio thread.
    target.lengthBeats = juce::jmax (0.0625, lengthBeats);

    patterns.publish();
}

// DESIGN NOTE, Trigger and Loop-versus-One-Shot windowing: triggerAnchorPpq
// is the single source of truth for "where in the pattern are we" - every
// position calculation below reads `ppq - triggerAnchorPpq` rather than raw
// ppq. It only ever moves in two places: (1) a Note On on the Trigger port,
// snapped to that note's own sample-accurate ppq position, regardless of
// Loop/One-Shot mode; (2) a stopped-to-playing transport transition while
// One-Shot is checked, snapped to this block's own start. Loop mode's
// windowing (the existing two-window wraparound split, now anchor-
// adjusted) and One-Shot mode's windowing (a new single non-wrapping
// window, silent once beatsSincePass reaches the pattern's own length) are
// two genuinely separate branches below, NOT one shared formula - a
// one-shot pass never needs the wraparound split at all, since it never
// loops. Both branches feed the same per-window slot walk, chronological
// sort and ownership walk afterward.
void SequencerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();

    // Trigger pass: scan for an incoming Note On before anything clears the
    // shared buffer. Any Note On fires it regardless of pitch/channel,
    // matching Lfo/Envelope/CurveLfo's own pitch-agnostic Retrigger
    // convention - Sequencer has exactly one MIDI input port, so nothing in
    // this buffer can come from anywhere else.
    bool triggerFired = false;
    int triggerSampleOffset = 0;
    for (const auto metadata : midiOut)
    {
        if (metadata.getMessage().isNoteOn())
        {
            triggerFired = true;
            triggerSampleOffset = metadata.samplePosition;   // last one wins if several arrive
        }
    }

    midiOut.clear();

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
    {
        liveStep.store (-1, std::memory_order_relaxed);
        return;   // no host position available - stay silent rather than guess
    }

    const auto ppqOpt = position->getPpqPosition();
    const auto bpmOpt = position->getBpm();
    if (! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
    {
        liveStep.store (-1, std::memory_order_relaxed);
        return;
    }

    const bool isPlayingNow = position->getIsPlaying();
    const bool isOneShot = oneShot.load (std::memory_order_relaxed) != 0;
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());

    // Transport-start pass: re-arms a One-Shot instance for exactly one
    // fresh pass, anchored at this block's own start. Deliberately does
    // NOT fire when One-Shot is unchecked, which is what keeps default
    // loop behavior untouched for every project that doesn't use this
    // feature. If a trigger ALSO fires in this same block, its own
    // sample-accurate anchor (below) is applied after this coarser one, so
    // it wins.
    //
    // DESIGN NOTE, arrangement panel held-state audit: a seek or loop wrap
    // re-arms One-Shot exactly like a fresh Play. Left alone, a backward
    // jump past the anchor made beatsSincePass negative and the pass
    // silently waited for the clock to catch up with the old anchor.
    const bool restarted = (! wasPlayingLastBlock || jumped) && isPlayingNow;
    if (restarted && isOneShot)
        triggerAnchorPpq = *ppqOpt;

    // Bug fix: leaving One-Shot mode drops any anchor a trigger or the
    // transport-start re-arm above left behind - see this class's own
    // top-of-file DESIGN NOTE. Without this, Loop mode's own
    // fmod(ppq - triggerAnchorPpq, lengthBeats) below stays phase-shifted
    // by that stale value forever, since nothing else ever moves the
    // anchor back toward 0.
    const bool leftOneShot = wasOneShotLastBlock && ! isOneShot;
    if (leftOneShot)
        triggerAnchorPpq = 0.0;

    wasPlayingLastBlock = isPlayingNow;
    wasOneShotLastBlock = isOneShot;

    const bool patternChanged = patterns.acquireLatest();
    const auto& pattern = patterns.readBuffer();

    // Closes the one voice, if any, at `offset` in `out`.
    const auto releaseVoice = [this] (juce::MidiBuffer& out, int offset)
    {
        if (soundingHit == -1)
            return;
        out.addEvent (juce::MidiMessage::noteOff (1, currentPitch), offset);
        soundingNoteIndex = -1;
        soundingHit = -1;
        soundingTied = false;
    };

    if (patternChanged || releaseOnNextBlock)
    {
        // Live pattern edits, see the header's DESIGN NOTE: find the
        // sounding step in the new pattern by its startBeat.
        int keptIndex = -1;
        if (! releaseOnNextBlock && soundingHit != -1
            && std::abs (pattern.lengthBeats - lastPatternLengthBeats) < 1.0e-9)
        {
            for (int i = 0; i < pattern.count; ++i)
            {
                if (std::abs (pattern.notes[(size_t) i].startBeat - soundingStartBeat) < 1.0e-6)
                {
                    keptIndex = i;
                    break;
                }
            }
        }

        if (keptIndex != -1)
        {
            soundingNoteIndex = keptIndex;
            recheckSoundingGate = true;
        }
        else
        {
            releaseVoice (midiOut, 0);
        }

        releaseOnNextBlock = false;
    }
    lastPatternLengthBeats = pattern.lengthBeats;

    // Held-state audit, see the One-Shot re-arm above: the sounding step's
    // note-off sits in the skipped part of the timeline, so close it now
    // rather than letting it ring until the next step happens to steal it.
    if (jumped)
        releaseVoice (midiOut, 0);

    const int numSamples = buffer.getNumSamples();
    int stepNow = -1;

    if (! isPlayingNow)
    {
        // A trigger arriving while stopped is ignored outright - see this
        // class's own top-of-file DESIGN NOTE - so triggerFired is never
        // consulted in this branch, same as before this feature existed.
        releaseVoice (midiOut, 0);
    }
    else
    {
        const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
        const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
        const double lengthBeats = pattern.lengthBeats;

        // Trigger pass: cuts whatever's sounding and restarts the pattern
        // at its OWN sample, in both Loop and One-Shot mode. Applied before
        // this block's own windows are computed below, so the rest of this
        // block's scheduling already runs against the new anchor.
        if (triggerFired)
        {
            releaseVoice (midiOut, triggerSampleOffset);
            triggerAnchorPpq = *ppqOpt + (double) triggerSampleOffset / samplesPerBeat;
        }

        const float velocityOffset = velocityModOffset.load (std::memory_order_relaxed);
        const int rateIndex = juce::jlimit (0, 9, rateDivisionIndex.load (std::memory_order_relaxed));
        const double stepBeats = beatsPerDivision[(size_t) rateIndex];
        const double decayOffsetBeats = (double) decayModOffset.load (std::memory_order_relaxed) * stepBeats;

        // Bug fix, mod offsets pushing a step past its own range: the
        // effective gate (step Decay + Decay Mod) is clamped to
        // [minGateFraction of one step, the whole pattern length]. Below the
        // floor, a zero-length gate put its note-off on the same sample as
        // its note-on, the sort placed the off first, and the step hung on
        // until the next step stole it. Above the pattern length, the
        // single wrap below could never bring the end back into range, so
        // the note-off never fired at all. minGateFraction matches the
        // floor sequencerEdit.ts's Decay row already applies.
        constexpr double minGateFraction = 0.01;
        const double minGateBeats = juce::jmin (minGateFraction * stepBeats, lengthBeats);

        // Under a tempo map the span comes from the transport's own
        // ppqAtSample() instead, the same telescoping (BlockPpq.h).
        const auto samplesOpt = position->getTimeInSamples();
        const auto mapped = tempoMapBlockPpq (playHead, *position, numSamples);
        const double blockSpanBeats = mapped ? mapped->end - mapped->start
            : samplesOpt.hasValue()
            ? (static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * (*bpmOpt) / 60.0)
              - (static_cast<double> (*samplesOpt) / currentSampleRate * (*bpmOpt) / 60.0)
            : blockBeats;

        // Shared pitch for this block; each step adds its own stored
        // offset at note-on time below (step pitch pass), then Scale snaps.
        const int keyNow = key.load (std::memory_order_relaxed);
        const int pitchBase = fixedPitch + keyNow + octave.load (std::memory_order_relaxed) * 12;
        const int pitchModSemis = juce::jlimit (minStepPitchOffset, maxStepPitchOffset,
                                                (int) std::lround (pitchModOffset.load (std::memory_order_relaxed)));
        const int mask = scaleMask.load (std::memory_order_relaxed);

        const float chanceOffset = chanceModOffset.load (std::memory_order_relaxed);
        const auto seedValue = static_cast<uint32_t> (seed.load (std::memory_order_relaxed));
        const double swingBeats = (double) swing.load (std::memory_order_relaxed) * 0.5 * stepBeats;
        const auto dir = static_cast<Direction> (juce::jlimit (0, numDirections - 1, direction.load (std::memory_order_relaxed)));

        // Groove DESIGN NOTE: the time slots of one pass. Every note below
        // the pattern length lands in one, so Forward plays exactly the
        // notes it always did.
        const int numSlots = juce::jlimit (1, maxSlots, (int) std::ceil (lengthBeats / stepBeats - 1.0e-9));

        // Each slot's notes, as a chain through the snapshot (a step is
        // normally one note; a malformed pattern with two on one step
        // still plays both, as before).
        std::array<int16_t, maxSlots> firstNote;
        firstNote.fill (-1);
        std::array<int16_t, PatternSnapshot::maxNotes> nextNote;
        for (int i = pattern.count - 1; i >= 0; --i)
        {
            const int idx = (int) std::floor (pattern.notes[(size_t) i].startBeat / stepBeats + 1.0e-9);
            if (idx < 0 || idx >= numSlots)
                continue;
            nextNote[(size_t) i] = firstNote[(size_t) idx];
            firstNote[(size_t) idx] = (int16_t) i;
        }

        // `pass` counts whole pattern passes since the anchor, for Chance,
        // Condition and Direction.
        struct Window { double beatStart, beatEnd; int sampleOffset; int64_t pass; };
        std::array<Window, 2> windows;
        int numWindows = 0;

        // >= 0 only when a One-Shot pass's own end got clamped into this
        // block (i.e. the pass finishes partway through it) - the sample
        // offset (within this block) to force a note-off at, after the
        // ownership walk below, if something is still sounding at that
        // point.
        int oneShotForcedOffSample = -1;

        // Pattern-relative position at this block's start, for the kept-
        // voice gate re-check and the step LED below.
        double passPosition = 0.0;
        bool passRunning = true;

        if (isOneShot)
        {
            // Deliberately NOT clamped to >= 0: a same-block trigger
            // legitimately makes this negative for the part of the block
            // before the trigger sample, and the per-window offset
            // arithmetic below already resolves that on its own.
            const double beatsSincePass = *ppqOpt - triggerAnchorPpq;
            passPosition = beatsSincePass;
            firstPass = 0;   // every One-Shot pass is pass 0, a first pass

            if (beatsSincePass >= lengthBeats)
            {
                // The pass already finished - release and schedule nothing
                // else this block, same unconditional-cleanup idiom as the
                // stopped-transport branch above.
                releaseVoice (midiOut, 0);
                passRunning = false;
            }
            else
            {
                const double windowEnd = juce::jmin (beatsSincePass + blockSpanBeats, lengthBeats);
                windows[(size_t) numWindows++] = { beatsSincePass, windowEnd, 0, 0 };

                if (beatsSincePass + blockSpanBeats > lengthBeats)
                    oneShotForcedOffSample = juce::jlimit (0, numSamples - 1,
                        (int) std::lround ((lengthBeats - beatsSincePass) * samplesPerBeat));
            }
        }
        else
        {
            const double sinceAnchor = *ppqOpt - triggerAnchorPpq;
            double blockStartBeat = std::fmod (sinceAnchor, lengthBeats);
            if (blockStartBeat < 0.0)
                blockStartBeat += lengthBeats;
            passPosition = blockStartBeat;

            // Rounded from the same fmod result, so the pass number can
            // never disagree with blockStartBeat at a pass boundary.
            const auto pass = static_cast<int64_t> (std::llround ((sinceAnchor - blockStartBeat) / lengthBeats));

            // Bug fix, First and Not first: they counted from the anchor,
            // which Loop mode leaves at song beat 0, so starting playback
            // anywhere past the first pass never played a First step. The
            // first pass is now the one playback starts in (Play, a seek, a
            // loop wrap); a Trigger moves the anchor, so its pass 0.
            if (triggerFired)
                firstPass = 0;
            else if (restarted || leftOneShot)
                firstPass = pass;

            if (blockStartBeat + blockSpanBeats <= lengthBeats)
            {
                windows[(size_t) numWindows++] = { blockStartBeat, blockStartBeat + blockSpanBeats, 0, pass };
            }
            else
            {
                const double firstBeats = lengthBeats - blockStartBeat;
                const int firstSamples = static_cast<int> (std::lround (firstBeats * samplesPerBeat));
                windows[(size_t) numWindows++] = { blockStartBeat, lengthBeats, 0, pass };
                windows[(size_t) numWindows++] = { 0.0, blockSpanBeats - firstBeats, firstSamples, pass + 1 };
            }
        }

        const auto offsetIn = [&] (const Window& win, double beat)
        {
            return juce::jlimit (0, numSamples - 1,
                                 win.sampleOffset + static_cast<int> (std::lround ((beat - win.beatStart) * samplesPerBeat)));
        };

        // Each hit's gate: the step's Decay plus Decay Mod, clamped, split
        // across its ratchet hits.
        const auto hitGateFor = [&] (const MidiNoteDescriptor& note)
        {
            const int ratchet = juce::jlimit (1, maxRatchet, note.ratchet);
            const double gate = juce::jlimit (minGateBeats, lengthBeats, (double) note.lengthBeats + decayOffsetBeats);
            return juce::jmax (minGateBeats, gate / ratchet);
        };

        // Live pattern edits, see the header's DESIGN NOTE: a kept voice
        // takes its step's NEW gate, measured from where its hit started.
        // In Loop mode a gate may have started in the previous pass.
        if (recheckSoundingGate && soundingHit != -1 && soundingTied && pattern.notes[(size_t) soundingNoteIndex].link == 1)
        {
            // A tied voice still tied keeps its hand-over end.
        }
        else if (recheckSoundingGate && soundingHit != -1)
        {
            soundingTied = false;
            const double gate = hitGateFor (pattern.notes[(size_t) soundingNoteIndex]);
            double elapsed = passPosition - soundingHitStart;
            if (! isOneShot && elapsed < 0.0)
                elapsed += lengthBeats;

            if (elapsed >= gate)
                releaseVoice (midiOut, 0);
            else
                soundingEnd = soundingHitStart + gate;
        }

        int numEvents = 0;
        const int capacity = static_cast<int> (events.size());

        // The voice carried in from an earlier block ends here if its
        // locked end falls in one of this block's windows.
        if (soundingHit != -1)
        {
            const double end = soundingEnd >= lengthBeats ? soundingEnd - lengthBeats : soundingEnd;
            for (int w = 0; w < numWindows; ++w)
            {
                const auto& win = windows[(size_t) w];
                if (end >= win.beatStart && end < win.beatEnd)
                {
                    events[(size_t) numEvents++] = { offsetIn (win, end), false, 0.0f, soundingNoteIndex, soundingHit, 0, 0.0, 0.0, false };
                    break;
                }
            }
        }

        for (int w = 0; w < numWindows; ++w)
        {
            const auto& win = windows[(size_t) w];

            for (int slot = 0; slot < numSlots; ++slot)
            {
                const double slotStart = slot * stepBeats;
                // A slot's hits all start inside [slotStart, slotStart + one
                // step), give or take a sub-grid note offset: skip the slot
                // when it cannot reach this window.
                if (slotStart >= win.beatEnd || slotStart + 2.0 * stepBeats <= win.beatStart)
                    continue;

                const int step = sourceStep (dir, slot, win.pass, numSlots, seedValue, triggerAnchorPpq);
                const double delay = (slot & 1) != 0 ? swingBeats : 0.0;

                for (int i = firstNote[(size_t) step]; i != -1; i = nextNote[(size_t) i])
                {
                    const auto& note = pattern.notes[(size_t) i];

                    const float velocity = juce::jlimit (0.0f, 1.0f, note.velocity + velocityOffset);

                    // Bug fix: a velocity that quantizes to MIDI 0 (Velocity
                    // Mod pulled below the step's own value) used to emit a
                    // velocity-0 note-on, which every receiver reads as a
                    // note-off. Such a step is a rest, like a disabled step.
                    if (juce::MidiMessage::floatValueToMidiByte (velocity) == 0)
                        continue;

                    // The note's own offset from its step's grid line: 0 for
                    // every step the UI writes, kept so an off-grid note
                    // still plays exactly where it sits.
                    const double inStep = note.startBeat - step * stepBeats;
                    const int ratchet = juce::jlimit (1, maxRatchet, note.ratchet);
                    const double firstHit = slotStart + inStep + delay;
                    const double spacing = juce::jmax (stepBeats - inStep - delay, minGateBeats) / ratchet;
                    const double gate = hitGateFor (note);

                    for (int r = 0; r < ratchet; ++r)
                    {
                        const double start = firstHit + r * spacing;
                        if (start < win.beatStart || start >= win.beatEnd)
                            continue;

                        // Condition, then Chance: both only rolled for a hit
                        // that starts in this window, and both pure, so a
                        // ratchet's later hits in a later block agree.
                        if (! conditionPlays (note.condition, win.pass, firstPass)
                            || ! stepPlays (juce::jlimit (0.0f, 1.0f, note.chance + chanceOffset), seedValue,
                                            slot, win.pass, triggerAnchorPpq))
                            continue;

                        if (numEvents > capacity - 2)
                            break;

                        int notePitch = pitchBase + juce::jlimit (minStepPitchOffset, maxStepPitchOffset, note.pitch - fixedPitch)
                                        + pitchModSemis;
                        if (mask != 0)
                            notePitch = ScaleFitProcessor::fitPitch (notePitch, keyNow, mask,
                                                                     ScaleFitProcessor::SnapMode::Nearest, 0);
                        notePitch = juce::jlimit (0, 127, notePitch);

                        const int hit = slot * maxRatchet + r;
                        // Tie: the last hit holds a hair past the next slot's
                        // start, so that slot's note-on finds it sounding and
                        // hands over legato (the walk below).
                        const bool tied = note.link == 1 && r == ratchet - 1;
                        double end = start + gate;
                        if (tied)
                        {
                            const int nextSlot = slot + 1;
                            const double nextStart = nextSlot >= numSlots ? lengthBeats
                                                                           : nextSlot * stepBeats + ((nextSlot & 1) != 0 ? swingBeats : 0.0);
                            end = juce::jmax (end, nextStart + minGateBeats);
                        }
                        events[(size_t) numEvents++] = { offsetIn (win, start), true, velocity, i, hit, notePitch, start, end,
                                                         tied };

                        // Its own note-off, when it lands in this block: the
                        // same window, or past the loop point the next one.
                        const int offWindow = end >= lengthBeats ? w + 1 : w;
                        const double wrappedEnd = end >= lengthBeats ? end - lengthBeats : end;
                        if (offWindow < numWindows)
                        {
                            const auto& offWin = windows[(size_t) offWindow];
                            if (wrappedEnd >= offWin.beatStart && wrappedEnd < offWin.beatEnd)
                                events[(size_t) numEvents++] = { offsetIn (offWin, wrappedEnd), false, 0.0f, i, hit, 0, 0.0, 0.0, false };
                        }
                    }
                }
            }
        }

        // Chronological, a note-off before a note-on on the same sample.
        // Insertion sort: stable, allocation-free, and a block holds a
        // handful of events.
        for (int a = 1; a < numEvents; ++a)
        {
            const auto e = events[(size_t) a];
            int b = a - 1;
            while (b >= 0)
            {
                const auto& prev = events[(size_t) b];
                const bool after = prev.sampleOffset > e.sampleOffset
                                   || (prev.sampleOffset == e.sampleOffset && prev.noteOn && ! e.noteOn);
                if (! after)
                    break;
                events[(size_t) b + 1] = prev;
                --b;
            }
            events[(size_t) b + 1] = e;
        }

        scratchOutput.clear();
        for (int i = 0; i < numEvents; ++i)
        {
            const auto& e = events[(size_t) i];

            if (e.noteOn)
            {
                if (soundingHit != -1 && soundingTied)
                {
                    // Tie hand-over, see the beyond-MIDI DESIGN NOTE: the
                    // same pitch keeps the voice and sends nothing; another
                    // pitch overlaps, new note-on first.
                    if (e.pitch != currentPitch)
                    {
                        scratchOutput.addEvent (juce::MidiMessage::noteOn (1, e.pitch, e.velocity), e.sampleOffset);
                        scratchOutput.addEvent (juce::MidiMessage::noteOff (1, currentPitch), e.sampleOffset);
                    }
                }
                else
                {
                    // Any still-sounding voice is closed before a new
                    // note-on, including the SAME step re-firing at the same
                    // pitch (a gate as long as the whole pattern, via Decay
                    // Mod). Skipping that case stacked a second note-on with
                    // no note-off, leaving a stuck voice downstream.
                    releaseVoice (scratchOutput, e.sampleOffset);
                    scratchOutput.addEvent (juce::MidiMessage::noteOn (1, e.pitch, e.velocity), e.sampleOffset);
                }
                soundingNoteIndex = e.noteIndex;
                soundingHit = e.hit;
                soundingStartBeat = pattern.notes[(size_t) e.noteIndex].startBeat;
                soundingHitStart = e.start;
                soundingEnd = e.end;
                soundingTied = e.tied;
                currentPitch = e.pitch;
            }
            else if (soundingHit == e.hit)
            {
                releaseVoice (scratchOutput, e.sampleOffset);
            }
        }

        // One-Shot pass ending partway through this block: whatever's still
        // sounding at the pattern's own length boundary gets its own
        // note-off here, after the walk, so it's never left hanging into
        // silence - only if genuinely still sounding (the walk above may
        // have already closed it via its own decay).
        if (oneShotForcedOffSample >= 0)
            releaseVoice (scratchOutput, oneShotForcedOffSample);

        midiOut.addEvents (scratchOutput, 0, -1, 0);

        // Step LED: the step the walk is on at this block's start.
        if (passRunning && passPosition >= 0.0 && passPosition < lengthBeats && numWindows > 0)
        {
            const int slot = juce::jlimit (0, numSlots - 1, (int) std::floor (passPosition / stepBeats));
            stepNow = sourceStep (dir, slot, windows[0].pass, numSlots, seedValue, triggerAnchorPpq);
        }
    }

    // Resolved above, or moot: stop, a jump and a trigger all cut the voice.
    recheckSoundingGate = false;

    // UI playhead feed: published unconditionally, after every path above
    // that can move triggerAnchorPpq this block (transport-start re-arm,
    // the One-Shot-to-Loop reset, a trigger's own sample-accurate anchor) -
    // see getLiveAnchorPpq()'s own comment.
    liveAnchorPpq.store (triggerAnchorPpq, std::memory_order_relaxed);
    liveStep.store (stepNow, std::memory_order_relaxed);
}

} // namespace loom
