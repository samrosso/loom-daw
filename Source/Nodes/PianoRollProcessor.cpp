#include "PianoRollProcessor.h"
#include "BlockPpq.h"
#include "../Graph/ModulationRouter.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace loom
{

PianoRollProcessor::PianoRollProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - see this class's header comment
{
    soundingNoteIndex.fill (-1);
    captured.resize ((size_t) maxCapturedEvents);
    lastLaneValue.fill (-1);
}

void PianoRollProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    releaseAllOnNextBlock = true;
    soundingNoteIndex.fill (-1);

    // Generous headroom for the worst case: every one of 128 pitches
    // stolen-then-retriggered in a single block (256 note-on/off events).
    scratchOutput.ensureSize (8192);
    inputScratch.ensureSize (8192);
}

void PianoRollProcessor::setLanes (const std::vector<PianoRollLane>& lanes)
{
    auto& target = laneBuffers->writeBuffer();
    target.count = 0;
    for (const auto& lane : lanes)
    {
        if (target.count >= maxPianoRollLanes)
            break;
        auto& slot = target.lanes[(size_t) target.count++];
        slot.id = lane.id;
        slot.kind = lane.kind;
        slot.cc = juce::jlimit (0, 127, lane.cc);
        slot.numPoints = juce::jmin ((int) lane.points.size(), maxPianoRollLanePoints);
        for (int i = 0; i < slot.numPoints; ++i)
        {
            const auto& p = lane.points[(size_t) i];
            slot.points[(size_t) i] = { p.beat, p.value, p.tension };
        }
    }
    laneBuffers->publish();
}

void PianoRollProcessor::setLaneOutputCell (int laneId, SourceValueBlock* cell) noexcept
{
    if (laneId >= 1 && laneId <= maxPianoRollLanes)
        laneCells[(size_t) laneId].store (cell, std::memory_order_release);
}

void PianoRollProcessor::renderLanes (const LaneSnapshot& lanes, juce::MidiBuffer& out, int numSamples, double startBeat,
                                      double beatsPerSample, double loopBeats, bool playing)
{
    const auto beatAt = [&] (int sample)
    {
        const double b = startBeat + sample * beatsPerSample;
        return loopBeats > 0.0 ? std::fmod (b, loopBeats) : b;
    };

    for (int l = 0; l < lanes.count; ++l)
    {
        const auto& lane = lanes.lanes[(size_t) l];
        if (lane.numPoints <= 0)
            continue;

        if (lane.kind == PianoRollLaneKind::Mod)
        {
            auto* cell = laneCells[(size_t) juce::jlimit (0, maxPianoRollLanes, lane.id)].load (std::memory_order_acquire);
            if (cell == nullptr)
                continue;
            const int n = juce::jmin (numSamples, SourceValueBlock::maxSamples);
            for (int i = 0; i < n; ++i)
                cell->samples[(size_t) i] = evaluateAutomationPoints (lane.points.data(), lane.numPoints, beatAt (i));
            cell->numSamples = n;
            continue;
        }

        if (! playing)
            continue;

        auto& last = lastLaneValue[(size_t) l];
        for (int s = 0; s < numSamples; s += laneStepSamples)
        {
            const float v = evaluateAutomationPoints (lane.points.data(), lane.numPoints, beatAt (s));
            if (lane.kind == PianoRollLaneKind::Cc)
            {
                const int value = juce::jlimit (0, 127, (int) std::lround (v * 127.0f));
                if (value != last)
                    out.addEvent (juce::MidiMessage::controllerEvent (1, lane.cc, value), s);
                last = value;
            }
            else
            {
                const int value = juce::jlimit (0, 16383, (int) std::lround (v * 16383.0f));
                if (value != last)
                {
                    out.addEvent (juce::MidiMessage::pitchWheel (1, value), s);
                    bendOffCentre = value != 8192;
                }
                last = value;
            }
        }
    }
}

void PianoRollProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == armParamId)
        armed.store (value >= 0.5f, std::memory_order_relaxed);
}

