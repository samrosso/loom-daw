#include "PluginScanner.h"

namespace loom
{

juce::String PluginScanner::currentExecutablePath()
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName();
}

namespace
{
    // Shared by scanIsolated()/scanIsolatedAndDescribe() — launches the
    // isolated child, waits up to timeoutMs (killing and failing it if it
    // doesn't finish in time), and maps its exit code to the same pass/fail
    // contract both callers need. `wantOutput` opts into capturing the
    // child's stdout (scanIsolatedAndDescribe() only — scanIsolated() has no
    // use for it, see its own "no capture needed" precedent).
    bool runScannerChild (const juce::StringArray& args, bool wantOutput, juce::String& capturedOutput,
                          juce::String& errorMessage, const juce::String& pluginPath, int timeoutMs)
    {
        juce::ChildProcess child;
        if (! child.start (args, wantOutput ? juce::ChildProcess::wantStdOut : 0))
        {
            errorMessage = "could not launch the scanner process";
            return false;
        }

        if (! child.waitForProcessToFinish (timeoutMs))
        {
            child.kill();
            errorMessage = "scanner process did not finish within " + juce::String (timeoutMs) + "ms - killed";
            juce::Logger::writeToLog ("PluginScanner: " + errorMessage + " (" + pluginPath + ")");
            return false;
        }

        if (wantOutput)
            capturedOutput = child.readAllProcessOutput();

        const auto exitCode = child.getExitCode();
        if (exitCode != 0)
        {
            // A crash and a graceful "this file isn't a valid plugin" failure
            // both land here as a non-zero exit code — from the caller's
            // perspective both mean the same thing: don't load this in-process.
            errorMessage = "scanner process exited with code " + juce::String (exitCode);
            juce::Logger::writeToLog ("PluginScanner: plugin marked unusable - " + errorMessage + " (" + pluginPath + ")");
            return false;
        }

        return true;
    }
}

bool PluginScanner::scanIsolated (const juce::String& pluginPath, const juce::String& formatName,
                                  juce::String& errorMessage, int timeoutMs,
                                  std::optional<juce::PluginDescription>* outDescription)
{
    // The StringArray overload of ChildProcess::start() quotes each argument
    // itself — this repo's own path ("...Projets Perso\LOOM DAW\...") has
    // spaces in it, so building a single command-line string by hand here
    // would be a real, not theoretical, way to get this wrong.

    // Session memo (see PluginScanner.h's perf DESIGN NOTE): a path this
    // instance already vetted once is trusted for the rest of the session,
    // so reopening a project / undo / redo / duplicate doesn't re-spawn one
    // isolated child per plugin instance every time.
    const auto memoKey = formatName + "|" + pluginPath;
    std::shared_ptr<PluginVettingCache> persistent;
    {
        const juce::ScopedLock lock (vettedLock);
        if (const auto it = vettedThisSession.find (memoKey); it != vettedThisSession.end())
        {
            if (outDescription != nullptr)
                *outDescription = it->second;
            return true;
        }
        persistent = persistentVetting;
    }

    // Passed in an earlier launch and the file is unchanged since: trust it
    // without a child. See PluginVettingCache's DESIGN NOTE.
    if (persistent != nullptr)
    {
        if (auto earlier = persistent->lookup (formatName, pluginPath))
        {
            {
                const juce::ScopedLock lock (vettedLock);
                vettedThisSession[memoKey] = *earlier;
            }

            if (outDescription != nullptr)
                *outDescription = std::move (*earlier);
            return true;
        }
    }

    // The child writes the description here (see PluginScanner.h's DESIGN
    // NOTE on why a file and not stdout). Deleted whatever the outcome.
    const auto descFile = juce::File::createTempFile (".loomscan.xml");
    juce::StringArray args { currentExecutablePath(), "--scan-plugin", pluginPath, formatName,
                             descFile.getFullPathName() };
    juce::String unused;
    const bool ok = runScannerChild (args, false, unused, errorMessage, pluginPath, timeoutMs);

    std::optional<juce::PluginDescription> description;
    if (ok)
    {
        juce::PluginDescription parsed;
        if (const auto xml = juce::parseXML (descFile); xml != nullptr && parsed.loadFromXml (*xml))
            description = parsed;
    }
    descFile.deleteFile();

    if (ok)
    {
        const juce::ScopedLock lock (vettedLock);
        vettedThisSession[memoKey] = description;
    }

    if (persistent != nullptr)
    {
        if (ok)
            persistent->recordPass (formatName, pluginPath, description);
        else
            persistent->forget (formatName, pluginPath);
    }

    if (outDescription != nullptr)
        *outDescription = description;

    return ok;
}

bool PluginScanner::scanIsolatedAndDescribe (const juce::String& pluginPath, const juce::String& formatName,
                                             std::vector<DescribedPlugin>& outPlugins,
                                             juce::String& errorMessage, int timeoutMs)
{
    juce::StringArray args { currentExecutablePath(), "--scan-plugin", pluginPath, formatName };
    juce::String output;

    if (! runScannerChild (args, true, output, errorMessage, pluginPath, timeoutMs))
        return false;

    // Main.cpp's runScanPlugin() prints "SCAN_PLUGIN PASS: <name>\t<vendor>"
    // as its last line on success (see its report() calls) — find that line
    // rather than assuming it's the only output (JUCE/plugin startup code
    // can write other things to stdout first).
    //
    // It also prints one "SCAN_PLUGIN ENTRY: <identifier>\t<name>\t<vendor>"
    // line per plugin the file exports (a multi-plugin .clap lists several,
    // see PluginIdentifier.h). The PASS line alone still means one plugin
    // under the bare path.
    outPlugins.clear();
    const auto lines = juce::StringArray::fromLines (output);
    bool passed = false;
    DescribedPlugin passEntry { pluginPath, {}, {} };

    for (const auto& line : lines)
    {
        if (line.startsWith ("SCAN_PLUGIN ENTRY: "))
        {
            const auto payload = line.fromFirstOccurrenceOf ("SCAN_PLUGIN ENTRY: ", false, false);
            const auto rest = payload.fromFirstOccurrenceOf ("\t", false, false);
            outPlugins.push_back ({ payload.upToFirstOccurrenceOf ("\t", false, false),
                                    rest.upToFirstOccurrenceOf ("\t", false, false),
                                    rest.fromFirstOccurrenceOf ("\t", false, false) });
        }
        else if (line.startsWith ("SCAN_PLUGIN PASS: "))
        {
            const auto payload = line.fromFirstOccurrenceOf ("SCAN_PLUGIN PASS: ", false, false);
            passEntry.name = payload.upToFirstOccurrenceOf ("\t", false, false);
            passEntry.vendor = payload.fromFirstOccurrenceOf ("\t", false, false);
            passed = true;
        }
    }

    if (passed)
    {
        if (outPlugins.empty())
            outPlugins.push_back (passEntry);
        return true;
    }

    errorMessage = "scanner process exited successfully but reported no plugin description";
    return false;
}

} // namespace loom
