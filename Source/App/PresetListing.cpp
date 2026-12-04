#include "PresetListing.h"
#include "../Nodes/CurveLfoProcessor.h"

#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>
#include <cmath>
#include <optional>

namespace loom
{

namespace
{
    constexpr const char* presetFileExtension = ".loompreset";
    constexpr const char* presetRootTag = "LoomPreset";
    constexpr const char* presetNameProperty = "name";
    // The fixed display name a "Make Default Preset" save writes, and the
    // one defaultPresetFile() / ProjectController's auto-load-on-create
    // path look for. Kept here alongside the other preset-format literals.
    constexpr const char* defaultPresetDisplayName = "default";

    void sortByName (std::vector<PresetEntry>& entries)
    {
        std::sort (entries.begin(), entries.end(), [] (const PresetEntry& a, const PresetEntry& b)
        {
            return a.name.compareIgnoreCase (b.name) < 0;
        });
    }
}

juce::File presetsRootFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom")
        .getChildFile ("Presets");
}

juce::File presetGroupFolder (const juce::File& presetsRoot, NodeKind kind, const juce::String& pluginIdentifier)
{
    if (kind == NodeKind::PluginInstance && pluginIdentifier.isNotEmpty())
        return presetsRoot.getChildFile ("plugin-" + juce::String::toHexString (
            (juce::int64) pluginIdentifier.hashCode64()));

    return presetsRoot.getChildFile ("kind-" + juce::String (static_cast<int> (kind)));
}

std::vector<PresetEntry> listPresetsInGroup (const juce::File& groupFolder)
{
    std::vector<PresetEntry> entries;
    if (! groupFolder.isDirectory())
        return entries;

    for (const auto& child : juce::RangedDirectoryIterator (groupFolder, false,
                                                              juce::String ("*") + presetFileExtension,
                                                              juce::File::findFiles))
    {
        const auto file = child.getFile();
        auto root = juce::ValueTree::fromXml (file.loadFileAsString());
        if (! root.isValid() || ! root.hasType (presetRootTag))
            continue;

        entries.push_back ({ root.getProperty (presetNameProperty).toString(), file.getFullPathName() });
    }

    sortByName (entries);
    return entries;
}

bool presetFileIsGroup (const juce::File& presetFile)
{
    juce::FileInputStream stream (presetFile);
    if (! stream.openedOk())
        return false;

    char head[128] = {};
    const auto bytesRead = stream.read (head, (int) sizeof (head) - 1);
    return bytesRead > 0 && juce::String (juce::CharPointer_UTF8 (head)).contains ("<LoomGroupPreset");
}

juce::String nextAvailablePresetName (const juce::File& groupFolder, const juce::String& baseName)
{
    const auto existing = listPresetsInGroup (groupFolder);
    const auto isTaken = [&] (const juce::String& candidate)
    {
        return std::any_of (existing.begin(), existing.end(),
                             [&] (const PresetEntry& e) { return e.name.equalsIgnoreCase (candidate); });
    };

    if (! isTaken (baseName))
        return baseName;

    for (int suffix = 2; suffix < 10000; ++suffix)
    {
        const auto candidate = baseName + " " + juce::String (suffix);
        if (! isTaken (candidate))
            return candidate;
    }

    // Effectively unreachable (10000 presets of the same kind), but keeps
    // this total rather than partial.
    return baseName + " " + juce::String (juce::Random::getSystemRandom().nextInt());
}

juce::File defaultPresetFile (const juce::File& groupFolder)
{
    for (const auto& entry : listPresetsInGroup (groupFolder))
        if (entry.name.equalsIgnoreCase (defaultPresetDisplayName))
            return juce::File (entry.path);

    return {};
}

juce::String sanitizeForFilename (const juce::String& raw)
{
    juce::String result;
    for (const auto c : raw)
        result += (juce::CharacterFunctions::isLetterOrDigit (c) || c == '-' || c == '_' || c == ' ') ? c : '_';

    result = result.trim();
    return result.isEmpty() ? "Preset" : result;
}

juce::File uniquePresetFile (const juce::File& groupFolder, const juce::String& displayName)
{
    groupFolder.createDirectory();

    const auto sanitized = sanitizeForFilename (displayName);
    auto candidate = groupFolder.getChildFile (sanitized + presetFileExtension);
    if (! candidate.existsAsFile())
        return candidate;

    for (int suffix = 2; suffix < 10000; ++suffix)
    {
        candidate = groupFolder.getChildFile (sanitized + "-" + juce::String (suffix) + presetFileExtension);
        if (! candidate.existsAsFile())
            return candidate;
    }

    return groupFolder.getChildFile (sanitized + "-" + juce::String (juce::Random::getSystemRandom().nextInt())
                                      + presetFileExtension);
}

