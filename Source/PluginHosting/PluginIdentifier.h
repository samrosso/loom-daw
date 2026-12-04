#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

/**
    A plugin identifier is the string Loom stores for a plugin everywhere:
    NodeDescriptor::pluginIdentifier, the picker catalogue, project files,
    preset folder keys. It is normally the plugin's file path.

    DESIGN NOTE: one .clap file can export several plugins. Those get
    "<path>|<clap plugin id>", e.g. "C:\Plugins\Bundle.clap|com.vendor.synth".
    The pipe can never appear in a Windows path, so splitting is unambiguous.
    The CLAP id string, not the factory index, is used so a vendor reordering
    plugins in an update doesn't swap them in saved projects. A file that
    exports only one plugin keeps its bare path, and a bare path always means
    the file's first plugin, so every identifier saved before this existed
    still loads the same plugin.
*/
struct PluginIdentifier
{
    static constexpr juce::juce_wchar separator = '|';

    juce::String path;
    juce::String subId;   // empty: the file's first (or only) plugin

    static PluginIdentifier parse (const juce::String& identifier)
    {
        const int split = identifier.lastIndexOfChar (separator);
        if (split < 0)
            return { identifier, {} };
        return { identifier.substring (0, split), identifier.substring (split + 1) };
    }

    static juce::String make (const juce::String& path, const juce::String& subId)
    {
        return subId.isEmpty() ? path : path + juce::String::charToString (separator) + subId;
    }

    // Same plugin: same file (compared as files, so separators and case
    // don't matter) and the same sub-plugin.
    static bool same (const juce::String& a, const juce::String& b)
    {
        const auto pa = parse (a), pb = parse (b);
        return pa.subId == pb.subId && juce::File (pa.path) == juce::File (pb.path);
    }
};

} // namespace loom
