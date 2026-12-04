#pragma once

#include "PluginLoadPreparation.h"

#include <juce_core/juce_core.h>

#include <functional>

namespace loom
{

/**
    Runs prepareLoadPlugin() (PluginScanner::scanIsolated's child-process
    wait, or SandboxedPluginNode::create's worker-process launch+handshake —
    the multi-second cost) on its own background juce::Thread instead of the
    message thread, so instantiating a plugin no longer freezes the WebView
    for however long that child process takes. One request in flight at a
    time: a second beginLoad() cancels/waits for whatever the first one was
    doing, same "serialize, don't parallelize isolated child-process work"
    precedent PluginDirectoryScanner already set for folder sweeps.

    `onComplete` always fires on the message thread (juce::MessageManager::
    callAsync), never from the background thread itself — see notifyComplete()
    — so the callback is free to touch GraphModel/ProjectController without
    its own locking, matching PluginDirectoryScanner::notifyProgress's own
    precedent.
*/
class PluginInstantiationWorker : private juce::Thread
{
public:
    PluginInstantiationWorker();
    ~PluginInstantiationWorker() override;

    using CompletionCallback = std::function<void (PreparedPluginLoad)>;

    // Cancels and waits for any load already in flight (safe to call
    // immediately again afterward), then starts a fresh one.
    void beginLoad (juce::String path, bool sandboxed, double sampleRate, int blockSize,
                     CompletionCallback onComplete);

    // See PluginScanner::setPersistentVetting. Its own lock makes this safe
    // even with a load in flight.
    void setPersistentVetting (std::shared_ptr<PluginVettingCache> cache) { scanner.setPersistentVetting (std::move (cache)); }

private:
    void run() override;

    // Request fields below are only ever touched from the message thread
    // (beginLoad()) or read back on this thread once started — never both at
    // once, since beginLoad() always stopThread()s any prior run first,
    // same "only ever touched from this thread once started" invariant
    // PluginDirectoryScanner::startScan documents for its own fields.
    juce::String path;
    bool sandboxed = false;
    double sampleRate = 0.0;
    int blockSize = 0;
    CompletionCallback onComplete;

    PluginScanner scanner;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginInstantiationWorker)
};

} // namespace loom
