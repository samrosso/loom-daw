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

// The anchor joins the stream, so re-arms roll fresh.
uint32_t anchoredStream (uint32_t base, double anchorPpq) noexcept
{
    const auto anchorTicks = static_cast<uint64_t> (std::llround (anchorPpq * 960.0));
    return base ^ seededhash::mix32 (static_cast<uint32_t> (anchorTicks)
                                     ^ seededhash::mix32 (static_cast<uint32_t> (anchorTicks >> 32)));
}

// Scale choice to ScaleFit value, -1 = Off.
// Custom is skipped: no mask control here.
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
            // Ping-Pong never repeats either end.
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
    : NodeProcessorBase (BusesProperties())   // no audio buses
{
}

void SequencerProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    releaseOnNextBlock = true;
    soundingNoteIndex = -1;
    soundingHit = -1;

    // Generous headroom, even at four ratchets.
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

    // Guards std::fmod against zero or negative length.
    target.lengthBeats = juce::jmax (0.0625, lengthBeats);

    patterns.publish();
}

// DESIGN NOTE, Trigger and Loop-versus-One-Shot windowing:
// positions are measured from triggerAnchorPpq.
// Loop wraps in two windows; One-Shot never wraps.
void SequencerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();

    // Scan for a trigger before the buffer clears.
    bool triggerFired = false;
    int triggerSampleOffset = 0;
    for (const auto metadata : midiOut)
    {
        if (metadata.getMessage().isNoteOn())
        {
            triggerFired = true;
            triggerSampleOffset = metadata.samplePosition;   // last one wins
        }
    }

    midiOut.clear();

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
    {
        liveStep.store (-1, std::memory_order_relaxed);
        return;   // no host position: stay silent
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

    // Transport start re-arms One-Shot only.
    // A same-block trigger anchor wins later.
    // DESIGN NOTE, arrangement panel held-state audit:
    // seeks and loop wraps re-arm too.
    const bool restarted = (! wasPlayingLastBlock || jumped) && isPlayingNow;
    if (restarted && isOneShot)
        triggerAnchorPpq = *ppqOpt;

    // Leaving One-Shot drops its anchor, see the header.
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
        // Live pattern edits: find the sounding step again.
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

    // The note-off may be skipped by a jump.
    if (jumped)
        releaseVoice (midiOut, 0);

    const int numSamples = buffer.getNumSamples();
    int stepNow = -1;

    if (! isPlayingNow)
    {
        // Triggers are ignored while stopped.
        releaseVoice (midiOut, 0);
    }
    else
    {
        const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
        const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
        const double lengthBeats = pattern.lengthBeats;

        // Applied before windows, so they use the new anchor.
        if (triggerFired)
        {
            releaseVoice (midiOut, triggerSampleOffset);
            triggerAnchorPpq = *ppqOpt + (double) triggerSampleOffset / samplesPerBeat;
        }

        const float velocityOffset = velocityModOffset.load (std::memory_order_relaxed);
        const int rateIndex = juce::jlimit (0, 9, rateDivisionIndex.load (std::memory_order_relaxed));
        const double stepBeats = beatsPerDivision[(size_t) rateIndex];
        const double decayOffsetBeats = (double) decayModOffset.load (std::memory_order_relaxed) * stepBeats;

        // Clamp the gate. Zero length would hang it.
        // Over-long would never send note-off.
        // Matches sequencerEdit.ts's Decay floor.
        constexpr double minGateFraction = 0.01;
        const double minGateBeats = juce::jmin (minGateFraction * stepBeats, lengthBeats);

        // Tempo maps use ppqAtSample(), see BlockPpq.h.
        const auto samplesOpt = position->getTimeInSamples();
        const auto mapped = tempoMapBlockPpq (playHead, *position, numSamples);
        const double blockSpanBeats = mapped ? mapped->end - mapped->start
            : samplesOpt.hasValue()
            ? (static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * (*bpmOpt) / 60.0)
              - (static_cast<double> (*samplesOpt) / currentSampleRate * (*bpmOpt) / 60.0)
            : blockBeats;

        // Shared pitch; steps add offsets, then Scale snaps.
        const int keyNow = key.load (std::memory_order_relaxed);
        const int pitchBase = fixedPitch + keyNow + octave.load (std::memory_order_relaxed) * 12;
        const int pitchModSemis = juce::jlimit (minStepPitchOffset, maxStepPitchOffset,
                                                (int) std::lround (pitchModOffset.load (std::memory_order_relaxed)));
        const int mask = scaleMask.load (std::memory_order_relaxed);

        const float chanceOffset = chanceModOffset.load (std::memory_order_relaxed);
        const auto seedValue = static_cast<uint32_t> (seed.load (std::memory_order_relaxed));
        const double swingBeats = (double) swing.load (std::memory_order_relaxed) * 0.5 * stepBeats;
        const auto dir = static_cast<Direction> (juce::jlimit (0, numDirections - 1, direction.load (std::memory_order_relaxed)));

        // Groove DESIGN NOTE: one pass's time slots.
        const int numSlots = juce::jlimit (1, maxSlots, (int) std::ceil (lengthBeats / stepBeats - 1.0e-9));

        // Chains each slot's notes through the snapshot.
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

        // `pass` counts passes since the anchor.
        struct Window { double beatStart, beatEnd; int sampleOffset; int64_t pass; };
        std::array<Window, 2> windows;
        int numWindows = 0;

        // Set when a One-Shot pass ends mid-block.
        int oneShotForcedOffSample = -1;

        // Block-start position, for gate re-check and LED.
        double passPosition = 0.0;
        bool passRunning = true;

        if (isOneShot)
        {
            // Not clamped: same-block triggers make it negative.
            const double beatsSincePass = *ppqOpt - triggerAnchorPpq;
            passPosition = beatsSincePass;
            firstPass = 0;   // every One-Shot pass is pass 0, a first pass

            if (beatsSincePass >= lengthBeats)
            {
                // Pass finished: release and schedule nothing.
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

            // Same fmod result, so pass number never disagrees.
            const auto pass = static_cast<int64_t> (std::llround ((sinceAnchor - blockStartBeat) / lengthBeats));

            // First means the pass playback started in.
            if (triggerFired)
                firstPass = 0;
            else if (restarted || leftOneShot)
                // A seek may land one sample early.
                firstPass = static_cast<int64_t> (std::floor ((sinceAnchor + 1.0 / samplesPerBeat) / lengthBeats));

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

        // Each ratchet hit's share of the gate.
        const auto hitGateFor = [&] (const MidiNoteDescriptor& note)
        {
            const int ratchet = juce::jlimit (1, maxRatchet, note.ratchet);
            const double gate = juce::jlimit (minGateBeats, lengthBeats, (double) note.lengthBeats + decayOffsetBeats);
            return juce::jmax (minGateBeats, gate / ratchet);
        };

        // Live edits: a kept voice takes the new gate.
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

        // End a carried voice if it falls in a window.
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
                // Skip slots that cannot reach this window.
                if (slotStart >= win.beatEnd || slotStart + 2.0 * stepBeats <= win.beatStart)
                    continue;

                const int step = sourceStep (dir, slot, win.pass, numSlots, seedValue, triggerAnchorPpq);
                const double delay = (slot & 1) != 0 ? swingBeats : 0.0;

                for (int i = firstNote[(size_t) step]; i != -1; i = nextNote[(size_t) i])
                {
                    const auto& note = pattern.notes[(size_t) i];

                    const float velocity = juce::jlimit (0.0f, 1.0f, note.velocity + velocityOffset);

                    // MIDI velocity 0 reads as note-off: rest.
                    if (juce::MidiMessage::floatValueToMidiByte (velocity) == 0)
                        continue;

                    // Off-grid notes keep their offset.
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

                        // Pure rolls, so later ratchet hits agree.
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
                        // Tie holds just past the next slot start.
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

                        // Own note-off, possibly in the next window.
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

        // Off before on at the same sample.
        // Insertion sort: stable, allocation-free.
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
                    // Tie hand-over: same pitch sends nothing.
                    if (e.pitch != currentPitch)
                    {
                        scratchOutput.addEvent (juce::MidiMessage::noteOn (1, e.pitch, e.velocity), e.sampleOffset);
                        scratchOutput.addEvent (juce::MidiMessage::noteOff (1, currentPitch), e.sampleOffset);
                    }
                }
                else
                {
                    // Close even the same step, else voices stick.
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

        // Close anything still sounding at One-Shot's end.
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

    // Published after every path that moves the anchor.
    liveAnchorPpq.store (triggerAnchorPpq, std::memory_order_relaxed);
    liveStep.store (stepNow, std::memory_order_relaxed);
}

} // namespace loom
