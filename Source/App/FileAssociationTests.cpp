#include "FileAssociation.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    Double-click-to-open: command-line parsing, and the registry round trip
    under a throwaway HKCU key (never the real Software\Classes).
*/
class FileAssociationTests final : public juce::UnitTest
{
public:
    FileAssociationTests() : juce::UnitTest ("FileAssociation", "Loom") {}

    void runTest() override
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("Loom File Assoc Test");
        dir.createDirectory();
        const auto project = dir.getChildFile ("my song.loomproj");
        project.replaceWithText ("<x/>");

        beginTest ("finds a quoted project path with spaces in a raw command line");
        expect (fileassoc::findProjectFileArgument ("--foo " + project.getFullPathName().quoted()) == project);

        beginTest ("ignores a missing file, a relative path and other extensions");
        expect (fileassoc::findProjectFileArgument (dir.getChildFile ("missing.loomproj").getFullPathName().quoted())
                == juce::File{});
        expect (fileassoc::findProjectFileArgument ("song.loomproj") == juce::File{});
        expect (fileassoc::findProjectFileArgument ("--run-tests") == juce::File{});
        expect (fileassoc::findProjectFileArgument (juce::String{}) == juce::File{});

       #if JUCE_WINDOWS
        const juce::String testParent = "HKEY_CURRENT_USER\\Software\\LoomFileAssociationTest";
        const juce::String root = testParent + "\\Classes\\";
        const juce::File exe ("C:\\Loom Test\\Loom.exe");
        juce::WindowsRegistry::deleteKey (testParent);

        beginTest ("register then isRegistered, and a moved exe reads as unregistered");
        expect (! fileassoc::isRegistered (exe, root));
        expect (fileassoc::registerAssociation (exe, root));
        expect (fileassoc::isRegistered (exe, root));
        expect (! fileassoc::isRegistered (juce::File ("C:\\Elsewhere\\Loom.exe"), root));

        beginTest ("unregister removes both keys");
        fileassoc::unregisterAssociation (root);
        expect (! fileassoc::isRegistered (exe, root));
        expect (! juce::WindowsRegistry::keyExists (root + fileassoc::progId));
        expect (! juce::WindowsRegistry::keyExists (root + fileassoc::projectExtension));

        beginTest ("unregister leaves another app's claim on .loomproj alone");
        juce::WindowsRegistry::setValue (root + fileassoc::projectExtension + "\\", juce::String ("Other.App"));
        fileassoc::unregisterAssociation (root);
        expectEquals (juce::WindowsRegistry::getValue (root + fileassoc::projectExtension + "\\"),
                      juce::String ("Other.App"));

        juce::WindowsRegistry::deleteKey (testParent);
       #endif

        dir.deleteRecursively();
    }
};

static FileAssociationTests fileAssociationTests;

} // namespace loom
