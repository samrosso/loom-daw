#include "WindowBridge.h"
#include "BridgeArgs.h"

// Custom window chrome (handleStartWindowDrag): the win32 "fake caption
// click" trick needs raw PostMessage/WM_NCLBUTTONDOWN, not anything JUCE
// wraps — see ClapPluginFormat.cpp for the existing precedent of reaching
// for the platform header directly rather than a JUCE abstraction that
// doesn't exist for this. NOMINMAX/WIN32_LEAN_AND_MEAN first, same reason
// any Windows.h include needs them in a codebase that already uses
// std::min/max and juce::var freely.
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <commctrl.h>   // SetWindowSubclass / DefSubclassProc — see the
                         // maximised-window resize guard near the window
                         // chrome section below. comctl32 is already linked
                         // (JUCE's juce_gui_basics.cpp #pragma comment(lib)).
#endif
namespace loom
{

using namespace bridge;

// See this function's declaration in WindowBridge.h for the JUCE bug this
// works around. juce::ResizableWindow::setFullScreen(true) on Windows
// delegates to HWNDComponentPeer::setFullScreen(), which calls
// ShowWindow(hwnd, SW_SHOWMAXIMIZED). Normally correct, but that peer's
// WM_NCCALCSIZE handler (only reached because this window has no native
// titlebar) then re-pads the maximised rect using the monitor's full
// bounds instead of its work-area bounds, undoing Windows' own
// taskbar-avoidance.
//
// Can't fix this with juce::Component::setBounds() afterward: that goes
// through ComponentPeer::updateBounds(), which always calls the Windows
// peer's setBounds(bounds, /*isNowFullScreen*/ false). The hardcoded
// `false` doesn't match the peer's still-true isFullScreen(), so the peer's
// setBounds() reads that mismatch as "user is restoring the window" and
// calls setFullScreen(false) (SW_SHOWNORMAL), silently un-maximising it.
// So this reaches for the same raw-HWND escape hatch handleStartWindowDrag()
// uses and repositions the window directly with SetWindowPos, below JUCE's
// bounds/fullscreen bookkeeping. isFullScreen() (and so the frontend's
// restore-icon state) is unaffected.
void fixMaximizedWindowBoundsForTaskbar (juce::ResizableWindow& window)
{
#if JUCE_WINDOWS
    if (! window.isFullScreen())
        return;

    auto* peer = window.getPeer();
    if (peer == nullptr)
        return;

    auto hwnd = static_cast<HWND> (peer->getNativeHandle());
    if (hwnd == nullptr)
        return;

    const auto monitor = MonitorFromWindow (hwnd, MONITOR_DEFAULTTONULL);
    if (monitor == nullptr)
        return;

    MONITORINFO info {};
    info.cbSize = sizeof (info);
    if (! GetMonitorInfo (monitor, &info))
        return;

    const auto& work = info.rcWork;
    SetWindowPos (hwnd, nullptr, work.left, work.top,
                  work.right - work.left, work.bottom - work.top,
                  SWP_NOZORDER | SWP_NOACTIVATE);
#else
    juce::ignoreUnused (window);
#endif
}

#if JUCE_WINDOWS
namespace
{
    // Custom window chrome: the maximised-window resize guard. Defined up
    // here (not next to the other window-chrome code lower down) so both
    // ~WindowBridge and installMaximizedResizeGuardIfNeeded() can name it.
    //
    // Any constant unique within this HWND's SetWindowSubclass chain. JUCE's
    // own peer owns the raw WndProc directly and never uses the subclass
    // API, so there is nothing here to collide with.
    constexpr UINT_PTR kMaximizedNoResizeSubclassId = 1;

