#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

/**
    The string Loom stores for a plugin everywhere.
    Normally the file path.

    DESIGN NOTE: multi-plugin .clap files use "<path>|<clap id>".
    Windows paths can't contain a pipe.
    Ids, not indexes, survive vendor reordering.
    A bare path means the first plugin, keeping old saves.
*/
struct PluginIdentifier
{
    static constexpr juce::juce_wchar separator = '|';

    juce::String path;
    juce::String subId;   // empty: the file's first plugin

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

    // Same file, compared as files, and same sub-plugin.
    static bool same (const juce::String& a, const juce::String& b)
    {
        const auto pa = parse (a), pb = parse (b);
        return pa.subId == pb.subId && juce::File (pa.path) == juce::File (pb.path);
    }
};

} // namespace loom
