#include "ArpeggiatorProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    constexpr double rateBeats[ArpeggiatorProcessor::numRates] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };

    // A hard ceiling on steps fired per block, far above anything real
    // (1/32 triplet at 999 BPM is still under 4 per 512-sample block). It
    // only bounds the loop if a corrupt tempo ever slips through.
    constexpr int maxStepsPerRange = 256;

    int foldPitch (int pitch) noexcept
    {
        while (pitch > 127)
            pitch -= 12;
        return juce::jmax (0, pitch);
    }
}

// --- static pattern helpers -------------------------------------------------

double ArpeggiatorProcessor::stepLengthBeats (int rateIndex, Feel feel) noexcept
{
    const double base = rateBeats[juce::jlimit (0, numRates - 1, rateIndex)];
    switch (feel)
    {
        case Feel::Dotted:  return base * 1.5;
        case Feel::Triplet: return base * 2.0 / 3.0;
        case Feel::Straight:
        default:            return base;
    }
}

int ArpeggiatorProcessor::patternLength (Mode mode, int count, int octaveCount) noexcept
{
    if (count <= 0)
        return 0;

    const int o = juce::jlimit (minOctaves, maxOctaves, octaveCount);
    const int m = count * o;

    switch (mode)
    {
        case Mode::UpDown:
        case Mode::DownUp: return m <= 2 ? m : 2 * m - 2;
        case Mode::Chord:  return o;
        case Mode::Up:
        case Mode::Down:
        case Mode::Random:
        case Mode::AsPlayed:
        default:           return m;
    }
}

ArpeggiatorProcessor::PatternEntry ArpeggiatorProcessor::patternEntry (Mode mode, const int* sortedPitches, int count,
                                                                       int octaveCount, uint64_t index) noexcept
{
    PatternEntry entry;
    if (count <= 0 || sortedPitches == nullptr)
        return entry;

    const int o = juce::jlimit (minOctaves, maxOctaves, octaveCount);
    const int m = count * o;

    // j indexes the ascending run "every held note, octave 0, then octave 1..."
    int j = 0;
    switch (mode)
    {
        case Mode::Down:
            j = m - 1 - (int) (index % (uint64_t) m);
            break;

        case Mode::UpDown:
        case Mode::DownUp:
        {
            // Bounce without repeating the turn-around notes: for C E G,
            // Up/Down is C E G E, not C E G G E C.
            const int period = m <= 2 ? m : 2 * m - 2;
            const int r = (int) (index % (uint64_t) period);
            j = r < m ? r : 2 * m - 2 - r;
            if (mode == Mode::DownUp)
                j = m - 1 - j;
            break;
        }

        case Mode::Up:
        case Mode::AsPlayed:
        case Mode::Random:
        case Mode::Chord:
        default:
            j = (int) (index % (uint64_t) m);
            break;
    }

    entry.heldIndex = j % count;
    entry.octave = j / count;
    entry.pitch = foldPitch (sortedPitches[entry.heldIndex] + 12 * entry.octave);
    return entry;
}

// --- NoteSet ----------------------------------------------------------------

void ArpeggiatorProcessor::NoteSet::add (int pitch, float vel, int ch, uint32_t stamp) noexcept
{
    const auto p = (size_t) pitch;
    if (order[p] == 0)
        ++count;
    order[p] = stamp;
    velocity[p] = vel;
    channel[p] = (uint8_t) juce::jlimit (1, 16, ch);
}

void ArpeggiatorProcessor::NoteSet::remove (int pitch) noexcept
{
    const auto p = (size_t) pitch;
    if (order[p] != 0)
    {
        order[p] = 0;
        --count;
    }
}

void ArpeggiatorProcessor::NoteSet::clear() noexcept
{
    order.fill (0);
    count = 0;
}

// --- processor ----------------------------------------------------------------

ArpeggiatorProcessor::ArpeggiatorProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - pure MIDI effect
{
    for (auto& p : displayPitches)
        p.store (0, std::memory_order_relaxed);
}

void ArpeggiatorProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    physical.clear();
    playSet.clear();
    pressStamp = 0;
    heldCount = 0;
    activeCount = 0;
    stepCursor = 0;
    lastRandomIndex = -1;
    blockStartAbsolute = 0;
    freeBeat = 0.0;
    scratchOutput.ensureSize (4096);
    publishHeld();
    publishStep (-1, 0);
}

void ArpeggiatorProcessor::releaseResources() {}

double ArpeggiatorProcessor::stepStartBeat (int64_t k, const Settings& s) const noexcept
{
    double beat = (double) k * s.stepBeats;
    if ((k & 1) != 0)
        beat += (double) s.swing * (double) maxSwingStepFraction * s.stepBeats;
    return beat;
}

void ArpeggiatorProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses - same precedent ScaleFitProcessor sets

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    Settings s;
    s.mode = static_cast<Mode> (juce::jlimit (0, numModes - 1, mode.load (std::memory_order_relaxed)));
    s.stepBeats = stepLengthBeats (rate.load (std::memory_order_relaxed),
                                   static_cast<Feel> (juce::jlimit (0, numFeels - 1, feel.load (std::memory_order_relaxed))));
    s.octaves = juce::jlimit (minOctaves, maxOctaves, octaves.load (std::memory_order_relaxed));
    s.gate = juce::jlimit (minGate, maxGate, gate.load (std::memory_order_relaxed));
    s.swing = juce::jlimit (0.0f, 1.0f, swing.load (std::memory_order_relaxed));

    // See this class's Latch DESIGN NOTE: switching Latch off drops the
    // play set back to whatever keys are physically down.
    const bool latchOn = latch.load (std::memory_order_relaxed) != 0;
    const bool asPlayed = s.mode == Mode::AsPlayed;
    bool heldDirty = asPlayed != heldListAsPlayed;
    heldListAsPlayed = asPlayed;
    if (latchWasOn && ! latchOn)
    {
        playSet = physical;
        heldDirty = true;
    }
    latchWasOn = latchOn;
    if (heldDirty)
        rebuildHeldList();

    // See this class's clock DESIGN NOTE.
    double bpm = 120.0;
    bool playing = false;
    double ppq = 0.0;
    if (auto* head = getPlayHead())
    {
        if (const auto position = head->getPosition(); position.hasValue())
        {
            if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                bpm = *bpmOpt;
            if (const auto ppqOpt = position->getPpqPosition(); ppqOpt.hasValue() && position->getIsPlaying())
            {
                playing = true;
                ppq = *ppqOpt;
            }
        }
    }

    beatsPerSample = (juce::jlimit (1.0, 999.0, bpm) / 60.0) / currentSampleRate;
    clockPlaying = playing;
    blockBeat0 = playing ? ppq : freeBeat;

    scratchOutput.clear();

    int cursor = 0;
    for (const auto metadata : midi)
    {
        const int pos = juce::jlimit (0, numSamples - 1, metadata.samplePosition);
        if (pos > cursor)
        {
            renderRange (cursor, pos, s, scratchOutput);
            cursor = pos;
        }

        const auto msg = metadata.getMessage();
        if (msg.isNoteOn())
        {
            handleNoteOn (msg.getNoteNumber(), msg.getFloatVelocity(), msg.getChannel(), pos);
        }
        else if (msg.isNoteOff())
        {
            handleNoteOff (msg.getNoteNumber());
        }
        else
        {
            // Everything that is not a note passes straight through. A panic
            // also ends the phrase and silences every note this node owns.
            if (msg.isAllNotesOff() || msg.isAllSoundOff())
            {
                physical.clear();
                playSet.clear();
                rebuildHeldList();
                flushOffs (blockStartAbsolute + pos - 1, scratchOutput);
                allActiveOff (pos, scratchOutput);
            }
            scratchOutput.addEvent (msg, pos);
        }
    }

    renderRange (cursor, numSamples, s, scratchOutput);

    blockStartAbsolute += numSamples;
    freeBeat = blockBeat0 + (double) numSamples * beatsPerSample;

    // Copy rather than swapWith(): see ScaleFitProcessor::processBlock.
    midi.clear();
    midi.addEvents (scratchOutput, 0, -1, 0);
}

void ArpeggiatorProcessor::handleNoteOn (int pitch, float vel, int ch, int sample) noexcept
{
    const bool wasEmpty = playSet.count == 0;
    const bool freshLatchGesture = latchWasOn && physical.count == 0 && ! wasEmpty;
    if (freshLatchGesture)
        playSet.clear();

    ++pressStamp;
    if (pressStamp == 0)
        pressStamp = 1;   // 0 means "not in the set"

    physical.add (pitch, vel, ch, pressStamp);
    playSet.add (pitch, vel, ch, pressStamp);
    rebuildHeldList();

    if (wasEmpty || freshLatchGesture)
    {
        // A new phrase: the pattern starts from its first position, and a
        // free-running clock restarts here so the first step sounds now.
        stepCursor = 0;
        lastRandomIndex = -1;
        if (! clockPlaying)
            blockBeat0 = -(double) sample * beatsPerSample;
    }
    else if (stepCursor == 1
             && blockStartAbsolute + sample - firstStepAbsolute < (int64_t) (chordPickupSeconds * currentSampleRate))
    {
        // DESIGN NOTE, chord pickup: a played chord's notes land a few ms
        // apart, and the free clock fires step 0 on the first of them. A
        // note joining within chordPickupSeconds of that step restarts the
        // pattern position, so the phrase continues from the bottom of the
        // full chord rather than from index 1 of a set that just changed
        // under it. Later additions are a deliberate new note, not part of
        // the chord, and leave the position alone.
        stepCursor = 0;
    }
}

