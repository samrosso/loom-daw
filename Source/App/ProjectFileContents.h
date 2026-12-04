#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <optional>
#include <vector>

namespace loom
{

// One node of a .loomproj on disk, what the Files tab shows when a project
// unfolds. `id` is that file's own id, only meaningful alongside its path,
// and what ProjectController::importNodesFromProject takes back. `kind` is
// the bridge string (graphwire::nodeKindName). `name` is the user's label,
// empty for a node never renamed: its default label is a frontend concern
// (Palette.tsx's LABELS). `pluginName` is set on a loaded plugin node only.
// parentGroupId is invalidNodeId at the project root.
struct ProjectContentItem
{
    NodeId id = invalidNodeId;
    NodeId parentGroupId = invalidNodeId;
    juce::String kind;
    juce::String name;
    juce::String pluginName;
};

// Reads the nodes of `file` without touching the open project. GroupInput
// and GroupOutput are left out: both only exist as a part of their Group,
// never as something to pick. Safe off the message thread, and meant to run
// there: a project holding plugin state can be megabytes of XML. nullopt for
// a file that is missing or isn't a Loom project. Unordered.
[[nodiscard]] std::optional<std::vector<ProjectContentItem>> readProjectContents (const juce::File& file);

} // namespace loom
