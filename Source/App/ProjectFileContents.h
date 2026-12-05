#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <optional>
#include <vector>

namespace loom
{

// One node of a .loomproj, for the Files tab.
// `id` is that file's own, used by import.
// `name` is empty if never renamed.
// parentGroupId is invalidNodeId at root.
struct ProjectContentItem
{
    NodeId id = invalidNodeId;
    NodeId parentGroupId = invalidNodeId;
    juce::String kind;
    juce::String name;
    juce::String pluginName;
};

// Reads `file`'s nodes without opening it, unordered.
// Skips group I/O. Safe off the message thread.
// Run it there: files can be megabytes.
[[nodiscard]] std::optional<std::vector<ProjectContentItem>> readProjectContents (const juce::File& file);

} // namespace loom
