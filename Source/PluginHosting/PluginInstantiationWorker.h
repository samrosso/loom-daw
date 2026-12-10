#pragma once

#include "PluginLoadPreparation.h"

#include <juce_core/juce_core.h>

#include <deque>
#include <functional>

namespace loom
{

/**
    Runs prepareLoadPlugin() on a background thread.
    Keeps the WebView responsive. One load at a time.

    onComplete always fires on the message thread.
*/
class PluginInstantiationWorker : private juce::Thread
{
public:
    PluginInstantiationWorker();
    ~PluginInstantiationWorker() override;

    using CompletionCallback = std::function<void (PreparedPluginLoad)>;

    // Never blocks. Queued loads run in order.
    void beginLoad (juce::String path, bool sandboxed, double sampleRate, int blockSize,
                     CompletionCallback onComplete);

    // Safe during a load, thanks to its own lock.
    void setPersistentVetting (std::shared_ptr<PluginVettingCache> cache) { scanner.setPersistentVetting (std::move (cache)); }

private:
    void run() override;

    struct Request
    {
        juce::String path;
        bool sandboxed = false;
        double sampleRate = 0.0;
        int blockSize = 0;
        CompletionCallback onComplete;
    };

    juce::CriticalSection queueLock;
    std::deque<Request> queue;   // guarded by queueLock

    PluginScanner scanner;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginInstantiationWorker)
};

} // namespace loom
