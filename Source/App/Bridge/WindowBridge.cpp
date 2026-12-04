#include "WindowBridge.h"
#include "BridgeArgs.h"

// Window drag needs raw win32 calls JUCE doesn't wrap.
// NOMINMAX first, because of std::min and std::max.
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <commctrl.h>   // SetWindowSubclass / DefSubclassProc. See the
                         // maximised-window resize guard under window chrome.
                         // comctl32 is already linked via JUCE's
                         // juce_gui_basics.cpp `#pragma comment(lib)`.
#endif
namespace loom
{

using namespace bridge;

// JUCE pads a maximised borderless window to full monitor.
// setBounds() would silently un-maximise it.
// So move the HWND directly with SetWindowPos.
// isFullScreen() stays unaffected.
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
    // Maximised-window resize guard.
    // Any id unique within this HWND's subclass chain.
    constexpr UINT_PTR kMaximizedNoResizeSubclassId = 1;

    // JUCE emulates resize borders even when maximised.
    // Dragging one would un-maximise the window.
    // Fold those hit codes back to HTCLIENT then.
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
    // The HWND is still valid. Remove the subclass explicitly.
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
    // A fork must set LOOM_SOURCE_URL to its own repo.
    // The AGPL requires reachable source.
   #ifndef LOOM_SOURCE_URL
    #define LOOM_SOURCE_URL ""
   #endif
   #ifndef LOOM_COPYRIGHT
    #define LOOM_COPYRIGHT ""
   #endif

    // Licence files sit beside Loom.exe, except in dev builds.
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

    // Fixed targets: the page can't open arbitrary URLs.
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

    // Physical pixels. The edge zone beats OS clamping.
    // Land outside the opposite zone, so no bouncing back.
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
            // SC_MOVE does nothing while maximised, the launch state.
            // So restore and reposition first, then SC_MOVE.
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

                // Half the toolbar height, keeping the header under cursor.
                const auto newLeft = (int) juce::jmax (0.0, cursorPos.x - fracX * restoredWidth);
                const auto newTop = juce::jmax (0L, cursorPos.y - 20L);
                SetWindowPos (hwnd, nullptr, newLeft, newTop, restoredWidth, restoredHeight,
                              SWP_NOZORDER | SWP_NOACTIVATE);
            }

            // The WM_NCLBUTTONDOWN caption trick fails here.
            // The WebView2 child covers the whole client area.
            // So no non-client move ever arrives.
            //
            // SC_MOVE with the 0x0002 bit tracks the mouse.
            // Its capture beats child hit testing. Aero Snap works.
            //
            // PostMessage, not SendMessage: we are inside a WebView2 call.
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

    // Aero Snap maximises without the toggle handler.
    // So the taskbar fix applies here too.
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
        return;   // Peer not on desktop yet: retry next tick.

    SetWindowSubclass (hwnd, maximizedNoResizeSubclassProc, kMaximizedNoResizeSubclassId, 0);
    maximizedResizeGuardInstalled = true;
   #endif
}

} // namespace loom