namespace
{
    constexpr const char* curvePresetExtension = ".loomcurve";

    std::vector<CurveLfoPoint> sanitizeCurvePoints (std::vector<CurveLfoPoint> points)
    {
        for (auto& p : points)
        {
            p.x = juce::jlimit (0.0f, 0.9999f, std::isfinite (p.x) ? p.x : 0.0f);
            p.y = juce::jlimit (-1.0f, 1.0f, std::isfinite (p.y) ? p.y : 0.0f);
            p.curve = juce::jlimit (-1.0f, 1.0f, std::isfinite (p.curve) ? p.curve : 0.0f);
        }
        std::stable_sort (points.begin(), points.end(),
                          [] (const CurveLfoPoint& a, const CurveLfoPoint& b) { return a.x < b.x; });
        if (points.size() > (size_t) CurveLfoProcessor::maxPoints)
            points.resize ((size_t) CurveLfoProcessor::maxPoints);
        if (! points.empty())
            points.front().x = 0.0f;   // every curve editor pins its first point there
        return points;
    }

    std::optional<CurvePresetEntry> readCurvePreset (const juce::File& file)
    {
        const auto json = juce::JSON::parse (file.loadFileAsString());
        const auto* pointsArray = json.getProperty ("points", {}).getArray();
        const auto name = json.getProperty ("name", {}).toString().trim();
        if (pointsArray == nullptr || name.isEmpty())
            return std::nullopt;

        std::vector<CurveLfoPoint> points;
        for (const auto& v : *pointsArray)
            points.push_back ({ static_cast<float> (static_cast<double> (v.getProperty ("x", 0.0))),
                                static_cast<float> (static_cast<double> (v.getProperty ("y", 0.0))),
                                static_cast<float> (static_cast<double> (v.getProperty ("curve", 0.0))) });

        points = sanitizeCurvePoints (std::move (points));
        if (points.size() < 2)
            return std::nullopt;

        return CurvePresetEntry { name, file.getFullPathName(), std::move (points) };
    }
}

juce::File curvePresetsFolder (const juce::File& presetsRoot)
{
    return presetsRoot.getChildFile ("Curves");
}

std::vector<CurvePresetEntry> listCurvePresets (const juce::File& folder)
{
    std::vector<CurvePresetEntry> entries;
    if (! folder.isDirectory())
        return entries;

    for (const auto& child : juce::RangedDirectoryIterator (folder, false,
                                                              juce::String ("*") + curvePresetExtension,
                                                              juce::File::findFiles))
        if (auto entry = readCurvePreset (child.getFile()))
            entries.push_back (std::move (*entry));

    std::sort (entries.begin(), entries.end(), [] (const CurvePresetEntry& a, const CurvePresetEntry& b)
    {
        return a.name.compareIgnoreCase (b.name) < 0;
    });
    return entries;
}

juce::File saveCurvePreset (const juce::File& folder, const juce::String& rawName,
                            const std::vector<CurveLfoPoint>& rawPoints)
{
    const auto name = rawName.trim();
    const auto points = sanitizeCurvePoints (rawPoints);
    if (name.isEmpty() || points.size() < 2)
        return {};

    if (folder.createDirectory().failed())
        return {};

    juce::File target;
    for (const auto& existing : listCurvePresets (folder))
        if (existing.name.equalsIgnoreCase (name))
            target = juce::File (existing.path);

    if (target == juce::File())
    {
        const auto sanitized = sanitizeForFilename (name);
        target = folder.getChildFile (sanitized + curvePresetExtension);
        for (int suffix = 2; target.existsAsFile() && suffix < 10000; ++suffix)
            target = folder.getChildFile (sanitized + "-" + juce::String (suffix) + curvePresetExtension);
    }

    juce::Array<juce::var> pointVars;
    for (const auto& p : points)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("x", (double) p.x);
        obj->setProperty ("y", (double) p.y);
        obj->setProperty ("curve", (double) p.curve);
        pointVars.add (juce::var (obj));
    }

    auto* root = new juce::DynamicObject();
    root->setProperty ("name", name);
    root->setProperty ("points", pointVars);

    if (! target.replaceWithText (juce::JSON::toString (juce::var (root))))
        return {};
    return target;
}

bool deleteCurvePreset (const juce::File& folder, const juce::File& file)
{
    if (file.getParentDirectory() != folder || ! file.hasFileExtension (curvePresetExtension)
        || ! file.existsAsFile())
        return false;

    return file.deleteFile();
}

} // namespace loom
