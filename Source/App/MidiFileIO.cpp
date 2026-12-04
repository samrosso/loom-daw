#include "MidiFileIO.h"
#include "../Graph/TempoMap.h"

#include <cmath>

namespace loom
{

bool readPatternFromMidiFile (const juce::File& file, std::vector<MidiNoteDescriptor>& notes, double& patternLengthBeats)
{
    juce::FileInputStream stream (file);
    if (! stream.openedOk())
        return false;

    juce::MidiFile midiFile;
    if (! midiFile.readFrom (stream))   // createMatchingNoteOffs defaults true, pairs matched below.
        return false;

    const auto timeFormat = midiFile.getTimeFormat();
    if (timeFormat <= 0)   // negative = SMPTE timing, no ticks-per-quarter ratio.
        return false;

    const auto ticksPerQuarterNote = static_cast<double> (timeFormat);

    std::vector<MidiNoteDescriptor> result;
    double maxEndBeat = 0.0;
    double trackEndBeat = 0.0;

    for (int t = 0; t < midiFile.getNumTracks(); ++t)
    {
        const auto* track = midiFile.getTrack (t);
        if (track == nullptr)
            continue;

        bool trackHasNotes = false;
        double endOfTrackBeat = 0.0;

        for (int i = 0; i < track->getNumEvents(); ++i)
        {
            const auto* ev = track->getEventPointer (i);
            if (ev == nullptr)
                continue;

            if (ev->message.isEndOfTrackMetaEvent())
                endOfTrackBeat = juce::jmax (endOfTrackBeat, ev->message.getTimeStamp() / ticksPerQuarterNote);

            if (! ev->message.isNoteOn() || ev->noteOffObject == nullptr)
                continue;   // not a note-on, or dangling: skip, don't guess.

            MidiNoteDescriptor note;
            note.pitch = ev->message.getNoteNumber();
            note.startBeat = ev->message.getTimeStamp() / ticksPerQuarterNote;
            note.lengthBeats = juce::jmax (0.0625, (ev->noteOffObject->message.getTimeStamp() - ev->message.getTimeStamp()) / ticksPerQuarterNote);
            note.velocity = ev->message.getFloatVelocity();
            result.push_back (note);
            trackHasNotes = true;

            maxEndBeat = juce::jmax (maxEndBeat, note.startBeat + note.lengthBeats);
        }

        // Note tracks' end-of-track marks the pattern end.
        // Tempo-only conductor tracks don't count.
        if (trackHasNotes)
            trackEndBeat = juce::jmax (trackEndBeat, endOfTrackBeat);
    }

    if (result.empty())
        return false;

    notes = std::move (result);
    patternLengthBeats = juce::jmax (0.0625, maxEndBeat, trackEndBeat);
    return true;
}

bool writePatternToMidiFile (const juce::File& file, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats,
                             double bpm, int beatsPerBar, int beatUnit)
{
    juce::MidiMessageSequence sequence;
    const double tempo = bpm > 0.0 ? bpm : 120.0;
    sequence.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::lround (60000000.0 / tempo)).withTimeStamp (0.0));
    sequence.addEvent (juce::MidiMessage::timeSignatureMetaEvent (tempoMapLimits::clampNumerator (beatsPerBar), tempoMapLimits::clampDenominator (beatUnit)).withTimeStamp (0.0));

    // Whole ticks, so comparisons match the file.
    const auto toTicks = [] (double beats)
    {
        return static_cast<double> (std::llround (juce::jmax (0.0, beats) * static_cast<double> (midiFileTicksPerQuarterNote)));
    };

    // Note-offs go in before note-ons. Otherwise repeated
    // pitches on a shared tick collapse to nothing.
    double lastTick = 0.0;
    for (const auto& note : notes)
    {
        const auto startTicks = toTicks (note.startBeat);
        const auto endTicks = juce::jmax (startTicks + 1.0, toTicks (note.startBeat + note.lengthBeats));
        sequence.addEvent (juce::MidiMessage::noteOff (1, note.pitch).withTimeStamp (endTicks));
        lastTick = juce::jmax (lastTick, endTicks);
    }

    for (const auto& note : notes)
    {
        const auto velocity = juce::jlimit (1.0f / 127.0f, 1.0f, note.velocity);
        sequence.addEvent (juce::MidiMessage::noteOn (1, note.pitch, velocity).withTimeStamp (toTicks (note.startBeat)));
    }

    // Keeps trailing silence. End-of-track must stay last.
    sequence.addEvent (juce::MidiMessage::endOfTrack().withTimeStamp (juce::jmax (lastTick, toTicks (patternLengthBeats))));

    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote (midiFileTicksPerQuarterNote);
    midiFile.addTrack (sequence);

    juce::TemporaryFile temp (file);
    {
        juce::FileOutputStream out (temp.getFile());
        if (! out.openedOk() || ! midiFile.writeTo (out))
            return false;
    }
    return temp.overwriteTargetFileWithTemporary();
}

} // namespace loom