    // Loom's MainWindow is borderless (Main.cpp: setUsingNativeTitleBar
    // (false)). For that case JUCE's peer emulates a resize border itself,
    // returning HTLEFT/HTRIGHT/HTTOP/HTBOTTOM/corner codes from WM_NCHITTEST
    // for any point near a window edge (juce_Windowing_windows.cpp's
    // peerWindowProc). Unlike the WM_NCCALCSIZE handler right beside it,
    // that hit-test has no isFullScreen() guard - so a maximised window
    // still exposes a live resize strip along every edge, and dragging one
    // makes Windows un-maximise and resize. Fold those size hit codes back
    // to HTCLIENT while the window is maximised; leave the restored window,
    // and every other message, exactly as JUCE returned it.
    LRESULT CALLBACK maximizedNoResizeSubclassProc (HWND hwnd, UINT message, WPARAM wParam,
                                                    LPARAM lParam, UINT_PTR, DWORD_PTR)
    {
        const auto result = DefSubclassProc (hwnd, message, wParam, lParam);

        if (message == WM_NCHITTEST
            && result >= HTSIZEFIRST && result <= HTSIZELAST
            && IsZoomed (hwnd))
            return HTCLIENT;

        return result;
    }
}
#endif
WindowBridge::~WindowBridge()
{
   #if JUCE_WINDOWS
    // Content component is destroyed before the window drops its peer, so the
    // HWND is still valid here. A WM_NCDESTROY would auto-remove the subclass
    // anyway, but do it explicitly rather than rely on teardown order.
    if (maximizedResizeGuardInstalled)
        if (auto* top = ctx.hostComponent.getTopLevelComponent())
            if (auto* peer = top->getPeer())
                if (auto hwnd = static_cast<HWND> (peer->getNativeHandle()))
                    RemoveWindowSubclass (hwnd, maximizedNoResizeSubclassProc, kMaximizedNoResizeSubclassId);
   #endif
}

void WindowBridge::tick (BridgeTick& tick)
{
    pushWindowMaximizeChangedEventIfChanged();
    tick.mark ("windowMaximize");

    installMaximizedResizeGuardIfNeeded();
    tick.mark ("installResizeGuard");
}

void WindowBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("minimizeWindow", this, &WindowBridge::handleMinimizeWindow);
    r.add ("toggleMaximizeWindow", this, &WindowBridge::handleToggleMaximizeWindow);
    r.add ("isWindowMaximized", this, &WindowBridge::handleIsWindowMaximized);
    r.add ("closeWindow", this, &WindowBridge::handleCloseWindow);
    r.add ("startWindowDrag", this, &WindowBridge::handleStartWindowDrag);
    r.add ("wrapCursorVertically", this, &WindowBridge::handleWrapCursorVertically);
    r.add ("getAppInfo", this, &WindowBridge::handleGetAppInfo);
    r.add ("openAppLink", this, &WindowBridge::handleOpenAppLink);
    r.add ("frontendReady", this, &WindowBridge::handleFrontendReady);
}

juce::var WindowBridge::handleFrontendReady()
{
    if (ctx.frontendReady)
        ctx.frontendReady();

    return juce::var (true);
}

namespace
{
    // Set per file by CMakeLists.txt. A fork changes LOOM_SOURCE_URL to its
    // own repository: the AGPL asks that users can reach the source of the
    // version they run.
   #ifndef LOOM_SOURCE_URL
    #define LOOM_SOURCE_URL ""
   #endif
   #ifndef LOOM_COPYRIGHT
    #define LOOM_COPYRIGHT ""
   #endif

    // The licence and notices files the installer and the portable zip put
    // next to Loom.exe. A development build has neither.
    juce::File besideExe (const char* name)
    {
        return juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile (name);
    }
}

juce::var WindowBridge::handleGetAppInfo()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("version", juce::String (JUCE_APPLICATION_VERSION_STRING));
    obj->setProperty ("copyright", juce::String (LOOM_COPYRIGHT));
    obj->setProperty ("sourceUrl", juce::String (LOOM_SOURCE_URL));
    obj->setProperty ("hasNotices", besideExe ("THIRD_PARTY_NOTICES.txt").existsAsFile());
    return juce::var (obj);
}

juce::var WindowBridge::handleOpenAppLink (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // A fixed set of targets, so the page can never open an arbitrary URL.
    const auto kind = args[0].toString();
    const juce::String sourceUrl (LOOM_SOURCE_URL);

    if (kind == "source" && sourceUrl.startsWith ("https://"))
        return juce::var (juce::URL (sourceUrl).launchInDefaultBrowser());
    if (kind == "releases" && sourceUrl.startsWith ("https://"))
        return juce::var (juce::URL (sourceUrl + "/releases").launchInDefaultBrowser());
    if (kind == "license")
        return juce::var (juce::URL ("https://www.gnu.org/licenses/agpl-3.0.html").launchInDefaultBrowser());
    if (kind == "notices")
    {
        const auto notices = besideExe ("THIRD_PARTY_NOTICES.txt");
        return juce::var (notices.existsAsFile() && notices.startAsProcess());
    }
    return juce::var (false);
}

