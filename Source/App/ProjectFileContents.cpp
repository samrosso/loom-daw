#include "ProjectFileContents.h"

#include "GraphStateSerialization.h"
#include "../Persistence/ProjectState.h"

namespace loom
{

std::optional<std::vector<ProjectContentItem>> readProjectContents (const juce::File& file)
{
    // Through fromXmlString() for the same reason importNodesFromProject()
    // does: what is listed must be what an import of it will actually get.
    ProjectState project;
    if (! file.existsAsFile() || ! project.fromXmlString (file.loadFileAsString()))
        return std::nullopt;

    std::vector<ProjectContentItem> items;

    for (const auto child : project.getTree())
    {
        if (! child.hasType ("Node"))
            continue;

        const auto desc = ProjectState::nodeDescriptorFromValueTree (child);
        if (desc.kind == NodeKind::GroupInput || desc.kind == NodeKind::GroupOutput)
            continue;

        items.push_back ({ desc.id, desc.parentGroupId, graphwire::nodeKindName (desc.kind), desc.name.trim(),
                           desc.pluginName });
    }

    return items;
}

} // namespace loom
