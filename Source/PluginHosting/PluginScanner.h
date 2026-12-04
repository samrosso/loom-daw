#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginVettingCache.h"

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace loom
{

/**
    Out-of-process plugin scanning safety net — §2.1/§8 M6.

    Identifying and instantiating an unknown plugin binary is exactly when a
    badly-behaved plugin is most likely to crash, and that shouldn't be able
    to take the whole app down before a project is even open. Same approach
    JUCE's own AudioPluginHost example app uses: re-exec this same
    executable with `--scan-plugin <path> <format>` (see Main.cpp), and let
    the child process do the actual scan/instantiate. If the plugin crashes,
    only that child dies — this object just observes a non-zero/abnormal
    exit code and reports the plugin unusable.

    DESIGN NOTE: scanIsolated() can hand back the PluginDescription the child
    found (`outDescription`). It used not to, and the in-process
    PluginHost::loadPlugin() repeated findAllTypesForFile() on the message
    thread instead: measured 70-330 ms of a 100-730 ms UI freeze per plugin
    load (a VST3 without moduleinfo.json loads its DLL and walks its factory
    there). Running that in-process scan on a background thread instead is
    not safe: JUCE's VST3 RefCountedDllHandle registry is an unlocked static
    set the message thread also touches. So the child writes the description
    as XML to a temp file the parent names (`--scan-plugin <path> <format>
    <descFile>`, see Main.cpp's runScanPlugin()). A file, not stdout: the
    parent only reads a captured pipe after the child exits, so a plugin
    that prints more than a pipe buffer during load would stall the child
    until the timeout and get marked unusable.

    DESIGN NOTE (perf): scanIsolated() keeps a per-instance session memo of
    every (format, path) it has already passed once. A project with N
    in-process plugin instances used to pay one ~0.8s isolated child scan
    per instance on every project open / undo / redo / duplicate — the same
    binary, re-vetted from scratch each time. Once a path has passed in this
    session it is trusted for the rest of it. Trade-off: a plugin binary
    swapped on disk mid-session won't be re-scanned until the app restarts —
    acceptable (the file is the same file), and no worse than the fact that
    an already-loaded instance of it is still live in the graph anyway. A
    FAILED scan is never memoized (it stays retryable). The memo is
    per-instance, not static, so nothing leaks between unrelated scanners
    (tests included). Across launches, an optional PluginVettingCache (see
    setPersistentVetting) carries passes over, keyed on the file's size and
    mtime, so reopening a project after a restart doesn't re-vet either.

    DESIGN NOTE: scanIsolated() blocks the calling thread for up to
    `timeoutMs` (waitForProcessToFinish()). Called from ProjectController::
    loadPlugin(), which already runs on the message thread inside a
    FileChooser completion callback — same "blocks the message thread, never
    the audio thread" precedent §5.1 already established for the in-process
    scan/instantiate call this wraps. Worth revisiting if scan latency ever
    becomes a real UX problem; not needed for M6's scope.
*/
class PluginScanner
{
public:
    // `formatName` ("VST3" or "CLAP") is forwarded verbatim as --scan-plugin's
    // third argument — see Main.cpp's runScanPlugin(), which uses it to pick
    // the right PluginHost::loadPlugin() call in the child process. M6 always
    // passed a hardcoded "VST3" here (the only format that existed yet); M7
    // is what makes this parameter real.
    //
    // False (with `errorMessage` set) if the child process exited with a
    // non-zero code, crashed, or didn't finish within `timeoutMs` (killed
    // and treated as unusable — a hung scan is exactly the kind of
    // badly-behaved plugin this exists to guard against).
    //
    // On success, `outDescription` (if given) receives the plugin type the
    // child found, also on a session-memo hit. Left reset if the child
    // reported none; the caller then falls back to its own in-process scan.
    [[nodiscard]] bool scanIsolated (const juce::String& pluginPath, const juce::String& formatName,
                                     juce::String& errorMessage, int timeoutMs = 10000,
                                     std::optional<juce::PluginDescription>* outDescription = nullptr);

    // For background folder scanning (§8, M10 polish) — a folder-discovered
    // file is exactly as unvetted as a user-picked one, so this reuses the
    // same isolated child-process gate as scanIsolated() rather than ever
    // calling AudioPluginFormat::findAllTypesForFile() in this process.
    // Same pass/fail contract as scanIsolated(), plus `outName`/`outVendor`
    // captured from the child's stdout on success (see Main.cpp's
    // runScanPlugin(), which already prints the plugin's name on its PASS
    // line for logging purposes — this just also captures it, and adds the
    // vendor, rather than inventing a second IPC channel).
    //
    // A file can export several plugins (a multi-plugin .clap): one entry
    // per plugin, each with the identifier that loads it (PluginIdentifier.h).
    struct DescribedPlugin
    {
        juce::String identifier, name, vendor;
    };

    [[nodiscard]] bool scanIsolatedAndDescribe (const juce::String& pluginPath, const juce::String& formatName,
                                                std::vector<DescribedPlugin>& outPlugins,
                                                juce::String& errorMessage, int timeoutMs = 10000);

    // Lets scanIsolated() trust passes from earlier launches and record new
    // ones (see PluginVettingCache). Null (the default, and what tests get)
    // keeps the session-only memo. Shared, since several scanners (project
    // reload, background instantiation) vet the same files.
    void setPersistentVetting (std::shared_ptr<PluginVettingCache> cache)
    {
        const juce::ScopedLock lock (vettedLock);
        persistentVetting = std::move (cache);
    }

private:
    static juce::String currentExecutablePath();

    // (format, path) keys this instance has already passed once this
    // session, with the description the child reported — see the perf
    // DESIGN NOTE above. Guarded because scanIsolated() runs both on the
    // message thread (ProjectController::loadPlugin) and on
    // PluginInstantiationWorker's background thread.
    juce::CriticalSection vettedLock;
    std::map<juce::String, std::optional<juce::PluginDescription>> vettedThisSession;
    std::shared_ptr<PluginVettingCache> persistentVetting;
};

} // namespace loom
