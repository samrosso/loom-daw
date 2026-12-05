#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

// Standard MIDI File <-> pattern conversion, in beats.
// Ticks / ticksPerQuarterNote is a beat count directly.

// Flattens all tracks' matched notes into one list.
// Length is the later of last note and end-of-track.
// Returns false, outputs untouched, if unparseable,
// SMPTE-timed or without notes. Dangling note-ons skip.
[[nodiscard]] bool readPatternFromMidiFile (const juce::File& file,
                                             std::vector<MidiNoteDescriptor>& notes,
                                             double& patternLengthBeats);

// Writes a single-track file with tempo and meter events.
// Note-offs precede note-ons on shared ticks.
// Reading back ignores tempo and meter.
// Returns false if the file couldn't be written.
[[nodiscard]] bool writePatternToMidiFile (const juce::File& file,
                                            const std::vector<MidiNoteDescriptor>& notes,
                                            double patternLengthBeats,
                                            double bpm = 120.0,
                                            int beatsPerBar = 4,
                                            int beatUnit = 4);

// Exposed for MidiFileIOTests.cpp only.
constexpr short midiFileTicksPerQuarterNote = 960;

} // namespace loom
