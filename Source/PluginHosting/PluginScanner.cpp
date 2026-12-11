#include "PluginScanner.h"

#include <thread>

namespace loom
{

juce::String PluginScanner::currentExecutablePath()
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName();
}

namespace
{
    // Runs the child, killing it on timeout.
    // `wantOutput` captures its stdout.
    bool runScannerChild (const juce::StringArray& args, bool wantOutput, juce::String& capturedOutput,
                          juce::String& errorMessage, const juce::String& pluginPath, int timeoutMs,
                          PluginScanner::ScanFailure* failure = nullptr)
    {
        const auto fail = [failure] (PluginScanner::ScanFailure kind)
        {
            if (failure != nullptr)
                *failure = kind;
            return false;
        };

        juce::ChildProcess child;
        if (! child.start (args, wantOutput ? juce::ChildProcess::wantStdOut : 0))
        {
            errorMessage = "could not launch the scanner process";
            return fail (PluginScanner::ScanFailure::launchFailed);
        }

        // Drain while waiting: a full pipe blocks the child.
        std::thread reader;
        if (wantOutput)
            reader = std::thread ([&child, &capturedOutput] { capturedOutput = child.readAllProcessOutput(); });

        const bool finished = child.waitForProcessToFinish (timeoutMs);
        if (! finished)
            child.kill();

        if (reader.joinable())
            reader.join();

        if (! finished)
        {
            errorMessage = "scanner process did not finish within " + juce::String (timeoutMs) + "ms - killed";
            juce::Logger::writeToLog ("PluginScanner: " + errorMessage + " (" + pluginPath + ")");
            return fail (PluginScanner::ScanFailure::timedOut);
        }

        // The reader may miss bytes written just before exit.
        if (wantOutput)
            capturedOutput += child.readAllProcessOutput();

        const auto exitCode = child.getExitCode();
        if (exitCode != 0)
        {
            // Crash or invalid file: either way, don't load it.
            errorMessage = "scanner process exited with code " + juce::String (exitCode);
            juce::Logger::writeToLog ("PluginScanner: plugin marked unusable - " + errorMessage + " (" + pluginPath + ")");
            return fail (PluginScanner::ScanFailure::rejected);
        }

        return true;
    }
}

bool PluginScanner::scanIsolated (const juce::String& pluginPath, const juce::String& formatName,
                                  juce::String& errorMessage, int timeoutMs,
                                  std::optional<juce::PluginDescription>* outDescription)
{
    // The StringArray overload quotes arguments. Paths have spaces.

    // Session memo. See the header's perf DESIGN NOTE.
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

    // Passed in an earlier launch and unchanged: trust it.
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

    // Deleted whatever the outcome.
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
                                             juce::String& errorMessage, int timeoutMs, ScanFailure* failure)
{
    if (failure != nullptr)
        *failure = ScanFailure::none;

    juce::StringArray args { currentExecutablePath(), "--scan-plugin", pluginPath, formatName };
    juce::String output;

    if (! runScannerChild (args, true, output, errorMessage, pluginPath, timeoutMs, failure))
        return false;

    // Other output may precede the PASS line.
    // ENTRY lines list each plugin of multi-plugin files.
    // PASS alone means one plugin under the bare path.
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
    if (failure != nullptr)
        *failure = ScanFailure::rejected;
    return false;
}

} // namespace loom
