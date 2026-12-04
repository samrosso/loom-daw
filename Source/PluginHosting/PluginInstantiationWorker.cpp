#include "PluginInstantiationWorker.h"

#include <juce_events/juce_events.h>

namespace loom
{

PluginInstantiationWorker::PluginInstantiationWorker() : juce::Thread ("Loom Plugin Load") {}

PluginInstantiationWorker::~PluginInstantiationWorker()
{
    // Same generous-timeout precedent as PluginDirectoryScanner's own
    // destructor: a load can be blocked inside PluginScanner::scanIsolated's
    // own timeout (10s default) or SandboxedPluginNode::create's worker
    // handshake when shutdown happens to land mid-load.
    stopThread (12000);
}

void PluginInstantiationWorker::beginLoad (juce::String pathIn, bool sandboxedIn, double sampleRateIn, int blockSizeIn,
                                            CompletionCallback onCompleteIn)
{
    // Cancel and wait for any load already in flight before mutating the
    // request fields out from under it — mirrors PluginDirectoryScanner::
    // startScan's own precedent.
    stopThread (12000);

    path = std::move (pathIn);
    sandboxed = sandboxedIn;
    sampleRate = sampleRateIn;
    blockSize = blockSizeIn;
    onComplete = std::move (onCompleteIn);

    startThread();
}

void PluginInstantiationWorker::run()
{
    auto prepared = prepareLoadPlugin (path, sandboxed, sampleRate, blockSize, scanner);

    // A stopThread() from a *new* beginLoad() (or shutdown) mid-run means
    // nobody wants this result any more, and `onComplete`/the request fields
    // may already be about to be overwritten — drop it rather than racing.
    if (threadShouldExit())
        return;

    juce::MessageManager::callAsync ([cb = onComplete, prepared = std::move (prepared)]() mutable
    {
        cb (std::move (prepared));
    });
}

} // namespace loom
