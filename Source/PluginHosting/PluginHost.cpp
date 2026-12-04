#include "PluginHost.h"

namespace loom
{

PluginHost::PluginHost()
{
    juce::addDefaultFormatsToManager (formatManager);
    formatManager.addFormat (std::make_unique<ClapPluginFormat>());

    // JUCE_PLUGINHOST_VST3=1 (CMakeLists.txt) is what makes addDefaultFormatsToManager
    // register a VST3PluginFormat at all — if this fires, that define is missing.
    jassert (findFormat ("VST3") != nullptr);
    jassert (findFormat ("CLAP") != nullptr);
}

juce::AudioPluginFormat* PluginHost::findFormat (const juce::String& formatName) const
{
    for (auto* format : formatManager.getFormats())
        if (format->getName() == formatName)
            return format;

    return nullptr;
}

juce::String PluginHost::formatNameForPath (const juce::String& path)
{
    const juce::File file (PluginIdentifier::parse (path).path);

    if (file.hasFileExtension (".vst3"))
        return "VST3";

    if (file.hasFileExtension (".clap"))
        return "CLAP";

    return {};
}

PluginHost::LoadResult PluginHost::loadPlugin (const juce::String& path, const juce::String& formatName,
                                               double sampleRate, int blockSize,
                                               const juce::PluginDescription* knownDescription)
{
    LoadResult result;

    auto* format = findFormat (formatName);
    if (format == nullptr)
    {
        result.error = formatName + " hosting is not available in this build";
        return result;
    }

    const auto id = PluginIdentifier::parse (path);

    if (! juce::File (id.path).exists())
    {
        result.error = "file not found: " + id.path;
        return result;
    }

    // Compared as files, not strings: the child process re-derives the path
    // from its own command line, so separators or case could differ. A bare
    // path also accepts a description of the file's first plugin, which is
    // what the child scanned for it.
    if (knownDescription != nullptr && knownDescription->pluginFormatName == formatName
        && (PluginIdentifier::same (knownDescription->fileOrIdentifier, path)
            || (id.subId.isEmpty() && juce::File (PluginIdentifier::parse (knownDescription->fileOrIdentifier).path)
                                          == juce::File (id.path))))
    {
        result.description = *knownDescription;
    }
    else
    {
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile (found, id.path);

        if (found.isEmpty())
        {
            result.error = "no " + formatName + " plugin found at " + id.path;
            return result;
        }

        const juce::PluginDescription* chosen = id.subId.isEmpty() ? found.getFirst() : nullptr;
        for (auto* d : found)
            if (chosen == nullptr && PluginIdentifier::same (d->fileOrIdentifier, path))
                chosen = d;

        if (chosen == nullptr)
        {
            result.error = "no plugin " + id.subId + " in " + id.path;
            return result;
        }

        result.description = *chosen;
    }
    result.instance = formatManager.createPluginInstance (result.description, sampleRate, blockSize, result.error);

    // Some plugins (confirmed: Valhalla VintageVerb VST3) come back from
    // createPluginInstance() with their main bus 0 left disabled rather than
    // defaulting to enabled, so ProjectController::buildPluginAudioPorts sees
    // mainIn->isEnabled() == false and instance.getTotalNumOutputChannels()
    // == 0, and the node gets built with no Audio In/Out ports at all.
    //
    // Deliberately only touches bus 0 (in and out), not
    // AudioProcessor::enableAllBuses() (what JUCE's own reference host,
    // ThirdParty/JUCE/extras/AudioPluginHost/Source/Plugins/PluginGraph.cpp,
    // calls) - that would also force-enable every extra bus beyond 0 (e.g. a
    // sidechain input), which buildPluginAudioPorts and
    // ProjectController::setPluginBusEnabled deliberately leave at the
    // plugin's own declared default (off, typically) until the user opts in
    // via the UI toggle. Confirmed against PluginHostingTests.cpp's sidechain
    // fixture, which asserts exactly that "disabled by default" behaviour.
    if (result.instance != nullptr)
    {
        if (auto* mainIn = result.instance->getBus (true, 0); mainIn != nullptr && ! mainIn->isEnabled())
            mainIn->enable();

        if (auto* mainOut = result.instance->getBus (false, 0); mainOut != nullptr && ! mainOut->isEnabled())
            mainOut->enable();
    }

    return result;
}

std::vector<juce::PluginDescription> PluginHost::findAllTypes (const juce::String& path, const juce::String& formatName)
{
    std::vector<juce::PluginDescription> result;

    if (auto* format = findFormat (formatName))
    {
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile (found, PluginIdentifier::parse (path).path);
        for (auto* d : found)
            result.push_back (*d);
    }

    return result;
}

} // namespace loom
