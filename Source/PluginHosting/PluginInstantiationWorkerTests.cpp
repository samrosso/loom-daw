#include "PluginInstantiationWorker.h"

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    // Same fixtures PluginHostingTests.cpp/PluginSandboxTests.cpp already use.
    juce::String goodVst3PluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }
    juce::String crashingVst3PluginPath() { return LOOM_CRASH_TEST_PLUGIN_VST3_PATH; }
    juce::String goodClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // Same "pump the message loop until an async result lands" discipline
    // PluginDirectoryScannerTests.cpp/PluginSandboxTests.cpp already
    // established — --run-tests never starts a real message loop, so
    // MessageManager::callAsync (what PluginInstantiationWorker::run() uses
    // to deliver its result) needs someone to pump it manually.
    bool waitUntil (const std::function<bool()>& predicate, int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<uint32_t> (timeoutMs);
        while (juce::Time::getMillisecondCounter() < deadline)
        {
            if (predicate())
                return true;
            juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
        }
        return predicate();
    }
}

/**
    prepareLoadPlugin() (PluginLoadPreparation.h) and PluginInstantiationWorker
    (PluginInstantiationWorker.h) — the background-thread-safe split behind
    PluginBridge's async instantiatePlugin bridge call, which used to run
    this same isolated-scan/sandbox-launch work synchronously on the message
    thread and freeze the WebView for however long it took. See
    ProjectController::finishInstantiatePlugin for the message-thread half
    that consumes what these two produce.
*/
class PluginInstantiationWorkerTests final : public juce::UnitTest
{
public:
    PluginInstantiationWorkerTests() : juce::UnitTest ("PluginInstantiationWorker", "Loom") {}

    void runTest() override
    {
        beginTest ("prepareLoadPlugin's isolated scan rejects a crashing in-process plugin, and this process "
                   "survives");
        runInProcessCrashingPluginTest();

        beginTest ("prepareLoadPlugin launches a real sandbox worker for a well-behaved sandboxed plugin");
        runSandboxedGoodPluginTest();

        beginTest ("PluginInstantiationWorker::beginLoad runs the load on a background thread and delivers the "
                   "result via a message-thread callback");
        runBackgroundLoadDeliversOnMessageThreadTest();
    }

private:
    void runInProcessCrashingPluginTest()
    {
        PluginScanner scanner;
        const auto prepared = prepareLoadPlugin (crashingVst3PluginPath(), false, testSampleRate, testBlockSize, scanner);

        expect (prepared.error.isNotEmpty(), "a crashing plugin's isolated scan must be rejected, not crash this "
                                              "process");

        // The point of this whole test: still running, in the same process,
        // with the rest of the suite still to come.
        logMessage ("prepareLoadPlugin survived a crashing plugin - isolation held");
    }

    void runSandboxedGoodPluginTest()
    {
        PluginScanner scanner;
        auto prepared = prepareLoadPlugin (goodClapPluginPath(), true, testSampleRate, testBlockSize, scanner);

        expect (prepared.error.isEmpty(), "a well-behaved sandboxed plugin should launch and load cleanly: " + prepared.error);
        expect (prepared.sandboxedNode != nullptr, "success must hand back a live SandboxedPluginNode");
    }

    void runBackgroundLoadDeliversOnMessageThreadTest()
    {
        PluginInstantiationWorker worker;

        bool completed = false;
        bool ranOnMessageThread = false;
        juce::String deliveredFormat;
        juce::String deliveredError;

        worker.beginLoad (goodVst3PluginPath(), false, testSampleRate, testBlockSize,
            [&] (PreparedPluginLoad prepared)
        {
            ranOnMessageThread = juce::MessageManager::getInstance()->isThisTheMessageThread();
            deliveredFormat = prepared.format;
            deliveredError = prepared.error;
            completed = true;
        });

        const bool finished = waitUntil ([&] { return completed; }, 30000);
        expect (finished, "the background load should complete well within 30s");
        if (! finished)
            return;

        expect (ranOnMessageThread, "beginLoad's callback must always fire on the message thread");
        expectEquals (deliveredFormat, juce::String ("VST3"));
        expect (deliveredError.isEmpty(), "a well-behaved plugin should load cleanly: " + deliveredError);
    }
};

static PluginInstantiationWorkerTests pluginInstantiationWorkerTests;

} // namespace loom