void ArpeggiatorProcessor::handleNoteOff (int pitch) noexcept
{
    physical.remove (pitch);
    if (! latchWasOn)
    {
        playSet.remove (pitch);
        rebuildHeldList();
    }
}

void ArpeggiatorProcessor::rebuildHeldList() noexcept
{
    heldCount = 0;
    for (int p = 0; p < 128; ++p)
    {
        if (playSet.order[(size_t) p] == 0)
            continue;
        heldPitches[(size_t) heldCount] = p;
        heldVelocity[(size_t) heldCount] = playSet.velocity[(size_t) p];
        heldChannel[(size_t) heldCount] = playSet.channel[(size_t) p];
        ++heldCount;
    }

    if (heldListAsPlayed)
    {
        // Insertion sort by press order; at most 128 entries, no allocation.
        for (int i = 1; i < heldCount; ++i)
        {
            const int pitch = heldPitches[(size_t) i];
            const float vel = heldVelocity[(size_t) i];
            const int ch = heldChannel[(size_t) i];
            const uint32_t key = playSet.order[(size_t) pitch];
            int j = i - 1;
            while (j >= 0 && playSet.order[(size_t) heldPitches[(size_t) j]] > key)
            {
                heldPitches[(size_t) j + 1] = heldPitches[(size_t) j];
                heldVelocity[(size_t) j + 1] = heldVelocity[(size_t) j];
                heldChannel[(size_t) j + 1] = heldChannel[(size_t) j];
                --j;
            }
            heldPitches[(size_t) j + 1] = pitch;
            heldVelocity[(size_t) j + 1] = vel;
            heldChannel[(size_t) j + 1] = ch;
        }
    }

    publishHeld();
    if (heldCount == 0)
        publishStep (-1, 0);
}

void ArpeggiatorProcessor::renderRange (int from, int to, const Settings& s, juce::MidiBuffer& out) noexcept
{
    if (from >= to)
        return;

    if (beatsPerSample > 0.0 && s.stepBeats > 0.0)
    {
        // Every step whose start sample falls in [from, to). Step starts
        // increase strictly with k (swing delays an odd step by at most
        // half a step), so the walk can stop at the first one past `to`.
        const double fromBeat = blockBeat0 + (double) from * beatsPerSample;
        auto k = (int64_t) std::floor (fromBeat / s.stepBeats) - 1;

        for (int guard = 0; guard < maxStepsPerRange; ++guard, ++k)
        {
            const double rel = (stepStartBeat (k, s) - blockBeat0) / beatsPerSample;
            const auto t = (int64_t) std::ceil (rel - 1.0e-6);
            if (t >= to)
                break;
            if (t < from)
                continue;

            flushOffs (blockStartAbsolute + t, out);
            fireStep ((int) t, k, s, out);
        }
    }

    flushOffs (blockStartAbsolute + to - 1, out);
}

