#pragma once

#include "BridgeModule.h"

namespace loom
{

// Windows-only workaround for a real JUCE bug: juce_Windowing_windows.cpp's
// WM_NCCALCSIZE handler for a borderless/no-native-titlebar window uses the
// monitor's full rect, not its work-area rect, when un-padding a maximised
// window's proposed bounds. That overrides Windows' own taskbar-avoidance
// and leaves the maximised window covering the taskbar. Loom's MainWindow
// is exactly this borderless case (setUsingNativeTitleBar(false)), so both
// the launch-time setFullScreen(true) (Main.cpp) and the toolbar's maximise
// toggle (WindowBridge::handleToggleMaximizeWindow) call this right after,
// to snap the window back onto the real work area. A no-op off Windows, and
// on Windows if `window` isn't currently maximised.
void fixMaximizedWindowBoundsForTaskbar (juce::ResizableWindow& window);
/*  Custom window chrome. The window has no OS title bar (Main.cpp's
    MainWindow: setUsingNativeTitleBar(false) + setTitleBarHeight(0)), so
    ui/src/App.tsx's Toolbar is the only one and needs native calls for
    minimise, maximise, close and drag. Also keeps the frontend's maximise
    icon in sync and guards a maximised window against edge resizing. */
class WindowBridge final : public BridgeModule
{
public:
    explicit WindowBridge (BridgeContext& context) : BridgeModule (context) {}
    ~WindowBridge() override;

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // The window has no OS/native title bar at all (Main.cpp's MainWindow:
    // setUsingNativeTitleBar(false) + setTitleBarHeight(0)) — ui/src/App.tsx's
    // Toolbar is the only title bar, so it needs a native escape hatch for the
    // three things a title bar normally gets from the OS for free.
    juce::var handleMinimizeWindow();

    // Flips ResizableWindow::isFullScreen() (the same flag MainWindow starts
    // true, "maximised", with) and returns the new state so the frontend's
    // minimise/restore icon can update without a second round trip.
    juce::var handleToggleMaximizeWindow();

    // Bootstrap query for the frontend's initial icon state on mount — the
    // window already starts maximised, so this can't just be assumed false.
    juce::var handleIsWindowMaximized() const;
    juce::var handleCloseWindow();

    // Windows-only: hands off to the OS's own native window-move loop via
    // ReleaseCapture + WM_SYSCOMMAND/SC_MOVE — see .cpp for why the more
    // common WM_NCLBUTTONDOWN/HTCAPTION trick doesn't work here (WebView2
    // covers 100% of the client area). Called on mousedown in the
    // frontend's drag region, since a borderless window has no real caption
    // for the OS to hit-test against on its own.
    juce::var handleStartWindowDrag();

    // Infinite value drags (knobs and the like): when the cursor is within a
    // few pixels of the top or bottom edge of its monitor, warps it to the
    // opposite edge, so a drag never stalls against the screen border.
    // Returns true when it warped. The frontend detects the resulting jump
    // in pointer coordinates itself (ui/src/lib/drag/wrapDrag.ts).
    juce::var handleWrapCursorVertically();

    // Help > About. getAppInfo: { version, copyright, sourceUrl, hasNotices }.
    // hasNotices: THIRD_PARTY_NOTICES.txt sits next to Loom.exe, as the
    // installer and the portable zip put it. openAppLink(args[0] = "source"
    // | "releases" | "license" | "notices") opens the repository, its
    // releases page, the AGPL text, or the notices file. Returns a bool.
    juce::var handleGetAppInfo();
    juce::var handleOpenAppLink (const juce::Array<juce::var>& args);

    // Startup: the page has its first graph. Repeats after F5 are harmless.
    juce::var handleFrontendReady();

    // Diffed at the existing 30Hz timerCallback cadence (same "push only on
    // change" shape as syncPluginParams/syncPluginCrashState) so the
    // frontend's icon stays correct even when maximise state changes outside
    // a toggleMaximizeWindow() call — e.g. Aero-snapping the custom drag
    // region to the screen's top edge, which the win32 caption-drag trick
    // above makes possible for free.
    void pushWindowMaximizeChangedEventIfChanged();

    // Windows-only: installs a WM_NCHITTEST subclass on the top-level HWND
    // that folds JUCE's emulated edge-resize hit codes back to HTCLIENT
    // while the window is maximised, so a maximised borderless window can't
    // be edge-dragged into a resize. One-shot, guarded by
    // maximizedResizeGuardInstalled; called from timerCallback once the peer
    // exists. See the subclass proc's own comment in the .cpp for why JUCE
    // leaves this gap.
    void installMaximizedResizeGuardIfNeeded();

    // Custom window chrome: last value pushWindowMaximizeChangedEventIfChanged
    // sent, so it only emits on an actual change. Starts true — MainWindow
    // launches maximised (Main.cpp's setFullScreen(true)).
    bool lastKnownWindowMaximized = true;

    // Custom window chrome: whether installMaximizedResizeGuardIfNeeded() has
    // already installed its WM_NCHITTEST subclass. One-shot — the peer isn't
    // alive yet when this component is constructed, so the install is
    // deferred to the first timerCallback that finds a native handle.
    bool maximizedResizeGuardInstalled = false;

    JUCE_DECLARE_NON_COPYABLE (WindowBridge)
};

} // namespace loom
