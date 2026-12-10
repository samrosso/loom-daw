#include "PianoRollProcessor.h"
#include "BlockPpq.h"
#include "../Graph/ModulationRouter.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace loom
{

PianoRollProcessor::PianoRollProcessor()
    : NodeProcessorBase (BusesProperties())   // no audio buses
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

    // Worst case: 128 pitches stolen and retriggered.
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
        return;   // full: auditions never block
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
    // Not yet rewound: this take was already read.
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

void PianoRollProcessor::handleInput (const juce::MidiBuffer& input, bool capture, bool jumped, double blockStartPpq,
                                      double beatsPerSample, int numSamples)
{
    if (captureResetRequested.load (std::memory_order_acquire))
    {
        capturedCount.store (0, std::memory_order_release);
        captureResetRequested.store (false, std::memory_order_release);
        captureHeld.fill (false);
    }

    int count = capturedCount.load (std::memory_order_relaxed);

    if (capture && jumped)
    {
        for (int pitch = 0; pitch < 128 && count < maxCapturedEvents; ++pitch)
        {
            if (! captureHeld[(size_t) pitch])
                continue;
            captured[(size_t) count++] = { captureEndPpq, pitch, 0.0f, false };
            captureHeld[(size_t) pitch] = false;
        }
    }
    if (capture)
        captureEndPpq = blockStartPpq + numSamples * beatsPerSample;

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
        {
            captured[(size_t) count++] = { blockStartPpq + meta.samplePosition * beatsPerSample, pitch, msg.getFloatVelocity(), on };
            captureHeld[(size_t) pitch] = on;
        }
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

    // Guards std::fmod against zero or negative length.
    target.lengthBeats = juce::jmax (0.0625, lengthBeats);

    patterns.publish();
}

void PianoRollProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();
    // MIDI in and out share a buffer: keep the input.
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

    const bool jumped = timed && jumpDetector.update (position, buffer.getNumSamples());

    // MIDI In passes through, captured while armed.
    midiOut.addEvents (inputScratch, 0, -1, 0);
    handleInput (inputScratch,
                 timed && armed.load (std::memory_order_relaxed) && position->getIsPlaying(),
                 jumped,
                 timed ? *ppqOpt : 0.0,
                 timed ? (*bpmOpt / 60.0) / currentSampleRate : 0.0,
                 buffer.getNumSamples());

    if (! timed)
        return;   // no host position: silent

    const bool isPlayingNow = position->getIsPlaying();

    const bool patternChanged = patterns.acquireLatest();
    const auto& pattern = patterns.readBuffer();

    // Candidates go in `events`, see the ownership walk.
    int numEvents = 0;

    // Arrangement mode changes timelines: release everything.
    const bool arrangementMode = arrangementModeValue.load (std::memory_order_relaxed);
    const bool modeChanged = arrangementMode != lastArrangementMode;
    lastArrangementMode = arrangementMode;

    if (patternChanged || releaseAllOnNextBlock)
    {
        // Pattern changed: old note-offs are gone, so release all.
        for (int pitch = 0; pitch < 128; ++pitch)
            if (soundingNoteIndex[(size_t) pitch] != -1)
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);

        soundingNoteIndex.fill (-1);
        releaseAllOnNextBlock = false;
    }

    // DESIGN NOTE: jumps skip note-offs.
    // Release everything at sample 0 to avoid hangs.
    if (jumped || modeChanged)
    {
        for (int pitch = 0; pitch < 128; ++pitch)
            if (soundingNoteIndex[(size_t) pitch] != -1)
                midiOut.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);

        soundingNoteIndex.fill (-1);
    }

    const int numSamples = buffer.getNumSamples();

    // Lanes resend CCs on change, jump or stop.
    if (laneBuffers->acquireLatest() || jumped || ! isPlayingNow)
        lastLaneValue.fill (-1);

    // Centre a bend this node left behind.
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
        // Stopped: schedule nothing, else a frozen ppq
        // machine-guns. Release once.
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
        // Arrangement mode: unreachable length, no looping.
        const double lengthBeats = arrangementMode ? std::numeric_limits<double>::max() : pattern.lengthBeats;

        double blockStartBeat = arrangementMode ? juce::jmax (0.0, *ppqOpt) : std::fmod (*ppqOpt, lengthBeats);
        if (blockStartBeat < 0.0)
            blockStartBeat += lengthBeats;

        // Block end from absolute sample position. So
        // windows telescope without double note-ons.
        // See MidiSwitchOutputProcessor's grid detection.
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
            // Loop wraps mid-block: two windows, each offset.
            const double firstBeats = lengthBeats - blockStartBeat;
            const int firstSamples = static_cast<int> (std::lround (firstBeats * samplesPerBeat));
            windows[(size_t) numWindows++] = { blockStartBeat, lengthBeats, 0 };
            windows[(size_t) numWindows++] = { 0.0, blockSpanBeats - firstBeats, firstSamples };
        }

        for (int w = 0; w < numWindows; ++w)
        {
            const auto& win = windows[(size_t) w];

            // Headroom for this note's on and off candidates.
            // Geometry only. Ownership resolves after sorting,
            // since pattern order isn't chronological.
            for (int i = 0; i < pattern.count && numEvents < static_cast<int> (events.size()) - 2; ++i)
            {
                const auto& note = pattern.notes[(size_t) i];
                if (note.pitch < 0 || note.pitch > 127)
                    continue;

                // A lost Chance roll skips this pass.
                if (note.startBeat >= win.beatStart && note.startBeat < win.beatEnd
                    && (note.chance >= 1.0f || chanceRandom.nextFloat() < note.chance))
                {
                    const int offset = win.sampleOffset
                                      + static_cast<int> (std::lround ((note.startBeat - win.beatStart) * samplesPerBeat));
                    events[(size_t) numEvents++] = { juce::jlimit (0, numSamples - 1, offset), true, note.pitch, note.velocity, i };
                }

                // Ends past the loop wrap into the next pass.
                // else the note-off drops and notes hang.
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

    // Sort chronologically, offs before ons at equal offsets.
    // Bounded, stack only, no allocation.
    std::stable_sort (events.begin(), events.begin() + numEvents,
                       [] (const Event& a, const Event& b)
                       {
                           if (a.sampleOffset != b.sampleOffset)
                               return a.sampleOffset < b.sampleOffset;
                           return (! a.noteOn) && b.noteOn;
                       });

    // DESIGN NOTE: one time-ordered walk owns each pitch.
    // Stealing emits the old Off first.
    // Stale offs of stolen notes are skipped.
    scratchOutput.clear();
    for (int i = 0; i < numEvents; ++i)
    {
        const auto& e = events[(size_t) i];

        if (e.noteOn)
        {
            const int stolenIndex = soundingNoteIndex[(size_t) e.pitch];
            // Close any open voice, its own included.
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