juce::var WindowBridge::handleWrapCursorVertically()
{
   #if JUCE_WINDOWS
    POINT pos;
    if (! GetCursorPos (&pos))
        return juce::var (false);

    MONITORINFO info {};
    info.cbSize = sizeof (info);
    if (! GetMonitorInfo (MonitorFromPoint (pos, MONITOR_DEFAULTTONEAREST), &info))
        return juce::var (false);

    // Physical pixels: the process is per-monitor DPI aware, so cursor and
    // monitor rects share one space. The edge zone is wide enough to catch
    // the cursor before the OS clamps it. The warp keeps the overshoot and
    // lands just outside the opposite zone, so it never bounces back.
    constexpr LONG edge = 4;
    const auto& r = info.rcMonitor;
    const LONG span = (r.bottom - r.top) - 2 * edge;
    if (span <= 0)
        return juce::var (false);

    LONG y = pos.y;
    if (y < r.top + edge)
        y += span;
    else if (y >= r.bottom - edge)
        y -= span;
    else
        return juce::var (false);

    SetCursorPos (pos.x, y);
    return juce::var (true);
   #else
    return juce::var (false);
   #endif
}

juce::var WindowBridge::handleMinimizeWindow()
{
    if (auto* rw = dynamic_cast<juce::ResizableWindow*> (ctx.hostComponent.getTopLevelComponent()))
        rw->setMinimised (true);
    return juce::var (true);
}

juce::var WindowBridge::handleToggleMaximizeWindow()
{
    if (auto* rw = dynamic_cast<juce::ResizableWindow*> (ctx.hostComponent.getTopLevelComponent()))
    {
        rw->setFullScreen (! rw->isFullScreen());
        fixMaximizedWindowBoundsForTaskbar (*rw);
        lastKnownWindowMaximized = rw->isFullScreen();
        return juce::var (lastKnownWindowMaximized);
    }
    return juce::var (false);
}

juce::var WindowBridge::handleIsWindowMaximized() const
{
    if (auto* rw = dynamic_cast<juce::ResizableWindow*> (ctx.hostComponent.getTopLevelComponent()))
        return juce::var (rw->isFullScreen());
    return juce::var (false);
}

juce::var WindowBridge::handleCloseWindow()
{
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
    return juce::var (true);
}

