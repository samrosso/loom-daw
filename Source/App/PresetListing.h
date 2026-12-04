#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

// One saved node preset, as shown in the Palette's per-kind/per-plugin
// disclosure list. `name` is the file's root "name" property, the sole
// source of truth for display. A rename rewrites only that property, never
// `path`; see uniquePresetFile() for why. `path` is stable for the file's
// whole lifetime, safe to hold across a drag gesture.
struct PresetEntry
{
    juce::String name;
    juce::String path;
};

// Fixed, non-configurable: userApplicationDataDirectory/Loom/Presets/, one
// global preset library per machine, sibling of AppSettings::
// defaultSettingsFile()'s Loom/ folder. Unlike pluginFolders/fileFolders,
// no user-configurable multi-folder list is needed: presets are always
// Loom-authored files, not third-party content the user points Loom at.
[[nodiscard]] juce::File presetsRootFolder();

// Maps a preset's grouping key to the folder its files live in.
// kind != PluginInstance: an internal folder name derived from the enum
// value itself. The human-readable kind string (nodeKindToString()) is
// kept local to the bridge boundary (Bridge/BridgeArgs.cpp), so this file has no
// dependency on it.
// kind == PluginInstance: pluginIdentifier is an arbitrary absolute file
// path, illegal as a single path segment on any platform, so it's hashed
// into a short deterministic folder name. The same plugin identifier
// always maps to the same folder, so a Serum preset can never appear under
// a Diva entry.
[[nodiscard]] juce::File presetGroupFolder (const juce::File& presetsRoot, NodeKind kind,
                                            const juce::String& pluginIdentifier);

// Lists every readable *.loompreset file directly inside `groupFolder`,
// sorted alphabetically by display name, case-insensitive. Per the
// reject-silently convention, a file that fails to parse is skipped, not
// surfaced as an error. Returns empty if the folder doesn't exist yet.
[[nodiscard]] std::vector<PresetEntry> listPresetsInGroup (const juce::File& groupFolder);

// True for a group preset file (saveGroupAsPreset's own root tag) rather
// than a single-node one. Reads only the start of the file: a listing asks
// this per row, and a plugin preset's state blob can be large.
[[nodiscard]] bool presetFileIsGroup (const juce::File& presetFile);

// "Preset", "Preset 2", "Preset 3", ...: the first name in that sequence
// not already used (case-insensitive) by an existing preset's `name`
// property in this group. Auto-names a freshly saved preset, since this
// codebase has no blocking name-prompt dialog to ask first.
[[nodiscard]] juce::String nextAvailablePresetName (const juce::File& groupFolder, const juce::String& baseName = "Preset");

// The one preset file in `groupFolder` whose `name` property is exactly
// "default" (case-insensitive), or an invalid juce::File if there is none.
// Backs the right-click "Make Default Preset" convention: a node kind (or
// a specific plugin) with such a preset is materialized from it on every
// fresh creation instead of from its bare built-in defaults.
[[nodiscard]] juce::File defaultPresetFile (const juce::File& groupFolder);

// Any character outside [A-Za-z0-9-_ ] becomes '_'; empty input becomes
// "Preset". Shared by uniquePresetFile() below.
[[nodiscard]] juce::String sanitizeForFilename (const juce::String& raw);

// Picks a not-yet-existing file inside `groupFolder`, created on disk if
// missing, for a freshly-saved preset named `displayName`. Uses
// sanitizeForFilename(displayName), disambiguated with a numeric "-2",
// "-3", ... suffix when two different display names sanitize to the same
// string. Chosen once, at save time: a later rename rewrites only the
// file's `name` property (see ProjectController::renamePresetFile), never
// this path, so a PresetEntry::path handed to the frontend stays valid for
// the file's whole lifetime.
[[nodiscard]] juce::File uniquePresetFile (const juce::File& groupFolder, const juce::String& displayName);

// --- Curve presets -----------------------------------------------------------
// A user library of drawn curves, separate from node presets: loading one
// replaces only a curve's points, never a node's params. One flat folder,
// shared by every curve editor. Each file is JSON,
// { "name": "...", "points": [{ "x", "y", "curve" }, ...] }, so it can be
// read or hand-written outside Loom.

struct CurvePresetEntry
{
    juce::String name;
    juce::String path;
    std::vector<CurveLfoPoint> points;
};

// presetsRoot/Curves.
[[nodiscard]] juce::File curvePresetsFolder (const juce::File& presetsRoot);

// Every readable curve preset in `folder`, sorted by name, case-insensitive.
// Points come back sanitized: clamped to x [0, 1), y and curve [-1, 1],
// sorted by x, the first pinned at x 0, at most CurveLfoProcessor::
// maxPoints. A file that fails to parse or has fewer than two points is
// skipped, the reject-silently convention listPresetsInGroup() follows.
[[nodiscard]] std::vector<CurvePresetEntry> listCurvePresets (const juce::File& folder);

// Writes `points` as a preset named `name` (trimmed). A preset with the
// same name, case-insensitive, is overwritten in place, so "save as an
// existing name" updates it rather than adding a twin. Returns the file
// written, or an invalid juce::File for an empty name, fewer than two
// points or a failed write.
[[nodiscard]] juce::File saveCurvePreset (const juce::File& folder, const juce::String& name,
                                          const std::vector<CurveLfoPoint>& points);

// Deletes `file` only when it is a curve preset directly inside `folder`,
// so a path handed back by the frontend can never reach anything else.
[[nodiscard]] bool deleteCurvePreset (const juce::File& folder, const juce::File& file);

} // namespace loom
