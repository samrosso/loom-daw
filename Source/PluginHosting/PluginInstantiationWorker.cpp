#include "PluginInstantiationWorker.h"

#include <juce_events/juce_events.h>

namespace loom
{

PluginInstantiationWorker::PluginInstantiationWorker() : juce::Thread ("Loom Plugin Load") {}

PluginInstantiationWorker::~PluginInstantiationWorker()
{
    // Longer than a load's own 10 s timeout.
    stopThread (12000);
}

void PluginInstantiationWorker::beginLoad (juce::String pathIn, bool sandboxedIn, double sampleRateIn, int blockSizeIn,
                                            CompletionCallback onCompleteIn)
{
    {
        const juce::ScopedLock lock (queueLock);
        queue.push_back ({ std::move (pathIn), sandboxedIn, sampleRateIn, blockSizeIn, std::move (onCompleteIn) });
    }

    startThread();   // no-op while running
    notify();
}

void PluginInstantiationWorker::run()
{
    while (! threadShouldExit())
    {
        Request request;
        {
            const juce::ScopedLock lock (queueLock);
            if (! queue.empty())
            {
                request = std::move (queue.front());
                queue.pop_front();
            }
        }

        if (request.onComplete == nullptr)
        {
            wait (-1);
            continue;
        }

        auto prepared = prepareLoadPlugin (request.path, request.sandboxed, request.sampleRate, request.blockSize, scanner);

        // Shutting down: drop the result.
        if (threadShouldExit())
            return;

        juce::MessageManager::callAsync ([cb = request.onComplete, prepared = std::move (prepared)]() mutable
        {
            cb (std::move (prepared));
        });
    }
}

} // namespace loom
