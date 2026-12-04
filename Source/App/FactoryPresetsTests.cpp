#include "FactoryPresets.h"
#include "PresetListing.h"
#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <map>
#include <set>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    struct TempDirectory
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomFactoryPresetTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempDirectory() { dir.createDirectory(); }
        ~TempDirectory() { dir.deleteRecursively(); }
    };

    const ParamDescriptor* findParam (const NodeDescriptor& d, uint32_t id)
    {
        for (const auto& p : d.params)
            if (p.id == id)
                return &p;
        return nullptr;
    }

    bool listsName (const juce::File& groupFolder, const juce::String& name)
    {
        const auto entries = listPresetsInGroup (groupFolder);
        return std::any_of (entries.begin(), entries.end(), [&] (const PresetEntry& e) { return e.name == name; });
    }
}

/**
    The built-in factory preset library (FactoryPresets.h): every entry
    targets real params of its kind within their declared range, seeding
    writes ordinary .loompreset files exactly once, never clobbers a user
    preset or resurrects a deleted one, and every seeded file materializes
    through the same createNodeFromPreset path a user preset uses.
*/
class FactoryPresetsTests final : public juce::UnitTest
{
public:
    FactoryPresetsTests() : juce::UnitTest ("FactoryPresets", "Loom") {}

    void runTest() override
    {
        beginTest ("every factory preset names a real param of its kind, in range, stepped values whole");
        runLibraryShapeTest();

        beginTest ("seedFactoryPresets never restores a deleted preset nor overwrites a same-named user preset");
        runSeedRespectsUserTest();

        beginTest ("every seeded factory preset loads through createNodeFromPreset with its values intact");
        runRoundTripTest();
    }

private:
    void runLibraryShapeTest()
    {
        expect (factoryPresets().size() > 100, "the library should hold a substantial preset set");

        for (const auto& preset : factoryPresets())
        {
            const auto label = nodeKindWireName (preset.kind) + " / " + preset.name;

            NodeDescriptor fresh;
            fresh.kind = preset.kind;
            if (const auto build = nodeKindTraits (preset.kind).buildDescriptor)
                build (fresh);

            expect (! fresh.ports.empty(), label + ": kind should have a real descriptor");

            for (const auto& o : preset.params)
            {
                const auto* p = findParam (fresh, o.id);
                expect (p != nullptr, label + ": unknown param id " + juce::String (o.id));
                if (p == nullptr)
                    continue;

                expect (o.value >= p->range.getStart() && o.value <= p->range.getEnd(),
                        label + ": " + p->name + " = " + juce::String (o.value) + " is outside its range");
                if (p->stepped)
                    expectEquals (o.value, std::round (o.value), label + ": stepped " + p->name + " should be whole");
            }
        }
    }

    void runSeedRespectsUserTest()
    {
        TempDirectory root;

        // A user preset that happens to share a factory name, written first.
        const auto& clash = factoryPresets().front();
        const auto clashFolder = presetGroupFolder (root.dir, clash.kind, {});
        const auto userFile = uniquePresetFile (clashFolder, clash.name);
        juce::ValueTree userRoot { "LoomPreset" };
        userRoot.setProperty ("name", clash.name, nullptr);
        userRoot.setProperty ("marker", "user", nullptr);
        userRoot.appendChild (juce::ValueTree { "Node" }, nullptr);
        userFile.replaceWithText (userRoot.toXmlString());
        const auto userText = userFile.loadFileAsString();

        const auto total = (int) factoryPresets().size();
        expectEquals (seedFactoryPresets (root.dir), total - 1, "the clashing factory preset should be skipped");
        expectEquals (userFile.loadFileAsString(), userText, "the user's own preset must stay untouched");
        expectEquals ((int) listPresetsInGroup (clashFolder).size(),
                      (int) std::count_if (factoryPresets().begin(), factoryPresets().end(),
                                           [&] (const FactoryPreset& p) { return p.kind == clash.kind; }),
                      "no second copy of the clashing name should appear");

        // Deleting a seeded preset is permanent.
        const auto& victim = factoryPresets().back();
        const auto victimFolder = presetGroupFolder (root.dir, victim.kind, {});
        for (const auto& e : listPresetsInGroup (victimFolder))
            if (e.name == victim.name)
                expect (juce::File (e.path).deleteFile());

        expectEquals (seedFactoryPresets (root.dir), 0, "a deleted factory preset must not be re-seeded");
        expect (! listsName (victimFolder, victim.name));
    }

    void runRoundTripTest()
    {
        TempDirectory root;
        seedFactoryPresets (root.dir);
        ProjectController controller;

        for (const auto& preset : factoryPresets())
        {
            const auto label = nodeKindWireName (preset.kind) + " / " + preset.name;

            juce::File file;
            for (const auto& e : listPresetsInGroup (presetGroupFolder (root.dir, preset.kind, {})))
                if (e.name == preset.name)
                    file = juce::File (e.path);

            expect (file.existsAsFile(), label + ": seeded file missing");
            if (! file.existsAsFile())
                continue;

            const auto id = controller.createNodeFromPreset (file, { 0.0f, 0.0f }, invalidNodeId, testSampleRate, testBlockSize);
            expect (id != invalidNodeId, label + ": createNodeFromPreset failed");
            if (id == invalidNodeId)
                continue;

            const auto* desc = controller.getGraphModel().getNodeDescriptor (id);
            expect (desc != nullptr && desc->kind == preset.kind, label + ": wrong node kind");
            if (desc == nullptr)
                continue;

            expectEquals (desc->name, preset.name, label + ": node label should be the preset name");

            const auto expected = buildFactoryPresetDescriptor (preset);
            for (const auto& o : preset.params)
                if (const auto* p = findParam (*desc, o.id))
                    expectWithinAbsoluteError (p->defaultValue, o.value, 1.0e-3f, label + ": " + p->name);

            expectEquals ((int) desc->midiNotes.size(), (int) expected.midiNotes.size(), label + ": pattern note count");
            expectWithinAbsoluteError (desc->patternLengthBeats, expected.patternLengthBeats, 1.0e-6, label + ": pattern length");
            if (preset.kind == NodeKind::CurveLfo)
                expectEquals ((int) desc->curvePoints.size(), (int) expected.curvePoints.size(), label + ": curve point count");
        }
    }
};

static FactoryPresetsTests factoryPresetsTests;

} // namespace loom
