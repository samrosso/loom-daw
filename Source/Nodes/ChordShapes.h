#pragma once

#include <array>

namespace loom::chord
{

// Chord qualities. Indices are saved: append only.
// Order must match ParamOptionLabels.cpp chordShapes.
struct Shape
{
    int count;
    std::array<int, 6> intervals;
};

inline constexpr std::array<Shape, 21> shapes { {
    { 3, { 0, 4, 7 } },
    { 3, { 0, 3, 7 } },
    { 3, { 0, 7, 12 } },
    { 3, { 0, 2, 7 } },
    { 3, { 0, 5, 7 } },
    { 3, { 0, 3, 6 } },
    { 3, { 0, 4, 8 } },
    { 4, { 0, 4, 7, 9 } },
    { 4, { 0, 3, 7, 9 } },
    { 4, { 0, 4, 7, 10 } },
    { 4, { 0, 4, 7, 11 } },
    { 4, { 0, 3, 7, 10 } },
    { 4, { 0, 3, 6, 10 } },
    { 4, { 0, 3, 6, 9 } },
    { 4, { 0, 4, 7, 14 } },
    { 5, { 0, 4, 7, 10, 14 } },
    { 5, { 0, 4, 7, 11, 14 } },
    { 5, { 0, 3, 7, 10, 14 } },
    { 6, { 0, 3, 7, 10, 14, 17 } },
    { 5, { 0, 4, 10, 14, 21 } },
    { 5, { 0, 4, 7, 10, 15 } },
} };
inline constexpr int numShapes = (int) shapes.size();
inline constexpr int defaultShape = 10;   // Maj7

// Scale degree offsets stacked from a root. Size takes
// the first Size + 3. Order matches the Stack labels.
inline constexpr std::array<std::array<int, 7>, 4> stacks { {
    { 0, 2, 4, 6, 8, 10, 12 },   // 3rds
    { 0, 1, 4, 6, 8, 10, 12 },   // Sus2
    { 0, 3, 4, 6, 8, 10, 12 },   // Sus4
    { 0, 3, 6, 9, 12, 15, 18 },  // 4ths
} };
inline constexpr int numStacks = (int) stacks.size();
inline constexpr int numSizes = 5;   // Triad to 13th

enum class Voicing { Close = 0, Drop2, Drop3, Drop24, Open };
inline constexpr int numVoicings = 5;

enum class Mode { Shape = 0, Scale, Learn };
enum class Advance { Step = 0, Note, Clock, Keys };
enum class OnChange { Hold = 0, Follow, Retrig };
enum class InputMode { Poly = 0, Mono, Legato };
enum class Direction { Up = 0, Down, Alternate, Random };
enum class Register { Input = 0, Fixed };
enum class ClockFrom { Song = 0, Play };

// Altered Auto slots outside the borrowed scales.
// Indexed by Size, as shapes indices.
inline constexpr std::array<int, 5> alteredMajorShape { 0, 10, 16, 16, 16 };
inline constexpr std::array<int, 5> alteredSharpShape { 5, 13, 13, 13, 13 };
// Flat degrees borrow, in order: Natural Minor, Phrygian.
inline constexpr std::array<int, 2> borrowedScales { 5, 2 };
inline constexpr int maxCenterOffset = 24;

// Slot Chord: Auto, the shapes, Learned, then Rest.
inline constexpr int slotChordAuto = 0;
inline constexpr int slotChordLearned = numShapes + 1;
inline constexpr int slotChordRest = numShapes + 2;
inline constexpr int numSlotChords = numShapes + 3;

inline constexpr int numSlots = 8;
inline constexpr int maxSlotHalves = 32;
inline constexpr int maxInversion = 3;
// Pentatonic gaps of 4 need a double alter.
inline constexpr int maxAlter = 2;
inline constexpr int maxShift = 7;
// Chromatic has 12 degrees.
inline constexpr int maxDegree = 12;

// Learned shapes: bit i is i semitones above the lowest.
// 24 bits fit a float exactly.
inline constexpr int learnBits = 24;
inline constexpr int maxLearnMask = (1 << learnBits) - 1;
inline constexpr int defaultLearnMask = (1 << 0) | (1 << 4) | (1 << 7);

// Quantize grid in beats, Off first. Bar reads the meter.
inline constexpr std::array<double, 4> quantizeBeats { 0.25, 0.5, 1.0, 0.0 };
inline constexpr int numQuantize = 5;
inline constexpr int quantizeBar = 4;

// Chord's Scale list is Scale Fit's without Custom.
// Index i maps to ScaleFitProcessor::Scale below.
inline constexpr int numChordScales = 21;
inline constexpr int scaleFitCustomIndex = 11;
[[nodiscard]] inline constexpr int toScaleFitScale (int chordScale) noexcept
{
    return chordScale < scaleFitCustomIndex ? chordScale : chordScale + 1;
}

} // namespace loom::chord
