#pragma once

#include "BridgeModule.h"

namespace loom
{

// JUCE bug: a maximised borderless window covers the taskbar.
// Call right after maximising to snap to the work area.
// No-op off Windows or when not maximised.
void fixMaximizedWindowBoundsForTaskbar (juce::ResizableWindow& window);
/*  Custom window chrome. There is no OS title bar. */
class WindowBridge final : public BridgeModule
{
public:
    explicit WindowBridge (BridgeContext& context) : BridgeModule (context) {}
    ~WindowBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // The Toolbar is the title bar, so needs native calls.
    juce::var handleMinimizeWindow();

    // Toggles maximise and returns the new state.
    juce::var handleToggleMaximizeWindow();

    // Initial icon state: the window starts maximised.
    juce::var handleIsWindowMaximized() const;
    juce::var handleCloseWindow();

    // OS window-move loop, called on drag-region mousedown.
    // See the .cpp for why SC_MOVE.
    juce::var handleStartWindowDrag();

    // Wraps the cursor vertically for infinite value drags.
    // Returns true when warped. See ui/src/lib/drag/wrapDrag.ts.
    juce::var handleWrapCursorVertically();

    // getAppInfo: { version, copyright, sourceUrl, hasNotices }.
    // openAppLink: "source" | "releases" | "license" | "notices".
    juce::var handleGetAppInfo();
    juce::var handleOpenAppLink (const juce::Array<juce::var>& args);

    // The page has its first graph. Repeats are harmless.
    juce::var handleFrontendReady();

    // Catches maximise changes made outside the toggle.
    void pushWindowMaximizeChangedEventIfChanged();

    // One-shot resize guard, installed once the peer exists.
    void installMaximizedResizeGuardIfNeeded();

    // Starts true: the window launches maximised.
    bool lastKnownWindowMaximized = true;

    // Deferred install: no peer at construction time.
    bool maximizedResizeGuardInstalled = false;

    JUCE_DECLARE_NON_COPYABLE (WindowBridge)
};

} // namespace loom
