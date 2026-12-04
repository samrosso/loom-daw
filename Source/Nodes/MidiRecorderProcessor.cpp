#include "MidiRecorderProcessor.h"

#include <array>

namespace loom
{

MidiRecorderProcessor::MidiRecorderProcessor()
    : juce::AudioProcessor (BusesProperties())   // no audio buses - pure MIDI effect
{
    // Sized once, here, never resized again - see the header's own comment
    // on capturedEvents for why this lives on the heap rather than inline.
    capturedEvents.resize (maxCapturedEvents);
}

void MidiRecorderProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    wasCapturing = false;
}

void MidiRecorderProcessor::releaseResources() {}

void MidiRecorderProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // defensive, even with no audio buses - same precedent MidiTransposeProcessor::processBlock sets

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};

    const auto ppqOpt = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    const auto bpmOpt = position.hasValue() ? position->getBpm() : juce::Optional<double> {};
    const bool haveTransportInfo = ppqOpt.hasValue() && bpmOpt.hasValue() && *bpmOpt > 0.0 && currentSampleRate > 0.0;
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();
    const bool shouldCapture = armed.load (std::memory_order_relaxed) && transportPlaying && haveTransportInfo;
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());

    // DESIGN NOTE, arrangement panel held-state audit: a take stores
    // absolute ppq. A loop wrap or seek mid-take made later events land
    // back at the top of the take, on top of what was already recorded,
    // and could put the end before the start. The take now keeps running
    // forward: each jump adds the skipped distance to jumpBeatOffset, so
    // recorded beats stay continuous, the same way an audio Recorder's
    // samples simply keep flowing through a wrap.
    if (shouldCapture && wasCapturing && jumped)
        jumpBeatOffset += lastCaptureEndPpq - *ppqOpt;

    if (shouldCapture && ! wasCapturing)
    {
        jumpBeatOffset = 0.0;
        // Rising edge: a fresh take starts here - reset everything a reader
        // (finalizeActiveTake(), or a live UI poll) might still be looking
        // at from a previous take. See class DESIGN NOTE for why the
        // generation bump, not just the count reset, is the signal a live
        // counter watches for.
        capturedEventCount.store (0, std::memory_order_relaxed);
        captureOverflowed.store (false, std::memory_order_relaxed);
        recordedSamples.store (0, std::memory_order_relaxed);
        captureStartBeatPosition.store (*ppqOpt, std::memory_order_relaxed);
        captureGeneration.fetch_add (1, std::memory_order_release);
        recording.store (true, std::memory_order_relaxed);
    }
    else if (! shouldCapture && wasCapturing)
    {
        // Deliberately does NOT read ppq here: TransportState::stop() resets
        // its own sample clock to 0 as part of its two-button-transport
        // contract (see that class's own comment), and that reset can
        // easily have already happened by the time THIS block runs (a plain
        // "stop, then process one more block" sequence, exactly what every
        // real call site here does). Reading ppq on this block would
        // therefore often read back 0 instead of the real position capture
        // actually stopped at. captureEndBeatPosition is instead kept
        // continuously up to date below, every block WHILE capture is
        // active - by the time this falling edge fires, it already holds
        // the correct value from the last actively-capturing block.
        recording.store (false, std::memory_order_relaxed);
    }
    wasCapturing = shouldCapture;

    if (shouldCapture)
    {
        // Exact inverse of PianoRollProcessor::processBlock's
        // samplesPerBeat = (60/bpm) * sampleRate.
        const double beatsPerSample = *bpmOpt / (60.0 * currentSampleRate);

        for (const auto metadata : midi)
        {
            const auto msg = metadata.getMessage();
            if (! msg.isNoteOn() && ! msg.isNoteOff())
                continue;   // CC/pitch-bend/etc pass through uncaptured - only note pitch/timing is this node's concern

            const double eventBeat = *ppqOpt + jumpBeatOffset + static_cast<double> (metadata.samplePosition) * beatsPerSample;

            const int count = capturedEventCount.load (std::memory_order_relaxed);
            if (count >= maxCapturedEvents)
            {
                captureOverflowed.store (true, std::memory_order_relaxed);
                continue;
            }

            capturedEvents[(size_t) count] = { eventBeat, msg.getNoteNumber(), msg.getFloatVelocity(), msg.isNoteOn() };
            capturedEventCount.store (count + 1, std::memory_order_release);
        }

        recordedSamples.fetch_add (buffer.getNumSamples(), std::memory_order_relaxed);

        // See this function's "falling edge" comment above for why this is
        // updated every capturing block rather than read once when capture
        // stops - this is what makes captureEndBeatPosition reliable by the
        // time the falling edge observes it.
        lastCaptureEndPpq = *ppqOpt + static_cast<double> (buffer.getNumSamples()) * beatsPerSample;
        captureEndBeatPosition.store (lastCaptureEndPpq + jumpBeatOffset, std::memory_order_relaxed);
    }

    // MIDI Out is always the unmodified passthrough signal - see
    // NodeKind::MidiRecorder's own comment for why this is deliberate.
    // `midi` is never cleared/rebuilt/swapped above, only read - passthrough
    // is structurally guaranteed by that, not merely documented.
}

void MidiRecorderProcessor::setParamValue (uint32_t paramId, float value)
{
    // Deliberately side-effect-free - see class DESIGN NOTE, "arm lifecycle".
    if (paramId == armParamId)
        armed.store (value >= 0.5f, std::memory_order_relaxed);
}

bool MidiRecorderProcessor::armAndPrepare()
{
    if (takeInFlight)
        return true;   // already have a take ready/in-flight - idempotent, see header comment

    takeInFlight = true;
    return true;
}

