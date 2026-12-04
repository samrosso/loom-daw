#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

// Standard MIDI File <-> PianoRoll/Sequencer pattern conversion. Both
// directions work in beats (quarter notes), never seconds. A
// MidiNoteDescriptor is tempo-independent by design (see its own comment),
// and an SMF's delta-times are ticks-per-quarter-note under ordinary
// metrical timing, so ticks/ticksPerQuarterNote is a beat count directly,
// no tempo-map interpretation needed either way.

// Reads `file` as a Standard MIDI File and flattens every track's matched
// note-on/note-off pairs into one beats-positioned note list. `notes` is
// replaced only on success. `patternLengthBeats` is set to the later of the
// last note's end and the end-of-track event of any track holding notes, so
// a pattern's trailing silence survives. Returns false, leaving both output
// params untouched, if the file can't be parsed, uses SMPTE (frame-based)
// timing, or contains no matched note pairs. A dangling note-on with no matching note-off is
// skipped rather than guessed at.
[[nodiscard]] bool readPatternFromMidiFile (const juce::File& file,
                                             std::vector<MidiNoteDescriptor>& notes,
                                             double& patternLengthBeats);

// Writes `notes` out as a single-track Standard MIDI File at
// midiFileTicksPerQuarterNote ticks per quarter note, headed by a tempo
// and a time signature meta-event: the project tempo and bar 1's meter,
// so whatever DAW opens the file next lays it out the way Loom shows it.
// The track ends at `patternLengthBeats` (or the last note-off, if later).
// At a shared tick every note-off comes before any note-on, so a repeated
// pitch played back to back stays two notes in any reader.
// Loom's own playback re-resolves every note's beat position against the
// live tempo regardless, per MidiNoteDescriptor's comment, and reading a
// file back ignores both events (notes are beats either way). Returns
// false if the file couldn't be written.
[[nodiscard]] bool writePatternToMidiFile (const juce::File& file,
                                            const std::vector<MidiNoteDescriptor>& notes,
                                            double patternLengthBeats,
                                            double bpm = 120.0,
                                            int beatsPerBar = 4,
                                            int beatUnit = 4);

// Exposed for MidiFileIOTests.cpp only.
constexpr short midiFileTicksPerQuarterNote = 960;

} // namespace loom
