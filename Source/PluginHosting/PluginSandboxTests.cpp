#include "PluginHost.h"
#include "SandboxedPluginNode.h"
#include "../App/ProjectController.h"
#include "../Nodes/ParameterizedNode.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

namespace loom
{
namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    // The CLAP fixture. The process boundary is under test.
    juce::String testPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // Crash detection arrives asynchronously via the message loop.
    // --run-tests starts none, so pump it here.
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

    void fillWithOnes (juce::AudioBuffer<float>& buffer)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                buffer.setSample (ch, i, 1.0f);
    }

    // The child may take a few blocks, so retry.
    // Attempts stay bounded.
    float renderUntilGainApplied (juce::AudioProcessor& processor, float expectedGain, int maxAttempts = 25)
    {
        juce::AudioBuffer<float> buffer (2, 128);
        juce::MidiBuffer midi;
        float sample = 0.0f;

        for (int attempt = 0; attempt < maxAttempts; ++attempt)
        {
            fillWithOnes (buffer);
            processor.processBlock (buffer, midi);
            sample = buffer.getSample (0, 0);

            if (std::abs (sample - expectedGain) < 1.0e-2f)
                break;

            juce::Thread::sleep (10);
        }

        return sample;
    }
}

/**
    Out-of-process plugin tests.
    Real child process, real IPC and a real abort().
*/
class PluginSandboxTests final : public juce::UnitTest
{
public:
    PluginSandboxTests() : juce::UnitTest ("PluginSandbox", "Loom") {}

    void runTest() override
    {
        beginTest ("loadPluginSandboxed loads the real CLAP fixture out-of-process with correct ports/params");
        runLoadTest();

        beginTest ("a parameter change reaches the sandboxed plugin's DSP through the real IPC round trip");
        runParamAndAudioTest();

        beginTest ("simulateCrash kills only the sandboxed child - the rest of the graph keeps playing");
        runCrashIsolationTest();

        beginTest ("restartPlugin reloads a crashed node with its prior parameter state");
        runRestartTest();

        beginTest ("frame buffering: getLatencySamples() includes frameSize, and audio comes back delayed by exactly one frame");
        runFrameBufferingLatencyTest();

        beginTest ("the attach message carries the sample rate to the worker");
        {
            const auto attach = sandbox::decodeAttachSharedMemory (
                sandbox::encodeAttachSharedMemory ("region", 1, 256, 2, 48000.0, 0b101u));
            expectEquals (attach.sampleRate, 48000.0);
            expectEquals ((int) attach.enabledInputBuses, 0b101);
        }

        beginTest ("the load result carries every input bus");
        {
            sandbox::PluginShape shape;
            shape.inputBuses = { { "Main", 2, true }, { "Sidechain", 1, false } };
            const auto decoded = sandbox::decodeLoadResult (sandbox::encodeLoadResult (true, {}, "P", "V", {}, shape));
            expectEquals ((int) decoded.shape.inputBuses.size(), 2);
            if (decoded.shape.inputBuses.size() == 2)
            {
                expectEquals (decoded.shape.inputBuses[1].name, juce::String ("Sidechain"));
                expectEquals (decoded.shape.inputBuses[1].channels, 1);
                expect (decoded.shape.inputBuses[0].enabled && ! decoded.shape.inputBuses[1].enabled);
            }
            expectEquals (decoded.shape.numOutputChannels, 2);
        }

        beginTest ("a sandboxed plugin's sidechain bus toggles, and survives a restart");
        runSidechainBusTest();

        beginTest ("a second prepareToPlay (device change) re-attaches and keeps processing");
        runReprepareTest();

        beginTest ("state round-trips before the shared-memory attach, and a crashed node still saves its last state");
        runStateWithoutAttachTest();

        beginTest ("a state change inside the sandboxed plugin marks the project unsaved");
        runStateChangeMarksDirtyTest();
    }

private:
    // The VST3 fixture: stereo main plus a disabled stereo sidechain.
    void runSidechainBusTest()
    {
        ProjectController controller;
        const auto plugin = controller.loadPluginSandboxed (LOOM_TEST_PLUGIN_VST3_PATH, testSampleRate, testBlockSize, {});
        expect (plugin.id != invalidNodeId, "loadPluginSandboxed should succeed: " + plugin.error);
        if (plugin.id == invalidNodeId)
            return;

        const auto& buses = plugin.descriptor.pluginInputBuses;
        expectEquals ((int) buses.size(), 1, "the Sidechain bus is offered as a toggle");
        if (buses.size() != 1)
            return;
        expectEquals (buses[0].name, juce::String ("Sidechain"));
        expect (! buses[0].enabled);

        expect (controller.setPluginBusEnabled (plugin.id, 1, true));

        const auto* desc = controller.getGraphModel().getNodeDescriptor (plugin.id);
        expect (desc != nullptr && std::any_of (desc->ports.begin(), desc->ports.end(), [] (const PortDescriptor& p)
                                                { return p.name == "Sidechain" && p.direction == PortDirection::In
                                                         && p.channels == 2; }),
                "an enabled sidechain gets its own input port");

        auto* processor = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (processor != nullptr && processor->getTotalNumInputChannels() == 4);
        if (processor == nullptr)
            return;

        // The attach fails unless the child enabled it too.
        expectWithinAbsoluteError (renderUntilGainApplied (*processor, 0.5f), 0.5f, 1.0e-2f,
                                   "the node attaches with the sidechain on in the child");

        controller.simulatePluginCrash (plugin.id);
        expect (waitUntil ([&] { return controller.hasPluginCrashed (plugin.id); }, 8000));
        expect (controller.restartPlugin (plugin.id, testSampleRate, testBlockSize));

        auto* restarted = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (restarted != nullptr && restarted->getTotalNumInputChannels() == 4,
                "restartPlugin keeps the sidechain enabled");
        if (restarted == nullptr)
            return;

        restarted->prepareToPlay (testSampleRate, testBlockSize);
        expectWithinAbsoluteError (renderUntilGainApplied (*restarted, 0.5f), 0.5f, 1.0e-2f);
        restarted->releaseResources();
    }

    void runStateChangeMarksDirtyTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        auto* node = dynamic_cast<SandboxedPluginNode*> (controller.getGraphModel().getLiveProcessor (result.id));
        expect (node != nullptr);
        if (node == nullptr)
            return;

        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory)
                              .getNonexistentChildFile ("LoomSandboxDirty", ".loomproj");
        expect (controller.saveProjectToFile (file));
        expect (! controller.isDirty(), "a fresh save is clean");

        juce::MemoryBlock state;
        node->getStateInformation (state);
        node->setStateInformation (state.getData(), (int) state.getSize());
        waitUntil ([] { return false; }, 400);
        expect (! controller.isDirty(), "restoring state is not an edit");

        node->simulateStateChange();
        expect (waitUntil ([&] { return controller.isDirty(); }, 3000),
                "the child's state change reaches the dirty flag");

        file.deleteFile();
    }

    void runLoadTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, { 10.0f, 20.0f });

        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        const auto* desc = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (desc != nullptr);
        if (desc == nullptr)
            return;

        expect (desc->kind == NodeKind::PluginInstance);
        expect (desc->sandboxed, "the descriptor should record that this node is sandboxed");
        expectEquals (desc->pluginName, juce::String ("LoomClapTestPlugin"));
        expect (desc->pluginFormat == NodeDescriptor::Format::CLAP, "the real underlying format should still be reported");
        expectEquals (desc->params.size(), (size_t) 1);
        if (! desc->params.empty())
            expectEquals (desc->params[0].name, juce::String ("Level"));

        expect (controller.getGraphModel().getLiveProcessor (result.id) != nullptr,
               "a live SandboxedPluginNode should be wired into the graph");
        expect (! controller.hasPluginCrashed (result.id), "a freshly loaded node should not be reported crashed");
    }

    void runParamAndAudioTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        expect (! result.descriptor.params.empty());
        if (result.descriptor.params.empty())
            return;

        const auto paramId = result.descriptor.params[0].id;
        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        // Nothing auto-prepares nodes offline.
        // This also performs the shared-memory attach.
        processor->prepareToPlay (testSampleRate, testBlockSize);

        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.25f);

        const auto sample = renderUntilGainApplied (*processor, 0.25f);
        expectWithinAbsoluteError (sample, 0.25f, 1.0e-2f,
                                   "the sandboxed plugin's DSP should apply the 0.25 gain, not its 0.5 default");

        processor->releaseResources();
    }

    void runCrashIsolationTest()
    {
        ProjectController controller;

        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto plugin = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (plugin.id != invalidNodeId, "loadPluginSandboxed should succeed: " + plugin.error);
        if (plugin.id == invalidNodeId)
            return;

        auto* gainProcessor = controller.getGraphModel().getLiveProcessor (gain);
        auto* pluginProcessor = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (gainProcessor != nullptr && pluginProcessor != nullptr);
        if (gainProcessor == nullptr || pluginProcessor == nullptr)
            return;

        gainProcessor->prepareToPlay (testSampleRate, testBlockSize);
        pluginProcessor->prepareToPlay (testSampleRate, testBlockSize);

        controller.simulatePluginCrash (plugin.id);

        const bool crashed = waitUntil ([&] { return controller.hasPluginCrashed (plugin.id); }, 8000);
        expect (crashed, "hasPluginCrashed should become true once the killed child's connection is confirmed lost");

        // The crashed node outputs silence rather than stale/garbage audio.
        juce::AudioBuffer<float> pluginBuffer (2, 128);
        fillWithOnes (pluginBuffer);
        juce::MidiBuffer midi;
        pluginProcessor->processBlock (pluginBuffer, midi);
        expectWithinAbsoluteError (pluginBuffer.getSample (0, 0), 0.0f, 1.0e-6f,
                                   "a crashed node should output silence, not garbage");

        // The rest of the graph keeps playing.
        dynamic_cast<ParameterizedNode*> (gainProcessor)->setParamValue (1, juce::Decibels::gainToDecibels (0.5f));
        juce::AudioBuffer<float> gainBuffer (2, 128);

        // Gain ramps over 20 ms, so let it settle.
        for (int block = 0; block < 10; ++block)
        {
            fillWithOnes (gainBuffer);
            gainProcessor->processBlock (gainBuffer, midi);
        }
        expectWithinAbsoluteError (gainBuffer.getSample (0, 0), 0.5f, 1.0e-3f,
                                   "an unrelated node must keep processing normally after the sandboxed node's child crashed");
    }

    void runRestartTest()
    {
        ProjectController controller;
        const auto plugin = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (plugin.id != invalidNodeId, "loadPluginSandboxed should succeed: " + plugin.error);
        if (plugin.id == invalidNodeId)
            return;

        expect (! plugin.descriptor.params.empty());
        if (plugin.descriptor.params.empty())
            return;

        const auto paramId = plugin.descriptor.params[0].id;
        auto* processor = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);
        // Non-default, to prove it survives the restart.
        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.75f);

        controller.simulatePluginCrash (plugin.id);
        const bool crashed = waitUntil ([&] { return controller.hasPluginCrashed (plugin.id); }, 8000);
        expect (crashed, "the node should be reported crashed before attempting restart");
        if (! crashed)
            return;

        const bool restarted = controller.restartPlugin (plugin.id, testSampleRate, testBlockSize);
        expect (restarted, "restartPlugin should succeed against a freshly-crashed node");
        if (! restarted)
            return;

        expect (! controller.hasPluginCrashed (plugin.id), "a successfully restarted node should no longer report crashed");

        auto* restartedProcessor = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (restartedProcessor != nullptr, "the node should still have a live processor after restart");
        if (restartedProcessor == nullptr)
            return;

        // The replacement needs preparing too, which attaches it.
        restartedProcessor->prepareToPlay (testSampleRate, testBlockSize);

        // restartPlugin() must reapply the pre-crash value.
        expectWithinAbsoluteError (
            restartedProcessor->getParameters().getUnchecked (static_cast<int> (paramId))->getValue(), 0.75f, 1.0e-3f,
            "the restarted node's parameter should read 0.75, not the plugin's 0.5 default");

        // DSP proof, not just the cache.
        const auto sample = renderUntilGainApplied (*restartedProcessor, 0.75f);
        expectWithinAbsoluteError (sample, 0.75f, 1.0e-2f,
                                   "the restarted node's DSP should apply the restored 0.75 gain");
    }

    // Sub-blocks accumulate into one frame per IPC round trip.
    // Output lags input by exactly one frame.
    void runFrameBufferingLatencyTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);

        // Fixture reports 256 latency. Add one frame.
        const int frameSize = juce::jmax (testBlockSize, 64);
        expectEquals (processor->getLatencySamples(), 256 + frameSize,
                      "the node must add exactly one device-buffer frame of latency on top of the plugin's own");

        juce::MidiBuffer midi;
        auto drive = [&] (float inputValue, int subBlock, int totalSamples, std::vector<float>& outFirstChannel)
        {
            for (int done = 0; done < totalSamples; done += subBlock)
            {
                const int n = juce::jmin (subBlock, totalSamples - done);
                juce::AudioBuffer<float> b (2, n);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < n; ++i)
                        b.setSample (ch, i, inputValue);
                processor->processBlock (b, midi);
                for (int i = 0; i < n; ++i)
                    outFirstChannel.push_back (b.getSample (0, i));

                // Give the child time. Not a realtime test.
                juce::Thread::sleep (1);
            }
        };

        // Warm up 20 frames until steady at 0.5.
        // Ends exactly on a frame boundary.
        std::vector<float> warm;
        drive (1.0f, 128, frameSize * 20, warm);
        expectWithinAbsoluteError (warm.back(), 0.5f, 2.0e-2f,
                                   "after warm-up the sandboxed plugin's steady output should be its 0.5 gain");
        if (std::abs (warm.back() - 0.5f) > 2.0e-2f)
            return;

        // Step input at a boundary. Find output crossing 0.75.
        std::vector<float> probe;
        drive (2.0f, 128, frameSize * 4, probe);

        int crossedAt = -1;
        for (int i = 0; i < (int) probe.size(); ++i)
            if (probe[(size_t) i] > 0.75f) { crossedAt = i; break; }

        expect (crossedAt >= frameSize && crossedAt < 2 * frameSize,
                "the input change must surface one frame later - not immediately, and not more than one frame late");

        processor->releaseResources();
    }

    // Renders 128-sample sub-blocks, feeding midiAt per frame.
    // Collects channel 0 and MIDI at global positions.
    struct Rendered
    {
        std::vector<float> audio;
        std::vector<std::pair<int, juce::MidiMessage>> midi;
    };

    static Rendered drive (juce::AudioProcessor& processor, int frameSize, int frames,
                           const std::function<void (int frame, juce::MidiBuffer&)>& midiAt)
    {
        Rendered out;
        constexpr int subBlock = 128;

        for (int frame = 0; frame < frames; ++frame)
        {
            juce::MidiBuffer frameMidi;
            if (midiAt != nullptr)
                midiAt (frame, frameMidi);

            for (int done = 0; done < frameSize; done += subBlock)
            {
                juce::AudioBuffer<float> b (2, subBlock);
                b.clear();
                juce::MidiBuffer midi;
                for (const auto meta : frameMidi)
                    if (meta.samplePosition >= done && meta.samplePosition < done + subBlock)
                        midi.addEvent (meta.getMessage(), meta.samplePosition - done);

                processor.processBlock (b, midi);

                const int base = frame * frameSize + done;
                for (int i = 0; i < subBlock; ++i)
                    out.audio.push_back (b.getSample (0, i));
                for (const auto meta : midi)
                    out.midi.emplace_back (base + meta.samplePosition, meta.getMessage());

                juce::Thread::sleep (1);   // let the child's pump keep up
            }
        }

        return out;
    }

    // A device change re-prepares while both map the old file.
    // So re-attach must not depend on replacing it.
    void runReprepareTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId || result.descriptor.params.empty())
            return;

        const auto paramId = result.descriptor.params[0].id;
        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);
        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.25f);
        expectWithinAbsoluteError (renderUntilGainApplied (*processor, 0.25f), 0.25f, 1.0e-2f,
                                   "the first attach should process");

        processor->releaseResources();
        processor->prepareToPlay (testSampleRate, 256);

        expectEquals (processor->getLatencySamples(), 256 + 256,
                      "the re-attach should report the plugin's latency plus the new 256-sample frame");
        expectWithinAbsoluteError (renderUntilGainApplied (*processor, 0.25f, 50), 0.25f, 1.0e-2f,
                                   "after a re-prepare the node should still process, with its parameter kept");

        processor->releaseResources();
    }

    // Projects can load before the graph is prepared.
    // State calls must work without an attach.
    void runStateWithoutAttachTest()
    {
        ProjectController controller;
        const auto source = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        const auto target = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (source.id != invalidNodeId && target.id != invalidNodeId, "both loads should succeed");
        if (source.id == invalidNodeId || target.id == invalidNodeId || source.descriptor.params.empty())
            return;

        const auto paramIndex = static_cast<int> (source.descriptor.params[0].id);
        auto* sourceProcessor = controller.getGraphModel().getLiveProcessor (source.id);
        auto* targetProcessor = controller.getGraphModel().getLiveProcessor (target.id);
        expect (sourceProcessor != nullptr && targetProcessor != nullptr);
        if (sourceProcessor == nullptr || targetProcessor == nullptr)
            return;

        // Neither node is prepared, so neither is attached.
        sourceProcessor->getParameters().getUnchecked (paramIndex)->setValueNotifyingHost (0.25f);
        targetProcessor->setStateInformation (nullptr, 0);   // empty: must be a harmless no-op

        // Attach once so the change reaches the child.
        sourceProcessor->prepareToPlay (testSampleRate, testBlockSize);
        expectWithinAbsoluteError (renderUntilGainApplied (*sourceProcessor, 0.25f), 0.25f, 1.0e-2f);

        juce::MemoryBlock saved;
        sourceProcessor->getStateInformation (saved);
        expect (saved.getSize() > 0, "an attached node should return its plugin's state");

        juce::MemoryBlock unattachedState;
        targetProcessor->getStateInformation (unattachedState);
        expect (unattachedState.getSize() > 0, "an unattached but live node should still return its plugin's state");

        targetProcessor->setStateInformation (saved.getData(), (int) saved.getSize());
        expectWithinAbsoluteError (targetProcessor->getParameters().getUnchecked (paramIndex)->getValue(), 0.25f, 1.0e-3f,
                                   "state applied before the attach should resync the parameter cache");

        targetProcessor->prepareToPlay (testSampleRate, testBlockSize);
        expectWithinAbsoluteError (renderUntilGainApplied (*targetProcessor, 0.25f), 0.25f, 1.0e-2f,
                                   "state applied before the attach should reach the plugin's DSP");

        controller.simulatePluginCrash (target.id);
        const bool crashed = waitUntil ([&] { return controller.hasPluginCrashed (target.id); }, 8000);
        expect (crashed, "the node should be reported crashed");

        juce::MemoryBlock afterCrash;
        targetProcessor->getStateInformation (afterCrash);
        expect (afterCrash == saved, "a crashed node should save the last state it saw, not an empty blob");

        sourceProcessor->releaseResources();
        targetProcessor->releaseResources();
    }
};

static PluginSandboxTests pluginSandboxTests;

} // namespace loom
