#include "PluginCache.h"
#include "PluginIdentifier.h"

#include <algorithm>

namespace loom
{

namespace
{
    constexpr const char* pluginTag = "PLUGIN";
    constexpr const char* identifierAttribute = "identifier";
    constexpr const char* nameAttribute = "name";
    constexpr const char* vendorAttribute = "vendor";
    constexpr const char* formatAttribute = "format";
    // Stored as strings, not XmlElement::setAttribute's int overload: a
    // modification time in milliseconds-since-epoch is already well past
    // int32 range, so this always goes through juce::String round-tripped
    // via getLargeIntValue() rather than risking silent truncation.
    constexpr const char* sizeAttribute = "size";
    constexpr const char* modTimeAttribute = "modTime";
}

PluginCache::PluginCache() : file (defaultCacheFile()) {}

PluginCache::PluginCache (juce::File customCacheFile) : file (std::move (customCacheFile)) {}

juce::File PluginCache::defaultCacheFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom")
        .getChildFile ("PluginCache.xml");
}

std::vector<AvailablePluginInfo> PluginCache::load() const
{
    std::vector<AvailablePluginInfo> plugins;

    if (! file.existsAsFile())
        return plugins;

    auto xml = juce::parseXML (file);
    if (xml == nullptr)
        return plugins;

    for (auto* child : xml->getChildWithTagNameIterator (pluginTag))
    {
        // A cache written before duplicates were filtered may repeat a
        // plugin. Drop repeats so the picker never seeds with them.
        const auto identifier = child->getStringAttribute (identifierAttribute);
        if (std::any_of (plugins.begin(), plugins.end(), [&] (const AvailablePluginInfo& p)
                         { return PluginIdentifier::same (p.identifier, identifier); }))
            continue;

        plugins.push_back ({ identifier,
                              child->getStringAttribute (nameAttribute),
                              child->getStringAttribute (vendorAttribute),
                              child->getStringAttribute (formatAttribute),
                              child->getStringAttribute (sizeAttribute).getLargeIntValue(),
                              child->getStringAttribute (modTimeAttribute).getLargeIntValue() });
    }

    return plugins;
}

void PluginCache::save (const std::vector<AvailablePluginInfo>& plugins) const
{
    juce::XmlElement root ("LoomPluginCache");

    for (const auto& plugin : plugins)
    {
        auto* child = root.createNewChildElement (pluginTag);
        child->setAttribute (identifierAttribute, plugin.identifier);
        child->setAttribute (nameAttribute, plugin.name);
        child->setAttribute (vendorAttribute, plugin.vendor);
        child->setAttribute (formatAttribute, plugin.format);
        child->setAttribute (sizeAttribute, juce::String (plugin.fileSize));
        child->setAttribute (modTimeAttribute, juce::String (plugin.modificationTimeMs));
    }

    file.getParentDirectory().createDirectory();
    root.writeTo (file);
}

} // namespace loom
