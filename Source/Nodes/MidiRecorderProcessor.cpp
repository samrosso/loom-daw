#include "MidiRecorderProcessor.h"

#include <array>

namespace loom
{

MidiRecorderProcessor::MidiRecorderProcessor()
    : juce::AudioProcessor (BusesProperties())   // pure MIDI effect
{
    // Sized once, never again.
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
    buffer.clear();   // defensive, even with no audio buses

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};

    const auto ppqOpt = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    const auto bpmOpt = position.hasValue() ? position->getBpm() : juce::Optional<double> {};
    const bool haveTransportInfo = ppqOpt.hasValue() && bpmOpt.hasValue() && *bpmOpt > 0.0 && currentSampleRate > 0.0;
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();
    const bool shouldCapture = armed.load (std::memory_order_relaxed) && transportPlaying && haveTransportInfo;
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());

    // DESIGN NOTE: takes store absolute ppq.
    // Jumps add jumpBeatOffset, keeping beats continuous.
    if (shouldCapture && wasCapturing && jumped)
        jumpBeatOffset += lastCaptureEndPpq - *ppqOpt;

    if (shouldCapture && ! wasCapturing)
    {
        jumpBeatOffset = 0.0;
        // Rising edge: reset for a fresh take.
        capturedEventCount.store (0, std::memory_order_relaxed);
        captureOverflowed.store (false, std::memory_order_relaxed);
        recordedSamples.store (0, std::memory_order_relaxed);
        captureStartBeatPosition.store (*ppqOpt, std::memory_order_relaxed);
        captureGeneration.fetch_add (1, std::memory_order_release);
        captureStarted.store (true, std::memory_order_release);
        recording.store (true, std::memory_order_relaxed);
    }
    else if (! shouldCapture && wasCapturing)
    {
        // No ppq read here: Stop already reset it to 0.
        // captureEndBeatPosition updates while capturing instead.
        recording.store (false, std::memory_order_relaxed);
    }
    wasCapturing = shouldCapture;

    if (shouldCapture)
    {
        // Inverse of PianoRoll's samplesPerBeat.
        const double beatsPerSample = *bpmOpt / (60.0 * currentSampleRate);

        for (const auto metadata : midi)
        {
            const auto msg = metadata.getMessage();
            if (! msg.isNoteOn() && ! msg.isNoteOff())
                continue;   // only notes are captured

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

        // Updated each block, see the falling edge.
        lastCaptureEndPpq = *ppqOpt + static_cast<double> (buffer.getNumSamples()) * beatsPerSample;
        captureEndBeatPosition.store (lastCaptureEndPpq + jumpBeatOffset, std::memory_order_relaxed);
    }

    // MIDI Out is the untouched input.
}

void MidiRecorderProcessor::setParamValue (uint32_t paramId, float value)
{
    // Side-effect free: restore calls this too.
    if (paramId == armParamId)
        armed.store (value >= 0.5f, std::memory_order_relaxed);
}

bool MidiRecorderProcessor::armAndPrepare()
{
    if (takeInFlight)
        return true;   // already ready or in flight

    takeInFlight = true;
    return true;
}

MidiRecorderProcessor::FinalizeResult MidiRecorderProcessor::finalizeActiveTake()
{
    FinalizeResult result;
    if (! takeInFlight)
        return result;

    // Wait up to 250ms for audio to stop capturing.
    // Message thread only, so waiting is allowed.
    const auto deadline = juce::Time::getMillisecondCounter() + 250;
    while (recording.load (std::memory_order_relaxed) && juce::Time::getMillisecondCounter() < deadline)
        juce::Thread::sleep (1);

    if (recording.load (std::memory_order_relaxed))
        juce::Logger::writeToLog ("MidiRecorderProcessor::finalizeActiveTake: timed out waiting for the audio "
                                  "thread to observe the stop (is the audio engine running?) - draining whatever "
                                  "state is currently there");

    // Arm then disarm or Stop, never playing.
    if (! captureStarted.exchange (false, std::memory_order_acq_rel))
    {
        takeInFlight = false;
        return result;
    }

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

    // -1 means no open note.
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
                // Retrigger closes the earlier instance.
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
                continue;   // stray note-off: ignore

            MidiNoteDescriptor note;
            note.pitch = ev.pitch;
            note.startBeat = openStartBeat[pitch];
            note.lengthBeats = juce::jmax (0.0625, relBeat - openStartBeat[pitch]);
            note.velocity = openVelocity[pitch];
            notes.push_back (note);
            openStartBeat[pitch] = -1.0;
        }
    }

    // Force-close notes still open at stop.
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