void ArpeggiatorProcessor::fireStep (int sample, int64_t k, const Settings& s, juce::MidiBuffer& out) noexcept
{
    if (heldCount == 0)
        return;

    const double gapBeats = stepStartBeat (k + 1, s) - stepStartBeat (k, s);
    const auto lengthSamples = juce::jmax<int64_t> (1, (int64_t) std::llround ((double) s.gate * gapBeats / beatsPerSample));
    const int64_t offAt = blockStartAbsolute + sample + lengthSamples;

    auto emit = [&] (int pitch, float vel, int ch)
    {
        // Re-firing a pitch that still sounds: Off first, same sample.
        for (int i = 0; i < activeCount; ++i)
        {
            if (active[(size_t) i].pitch == pitch && active[(size_t) i].channel == ch)
            {
                out.addEvent (juce::MidiMessage::noteOff (ch, pitch), sample);
                active[(size_t) i] = active[(size_t) --activeCount];
                break;
            }
        }

        if (activeCount == (int) active.size())
        {
            out.addEvent (juce::MidiMessage::noteOff (active[0].channel, active[0].pitch), sample);
            active[0] = active[(size_t) --activeCount];
        }

        out.addEvent (juce::MidiMessage::noteOn (ch, pitch, juce::jlimit (0.0f, 1.0f, vel)), sample);
        active[(size_t) activeCount++] = { pitch, ch, offAt };
    };

    if (s.mode == Mode::Chord)
    {
        const int octave = (int) (stepCursor % (uint64_t) s.octaves);
        for (int i = 0; i < heldCount; ++i)
            emit (foldPitch (heldPitches[(size_t) i] + 12 * octave), heldVelocity[(size_t) i], heldChannel[(size_t) i]);
        publishStep (displayChord, octave);
    }
    else
    {
        uint64_t index = stepCursor;
        if (s.mode == Mode::Random)
        {
            // Never the same position twice in a row, unless there is only one.
            const int m = patternLength (s.mode, heldCount, s.octaves);
            int r = 0;
            if (m > 1)
            {
                if (lastRandomIndex >= 0 && lastRandomIndex < m)
                {
                    r = random.nextInt (m - 1);
                    if (r >= lastRandomIndex)
                        ++r;
                }
                else
                {
                    r = random.nextInt (m);
                }
            }
            lastRandomIndex = r;
            index = (uint64_t) r;
        }

        const auto entry = patternEntry (s.mode, heldPitches.data(), heldCount, s.octaves, index);
        emit (entry.pitch, heldVelocity[(size_t) entry.heldIndex], heldChannel[(size_t) entry.heldIndex]);
        publishStep (entry.heldIndex, entry.octave);
    }

    if (stepCursor == 0)
        firstStepAbsolute = blockStartAbsolute + sample;
    ++stepCursor;
}

void ArpeggiatorProcessor::flushOffs (int64_t upToAbsolute, juce::MidiBuffer& out) noexcept
{
    for (int i = 0; i < activeCount;)
    {
        const auto& note = active[(size_t) i];
        if (note.offAt <= upToAbsolute)
        {
            const auto sample = (int) juce::jmax<int64_t> (0, note.offAt - blockStartAbsolute);
            out.addEvent (juce::MidiMessage::noteOff (note.channel, note.pitch), sample);
            active[(size_t) i] = active[(size_t) --activeCount];
        }
        else
        {
            ++i;
        }
    }
}

void ArpeggiatorProcessor::allActiveOff (int sample, juce::MidiBuffer& out) noexcept
{
    for (int i = 0; i < activeCount; ++i)
        out.addEvent (juce::MidiMessage::noteOff (active[(size_t) i].channel, active[(size_t) i].pitch), sample);
    activeCount = 0;
}

void ArpeggiatorProcessor::publishHeld() noexcept
{
    const int n = juce::jmin (heldCount, maxDisplayNotes);
    for (int i = 0; i < n; ++i)
        displayPitches[(size_t) i].store (heldPitches[(size_t) i], std::memory_order_relaxed);
    displayCount.store (n, std::memory_order_relaxed);
}

void ArpeggiatorProcessor::publishStep (int heldIndex, int octave) noexcept
{
    displayStep.store (heldIndex == -1 ? -1 : ((heldIndex + 2) | (octave << 8)), std::memory_order_relaxed);
}

ArpeggiatorProcessor::DisplayState ArpeggiatorProcessor::getDisplayState() const noexcept
{
    DisplayState state;
    state.count = juce::jlimit (0, maxDisplayNotes, displayCount.load (std::memory_order_relaxed));
    for (int i = 0; i < state.count; ++i)
        state.pitches[(size_t) i] = displayPitches[(size_t) i].load (std::memory_order_relaxed);

    const int step = displayStep.load (std::memory_order_relaxed);
    if (step >= 0 && state.count > 0)
    {
        state.heldIndex = (step & 0xff) - 2;
        state.octave = step >> 8;
    }
    return state;
}

void ArpeggiatorProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case modeParamId:    mode.store (juce::jlimit (0, numModes - 1, (int) std::lround (value))); break;
        case rateParamId:    rate.store (juce::jlimit (0, numRates - 1, (int) std::lround (value))); break;
        case feelParamId:    feel.store (juce::jlimit (0, numFeels - 1, (int) std::lround (value))); break;
        case octavesParamId: octaves.store (juce::jlimit (minOctaves, maxOctaves, (int) std::lround (value))); break;
        case gateParamId:    gate.store (juce::jlimit (minGate, maxGate, value)); break;
        case swingParamId:   swing.store (juce::jlimit (0.0f, 1.0f, value)); break;
        case latchParamId:   latch.store (value >= 0.5f ? 1 : 0); break;
        default: break;
    }
}

} // namespace loom
