#include "PresetListing.h"

#include <juce_data_structures/juce_data_structures.h>

#include <algorithm>

namespace loom
{

namespace
{
    struct TempDirectory
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomPresetListingTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempDirectory() { dir.createDirectory(); }
        ~TempDirectory() { dir.deleteRecursively(); }
    };

    void writePresetFile (const juce::File& file, const juce::String& name)
    {
        juce::ValueTree root { "LoomPreset" };
        root.setProperty ("name", name, nullptr);
        root.appendChild (juce::ValueTree { "Node" }, nullptr);
        file.replaceWithText (root.toXmlString());
    }

    // Group presets use root tag "LoomGroupPreset", a distinct format from
    // the single-node "LoomPreset" one above (see
    // ProjectController::saveGroupAsPreset's class doc), sharing the same
    // ".loompreset" extension and folder scheme. Group-tag-aware listing
    // lives in FilesBridge.cpp's handleListPresets; listPresetsInGroup()'s
    // tag check is fixed to "LoomPreset". This file's coverage is the other
    // direction: proving listPresetsInGroup() ignores a file carrying the
    // group tag, the same as any other wrong-root file.
    void writeGroupPresetFile (const juce::File& file, const juce::String& name)
    {
        juce::ValueTree root { "LoomGroupPreset" };
        root.setProperty ("name", name, nullptr);
        root.appendChild (juce::ValueTree { "Node" }, nullptr);
        file.replaceWithText (root.toXmlString());
    }

    bool containsNamed (const std::vector<PresetEntry>& entries, const juce::String& name)
    {
        return std::any_of (entries.begin(), entries.end(), [&] (const PresetEntry& e) { return e.name == name; });
    }
}

/**
    Pure free-function listing/naming helpers backing the node presets
    library: the on-demand "list one group's saved presets" read path, and
    the auto-naming/filename-disambiguation logic saveNodeAsPreset() relies
    on to avoid a blocking name-prompt dialog. Mirrors
    FileBrowserListingTests.cpp's TempDirectory pattern.
*/
class PresetListingTests final : public juce::UnitTest
{
public:
    PresetListingTests() : juce::UnitTest ("PresetListing", "Loom") {}

    void runTest() override
    {
        beginTest ("listPresetsInGroup lists valid preset files, sorted by name, skipping corrupt/wrong-root ones");
        runListingTest();

        beginTest ("Group presets: listPresetsInGroup ignores a file carrying the LoomGroupPreset root tag, "
                   "exactly like any other wrong-root file - the two preset formats can safely share a folder "
                   "without cross-contaminating each other's listing");
        runIgnoresGroupPresetTagTest();

        beginTest ("nextAvailablePresetName sequences Preset, Preset 2, Preset 3, ... skipping gaps");
        runNextAvailableNameTest();

        beginTest ("Curve presets: save, list sorted, overwrite by name, sanitize on read");
        runCurvePresetRoundTripTest();
    }

private:
    void runCurvePresetRoundTripTest()
    {
        TempDirectory root;
        const auto folder = curvePresetsFolder (root.dir);

        const std::vector<CurveLfoPoint> ramp { { 0.0f, -1.0f, 0.0f }, { 0.5f, 1.0f, 0.25f } };
        const auto zeta = saveCurvePreset (folder, "  Zeta  ", ramp);
        expect (zeta.existsAsFile(), "a save should create the folder and the file");
        expect (saveCurvePreset (folder, "alpha", ramp).existsAsFile());

        auto entries = listCurvePresets (folder);
        expectEquals ((int) entries.size(), 2);
        expectEquals (entries[0].name, juce::String ("alpha"), "sorted by name, case-insensitive");
        expectEquals (entries[1].name, juce::String ("Zeta"), "the name is stored trimmed");
        expect (entries[1].points == ramp, "points round-trip exactly");

        // Same name, other case: overwrites, never adds a twin.
        const std::vector<CurveLfoPoint> flat { { 0.0f, 0.5f, 0.0f }, { 0.5f, 0.5f, 0.0f }, { 0.75f, 0.0f, 0.0f } };
        expect (saveCurvePreset (folder, "ZETA", flat) == zeta, "an existing name is overwritten in place");
        entries = listCurvePresets (folder);
        expectEquals ((int) entries.size(), 2);
        expectEquals ((int) entries[1].points.size(), 3);

        // Out-of-range, unsorted, first not at 0: sanitized.
        const std::vector<CurveLfoPoint> messy { { 0.6f, 3.0f, -5.0f }, { 0.2f, -0.5f, 0.0f } };
        expect (saveCurvePreset (folder, "Messy", messy).existsAsFile());
        for (const auto& e : listCurvePresets (folder))
            if (e.name == "Messy")
            {
                expectEquals (e.points[0].x, 0.0f, "the first point is pinned at x 0");
                expectEquals (e.points[0].y, -0.5f, "points are sorted by x");
                expectEquals (e.points[1].y, 1.0f, "y clamps to 1");
                expectEquals (e.points[1].curve, -1.0f, "tension clamps to -1");
            }
    }

    void runListingTest()
    {
        TempDirectory root;
        writePresetFile (root.dir.getChildFile ("b.loompreset"), "Bravo");
        writePresetFile (root.dir.getChildFile ("a.loompreset"), "Alpha");
        root.dir.getChildFile ("corrupt.loompreset").replaceWithText ("not xml at all");

        juce::ValueTree wrongRoot { "NotAPreset" };
        root.dir.getChildFile ("wrongroot.loompreset").replaceWithText (wrongRoot.toXmlString());

        root.dir.getChildFile ("ignored.txt").replaceWithText ("ignore me");

        const auto entries = listPresetsInGroup (root.dir);

        expectEquals ((int) entries.size(), 2, "corrupt/wrong-root/non-preset files must be skipped");
        expect (containsNamed (entries, "Alpha"));
        expect (containsNamed (entries, "Bravo"));
        expect (entries.front().name == "Alpha", "entries should sort alphabetically by display name");
    }

    void runIgnoresGroupPresetTagTest()
    {
        TempDirectory root;
        writePresetFile (root.dir.getChildFile ("single.loompreset"), "Single-Node Preset");
        writeGroupPresetFile (root.dir.getChildFile ("group.loompreset"), "Group Preset");

        const auto entries = listPresetsInGroup (root.dir);

        expectEquals ((int) entries.size(), 1, "a LoomGroupPreset-tagged file must be skipped, same as any other "
                                                "wrong-root file - only the LoomPreset one should be listed");
        expect (containsNamed (entries, "Single-Node Preset"));
        expect (! containsNamed (entries, "Group Preset"), "the group preset's own name must never leak into the "
                                                            "single-node listing");
    }

    void runNextAvailableNameTest()
    {
        TempDirectory root;
        expectEquals (nextAvailablePresetName (root.dir), juce::String ("Preset"),
                      "an empty group should offer the bare base name first");

        writePresetFile (root.dir.getChildFile ("p1.loompreset"), "Preset");
        expectEquals (nextAvailablePresetName (root.dir), juce::String ("Preset 2"));

        writePresetFile (root.dir.getChildFile ("p2.loompreset"), "Preset 2");
        writePresetFile (root.dir.getChildFile ("p4.loompreset"), "Preset 4");
        expectEquals (nextAvailablePresetName (root.dir), juce::String ("Preset 3"),
                      "should fill the first gap rather than jump past it");
    }

};

static PresetListingTests presetListingTests;

} // namespace loom
