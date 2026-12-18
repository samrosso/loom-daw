#include "PluginHost.h"

namespace loom
{

PluginHost::PluginHost()
{
    juce::addDefaultFormatsToManager (formatManager);
    formatManager.addFormat (std::make_unique<ClapPluginFormat>());

    // Fails if JUCE_PLUGINHOST_VST3=1 is missing from CMakeLists.txt.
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

juce::StringArray PluginHost::standardPluginFolders (const juce::String& formatName)
{
    juce::StringArray formats;
    for (const auto* format : { "VST3", "CLAP" })
        if (formatName.isEmpty() || formatName == format)
            formats.add (format);

    juce::Array<juce::File> candidates;

    const auto addUnder = [&] (const juce::String& envVar, const juce::String& relative)
    {
        const auto base = juce::SystemStats::getEnvironmentVariable (envVar, {});
        if (base.isNotEmpty() && juce::File::isAbsolutePath (base))
            for (const auto& format : formats)
                candidates.add (juce::File (base).getChildFile (relative).getChildFile (format));
    };

    addUnder ("COMMONPROGRAMFILES", {});
    addUnder ("LOCALAPPDATA", "Programs/Common");

    if (formats.contains ("CLAP"))
        for (auto entry : juce::StringArray::fromTokens (juce::SystemStats::getEnvironmentVariable ("CLAP_PATH", {}),
                                                         ";", {}))
            if (entry = entry.trim(); entry.isNotEmpty() && juce::File::isAbsolutePath (entry))
                candidates.add (juce::File (entry));

    juce::Array<juce::File> unique;
    for (const auto& folder : candidates)
        if (folder.isDirectory() && ! unique.contains (folder))
            unique.add (folder);

    juce::StringArray result;
    for (const auto& folder : unique)
        result.add (folder.getFullPathName());
    return result;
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

    // Compare as files: the child may spell paths differently.
    // A bare path also accepts the first plugin.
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

    // Some plugins leave bus 0 disabled, yielding no ports.
    // Seen with Valhalla VintageVerb VST3.
    // Only bus 0: sidechains stay off until the user opts in.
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
