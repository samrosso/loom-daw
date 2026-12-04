#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <unordered_map>

namespace loom
{

class PluginEditorWindow;

/**
    Owns open plugin editor windows, keyed by NodeId.

    Every transition reports through StateChangedCallback.
    That includes closing from the titlebar.

    Editors reference their processor and must not outlive it.
    So close them before removeNode(), undo() and redo().
*/
class PluginGuiManager
{
public:
    PluginGuiManager();
    ~PluginGuiManager();

    using StateChangedCallback = std::function<void (NodeId, bool visible)>;
    void setStateChangedCallback (StateChangedCallback cb) { onStateChanged = std::move (cb); }

    // False if there is no processor or editor.
    // Reuses an existing window.
    bool showEditor (NodeId id, juce::AudioProcessor* processor);

    // Hides without destroying. The plugin keeps processing.
    void hideEditor (NodeId id);

    // Destroys the window and releases the editor.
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
