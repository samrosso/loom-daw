#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TempoMap.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace loom
{

/**
    Project-level song arrangement. Message-thread data only.

    Switch lanes: clips pick an input, Off or Auto.
    Automation lanes: curve clips. Gaps keep the knob value.
    Audio Loop and Piano Roll lanes: no clips.
    Those last two put the node in arrangement mode.
    Content stays on the node and plays once, unlooped.

    songEndBeats 0 means no song: no stop, following or Loop.
    Beats are quarter notes. Meter always applies.
    Tempo points apply only while the arrangement plays.
*/

// Never reused: nextId only grows. 0 is never live.
using ArrangementItemId = uint32_t;

enum class ArrangementSegmentKind : int
{
    Input = 0,
    Off = 1,
    Auto = 2
};

enum class ArrangementLaneKind : int
{
    Switch = 0,
    Automation = 1,
    AudioLoop = 2,
    PianoRoll = 3
};

// Offsets are clip-relative, so moved clips keep curves.
struct ArrangementAutomationPoint
{
    double offsetBeats = 0.0;   // [0, clip length]
    float value = 0.5f;         // [0, 1] fraction of the knob's sweep
    float tension = 0.0f;       // [-1, 1], bends the segment that starts here
};

struct ArrangementClip
{
    ArrangementItemId id = 0;
    juce::String name;          // may be empty: the panel then shows the value alone

    // DESIGN NOTE: a "#rrggbb" string, since custom colors exist.
    // Old stored indices map via arrangementColourFromVar().
    juce::String colour { "#3b82f6" };

    double startBeats = 0.0;    // >= 0
    double lengthBeats = 4.0;   // > 0
    ArrangementSegmentKind kind = ArrangementSegmentKind::Auto;   // switch lanes only
    PortId inputPort = 0;       // only meaningful for Input

    // Automation lanes only: sorted, at least one.
    std::vector<ArrangementAutomationPoint> points;

    [[nodiscard]] double endBeats() const noexcept { return startBeats + lengthBeats; }
};

struct ArrangementLane
{
    // nodeId and clips first: `{ nodeId, { clips } }` stays valid.
    NodeId nodeId = invalidNodeId;
    std::vector<ArrangementClip> clips;    // sorted by start, never overlapping
    ArrangementLaneKind kind = ArrangementLaneKind::Switch;
    uint32_t paramId = 0;                  // automation lanes only

    // Display only. heightPx 0 means the kind's default.
    // Collapsing keeps heightPx.
    int heightPx = 0;
    bool collapsed = false;

    // Random palette color. New clips inherit it.
    juce::String colour { "#3b82f6" };

    [[nodiscard]] bool isAutomation() const noexcept { return kind == ArrangementLaneKind::Automation; }
    [[nodiscard]] bool isSwitch() const noexcept { return kind == ArrangementLaneKind::Switch; }
    [[nodiscard]] bool isAudioLoop() const noexcept { return kind == ArrangementLaneKind::AudioLoop; }
    [[nodiscard]] bool isPianoRoll() const noexcept { return kind == ArrangementLaneKind::PianoRoll; }
    // Places its node on the timeline. Holds no clips.
    [[nodiscard]] bool isNodePlacement() const noexcept { return isAudioLoop() || isPianoRoll(); }
};

struct ArrangementMarker
{
    ArrangementItemId id = 0;
    juce::String name;
    juce::String colour { "#3b82f6" };   // "#rrggbb", see ArrangementClip::colour
    double startBeats = 0.0;
};

// One point of the tempo lane. See TempoPoint for what `ramp` means.
struct ArrangementTempoPoint
{
    ArrangementItemId id = 0;
    double startBeats = 0.0;    // > 0: beat 0 is the project tempo
    double bpm = 120.0;
    bool ramp = false;          // glide from the previous point instead of jumping here
};

// Time signature change at the start of 0-based `bar`.
struct ArrangementMeterChange
{
    ArrangementItemId id = 0;
    int bar = 1;
    int numerator = 4;
    int denominator = 4;        // 2, 4, 8 or 16
};

struct ArrangementState
{
    std::vector<ArrangementLane> lanes;          // lane order
    std::vector<ArrangementMarker> markers;      // sorted by start, unique starts
    std::vector<ArrangementTempoPoint> tempoPoints;    // sorted by start, unique starts
    int beatsPerBar = 4;                               // bar 1's numerator
    int beatUnit = 4;                                  // bar 1's denominator: 2, 4, 8 or 16
    std::vector<ArrangementMeterChange> meterChanges;  // sorted by bar, unique bars

    // Display only: rows hidden until added from toolbar.
    // normalizeArrangement() shows any row holding data.
    bool tempoLaneShown = false;
    bool meterRowShown = false;

    double songEndBeats = 0.0;                   // 0 = no song
    bool loopEnabled = false;
    double loopStartBeats = 0.0;
    double loopEndBeats = 0.0;                   // 0 = whole song
    int snap = 0;                                // index, see arrangementSnapBeats()
    ArrangementItemId nextId = 1;
};

// Fixed limits for audio-side snapshots.
// 256 clips flatten to at most 513 segments.
namespace arrangementLimits
{
    constexpr int maxLanes = 64;                 // every lane kind together
    constexpr int maxAutomationLanes = 32;       // ModulationSnapshot::maxAutomations
    // 512 points is 256 painted steps.
    // Lookup is binary search, so audio cost stays low.
    constexpr int maxPointsPerClip = 512;
    constexpr int maxClipsPerLane = 256;
    constexpr int maxMarkers = 128;
    constexpr int maxTempoPoints = tempoMapLimits::maxTempoPoints;
    constexpr int maxMeterChanges = tempoMapLimits::maxMeterChanges;
    constexpr int maxFlatSegments = 1024;        // per lane, whole song flattened
    constexpr int maxSongBars = 9999;
    constexpr int minLaneHeightPx = 18;          // also the collapsed height
    constexpr int maxLaneHeightPx = 320;
}

// Keep in step with NODE_COLOR_PALETTE in ui/src/lib/nodeColor.ts.
namespace arrangementColours
{
    inline constexpr const char* palette[] = {
        "#ef4444", "#f97316", "#f59e0b", "#eab308", "#84cc16", "#22c55e", "#14b8a6",
        "#06b6d4", "#3b82f6", "#6366f1", "#8b5cf6", "#d946ef", "#ec4899", "#78716c",
    };
    constexpr int paletteSize = (int) (sizeof (palette) / sizeof (palette[0]));

    // Violet is reserved for modulation, never picked randomly.
    inline constexpr const char* reservedForModulation = "#8b5cf6";

    // Old 8-hue indices mapped to the nearest hex.
    inline constexpr const char* legacyPalette[] = {
        "#3b82f6", "#06b6d4", "#22c55e", "#84cc16", "#f59e0b", "#f97316", "#ef4444", "#ec4899",
    };
    constexpr int legacyPaletteSize = (int) (sizeof (legacyPalette) / sizeof (legacyPalette[0]));
}

// Lowercase "#rrggbb", or `fallback` if not 6-digit hex.
[[nodiscard]] inline juce::String normalizeArrangementColour (const juce::String& text, const juce::String& fallback)
{
    auto hex = text.trim().toLowerCase();
    if (hex.startsWithChar ('#'))
        hex = hex.substring (1);
    if (hex.length() != 6 || ! hex.containsOnly ("0123456789abcdef"))
        return fallback;
    return "#" + hex;
}

// Hex string or legacy index. XML returns indices as strings.
[[nodiscard]] inline juce::String arrangementColourFromVar (const juce::var& value, const juce::String& fallback)
{
    const auto text = value.toString().trim();
    if (text.isEmpty())
        return fallback;
    if (value.isInt() || value.isInt64() || value.isDouble() || text.containsOnly ("-0123456789"))
    {
        const int n = arrangementColours::legacyPaletteSize;
        const int index = ((static_cast<int> (value) % n) + n) % n;
        return arrangementColours::legacyPalette[index];
    }
    return normalizeArrangementColour (text, fallback);
}

// Prefers an unused color. Neighbors never match.
[[nodiscard]] inline juce::String pickArrangementLaneColour (const ArrangementState& state, juce::Random& random)
{
    auto usable = [] (const char* hex) { return juce::String (hex) != arrangementColours::reservedForModulation; };

    std::vector<juce::String> choices;
    for (const auto* hex : arrangementColours::palette)
    {
        if (! usable (hex))
            continue;
        bool used = false;
        for (const auto& lane : state.lanes)
            used = used || lane.colour == hex;
        if (! used)
            choices.push_back (hex);
    }

    if (choices.empty())
    {
        const juce::String last = state.lanes.empty() ? juce::String() : state.lanes.back().colour;
        for (const auto* hex : arrangementColours::palette)
            if (usable (hex) && last != hex)
                choices.push_back (hex);
    }
    return choices[(size_t) random.nextInt ((int) choices.size())];
}

// Song end given when the first lane creates a song.
constexpr int defaultArrangementSongBars = 8;

// Shortest clip kept. UI gestures never go below snap.
constexpr double arrangementMinClipBeats = 1.0 / 64.0;

// Bar 1's meter in a project that never set one.
constexpr int arrangementDefaultBeatsPerBar = 4;

// --- Meter map helpers --------------------------------------------------
// TempoMap's bar math, for message-thread code.
// Safe on unnormalized state.

struct ArrangementBar
{
    int bar = 0;               // 0-based
    double startBeats = 0.0;
    double beats = 4.0;        // the bar's length, in quarter-note beats
    int denominator = 4;       // its meter's note value

    // One count of the meter, in beats: 0.5 in 7/8.
    [[nodiscard]] double unitBeats() const noexcept { return 4.0 / (double) denominator; }
};

[[nodiscard]] inline int arrangementClampNumerator (int n) noexcept
{
    return tempoMapLimits::clampNumerator (n);
}

[[nodiscard]] inline int arrangementClampDenominator (int d) noexcept
{
    return tempoMapLimits::clampDenominator (d);
}

// Start of 0-based bar `bar`, in beats.
[[nodiscard]] inline double arrangementBeatOfBar (const ArrangementState& state, int bar) noexcept
{
    int fromBar = 0;
    double fromBeat = 0.0;
    double length = tempoMapLimits::barBeats (state.beatsPerBar, state.beatUnit);
    for (const auto& m : state.meterChanges)
    {
        if (m.bar <= fromBar)
            continue;
        if (m.bar > bar)
            break;
        fromBeat += (double) (m.bar - fromBar) * length;
        fromBar = m.bar;
        length = tempoMapLimits::barBeats (m.numerator, m.denominator);
    }
    return fromBeat + (double) (juce::jmax (0, bar) - fromBar) * length;
}

// Within 1e-6 of a bar line counts as that bar.
[[nodiscard]] inline ArrangementBar arrangementBarAt (const ArrangementState& state, double beats) noexcept
{
    const double b = juce::jmax (0.0, beats);
    int fromBar = 0;
    double fromBeat = 0.0;
    double length = tempoMapLimits::barBeats (state.beatsPerBar, state.beatUnit);
    int denominator = arrangementClampDenominator (state.beatUnit);
    for (const auto& m : state.meterChanges)
    {
        if (m.bar <= fromBar)
            continue;
        const double at = fromBeat + (double) (m.bar - fromBar) * length;
        if (at > b + 1.0e-6)
            break;
        fromBeat = at;
        fromBar = m.bar;
        length = tempoMapLimits::barBeats (m.numerator, m.denominator);
        denominator = arrangementClampDenominator (m.denominator);
    }
    const int into = juce::jmax (0, (int) std::floor ((b - fromBeat) / length + 1.0e-6));
    return { fromBar + into, fromBeat + (double) into * length, length, denominator };
}

// The first bar line at or after `beats`.
[[nodiscard]] inline double arrangementBarCeilBeats (const ArrangementState& state, double beats) noexcept
{
    const auto bar = arrangementBarAt (state, beats);
    return bar.startBeats >= beats - 1.0e-6 ? bar.startBeats : bar.startBeats + bar.beats;
}

// Snap step: bar, half bar, meter count, then halves.
[[nodiscard]] inline double arrangementSnapBeats (const ArrangementState& state, double atBeats) noexcept
{
    const auto at = arrangementBarAt (state, atBeats);
    const double unit = at.unitBeats();
    switch (state.snap)
    {
        case 1:  return at.beats / 2.0;
        case 2:  return unit;
        case 3:  return unit * 0.5;
        case 4:  return unit * 0.25;
        case 5:  return unit * 0.125;
        case 6:  return unit * 0.0625;
        default: return at.beats;
    }
}

} // namespace loom
