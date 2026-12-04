#include "PluginVettingCache.h"
#include "PluginIdentifier.h"

namespace loom
{

namespace
{
    constexpr const char* rootTag = "LoomPluginVetting";
    constexpr const char* entryTag = "VETTED";
    constexpr const char* keyAttribute = "key";
    // Strings, not XmlElement's int overload: ms-since-epoch is past int32.
    // Same reason as PluginCache.cpp.
    constexpr const char* sizeAttribute = "size";
    constexpr const char* modTimeAttribute = "modTime";
}

PluginFileFingerprint fingerprintPluginFile (const juce::File& file)
{
    auto target = file;

    if (file.isDirectory())
    {
        const auto binary = file.getChildFile ("Contents").getChildFile ("x86_64-win").getChildFile (file.getFileName());
        if (binary.existsAsFile())
            target = binary;
    }

    return { target.getSize(), target.getLastModificationTime().toMilliseconds() };
}

PluginVettingCache::PluginVettingCache() : PluginVettingCache (defaultStoreFile()) {}

PluginVettingCache::PluginVettingCache (juce::File storeFile)
    : file (std::move (storeFile)),
      marker (file.getSiblingFile (file.getFileNameWithoutExtension() + ".session"))
{
    const juce::ScopedLock sl (lock);

    if (marker.exists())
    {
        // The last session never reached the destructor: it crashed or was
        // killed, possibly inside a plugin this store vouched for. See the
        // class comment's guard paragraph.
        discarded = true;
        file.deleteFile();
        juce::Logger::writeToLog ("PluginVettingCache: previous session did not exit cleanly, "
                                  "re-vetting every plugin this launch");
    }
    else
    {
        loadLocked();
    }

    file.getParentDirectory().createDirectory();
    marker.replaceWithText ("1");
}

PluginVettingCache::~PluginVettingCache()
{
    marker.deleteFile();
}

juce::File PluginVettingCache::defaultStoreFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom")
        .getChildFile ("PluginVetting.xml");
}

juce::String PluginVettingCache::keyFor (const juce::String& formatName, const juce::String& pluginPath)
{
    // Windows paths compare case-insensitively (PluginIdentifier::same), so
    // the path part is folded; the CLAP sub-id is kept as-is.
    const auto id = PluginIdentifier::parse (pluginPath);
    return formatName + "|" + PluginIdentifier::make (juce::File (id.path).getFullPathName().toLowerCase(), id.subId);
}

PluginFileFingerprint PluginVettingCache::fingerprintForIdentifier (const juce::String& pluginPath)
{
    return fingerprintPluginFile (juce::File (PluginIdentifier::parse (pluginPath).path));
}

std::optional<std::optional<juce::PluginDescription>>
    PluginVettingCache::lookup (const juce::String& formatName, const juce::String& pluginPath) const
{
    // Stat the file outside the lock; it's the slow part.
    const auto current = fingerprintForIdentifier (pluginPath);
    const auto key = keyFor (formatName, pluginPath);

    const juce::ScopedLock sl (lock);
    const auto it = entries.find (key);
    if (it == entries.end() || it->second.fingerprint != current)
        return std::nullopt;

    return it->second.description;
}

void PluginVettingCache::recordPass (const juce::String& formatName, const juce::String& pluginPath,
                                     const std::optional<juce::PluginDescription>& description)
{
    const auto current = fingerprintForIdentifier (pluginPath);
    const auto key = keyFor (formatName, pluginPath);

    const juce::ScopedLock sl (lock);
    entries[key] = { current, description };
    saveLocked();
}

void PluginVettingCache::forget (const juce::String& formatName, const juce::String& pluginPath)
{
    const auto key = keyFor (formatName, pluginPath);

    const juce::ScopedLock sl (lock);
    if (entries.erase (key) > 0)
        saveLocked();
}

void PluginVettingCache::loadLocked()
{
    entries.clear();

    if (! file.existsAsFile())
        return;

    const auto xml = juce::parseXML (file);
    if (xml == nullptr || ! xml->hasTagName (rootTag))
        return;

    for (auto* child : xml->getChildWithTagNameIterator (entryTag))
    {
        Entry entry;
        entry.fingerprint = { child->getStringAttribute (sizeAttribute).getLargeIntValue(),
                              child->getStringAttribute (modTimeAttribute).getLargeIntValue() };

        if (auto* descXml = child->getChildByName ("PLUGIN"))
        {
            juce::PluginDescription parsed;
            if (parsed.loadFromXml (*descXml))
                entry.description = parsed;
        }

        entries[child->getStringAttribute (keyAttribute)] = std::move (entry);
    }
}

void PluginVettingCache::saveLocked() const
{
    juce::XmlElement root (rootTag);

    for (const auto& [key, entry] : entries)
    {
        auto* child = root.createNewChildElement (entryTag);
        child->setAttribute (keyAttribute, key);
        child->setAttribute (sizeAttribute, juce::String (entry.fingerprint.size));
        child->setAttribute (modTimeAttribute, juce::String (entry.fingerprint.modTimeMs));

        if (entry.description)
            if (auto descXml = entry.description->createXml())
                child->addChildElement (descXml.release());
    }

    file.getParentDirectory().createDirectory();
    root.writeTo (file);
}

} // namespace loom
