#include "ProjectController.h"

#include <LoomExamples.h>
#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    juce::String exampleXml (int index)
    {
        int size = 0;
        const auto* data = LoomExamples::getNamedResource (LoomExamples::namedResourceList[index], size);
        return data != nullptr && size > 0 ? juce::String::fromUTF8 (data, size) : juce::String();
    }
}

// File > Examples: the projects in examples/, compiled into Loom.exe. A
// project format change that breaks one should fail here, not in a user's
// first minute with the app.
class ExamplesTests final : public juce::UnitTest
{
public:
    ExamplesTests() : juce::UnitTest ("Examples", "Loom") {}

    void runTest() override
    {
        beginTest ("every compiled-in example loads untitled, clean and wired");
        expect (LoomExamples::namedResourceListSize > 0, "at least one example is compiled in");

        for (int i = 0; i < LoomExamples::namedResourceListSize; ++i)
        {
            const juce::String example (LoomExamples::originalFilenames[i]);
            const auto xml = exampleXml (i);
            expect (xml.isNotEmpty(), example + " has data");

            ProjectController controller;
            expect (controller.loadUntitledProjectFromXml (xml, testSampleRate, testBlockSize), example + " loads");
            expect (controller.getCurrentProjectFile() == juce::File{}, example + " opens untitled");
            expect (! controller.isDirty(), example + " opens clean");
            expect (controller.getGraphModel().getAllNodes().size() > 2, example + " has nodes");
            expect (! controller.getGraphModel().getAllEdges().empty(), example + " has wires");
            expect (! xml.containsIgnoreCase ("C:\\") && ! xml.containsIgnoreCase ("C:/"),
                    example + " holds no absolute Windows path");
        }

        beginTest ("loading from a file still records that file");
        {
            const auto file = juce::File::createTempFile (".loomproj");
            expect (file.replaceWithText (exampleXml (0)));

            ProjectController controller;
            expect (controller.loadProjectFromFile (file, testSampleRate, testBlockSize));
            expect (controller.getCurrentProjectFile() == file, "the loaded file becomes the current project file");
            file.deleteFile();
        }
    }
};

static ExamplesTests examplesTests;

} // namespace loom
