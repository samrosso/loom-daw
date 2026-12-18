#pragma once

#include "ChordShapes.h"

#include <array>

namespace loom::chord
{

inline constexpr int maxOutputNotes = 8;

// Fixed-size pitch list. No allocation.
struct Notes
{
    static constexpr int capacity = 32;
    std::array<int, capacity> v {};
    int size = 0;

    void add (int pitch) noexcept
    {
        if (size < capacity)
            v[(size_t) size++] = pitch;
    }
    void sortUnique() noexcept;
    [[nodiscard]] bool contains (int pitch) const noexcept;
    [[nodiscard]] const int* begin() const noexcept { return v.data(); }
    [[nodiscard]] const int* end() const noexcept { return v.data() + size; }
    bool operator== (const Notes& other) const noexcept;
};

struct Slot
{
    int degree = 1;    // 1 = tonic
    int alter = 0;     // semitones, -2 to +2
    int chord = slotChordAuto;
    int inversion = 0;
    int halves = 8;    // length in half beats
    int mask = defaultLearnMask;

    [[nodiscard]] double beats() const noexcept { return halves * 0.5; }
    bool operator== (const Slot&) const = default;
};

// Everything that picks the chord. A difference
// under held notes is a change, see ChordProcessor.
struct Settings
{
    Mode mode = Mode::Scale;
    int shape = defaultShape;
    int root = 0;
    int scale = 0;
    int size = 1;
    int stack = 0;
    int learnMask = defaultLearnMask;
    int inversion = 0;
    Voicing voicing = Voicing::Close;
    int bass = 0;
    int omit = 0;
    bool smooth = true;
    Register reg = Register::Input;
    int center = 60;
    int offset = 0;

    bool prog = false;
    int length = 4;
    int step = 1;
    Advance advance = Advance::Step;
    bool anchorInput = false;
    int shift = 0;
    std::array<Slot, numSlots> slots {};

    bool operator== (const Settings&) const = default;
};

// Fields that cannot sound reset to defaults.
// Compare these to tell a real change.
[[nodiscard]] Settings audible (const Settings& s) noexcept;

// Where Smooth centers a chord played from `pitch`.
[[nodiscard]] int registerCenter (const Settings& s, int pitch) noexcept;

struct Key
{
    std::array<int, 12> tones {};
    int count = 0;
    int root = 0;
};

[[nodiscard]] Key makeKey (int root, int chordScale) noexcept;

// Semitones from the tonic to degree j, any octave.
[[nodiscard]] int degreeOffset (const Key& key, int j) noexcept;

struct Snapped
{
    int pitch = 0;
    int degree = 0;
    int tonic = 0;   // the tonic's pitch at or below
};

// Nearest scale note, ties go lower, as Scale Fit.
[[nodiscard]] Snapped snapToKey (int pitch, const Key& key) noexcept;

struct SlotContext
{
    int noteIndex = 0;
    double beats = 0.0;
};

// -1 with Prog off.
[[nodiscard]] int slotIndex (const Settings& s, const Key& key, int pitch, const SlotContext& context) noexcept;
[[nodiscard]] int clockSlot (const Settings& s, double beats) noexcept;

struct ClockPosition
{
    int slot = 0;
    double fraction = 0.0;   // 0..1 through the slot
};
[[nodiscard]] ClockPosition clockPosition (const Settings& s, double beats) noexcept;

// The first slot boundary after `beats`.
[[nodiscard]] double nextClockBoundary (const Settings& s, double beats) noexcept;

struct Chord
{
    Notes pitches;   // ascending, in 0..127
    int root = 0;
    bool rest = false;
};

// The whole pipeline but velocity and strum.
// `previous` is what Smooth leads from.
[[nodiscard]] Chord buildChord (int pitch, const Settings& s, const Key& key, int slot,
                                int center, const Notes& previous) noexcept;

// A held chord as a mask above its found root.
// The root sits at or below the lowest note.
[[nodiscard]] int learnMask (const Notes& held) noexcept;

// Pitch class of the root a chord shape names.
// The bass wins ties: Am7, not C6, over A.
[[nodiscard]] int learnedRoot (const Notes& sorted) noexcept;

// A held chord as a slot: nearest degree, alter, mask.
// The degree discounts Shift, so playback lands on it.
[[nodiscard]] Slot learnSlot (const Notes& held, const Key& key, int shift = 0) noexcept;

} // namespace loom::chord