juce::var WindowBridge::handleStartWindowDrag()
{
   #if JUCE_WINDOWS
    auto* rw = dynamic_cast<juce::ResizableWindow*> (ctx.hostComponent.getTopLevelComponent());
    if (auto* peer = ctx.hostComponent.getTopLevelComponent()->getPeer())
    {
        if (auto hwnd = static_cast<HWND> (peer->getNativeHandle()))
        {
            // WM_SYSCOMMAND/SC_MOVE (below) is a documented no-op while the
            // window is maximised (the app's default launch state, see
            // Main.cpp's setFullScreen(true)), because Windows only runs its
            // built-in "restore, then reposition so the clicked point stays
            // under the cursor" behaviour for a genuine WM_NCLBUTTONDOWN/
            // HTCAPTION caption click, a path this handler can't reach (see
            // the comment further down for why). So do that restore-and-
            // reposition step ourselves first when needed, then hand off to
            // the same SC_MOVE mechanism the already-windowed case uses.
            if (rw != nullptr && rw->isFullScreen())
            {
                POINT cursorPos;
                GetCursorPos (&cursorPos);

                RECT maximizedRect;
                GetWindowRect (hwnd, &maximizedRect);
                const auto maximizedWidth = maximizedRect.right - maximizedRect.left;
                const auto fracX = maximizedWidth > 0
                    ? (double) (cursorPos.x - maximizedRect.left) / (double) maximizedWidth
                    : 0.5;

                rw->setFullScreen (false);
                lastKnownWindowMaximized = false;

                RECT restoredRect;
                GetWindowRect (hwnd, &restoredRect);
                const auto restoredWidth = restoredRect.right - restoredRect.left;
                const auto restoredHeight = restoredRect.bottom - restoredRect.top;

                // 20px: half the Toolbar's h-10 (40px) header height
                // (ui/src/App.tsx), so the header lands back roughly under
                // the cursor, the way a real title bar's
                // restore-while-dragging keeps the caption under the mouse.
                const auto newLeft = (int) juce::jmax (0.0, cursorPos.x - fracX * restoredWidth);
                const auto newTop = juce::jmax (0L, cursorPos.y - 20L);
                SetWindowPos (hwnd, nullptr, newLeft, newTop, restoredWidth, restoredHeight,
                              SWP_NOZORDER | SWP_NOACTIVATE);
            }

            // Previously this posted WM_NCLBUTTONDOWN/HTCAPTION (the usual
            // "pretend the caption was clicked" trick), which relies on
            // JUCE's peer (juce_Windowing_windows.cpp's
            // HWNDComponentPeer::onNcLButtonDown/doMouseMove) deferring the
            // DefWindowProc hand-off until it sees a follow-up mouse move
            // classified as non-client (WM_NCMOUSEMOVE) at this window. That
            // classification comes from a live WM_NCHITTEST at the cursor's
            // current point, which Windows only sends to this top-level HWND
            // for points not already covered by a child window. WebView2 is
            // a real child HWND that fills 100% of the client area here, so
            // every point the user can put the cursor over hit-tests to the
            // WebView2 child instead, the deferred non-client move never
            // arrives, and DefWindowProc's real move loop never starts.
            // Confirmed by reproducing with a real OS-level SendInput drag
            // over an empty header point: the window's rect never changed by
            // even one pixel across a 150x100 drag.
            //
            // WM_SYSCOMMAND/SC_MOVE takes a different, unconditional path:
            // DefWindowProc's SC_MOVE handling doesn't wait for any prior
            // hit-test, and the low 0x0002 bit (undocumented but
            // long-standing, the same one every "drag a borderless window
            // from inside its own client area" implementation relies on)
            // tells it to track the mouse from its current position rather
            // than switching to keyboard-driven move mode. Once
            // DefWindowProc's loop is running it calls SetCapture() on this
            // HWND, and capture always wins over child-window hit testing, so
            // the WebView2 coverage that broke the old trick stops mattering
            // from here on. Aero Snap still works, same native loop either
            // way.
            //
            // PostMessage, not SendMessage, for reentrancy: this handler
            // already runs from inside WebView2's native-function-invoke
            // call stack on the message thread, and SendMessage would call
            // the WndProc synchronously from inside that in-progress call
            // rather than as a fresh dispatch off the message loop.
            ReleaseCapture();
            PostMessage (hwnd, WM_SYSCOMMAND, SC_MOVE | 0x0002, 0);
        }
    }
   #endif
    return juce::var (true);
}

void WindowBridge::pushWindowMaximizeChangedEventIfChanged()
{
    auto* rw = dynamic_cast<juce::ResizableWindow*> (ctx.hostComponent.getTopLevelComponent());
    if (rw == nullptr)
        return;

    const bool maximized = rw->isFullScreen();
    if (maximized == lastKnownWindowMaximized)
        return;

    // Reached here without going through handleToggleMaximizeWindow(), e.g.
    // Aero-snapping the draggable header to the screen's top edge, so the
    // taskbar-covering JUCE bug fix needs applying here too, not just in
    // that handler.
    if (maximized)
        fixMaximizedWindowBoundsForTaskbar (*rw);

    lastKnownWindowMaximized = maximized;
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("maximized", maximized);
    pushDiscreteEvent ("window-maximize-changed", juce::var (obj));   // already change-detected above
}

void WindowBridge::installMaximizedResizeGuardIfNeeded()
{
   #if JUCE_WINDOWS
    if (maximizedResizeGuardInstalled)
        return;

    auto* top = ctx.hostComponent.getTopLevelComponent();
    auto* peer = top != nullptr ? top->getPeer() : nullptr;
    auto hwnd = peer != nullptr ? static_cast<HWND> (peer->getNativeHandle()) : nullptr;
    if (hwnd == nullptr)
        return;   // peer not on desktop yet - try again next tick

    SetWindowSubclass (hwnd, maximizedNoResizeSubclassProc, kMaximizedNoResizeSubclassId, 0);
    maximizedResizeGuardInstalled = true;
   #endif
}

} // namespace loom
