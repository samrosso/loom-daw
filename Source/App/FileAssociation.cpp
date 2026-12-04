#include "FileAssociation.h"

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <shlobj.h>
 #pragma comment (lib, "shell32.lib")
#endif

namespace loom::fileassoc
{

juce::File findProjectFileArgument (const juce::StringArray& args)
{
    for (auto arg : args)
    {
        arg = arg.trim().unquoted();

        if (! arg.endsWithIgnoreCase (projectExtension) || ! juce::File::isAbsolutePath (arg))
            continue;

        const juce::File file (arg);
        if (file.existsAsFile())
            return file;
    }

    return {};
}

juce::File findProjectFileArgument (const juce::String& commandLine)
{
    // preserveQuotedStrings: "C:\My Projects\song.loomproj" stays one token.
    return findProjectFileArgument (juce::StringArray::fromTokens (commandLine, true));
}

juce::String openCommandFor (const juce::File& executable)
{
    return executable.getFullPathName().quoted() + " \"%1\"";
}

#if JUCE_WINDOWS

namespace
{
    juce::String extensionKey (const juce::String& root) { return root + projectExtension; }
    juce::String progIdKey (const juce::String& root)    { return root + progId; }
    juce::String commandKey (const juce::String& root)   { return progIdKey (root) + "\\shell\\open\\command"; }

    void notifyShellIfReal (const juce::String& root)
    {
        if (root == userClassesRoot)
            SHChangeNotify (SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
}

bool isRegistered (const juce::File& executable, const juce::String& root)
{
    using R = juce::WindowsRegistry;
    return R::getValue (extensionKey (root) + "\\") == progId
        && R::getValue (commandKey (root) + "\\") == openCommandFor (executable);
}

bool registerAssociation (const juce::File& executable, const juce::String& root)
{
    if (isRegistered (executable, root))
        return true;

    using R = juce::WindowsRegistry;
    const auto exe = executable.getFullPathName();

    // Trailing backslash = the key's (Default) value.
    const bool ok = R::setValue (extensionKey (root) + "\\", juce::String (progId))
                 && R::setValue (progIdKey (root) + "\\", juce::String ("Loom Project"))
                 && R::setValue (progIdKey (root) + "\\DefaultIcon\\", exe.quoted() + ",0")
                 && R::setValue (commandKey (root) + "\\", openCommandFor (executable));

    juce::Logger::writeToLog ("File association: " + juce::String (ok ? "registered " : "failed to register ")
                              + projectExtension + " -> " + exe);

    notifyShellIfReal (root);
    return ok;
}

void unregisterAssociation (const juce::String& root)
{
    using R = juce::WindowsRegistry;
    bool changed = false;

    if (R::getValue (extensionKey (root) + "\\") == progId)
        changed |= R::deleteKey (extensionKey (root));

    if (R::keyExists (progIdKey (root)))
        changed |= R::deleteKey (progIdKey (root));

    if (changed)
    {
        juce::Logger::writeToLog ("File association: removed " + juce::String (projectExtension));
        notifyShellIfReal (root);
    }
}

#else

bool isRegistered (const juce::File&, const juce::String&) { return false; }
bool registerAssociation (const juce::File&, const juce::String&) { return false; }
void unregisterAssociation (const juce::String&) {}

#endif

} // namespace loom::fileassoc
