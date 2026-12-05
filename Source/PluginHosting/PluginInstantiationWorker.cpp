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
    // Stop first: the thread reads the fields mutated below.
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

    // Superseded or shutting down: drop the result.
    if (threadShouldExit())
        return;

    juce::MessageManager::callAsync ([cb = onComplete, prepared = std::move (prepared)]() mutable
    {
        cb (std::move (prepared));
    });
}

} // namespace loom
