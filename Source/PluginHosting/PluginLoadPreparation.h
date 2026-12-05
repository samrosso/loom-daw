#pragma once

#include "PluginScanner.h"
#include "SandboxedPluginNode.h"

#include <juce_core/juce_core.h>

#include <memory>
#include <optional>

namespace loom
{

/**
    Outcome of the slow, blocking half of a plugin load.
    Touches no graph or project state, so any thread works.
    ProjectController's finish calls consume it on the message thread.
*/
struct PreparedPluginLoad
{
    juce::String format;                               // From the path. Empty means unrecognized.
    juce::String error;                                 // Set only on failure.
    std::unique_ptr<SandboxedPluginNode> sandboxedNode; // Only for successful sandboxed loads.

    // In-process only: lets loadPlugin() skip rescanning.
    // Empty means scan in-process.
    std::optional<juce::PluginDescription> description;
};

// The multi-second child-process cost. Any thread.
// Background callers pass their own scanner.
PreparedPluginLoad prepareLoadPlugin (const juce::String& path, bool sandboxed,
                                       double sampleRate, int blockSize, PluginScanner& scanner);

} // namespace loom