void PianoRollProcessor::queuePreview (int pitch, float velocity, bool on) noexcept
{
    if (pitch < 0 || pitch > 127)
        return;
    const auto w = previewWrite.load (std::memory_order_relaxed);
    if (w - previewRead.load (std::memory_order_acquire) >= (uint32_t) previewCapacity)
        return;   // full: an audition note is never worth blocking for
    previewRing[(size_t) (w & (previewCapacity - 1))] = { pitch, juce::jlimit (0.0f, 1.0f, velocity), on };
    previewWrite.store (w + 1, std::memory_order_release);
}

void PianoRollProcessor::releasePreviews() noexcept
{
    releasePreviewsRequested.store (true, std::memory_order_release);
}

std::vector<MidiNoteDescriptor> PianoRollProcessor::takeCapturedNotes (double endBeat, bool closeOpen)
{
    std::vector<MidiNoteDescriptor> out;
    // The audio thread has not rewound the capture yet: what is there is
    // the previous take's, already read.
    if (captureResetRequested.load (std::memory_order_acquire))
        return out;

    const auto close = [&] (int pitch, double beat)
    {
        auto note = captureOpen[(size_t) pitch];
        note.lengthBeats = juce::jmax (1.0 / 64.0, beat - note.startBeat);
        out.push_back (note);
        captureIsOpen[(size_t) pitch] = false;
    };

    const int count = capturedCount.load (std::memory_order_acquire);
    for (int i = capturedDrained; i < count; ++i)
    {
        const auto& e = captured[(size_t) i];
        if (captureIsOpen[(size_t) e.pitch])
            close (e.pitch, e.beat);
        if (e.on)
        {
            MidiNoteDescriptor note;
            note.pitch = e.pitch;
            note.startBeat = e.beat;
            note.velocity = e.velocity;
            captureOpen[(size_t) e.pitch] = note;
            captureIsOpen[(size_t) e.pitch] = true;
        }
    }
    capturedDrained = count;

    if (closeOpen)
    {
        for (int pitch = 0; pitch < 128; ++pitch)
            if (captureIsOpen[(size_t) pitch])
                close (pitch, juce::jmax (endBeat, captureOpen[(size_t) pitch].startBeat));
        capturedDrained = 0;
        captureResetRequested.store (true, std::memory_order_release);
    }

    std::sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.startBeat < b.startBeat; });
    return out;
}

std::vector<PianoRollProcessor::InputNote> PianoRollProcessor::takeInputNotes()
{
    std::vector<InputNote> out;
    auto r = inputRead.load (std::memory_order_relaxed);
    const auto w = inputWrite.load (std::memory_order_acquire);
    for (; r != w; ++r)
        out.push_back (inputRing[(size_t) (r & (inputCapacity - 1))]);
    inputRead.store (r, std::memory_order_release);
    return out;
}

void PianoRollProcessor::handleInput (const juce::MidiBuffer& input, bool capture, double blockStartPpq, double beatsPerSample)
{
    if (captureResetRequested.load (std::memory_order_acquire))
    {
        capturedCount.store (0, std::memory_order_release);
        captureResetRequested.store (false, std::memory_order_release);
    }

    int count = capturedCount.load (std::memory_order_relaxed);
    for (const auto meta : input)
    {
        const auto msg = meta.getMessage();
        const bool on = msg.isNoteOn();
        if (! on && ! msg.isNoteOff())
            continue;
        const int pitch = msg.getNoteNumber();

        if (on)
        {
            const auto w = inputWrite.load (std::memory_order_relaxed);
            if (w - inputRead.load (std::memory_order_acquire) < (uint32_t) inputCapacity)
            {
                inputRing[(size_t) (w & (inputCapacity - 1))] = { pitch, msg.getFloatVelocity() };
                inputWrite.store (w + 1, std::memory_order_release);
            }
        }
        if (inputHeld[(size_t) pitch] != on)
        {
            inputHeld[(size_t) pitch] = on;
            heldInputCount.fetch_add (on ? 1 : -1, std::memory_order_relaxed);
        }

        if (capture && count < maxCapturedEvents)
            captured[(size_t) count++] = { blockStartPpq + meta.samplePosition * beatsPerSample, pitch, msg.getFloatVelocity(), on };
    }
    capturedCount.store (count, std::memory_order_release);
}

