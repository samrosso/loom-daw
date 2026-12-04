#include "WebView2Runtime.h"

#if JUCE_WINDOWS
 // No WIN32_LEAN_AND_MEAN: WebView2.h needs the COM headers it strips.
 #define NOMINMAX
 #include <windows.h>
 #include <shellapi.h>
 #include <WebView2.h>
 #pragma comment (lib, "shell32.lib")
 #pragma comment (lib, "ole32.lib")
#endif

namespace loom::webview2
{

#if JUCE_WINDOWS

namespace
{
    // Microsoft's permanent link to the Evergreen bootstrapper (~2 MB). It
    // fetches the right runtime for the machine's architecture itself.
    constexpr auto bootstrapperUrl = "https://go.microsoft.com/fwlink/p/?LinkId=2124703";
    constexpr auto manualDownloadUrl = "https://developer.microsoft.com/microsoft-edge/webview2/";

    int showBox (const juce::String& message, UINT flags)
    {
        return MessageBoxW (nullptr, message.toWideCharPointer(), L"Loom", flags | MB_SETFOREGROUND | MB_TOPMOST);
    }

    juce::File downloadBootstrapper()
    {
        const auto target = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getChildFile ("MicrosoftEdgeWebview2Setup.exe");

        int statusCode = 0;
        const auto stream = juce::URL (bootstrapperUrl).createInputStream (
            juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                .withConnectionTimeoutMs (20000)
                .withNumRedirectsToFollow (10)
                .withStatusCode (&statusCode));

        if (stream == nullptr || statusCode != 200)
        {
            juce::Logger::writeToLog ("WebView2: bootstrapper download failed, HTTP " + juce::String (statusCode));
            return {};
        }

        target.deleteFile();

        {
            juce::FileOutputStream out (target);

            if (! out.openedOk() || out.writeFromInputStream (*stream, -1) <= 0)
            {
                juce::Logger::writeToLog ("WebView2: could not write " + target.getFullPathName());
                return {};
            }
        }

        return target;
    }

    // ShellExecuteEx rather than CreateProcess: the bootstrapper may ask for
    // elevation, and only the shell path raises the UAC prompt for it.
    bool runAndWait (const juce::File& exe)
    {
        const auto path = exe.getFullPathName();

        SHELLEXECUTEINFOW info {};
        info.cbSize = sizeof (info);
        info.fMask  = SEE_MASK_NOCLOSEPROCESS;
        info.lpVerb = L"open";
        info.lpFile = path.toWideCharPointer();
        info.nShow  = SW_SHOWNORMAL;

        if (! ShellExecuteExW (&info) || info.hProcess == nullptr)
        {
            juce::Logger::writeToLog ("WebView2: could not launch the bootstrapper, error "
                                      + juce::String ((int) GetLastError()));
            return false;
        }

        WaitForSingleObject (info.hProcess, INFINITE);

        DWORD exitCode = 1;
        GetExitCodeProcess (info.hProcess, &exitCode);
        CloseHandle (info.hProcess);

        juce::Logger::writeToLog ("WebView2: bootstrapper exited with " + juce::String ((int) exitCode));
        return true;
    }
}

juce::String installedRuntimeVersion()
{
    LPWSTR version = nullptr;
    const auto hr = GetAvailableCoreWebView2BrowserVersionString (nullptr, &version);

    juce::String result;

    if (SUCCEEDED (hr) && version != nullptr)
        result = juce::String (version);

    if (version != nullptr)
        CoTaskMemFree (version);

    return result;
}

bool ensureRuntimeAvailable()
{
    if (const auto version = installedRuntimeVersion(); version.isNotEmpty())
    {
        juce::Logger::writeToLog ("WebView2 runtime " + version);
        return true;
    }

    juce::Logger::writeToLog ("WebView2: runtime not installed");

    const auto answer = showBox ("Loom needs the Microsoft Edge WebView2 Runtime to draw its interface, "
                                 "and it isn't installed on this computer.\n\n"
                                 "Download and install it now? This takes a minute and needs an "
                                 "internet connection.",
                                 MB_YESNO | MB_ICONINFORMATION);

    if (answer != IDYES)
        return false;

    const auto bootstrapper = downloadBootstrapper();

    if (bootstrapper.existsAsFile())
        runAndWait (bootstrapper);

    bootstrapper.deleteFile();

    if (const auto version = installedRuntimeVersion(); version.isNotEmpty())
    {
        juce::Logger::writeToLog ("WebView2: installed runtime " + version);
        return true;
    }

    showBox (juce::String ("The WebView2 Runtime still isn't available, so Loom can't start.\n\n"
                           "Install the \"Evergreen Bootstrapper\" from\n")
                 + manualDownloadUrl + "\nthen launch Loom again.",
             MB_OK | MB_ICONERROR);
    return false;
}

#else

juce::String installedRuntimeVersion() { return "n/a"; }
bool ensureRuntimeAvailable()          { return true; }

#endif

} // namespace loom::webview2
