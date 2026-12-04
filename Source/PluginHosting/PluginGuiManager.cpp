#include "PluginGuiManager.h"
#include "PluginEditorWindow.h"

namespace loom
{

PluginGuiManager::PluginGuiManager() = default;
PluginGuiManager::~PluginGuiManager() = default;

void PluginGuiManager::notify (NodeId id, bool visible)
{
    if (onStateChanged)
        onStateChanged (id, visible);
}

bool PluginGuiManager::showEditor (NodeId id, juce::AudioProcessor* processor)
{
    if (const auto it = openEditors.find (id); it != openEditors.end())
    {
        it->second->showOnScreen();
        notify (id, true);
        return true;
    }

    if (processor == nullptr || ! processor->hasEditor())
        return false;

    auto* editor = processor->createEditorAndMakeActive();
    if (editor == nullptr)
        return false;

    openEditors[id] = std::make_unique<PluginEditorWindow> (editor, [this, id] { notify (id, false); });
    notify (id, true);
    return true;
}

void PluginGuiManager::hideEditor (NodeId id)
{
    const auto it = openEditors.find (id);
    if (it == openEditors.end())
        return;

    it->second->setVisible (false);
    notify (id, false);
}

void PluginGuiManager::closeEditor (NodeId id) { openEditors.erase (id); }
void PluginGuiManager::closeAllEditors() { openEditors.clear(); }

bool PluginGuiManager::isEditorOpen (NodeId id) const
{
    const auto it = openEditors.find (id);
    return it != openEditors.end() && it->second->isVisible();
}

} // namespace loom