void PianoRollProcessor::releaseResources() {}

void PianoRollProcessor::setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats)
{
    auto& target = patterns.writeBuffer();
    target.count = juce::jmin (static_cast<int> (notes.size()), maxNotes);

    for (int i = 0; i < target.count; ++i)
        target.notes[(size_t) i] = notes[(size_t) i];

    // Guards processBlock()'s std::fmod below against a zero/negative
    // length - a malformed call (e.g. a stale UI value) shouldn't be able to
    // divide by zero on the audio thread.
    target.lengthBeats = juce::jmax (0.0625, lengthBeats);

    patterns.publish();
}

void PianoRollProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();
    // The graph hands the MIDI in and the MIDI out in one buffer: keep the
    // input before clearing it for this node's own output.
    inputScratch.clear();
    inputScratch.addEvents (midiOut, 0, -1, 0);
    midiOut.clear();

    // Audition first, whatever the transport does.
    if (releasePreviewsRequested.exchange (false, std::memory_order_acq_rel))
    {
        for (int pitch = 0; pitch < 128; ++pitch)
            if (previewSounding[(size_t) pitch])
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);
        previewSounding.fill (false);
    }
    {
        auto r = previewRead.load (std::memory_order_relaxed);
        const auto w = previewWrite.load (std::memory_order_acquire);
        for (; r != w; ++r)
        {
            const auto e = previewRing[(size_t) (r & (previewCapacity - 1))];
            if (previewSounding[(size_t) e.pitch])
                midiOut.addEvent (juce::MidiMessage::noteOff (1, e.pitch), 0);
            if (e.on)
                midiOut.addEvent (juce::MidiMessage::noteOn (1, e.pitch, juce::jmax (0.01f, e.velocity)), 0);
            previewSounding[(size_t) e.pitch] = e.on;
        }
        previewRead.store (r, std::memory_order_release);
    }

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const auto ppqOpt = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    const auto bpmOpt = position.hasValue() ? position->getBpm() : juce::Optional<double> {};
    const bool timed = ppqOpt.hasValue() && bpmOpt.hasValue() && *bpmOpt > 0.0 && currentSampleRate > 0.0;

    // MIDI In: always passed through, captured while armed and playing.
    midiOut.addEvents (inputScratch, 0, -1, 0);
    handleInput (inputScratch,
                 timed && armed.load (std::memory_order_relaxed) && position->getIsPlaying(),
                 timed ? *ppqOpt : 0.0,
                 timed ? (*bpmOpt / 60.0) / currentSampleRate : 0.0);

    if (! timed)
        return;   // no host position available - stay silent rather than guess

    const bool isPlayingNow = position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());

    const bool patternChanged = patterns.acquireLatest();
    const auto& pattern = patterns.readBuffer();

    // Candidates go in the `events` member - see the ownership walk below.
    int numEvents = 0;

    // Entering or leaving arrangement mode moves every note to a different
    // timeline: release whatever is sounding, as a pattern change does.
    const bool arrangementMode = arrangementModeValue.load (std::memory_order_relaxed);
    const bool modeChanged = arrangementMode != lastArrangementMode;
    lastArrangementMode = arrangementMode;

    if (patternChanged || releaseAllOnNextBlock)
    {
        // The pattern just changed - a note this processor turned on under
        // the old pattern has no matching note-off left to find in the new
        // one. Silence everything it turned on rather than risk a stuck
        // note. Unconditional and immediate - queued directly into midiOut
        // rather than as a candidate for the ownership walk below, since
        // there's no note-index of its own to resolve stealing against and
        // soundingNoteIndex is being wholesale reset right here anyway.
        for (int pitch = 0; pitch < 128; ++pitch)
            if (soundingNoteIndex[(size_t) pitch] != -1)
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);

        soundingNoteIndex.fill (-1);
        releaseAllOnNextBlock = false;
    }

    // DESIGN NOTE, arrangement panel held-state audit: the pattern phase
    // follows a seek or loop wrap for free (fmod of ppq, below), but a note
    // that was sounding has its note-off in the part of the timeline the
    // jump skipped. Left alone it hangs, and if the same note's on comes
    // round again first, the ownership walk sees its own index and stacks a
    // second note-on with no off between. Release everything at sample 0,
    // the same direct-to-midiOut cleanup a pattern change uses.
    if (jumped || modeChanged)
    {
        for (int pitch = 0; pitch < 128; ++pitch)
            if (soundingNoteIndex[(size_t) pitch] != -1)
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);

        soundingNoteIndex.fill (-1);
    }

    const int numSamples = buffer.getNumSamples();

    // Phase 4 lanes: CC and pitch bend out of the MIDI out, mod lanes into
    // their Control cells. A change, a jump or a stop resends every CC.
    if (laneBuffers->acquireLatest() || jumped || ! isPlayingNow)
        lastLaneValue.fill (-1);

    // See the lanes DESIGN NOTE: centre a bend this node left behind once
    // nothing will move it any more, before anything else at sample 0.
    if (bendOffCentre)
    {
        bool bendLaneLeft = false;
        const auto& current = laneBuffers->readBuffer();
        for (int l = 0; l < current.count; ++l)
            bendLaneLeft = bendLaneLeft
                           || (current.lanes[(size_t) l].kind == PianoRollLaneKind::PitchBend && current.lanes[(size_t) l].numPoints > 0);

        if (! isPlayingNow || ! bendLaneLeft)
        {
            midiOut.addEvent (juce::MidiMessage::pitchWheel (1, 8192), 0);
            bendOffCentre = false;
        }
    }
    {
        const double loop = arrangementMode ? 0.0 : pattern.lengthBeats;
        double laneStart = arrangementMode ? juce::jmax (0.0, *ppqOpt) : std::fmod (*ppqOpt, loop);
        if (laneStart < 0.0)
            laneStart += loop;
        renderLanes (laneBuffers->readBuffer(), midiOut, numSamples, laneStart, (*bpmOpt / 60.0) / currentSampleRate, loop,
                     isPlayingNow);
    }

    if (! isPlayingNow)
    {
        // Stopped: don't schedule anything from the pattern at all - a
        // frozen ppq position (see TransportState::advance's own comment)
        // would otherwise make every block re-evaluate the exact same
        // window and re-fire the same note-ons over and over, a
        // buffer-rate machine-gun rather than silence. Just release
        // whatever was left sounding, once, and stay silent after that
        // (soundingNoteIndex is already all -1 on every subsequent stopped
        // block, so this loop finds nothing and no-ops). Same direct-to-
        // midiOut reasoning as the pattern-change cleanup above.
        for (int pitch = 0; pitch < 128; ++pitch)
        {
            if (soundingNoteIndex[(size_t) pitch] != -1)
            {
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);
                soundingNoteIndex[(size_t) pitch] = -1;
            }
        }
    }
    else
    {
        const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
        const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
        // Arrangement mode: no loop, the pattern is as long as the song.
        // An unreachable length keeps the window below single and every
        // note end unwrapped.
        const double lengthBeats = arrangementMode ? std::numeric_limits<double>::max() : pattern.lengthBeats;

        double blockStartBeat = arrangementMode ? juce::jmax (0.0, *ppqOpt) : std::fmod (*ppqOpt, lengthBeats);
        if (blockStartBeat < 0.0)
            blockStartBeat += lengthBeats;

        // This block's own beat SPAN, reconstructed from the playhead's
        // absolute sample position rather than taken as the local `blockBeats`
        // division - same fix, same rationale, as MidiSwitchOutputProcessor::
        // processBlock's own grid-crossing detection (see its "grid-overstay
        // fix (follow-up)" DESIGN NOTE): `*ppqOpt + blockBeats` and a fresh
        // `samples/sampleRate*bpm/60` recomputation at the NEXT block's own
        // absolute sample position round differently in floating point, so
        // this block's presumed window end can sit a hair past (or short of)
        // where the next block's own freshly-computed window actually starts.
        // For a note sitting in that hairline gap/overlap, the OLD `blockBeats`
        // end let it satisfy both this block's window AND the next block's -
        // a genuine double note-on one sample apart, not just at the pattern's
        // own loop-wrap point (this affects the plain, non-wrapping single-
        // window case just as much as the wrapping one below, since either
        // way this block's end is being compared against the next block's
        // independently-recomputed start). Falls back to the local `blockBeats`
        // only if the playhead can't report an absolute sample position.
        // Under a tempo map the span comes from the transport's own
        // ppqAtSample() instead, the same telescoping (BlockPpq.h).
        const auto samplesOpt = position->getTimeInSamples();
        const auto mapped = tempoMapBlockPpq (playHead, *position, numSamples);
        const double blockSpanBeats = mapped ? mapped->end - mapped->start
            : samplesOpt.hasValue()
            ? (static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * (*bpmOpt) / 60.0)
              - (static_cast<double> (*samplesOpt) / currentSampleRate * (*bpmOpt) / 60.0)
            : blockBeats;

        struct Window { double beatStart, beatEnd; int sampleOffset; };
        std::array<Window, 2> windows;
        int numWindows = 0;

        if (blockStartBeat + blockSpanBeats <= lengthBeats)
        {
            windows[(size_t) numWindows++] = { blockStartBeat, blockStartBeat + blockSpanBeats, 0 };
        }
        else
        {
            // The pattern loops back to its own start partway through this
            // block - two windows, the tail of this cycle then the head of the
            // next, each with its own sample-offset base.
            const double firstBeats = lengthBeats - blockStartBeat;
            const int firstSamples = static_cast<int> (std::lround (firstBeats * samplesPerBeat));
            windows[(size_t) numWindows++] = { blockStartBeat, lengthBeats, 0 };
            windows[(size_t) numWindows++] = { 0.0, blockSpanBeats - firstBeats, firstSamples };
        }

        for (int w = 0; w < numWindows; ++w)
        {
            const auto& win = windows[(size_t) w];

            // Reserves headroom for 2 events in the worst-case single
            // iteration below (this note's own on-candidate and off-candidate,
            // both in the same window) rather than just 1.
            // Pure geometry here - no ownership tracking, no soundingNoteIndex
            // reads/writes. Every note contributes at most one on-candidate
            // and one off-candidate per window; ownership (who actually gets
            // to sound, who gets stolen from whom) is resolved by a single
            // chronological walk over ALL candidates after both windows are
            // collected - see that walk's own DESIGN NOTE below for why
            // resolving ownership inline, per-note, in pattern-index order
            // (the old design) is fundamentally the wrong shape: a later
            // pattern-index note can start chronologically BEFORE an earlier
            // one ends, and a wrapping note's tail-window on and a different
            // note's head-window off can land in either order depending on
            // window-split arithmetic - no per-note-index processing order
            // is ever consistently correct, only a true time-sorted walk is.
            for (int i = 0; i < pattern.count && numEvents < static_cast<int> (events.size()) - 2; ++i)
            {
                const auto& note = pattern.notes[(size_t) i];
                if (note.pitch < 0 || note.pitch > 127)
                    continue;

                // Chance: a note that loses the roll is skipped for this pass.
                if (note.startBeat >= win.beatStart && note.startBeat < win.beatEnd
                    && (note.chance >= 1.0f || chanceRandom.nextFloat() < note.chance))
                {
                    const int offset = win.sampleOffset
                                      + static_cast<int> (std::lround ((note.startBeat - win.beatStart) * samplesPerBeat));
                    events[(size_t) numEvents++] = { juce::jlimit (0, numSamples - 1, offset), true, note.pitch, note.velocity, i };
                }

                // A note ending exactly on (or past) the loop point wraps into
                // the pattern's next pass, at phase (end - lengthBeats) rather
                // than the raw, unwrapped end - comparing the raw value against
                // window coordinates meant it was never matched by either
                // window, so its note-off was silently dropped and the note
                // hung until the next pattern edit's stuck-note cleanup rather
                // than ending exactly when it should.
                const double noteEndRaw = note.startBeat + note.lengthBeats;
                const double noteEnd = noteEndRaw >= lengthBeats ? noteEndRaw - lengthBeats : noteEndRaw;

                if (noteEnd >= win.beatStart && noteEnd < win.beatEnd)
                {
                    const int offset = win.sampleOffset
                                      + static_cast<int> (std::lround ((noteEnd - win.beatStart) * samplesPerBeat));
                    events[(size_t) numEvents++] = { juce::jlimit (0, numSamples - 1, offset), false, note.pitch, 0.0f, i };
                }
            }
        }
    }

    // Sort all raw candidates into true chronological order - the ONLY
    // ordering the ownership walk below can safely trust. Candidate
    // insertion order above follows pattern-index and window-split order,
    // neither of which is chronological (see the collection loop's own
    // DESIGN NOTE). At an equal offset, an off sorts before an on: this is
    // what turns a same-instant end-then-restart (the "wraps onto its own
    // start" case, or a stuck-note-cleanup off landing at the same offset as
    // a fresh on) into a clean off-then-on rather than an aborted attack.
    // Bounded (<= maxNotes*2 candidates - one on, one off, per note per
    // block), stack-only, no allocation - §2.3.
    std::stable_sort (events.begin(), events.begin() + numEvents,
                       [] (const Event& a, const Event& b)
                       {
                           if (a.sampleOffset != b.sampleOffset)
                               return a.sampleOffset < b.sampleOffset;
                           return (! a.noteOn) && b.noteOn;
                       });

    // DESIGN NOTE, the ownership walk: a single left-to-right pass over the
    // now-chronologically-sorted candidates, maintaining soundingNoteIndex
    // as the one source of truth for "which note currently owns this pitch"
    // and emitting the real output events directly - no second suppression
    // pass, no deferred-clear bookkeeping, no per-note-index special-casing
    // needed, because processing in true time order means ownership is
    // always resolved in the same order the events will actually be heard:
    //
    //   - An on-candidate for note i, pitch p: if soundingNoteIndex[p] is
    //     a DIFFERENT, still-open note j, that's a steal - emit j's off
    //     FIRST (a hosted synth is never handed two note-ons for the same
    //     pitch with no note-off between them; some retrigger cleanly on a
    //     bare second note-on, but plenty - mono/legato patches especially -
    //     instead glide or hang a stuck voice forever). Then emit i's own
    //     on and set soundingNoteIndex[p] = i.
    //   - An off-candidate for note i, pitch p: only emitted if
    //     soundingNoteIndex[p] == i still - i.e. nothing has stolen this
    //     pitch since i's own on. If something already did (this off is
    //     simply stale - i's voice was already closed, by the steal above,
    //     at the moment it was stolen), this off is silently skipped: not a
    //     bug, since by walking in time order the steal is GUARANTEED to
    //     have already run first if it chronologically preceded this off.
    scratchOutput.clear();
    for (int i = 0; i < numEvents; ++i)
    {
        const auto& e = events[(size_t) i];

        if (e.noteOn)
        {
            const int stolenIndex = soundingNoteIndex[(size_t) e.pitch];
            // Any still-open voice is closed first, the note's own included:
            // a note at least as long as the pattern never meets its own
            // note-off before its next note-on, and skipping the off there
            // stacked a second note-on (SequencerProcessor's same fix).
            if (stolenIndex != -1)
                scratchOutput.addEvent (juce::MidiMessage::noteOff (1, e.pitch), e.sampleOffset);

            scratchOutput.addEvent (juce::MidiMessage::noteOn (1, e.pitch, e.velocity), e.sampleOffset);
            soundingNoteIndex[(size_t) e.pitch] = e.noteIndex;
        }
        else if (soundingNoteIndex[(size_t) e.pitch] == e.noteIndex)
        {
            scratchOutput.addEvent (juce::MidiMessage::noteOff (1, e.pitch), e.sampleOffset);
            soundingNoteIndex[(size_t) e.pitch] = -1;
        }
    }

    midiOut.addEvents (scratchOutput, 0, -1, 0);
}

} // namespace loom
