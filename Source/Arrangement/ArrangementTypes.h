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
    The project-level song arrangement edited in the Arrangement panel
    (the removed spec 2026-11-05-arrangement-panel-design (git history)).

    Three kinds of lane, in one ordered list (`lanes`):

    - A switch lane, one per MidiSwitch/AudioSwitch in the arrangement.
      Each clip says what its switch does over its span: an input, Off, or
      Auto (the node runs its own Mode). Between clips the switch is Off.
    - An automation lane, one per automated knob (a node's continuous
      param). Each clip carries a curve of points with tension, drawn in
      fractions of the knob's sweep. Between clips the param keeps its own
      knob value. See the removed spec 2026-11-05-arrangement-automation-design (git history).
    - An Audio Loop lane, one per AudioLoop node in the arrangement. It
      holds no clips of its own: the node's tracks and clips stay on the
      node (NodeDescriptor::audioLoopTracks), so the panel and the node's
      editor edit the same data. Having the lane is what puts the node in
      arrangement mode: its clips play once on the song timeline, no loop
      wrap, no MIDI trigger (AudioLoopProcessor::setArrangementMode).
    - A Piano Roll lane, one per PianoRoll node in the arrangement. The
      same shape as an Audio Loop lane: no clips, the notes stay on the
      node (NodeDescriptor::midiNotes), and the lane puts the node in
      arrangement mode: every note plays once at its own beat on the song
      timeline, no pattern loop (PianoRollProcessor::setArrangementMode).

    Switch and automation lanes share the clip shape: a start, a length, a name and a color.

    `songEndBeats` is the explicit end of song marker. Zero means no song:
    no auto-stop, no lane following, Loop disabled, exactly like a project
    that never used the panel. Clips past the end are kept but never play.

    `markers` are named, colored song landmarks (Intro, Chorus). Purely
    visual: they change nothing on the audio side.

    The tempo lane and the time signature row (the removed spec 2026-11-09-tempo-map-time-signature-design (git history)): `tempoPoints` change
    the tempo from the project tempo at beat 0 onward, `beatsPerBar` /
    `beatUnit` is bar 1's meter and `meterChanges` change it at later bars.
    Beats stay quarter notes in every meter (TempoMap's DESIGN NOTE). The meter
    always applies; the tempo points only while the song plays its
    arrangement (a song exists and Live is off), like automation lanes.

    Message-thread data only. ProjectController owns the live copy, mirrors
    it into ProjectState and runs normalizeArrangement() on every write;
    ArrangementFlatten turns it into what the audio side consumes.
*/

// Stable within a project, never reused: ArrangementState::nextId only
// ever grows. Clips and markers share the one counter. 0 is never a live id.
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

// One point of an automation clip's curve. Offsets are clip-relative, so
// moving or duplicating a clip carries its curve along.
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

    // DESIGN NOTE, a "#rrggbb" hex string like a node's own nodeColor:
    // the panel offers the node color menu's palette plus a free custom
    // pick, so an index into a fixed table no longer covers every value.
    // Projects saved before stored an index; arrangementColourFromVar()
    // maps it onto this palette on load.
    juce::String colour { "#3b82f6" };

    double startBeats = 0.0;    // >= 0
    double lengthBeats = 4.0;   // > 0
    ArrangementSegmentKind kind = ArrangementSegmentKind::Auto;   // switch lanes only
    PortId inputPort = 0;       // only meaningful for Input

    // Automation lanes only: sorted by offset, at least one. Empty on a
    // switch lane.
    std::vector<ArrangementAutomationPoint> points;

    [[nodiscard]] double endBeats() const noexcept { return startBeats + lengthBeats; }
};

struct ArrangementLane
{
    // nodeId and clips first, so `{ nodeId, { clips } }` still builds a
    // switch lane, as it did before automation lanes.
    NodeId nodeId = invalidNodeId;
    std::vector<ArrangementClip> clips;    // sorted by start, never overlapping
    ArrangementLaneKind kind = ArrangementLaneKind::Switch;
    uint32_t paramId = 0;                  // automation lanes only

    // Panel display only, no effect on playback. heightPx 0 means the
    // default height for the lane's kind. Collapsing keeps heightPx, so
    // expanding returns the lane to the height it had before.
    int heightPx = 0;
    bool collapsed = false;

    // "#rrggbb", drawn at random from the palette when the lane is added.
    // Shown in the lane's label, and every new clip on the lane starts
    // with it. A clip can still be recolored on its own afterwards.
    juce::String colour { "#3b82f6" };

