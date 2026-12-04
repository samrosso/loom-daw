#pragma once

#include "PluginScanner.h"
#include "SandboxedPluginNode.h"

#include <juce_core/juce_core.h>

#include <memory>
#include <optional>

namespace loom
{

/**
    The outcome of the slow, blocking half of loading a plugin — an isolated
    child-process scan (PluginScanner::scanIsolated) for an in-process load,
    or a sandboxed worker-process launch+handshake (SandboxedPluginNode::
    create) for a sandboxed one — produced by prepareLoadPlugin() below
    before any graph/project state is touched.

    Deliberately touches nothing but PluginScanner/SandboxedPluginNode,
    neither of which knows GraphModel or ProjectState exist, so building one
    is safe from any thread — see PluginInstantiationWorker, which runs
    prepareLoadPlugin() on a background thread precisely so this multi-
    second cost stops blocking MainComponent's WebView while a plugin loads.
    ProjectController::finishLoadPluginInto()/finishInstantiatePlugin()
    consume the result; both are message-thread-only (they touch
    graphModel/projectState).
*/
struct PreparedPluginLoad
{
    juce::String format;                               // resolved from the path; empty means unrecognized
    juce::String error;                                 // set on failure, empty on success
    std::unique_ptr<SandboxedPluginNode> sandboxedNode; // non-null only for a successful sandboxed load

    // In-process load only: the plugin type the isolated scan found, so
    // PluginHost::loadPlugin() can skip its own findAllTypesForFile() on
    // the message thread. Empty means "scan in-process as before".
    std::optional<juce::PluginDescription> description;
};

// Runs PluginScanner::scanIsolated (in-process case) or SandboxedPluginNode::
// create (sandboxed case) — the multi-second child-process cost. Safe to
// call from any thread: touches no graph/project state, only `scanner`
// (caller-owned, so a background caller can use its own instance rather
// than sharing one with the message thread — same "one PluginScanner per
// concurrent user" precedent PluginDirectoryScanner already set).
PreparedPluginLoad prepareLoadPlugin (const juce::String& path, bool sandboxed,
                                       double sampleRate, int blockSize, PluginScanner& scanner);

} // namespace loom
