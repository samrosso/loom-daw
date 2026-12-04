#include "PluginLoadPreparation.h"
#include "PluginHost.h"

namespace loom
{

PreparedPluginLoad prepareLoadPlugin (const juce::String& path, bool sandboxed,
                                       double sampleRate, int blockSize, PluginScanner& scanner)
{
    PreparedPluginLoad prepared;

    prepared.format = PluginHost::formatNameForPath (path);
    if (prepared.format.isEmpty())
    {
        prepared.error = "unrecognized plugin file type: " + path;
        return prepared;
    }

    if (sandboxed)
    {
        juce::String error;
        prepared.sandboxedNode = SandboxedPluginNode::create (path, prepared.format, sampleRate, blockSize, error);

        if (prepared.sandboxedNode == nullptr)
            prepared.error = error;

        return prepared;
    }

    // §2.1/§8 M6 (extended to CLAP by M7, §7): never let an unknown plugin
    // touch this process directly — scan it in an isolated child first. Its
    // description is kept so the message-thread load doesn't scan again.
    juce::String scanError;
    if (! scanner.scanIsolated (path, prepared.format, scanError, 10000, &prepared.description))
        prepared.error = "plugin failed an isolated scan and was marked unusable: " + scanError;

    return prepared;
}

} // namespace loom