    [[nodiscard]] bool isAutomation() const noexcept { return kind == ArrangementLaneKind::Automation; }
    [[nodiscard]] bool isSwitch() const noexcept { return kind == ArrangementLaneKind::Switch; }
    [[nodiscard]] bool isAudioLoop() const noexcept { return kind == ArrangementLaneKind::AudioLoop; }
    [[nodiscard]] bool isPianoRoll() const noexcept { return kind == ArrangementLaneKind::PianoRoll; }
    // A lane that only places its node on the timeline, holding no clips.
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

// A time signature change at the start of bar `bar` (0-based, > 0).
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

    // Panel display only: the tempo lane and the time signature row are
    // hidden until the toolbar's BPM or Sig field adds them ("Add to
    // Arrangement"). normalizeArrangement() forces a row shown while it
    // holds points or changes, so nothing ever plays out of sight.
    bool tempoLaneShown = false;
    bool meterRowShown = false;

    double songEndBeats = 0.0;                   // 0 = no song
    bool loopEnabled = false;
    double loopStartBeats = 0.0;
    double loopEndBeats = 0.0;                   // 0 = whole song
    int snap = 0;                                // 0 = 1 bar, 1 = 1/2 bar, 2 = 1 beat, 3 = 1/2 beat, 4 = 1/4 beat, 5 = 1/8 beat, 6 = 1/16 beat
    ArrangementItemId nextId = 1;
};

// Limits, so the audio side can use fixed-size snapshots. The UI refuses
// edits past them; normalizeArrangement() truncates anything that still
// arrives past them. 256 clips flatten to at most 513 segments (a gap
// before each clip plus one after), safely under maxFlatSegments.
namespace arrangementLimits
{
    constexpr int maxLanes = 64;                 // every lane kind together
    constexpr int maxAutomationLanes = 32;       // ModulationSnapshot::maxAutomations
    // A painted step costs two points: 512 is 256 steps, 16 bars of
    // sixteenths. AutomationCurve's lookup is a binary search, so the
    // count does not cost the audio thread a linear scan.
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

// The color palette a clip, lane or marker picks from. The same 14 hexes
// as the node color menu: keep in step with NODE_COLOR_PALETTE in
// ui/src/lib/nodeColor.ts.
namespace arrangementColours
{
    inline constexpr const char* palette[] = {
        "#ef4444", "#f97316", "#f59e0b", "#eab308", "#84cc16", "#22c55e", "#14b8a6",
        "#06b6d4", "#3b82f6", "#6366f1", "#8b5cf6", "#d946ef", "#ec4899", "#78716c",
    };
    constexpr int paletteSize = (int) (sizeof (palette) / sizeof (palette[0]));

    // Violet is reserved for modulation: a random lane color never lands
    // on it. The user can still pick it by hand.
    inline constexpr const char* reservedForModulation = "#8b5cf6";

    // Projects saved before hex colors stored an index into an 8-hue
    // palette. Each old hue maps to its nearest entry above.
    inline constexpr const char* legacyPalette[] = {
        "#3b82f6", "#06b6d4", "#22c55e", "#84cc16", "#f59e0b", "#f97316", "#ef4444", "#ec4899",
    };
    constexpr int legacyPaletteSize = (int) (sizeof (legacyPalette) / sizeof (legacyPalette[0]));
}

// `text` as lowercase "#rrggbb", or `fallback` when it is not a 6-digit hex.
[[nodiscard]] inline juce::String normalizeArrangementColour (const juce::String& text, const juce::String& fallback)
{
    auto hex = text.trim().toLowerCase();
    if (hex.startsWithChar ('#'))
        hex = hex.substring (1);
    if (hex.length() != 6 || ! hex.containsOnly ("0123456789abcdef"))
        return fallback;
    return "#" + hex;
}

// A stored color: a hex string, or a pre-hex palette index. An index read
// back from XML arrives as a numeric string, so both forms are checked.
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

// A random palette color for a new lane: one no lane uses yet when one is
// left, else any color but the last lane's, so neighbours never match.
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

// The song end a project with no song gets when its first lane is added.
constexpr int defaultArrangementSongBars = 8;

// Shortest clip normalization keeps: one 64th of a beat. The UI's own
// gestures never go below one snap step.
constexpr double arrangementMinClipBeats = 1.0 / 64.0;

// Bar 1's meter in a project that never set one.
constexpr int arrangementDefaultBeatsPerBar = 4;

// --- Meter map helpers --------------------------------------------------
// The same bar math TempoMap does, straight over the state, for the
// message-thread code that has an ArrangementState and no TempoMap. They
// walk meterChanges in order and skip any change at or before the bar
// they've reached, so they are safe on an unnormalized state too.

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

// Where bar `bar` (0-based) starts, in beats.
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

// The bar `beats` lies in. A position within 1e-6 of a bar line counts as
// that bar, matching every other beat comparison in the arrangement.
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

// Snap step in beats for ArrangementState::snap, for the bar at `atBeats`:
// one bar, half of it, one count of the meter (an eighth in 7/8), then
// halves of a count down to a 16th of one.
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
