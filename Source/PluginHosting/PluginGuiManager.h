#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <unordered_map>

namespace loom
{

class PluginEditorWindow;

/**
    Owns every currently-open plugin editor window, keyed by NodeId — §5.2.

    showEditor()/hideEditor() reflect §5.2's "Edit button... reflects the
    plugin-gui-state event rather than local component state" requirement:
    every state transition (opened, hidden via the bridge, or closed by the
    user from the window's own titlebar) goes through the same
    StateChangedCallback, so the frontend always learns about the latter case
    too instead of only the ones it initiated itself.

    closeEditor()/closeAllEditors() are the safety net for a different
    problem: an AudioProcessorEditor holds a live reference to its
    AudioProcessor, so a window must never outlive the live node behind it.
    ProjectController calls these before removeNode() and before undo()/
    redo() (which rebuild the live graph from ProjectState::loadInto() and so
    can silently destroy the processor an open editor is pointing at) — see
    ProjectController.cpp.
*/
class PluginGuiManager
{
public:
    PluginGuiManager();
    ~PluginGuiManager();

    using StateChangedCallback = std::function<void (NodeId, bool visible)>;
    void setStateChangedCallback (StateChangedCallback cb) { onStateChanged = std::move (cb); }

    // False (no-op) if `processor` is null or has no editor. Reuses the
    // existing window (and its editor Component) if one is already open for
    // this id, rather than creating a second one.
    bool showEditor (NodeId id, juce::AudioProcessor* processor);

    // Hides without destroying — the node/processor stays alive either way
    // (§5.2: "the plugin keeps processing either way, same as Ableton's
    // device view"), and a later showEditor() just re-shows the same window.
    void hideEditor (NodeId id);

    // Actually destroys the window (and, via ~PluginEditorWindow, releases
    // the editor back to the processor) — see the class comment for why this
    // is a distinct operation from hideEditor().
    void closeEditor (NodeId id);
    void closeAllEditors();

    [[nodiscard]] bool isEditorOpen (NodeId id) const;

private:
    std::unordered_map<NodeId, std::unique_ptr<PluginEditorWindow>> openEditors;
    StateChangedCallback onStateChanged;

    void notify (NodeId id, bool visible);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginGuiManager)
};

} // namespace loom
