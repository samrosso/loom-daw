#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

// One saved preset. `name` comes from the file's property.
// Renames never change `path`, so it stays stable.
struct PresetEntry
{
    juce::String name;
    juce::String path;
};

// userApplicationDataDirectory/Loom/Presets/, one library per machine.
[[nodiscard]] juce::File presetsRootFolder();

// Folder for a preset's grouping key.
// Native kinds use an enum-derived name.
// Plugin identifiers are paths, so they're hashed.
[[nodiscard]] juce::File presetGroupFolder (const juce::File& presetsRoot, NodeKind kind,
                                            const juce::String& pluginIdentifier);

// All *.loompreset files in `groupFolder`, sorted by name.
// Unparseable files are skipped. Missing folder gives empty.
[[nodiscard]] std::vector<PresetEntry> listPresetsInGroup (const juce::File& groupFolder);

// True for group presets. Reads only the file start.
// Plugin state blobs can be large.
[[nodiscard]] bool presetFileIsGroup (const juce::File& presetFile);

// "Preset", "Preset 2", ...: first unused name.
// There's no blocking name prompt to ask instead.
[[nodiscard]] juce::String nextAvailablePresetName (const juce::File& groupFolder, const juce::String& baseName = "Preset");

// The preset named "default", else invalid File.
// New nodes of its kind are created from it.
[[nodiscard]] juce::File defaultPresetFile (const juce::File& groupFolder);

// Maps characters outside [A-Za-z0-9-_ ] to '_'.
// Empty becomes "Preset".
[[nodiscard]] juce::String sanitizeForFilename (const juce::String& raw);

// New file path for `displayName`, creating the folder.
// Collisions get "-2", "-3" suffixes.
// Renames never move files, keeping paths valid.
[[nodiscard]] juce::File uniquePresetFile (const juce::File& groupFolder, const juce::String& displayName);

// --- Curve presets -----------------------------------------------------------
// Drawn curves only, never node params. One flat folder.
// JSON: { "name", "points": [{ "x", "y", "curve" }] }.

struct CurvePresetEntry
{
    juce::String name;
    juce::String path;
    std::vector<CurveLfoPoint> points;
};

// presetsRoot/Curves.
[[nodiscard]] juce::File curvePresetsFolder (const juce::File& presetsRoot);

// Sorted by name. Points are sanitized, first at x 0.
// Bad files or under two points are skipped.
[[nodiscard]] std::vector<CurvePresetEntry> listCurvePresets (const juce::File& folder);

// Saves `points` as `name`, overwriting same-named presets.
// Invalid File on empty name, <2 points, or failure.
[[nodiscard]] juce::File saveCurvePreset (const juce::File& folder, const juce::String& name,
                                          const std::vector<CurveLfoPoint>& points);

// Deletes only curve presets directly inside `folder`.
[[nodiscard]] bool deleteCurvePreset (const juce::File& folder, const juce::File& file);

} // namespace loom