MidiRecorderProcessor::FinalizeResult MidiRecorderProcessor::finalizeActiveTake()
{
    FinalizeResult result;
    if (! takeInFlight)
        return result;

    // The falling edge (shouldCapture -> false) is detected INSIDE
    // processBlock() itself, same as RecorderProcessor's own writer
    // lifetime hand-off (see its header's DESIGN NOTE) - bounded wall-clock
    // wait for the audio thread to have actually observed it and stopped
    // `recording`, rather than draining while a concurrent audio callback
    // might still be actively appending to capturedEvents. A no-op wait if
    // the falling edge already fired (the common case, since every real
    // call site here processes one more block after stopping/disarming
    // before calling this). Message-thread only, never called from
    // processBlock, so a brief wait here is the same allowed exception
    // §2.3's "wall-clock-bounded spinning" rule carves out - same 250ms
    // bound RecorderProcessor::finalizeActiveTake() uses.
    const auto deadline = juce::Time::getMillisecondCounter() + 250;
    while (recording.load (std::memory_order_relaxed) && juce::Time::getMillisecondCounter() < deadline)
        juce::Thread::sleep (1);

    if (recording.load (std::memory_order_relaxed))
        juce::Logger::writeToLog ("MidiRecorderProcessor::finalizeActiveTake: timed out waiting for the audio "
                                  "thread to observe the stop (is the audio engine running?) - draining whatever "
                                  "state is currently there");

    const auto events = drainCapturedEvents();
    const double startBeat = captureStartBeatPosition.load (std::memory_order_relaxed);
    const double endBeat = captureEndBeatPosition.load (std::memory_order_relaxed);

    auto notes = pairEvents (events, startBeat, endBeat);
    takeInFlight = false;
    recording.store (false, std::memory_order_relaxed);

    if (! notes.empty())
    {
        TakeRecord record;
        record.lengthBeats = juce::jmax (0.0625, endBeat - startBeat);
        record.recordedAt = juce::Time::getCurrentTime();
        record.notes = notes;
        takeHistory.push_back (record);

        result.committed = true;
        result.lengthBeats = record.lengthBeats;
        result.notes = std::move (notes);
    }

    return result;
}

double MidiRecorderProcessor::getElapsedRecordSeconds() const noexcept
{
    if (currentSampleRate <= 0.0)
        return 0.0;

    return static_cast<double> (recordedSamples.load (std::memory_order_relaxed)) / currentSampleRate;
}

std::vector<MidiRecorderProcessor::CapturedMidiEvent> MidiRecorderProcessor::drainCapturedEvents() const
{
    const int count = capturedEventCount.load (std::memory_order_acquire);

    std::vector<CapturedMidiEvent> result;
    result.reserve ((size_t) count);
    for (int i = 0; i < count; ++i)
        result.push_back (capturedEvents[(size_t) i]);
    return result;
}

std::vector<MidiNoteDescriptor> MidiRecorderProcessor::pairEvents (
    const std::vector<CapturedMidiEvent>& events, double takeStartBeat, double takeEndBeat)
{
    std::vector<MidiNoteDescriptor> notes;

    // Local, fresh-every-call scratch - see class DESIGN NOTE, "note
    // pairing", for why this needn't be member state. -1 means "no note
    // currently open at this pitch."
    std::array<double, 128> openStartBeat;
    std::array<float, 128> openVelocity {};
    openStartBeat.fill (-1.0);

    const double patternEnd = juce::jmax (0.0, takeEndBeat - takeStartBeat);

    for (const auto& ev : events)
    {
        if (ev.pitch < 0 || ev.pitch > 127)
            continue;

        const double relBeat = ev.beatPosition - takeStartBeat;
        const auto pitch = (size_t) ev.pitch;

        if (ev.noteOn)
        {
            if (openStartBeat[pitch] >= 0.0)
            {
                // Same-pitch retrigger with no note-off in between - close
                // the earlier instance right here, at this note-on's start.
                MidiNoteDescriptor note;
                note.pitch = ev.pitch;
                note.startBeat = openStartBeat[pitch];
                note.lengthBeats = juce::jmax (0.0625, relBeat - openStartBeat[pitch]);
                note.velocity = openVelocity[pitch];
                notes.push_back (note);
            }

            openStartBeat[pitch] = relBeat;
            openVelocity[pitch] = ev.velocity;
        }
        else
        {
            if (openStartBeat[pitch] < 0.0)
                continue;   // stray note-off with no matching note-on - ignore

            MidiNoteDescriptor note;
            note.pitch = ev.pitch;
            note.startBeat = openStartBeat[pitch];
            note.lengthBeats = juce::jmax (0.0625, relBeat - openStartBeat[pitch]);
            note.velocity = openVelocity[pitch];
            notes.push_back (note);
            openStartBeat[pitch] = -1.0;
        }
    }

    // Force-close anything still open when capture stopped - mirrors
    // PianoRollProcessor's own "force note-off for anything still sounding"
    // convention.
    for (int pitch = 0; pitch < 128; ++pitch)
    {
        if (openStartBeat[(size_t) pitch] >= 0.0)
        {
            MidiNoteDescriptor note;
            note.pitch = pitch;
            note.startBeat = openStartBeat[(size_t) pitch];
            note.lengthBeats = juce::jmax (0.0625, patternEnd - openStartBeat[(size_t) pitch]);
            note.velocity = openVelocity[(size_t) pitch];
            notes.push_back (note);
        }
    }

    return notes;
}

} // namespace loom
