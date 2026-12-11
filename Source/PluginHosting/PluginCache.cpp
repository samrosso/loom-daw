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
    // Strings: ms since epoch overflows int32.
    constexpr const char* sizeAttribute = "size";
    constexpr const char* modTimeAttribute = "modTime";
    constexpr const char* failedTag = "FAILED";
    constexpr const char* pathAttribute = "path";
    constexpr const char* reasonAttribute = "reason";
    constexpr const char* timeoutsAttribute = "timeouts";
    constexpr const char* rejectedAttribute = "rejected";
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
        // Old caches may repeat plugins. Drop repeats.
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

std::vector<FailedPluginInfo> PluginCache::loadFailed() const
{
    std::vector<FailedPluginInfo> failed;

    if (! file.existsAsFile())
        return failed;

    auto xml = juce::parseXML (file);
    if (xml == nullptr)
        return failed;

    for (auto* child : xml->getChildWithTagNameIterator (failedTag))
    {
        FailedPluginInfo f;
        f.path = child->getStringAttribute (pathAttribute);
        f.format = child->getStringAttribute (formatAttribute);
        f.reason = child->getStringAttribute (reasonAttribute);
        f.fileSize = child->getStringAttribute (sizeAttribute).getLargeIntValue();
        f.modificationTimeMs = child->getStringAttribute (modTimeAttribute).getLargeIntValue();
        f.timeouts = juce::jmax (0, child->getIntAttribute (timeoutsAttribute));
        f.rejected = child->getBoolAttribute (rejectedAttribute);
        if (f.path.isNotEmpty())
            failed.push_back (f);
    }

    return failed;
}

void PluginCache::save (const std::vector<AvailablePluginInfo>& plugins,
                        const std::vector<FailedPluginInfo>& failed) const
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

    for (const auto& f : failed)
    {
        auto* child = root.createNewChildElement (failedTag);
        child->setAttribute (pathAttribute, f.path);
        child->setAttribute (formatAttribute, f.format);
        child->setAttribute (reasonAttribute, f.reason);
        child->setAttribute (sizeAttribute, juce::String (f.fileSize));
        child->setAttribute (modTimeAttribute, juce::String (f.modificationTimeMs));
        child->setAttribute (timeoutsAttribute, f.timeouts);
        child->setAttribute (rejectedAttribute, f.rejected);
    }

    file.getParentDirectory().createDirectory();
    root.writeTo (file);
}

} // namespace loom
