#include "PluginHost.h"
#include "SandboxedPluginNode.h"
#include "../App/ProjectController.h"
#include "../Nodes/ParameterizedNode.h"

#include <juce_core/juce_core.h>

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

    // Set by CMakeLists.txt from the LoomClapTestPlugin target - same
    // fixture ClapHostingTests.cpp already exercises in-process. Reused
    // here (rather than a purpose-built fixture) because the interesting
    // thing this file tests is the IPC/process boundary, not the plugin
    // itself - a real, already-proven plugin is the stronger proof.
    juce::String testPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // The CLAP instrument fixture (no audio input, note ports both ways,
    // tempo echoed as CC 119 on channel 16). See TestFixtures/
    // LoomClapSynthTestPlugin.
    juce::String synthPluginPath() { return LOOM_CLAP_SYNTH_TEST_PLUGIN_PATH; }

    struct FixedTempoPlayHead final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            info.setBpm (128.0);
            info.setIsPlaying (true);
            return info;
        }
    };

    // ChildProcessCoordinator::handleConnectionLost() fires once the killed
    // worker process's connection is actually confirmed dropped - not
    // synchronously with simulateCrash()/the child's std::abort() (see
    // SandboxedPluginNode::simulateCrash's comment). Confirmed by reading
    // juce_ConnectedChildProcess.cpp rather than assuming: the coordinator-
    // side Connection detects this via ChildProcessPingThread, which
    // reports failure through juce::AsyncUpdater::triggerAsyncUpdate() -
    // meaning the callback only actually runs once something pumps the
    // message loop. --run-tests never starts one (LoomApplication::
    // runUnitTests() calls quit() before JUCEApplicationBase::main() would
    // otherwise start it) - unlike the real running app, where the normal
    // event loop already does this continuously - so this bounded wait
    // pumps it explicitly, standing in for what the app's own loop would
    // otherwise be doing. Still the deterministic, CI-safe way to observe
    // an inherently asynchronous *real* process death (not a mock of one) -
    // the same "manual listening is not a CI-safe correctness test"
    // discipline (§2.3) applied to a different kind of asynchrony than this
    // test suite's audio-render checks.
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

    // The real round trip (shared-memory write, the sandboxed child's own
    // pump thread noticing and running the actual plugin, writing back) can
    // legitimately take a block or two to land, unlike the in-process CLAP
    // path's single synchronous call (ClapHostingTests.cpp) - the child
    // polls the shared region on its own ~1ms schedule (PluginSandboxWorker::
    // PumpThread) rather than inline within this call. Retrying across a
    // few blocks tolerates that scheduling jitter without weakening what's
    // actually asserted: the expected gain must genuinely arrive through
    // the real pipeline within a bounded number of attempts, not "eventually,
    // no matter how long".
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
    M9 (§5.3/§8) - out-of-process real-time isolation. Exercises
    ProjectController::loadPluginSandboxed/simulatePluginCrash/
    hasPluginCrashed/restartPlugin against the same real LoomClapTestPlugin
    fixture ClapHostingTests.cpp already hosts in-process - a real child
    process, real IPC (juce::ChildProcessCoordinator/Worker), and a real
    abnormal process termination (PluginSandboxWorker's simulateCrash
    handler calls std::abort(), the same guaranteed-abnormal-termination
    technique §8 M6's LoomCrashTestPluginProcessor already established -
    see its class comment), not a mock of any of it.

    §8 M9's actual acceptance criterion: "forcibly killing the child process
    hosting one plugin node... leaves the rest of the graph playing, visibly
    marks that node crashed, and a 'restart plugin' action successfully
    reloads it with its prior parameter state."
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

        beginTest ("a sandboxed instrument has no audio input, takes MIDI in and gives MIDI out, one frame late");
        runSandboxedInstrumentMidiTest();

        beginTest ("a second prepareToPlay (device change) re-attaches and keeps processing");
        runReprepareTest();

        beginTest ("state round-trips before the shared-memory attach, and a crashed node still saves its last state");
        runStateWithoutAttachTest();

        beginTest ("restartPlugin restores the crashed node's full state, not just its parameter values");
        runRestartFullStateTest();
    }

private:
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

        // Not called automatically here - this offline test never calls
        // AudioProcessorGraph::prepareToPlay() on the whole graph (no real
        // device involved), so no node in it gets auto-prepared (see
        // juce_AudioProcessorGraph.cpp's NodeStates::applySettings). Same
        // reason ClapHostingTests.cpp/ProjectPersistenceTests.cpp call this
        // directly on the live processor too. For a SandboxedPluginNode,
        // this is also what actually performs the shared-memory attach
        // handshake - see its own definition.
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

        // ...while an unrelated node in the same graph is completely
        // unaffected - the actual thing §8 M9's acceptance criterion asks
        // for ("leaves the rest of the graph playing").
        dynamic_cast<ParameterizedNode*> (gainProcessor)->setParamValue (1, juce::Decibels::gainToDecibels (0.5f));
        juce::AudioBuffer<float> gainBuffer (2, 128);

        // GainProcessor ramps over 20ms (~882 samples at 44.1kHz - see its
        // prepareToPlay) rather than jumping instantly, so the first block
        // right after setParamValue is still mid-ramp; render enough blocks
        // for it to settle before checking, same as any other smoothed-
        // parameter check would need to.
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
        // Deliberately non-default (the fixture's own default is 0.5, same
        // as ClapHostingTests.cpp/ProjectPersistenceTests.cpp already rely
        // on) - the whole point is proving this survives the crash+restart,
        // not just that *some* value does.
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

        // Same reason as runParamAndAudioTest's own comment: this offline
        // test never drives the whole graph's prepareToPlay(), so the
        // replacement node needs this called directly too - which is also
        // what performs its own fresh shared-memory attach handshake.
        restartedProcessor->prepareToPlay (testSampleRate, testBlockSize);

        // Host-side value: proves ProjectController::restartPlugin actually
        // re-applied the pre-crash value onto the *replacement* node's own
        // parameter cache (see SandboxedPluginNode::applyCachedParamValues),
        // rather than it silently resetting to the plugin's construction-
        // time default.
        expectWithinAbsoluteError (
            restartedProcessor->getParameters().getUnchecked (static_cast<int> (paramId))->getValue(), 0.75f, 1.0e-3f,
            "the restarted node's parameter should read 0.75, not the plugin's 0.5 default");

        // DSP-level proof, same discipline as every other audio check in
        // this file: render a block and confirm the actual gain applied
        // reflects the restored value, not just a cache agreeing with itself.
        const auto sample = renderUntilGainApplied (*restartedProcessor, 0.75f);
        expectWithinAbsoluteError (sample, 0.75f, 1.0e-2f,
                                   "the restarted node's DSP should apply the restored 0.75 gain");
    }

    // Sub-block rendering (LoomAudioEngine's own loop) must not multiply the
    // IPC round trips per device callback. SandboxedPluginNode accumulates
    // sub-blocks into one device-buffer-sized frame and crosses the process
    // boundary once, when the frame fills. The price is one frame of
    // buffering latency on top of the plugin's own, and output that lags
    // input by exactly one frame.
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

        // frameSize == jmax(testBlockSize, 64) == 512. The CLAP fixture
        // reports 256 internal latency and applies out = in * 0.5 with no
        // real delay of its own (TestFixtures/LoomClapTestPlugin), so the
        // node's total reported latency is the plugin's 256 plus our frame.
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

                // The child polls the shared region on its own ~1ms
                // schedule (PluginSandboxWorker::PumpThread) - give it room
                // to keep up, same as renderUntilGainApplied's own retry
                // sleep. This is an offline correctness test, not a
                // realtime one.
                juce::Thread::sleep (1);
            }
        };

        // Warm-up: drive 20 whole frames of input == 1.0 in 128-sample
        // sub-blocks until the round trip is reliably flowing and the
        // declick ramp has settled to a steady 0.5 output. 512 is a
        // multiple of 128, so every 4th sub-block lands on a frame boundary
        // and warm-up ends exactly on one.
        std::vector<float> warm;
        drive (1.0f, 128, frameSize * 20, warm);
        expectWithinAbsoluteError (warm.back(), 0.5f, 2.0e-2f,
                                   "after warm-up the sandboxed plugin's steady output should be its 0.5 gain");
        if (std::abs (warm.back() - 0.5f) > 2.0e-2f)
            return;

        // Probe: switch input to 2.0 (expected steady output 1.0) exactly on
        // a frame boundary, and find the global sample index at which the
        // output first crosses 0.75 (halfway between 0.5 and 1.0).
        std::vector<float> probe;
        drive (2.0f, 128, frameSize * 4, probe);

        int crossedAt = -1;
        for (int i = 0; i < (int) probe.size(); ++i)
            if (probe[(size_t) i] > 0.75f) { crossedAt = i; break; }

        expect (crossedAt >= frameSize && crossedAt < 2 * frameSize,
                "the input change must surface one frame later - not immediately, and not more than one frame late");

        processor->releaseResources();
    }

    // Drives `processor` in 128-sample sub-blocks for `frames` whole frames,
    // feeding `midiAt` (frame index -> events, offsets relative to that
    // frame) and collecting channel 0 plus every MIDI event at its global
    // sample index.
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

                juce::Thread::sleep (1);   // let the child's pump keep up, see runFrameBufferingLatencyTest
            }
        }

        return out;
    }

    void runSandboxedInstrumentMidiTest()
    {
        ProjectController controller;
        const auto result = controller.loadPluginSandboxed (synthPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPluginSandboxed should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        const auto& ports = result.descriptor.ports;
        expectEquals (ports.size(), (size_t) 3, "Audio Out + MIDI In + MIDI Out, no Audio In, same as in-process");
        if (ports.size() == 3)
        {
            expect (ports[0].kind == PortKind::Audio && ports[0].direction == PortDirection::Out && ports[0].channels == 2);
            expect (ports[1].kind == PortKind::Midi && ports[1].direction == PortDirection::In);
            expect (ports[2].kind == PortKind::Midi && ports[2].direction == PortDirection::Out);
        }

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);
        const int frameSize = juce::jmax (testBlockSize, 64);

        // Warm up so the round trip is flowing and the declick ramp is open,
        // then hold a full-velocity note from 64 samples into frame 0 of
        // the probe.
        drive (*processor, frameSize, 20, nullptr);

        const auto probe = drive (*processor, frameSize, 4, [] (int frame, juce::MidiBuffer& m)
        {
            if (frame == 0)
                m.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 64);
        });

        const int expectedAt = frameSize + 64;   // one frame of sandbox latency
        expectWithinAbsoluteError (probe.audio[(size_t) expectedAt - 1], 0.0f, 1.0e-3f, "silent before the note arrives");
        expectWithinAbsoluteError (probe.audio[(size_t) expectedAt], 1.0f, 2.0e-2f,
                                   "the note sounds exactly one frame after it was sent");

        bool echoed = false;
        for (const auto& [pos, msg] : probe.midi)
            if (msg.isNoteOn() && msg.getNoteNumber() == 60)
                echoed = echoed || pos == expectedAt;
        expect (echoed, "the plugin's MIDI output comes back at the same one-frame offset");

        processor->releaseResources();
    }

    // AudioProcessorGraph answers a device change (new buffer size or sample
    // rate) with releaseResources() then prepareToPlay() on every node. Both
    // processes still map the old region file at that point, so the second
    // attach must not depend on replacing that file on disk.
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

    // A project can load before the graph is prepared (no audio device yet),
    // so the state calls must work through the control channel alone. They
    // used to no-op until prepareToPlay, dropping the saved state, and the
    // next save then wrote an empty blob over it.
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

        // The source's change only reaches its child through the shared
        // region, so push it through a real attach before saving.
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

    // The fixture's state is { level, extra }, and `extra` is no parameter,
    // so only a full state restore brings it back after a restart.
    void runRestartFullStateTest()
    {
        ProjectController controller;
        const auto plugin = controller.loadPluginSandboxed (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (plugin.id != invalidNodeId, "loadPluginSandboxed should succeed: " + plugin.error);
        if (plugin.id == invalidNodeId)
            return;

        auto* processor = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->prepareToPlay (testSampleRate, testBlockSize);
        const float stateValues[2] { 0.25f, 7.0f };
        processor->setStateInformation (stateValues, (int) sizeof (stateValues));

        controller.simulatePluginCrash (plugin.id);
        const bool crashed = waitUntil ([&] { return controller.hasPluginCrashed (plugin.id); }, 8000);
        expect (crashed, "the node should be reported crashed before attempting restart");
        if (! crashed)
            return;

        expect (controller.restartPlugin (plugin.id, testSampleRate, testBlockSize), "restartPlugin should succeed");

        auto* restarted = controller.getGraphModel().getLiveProcessor (plugin.id);
        expect (restarted != nullptr);
        if (restarted == nullptr)
            return;

        restarted->prepareToPlay (testSampleRate, testBlockSize);

        juce::MemoryBlock state;
        restarted->getStateInformation (state);
        expectEquals ((int) state.getSize(), (int) sizeof (stateValues), "the fixture saves level and extra");
        if (state.getSize() == sizeof (stateValues))
        {
            float values[2] {};
            std::memcpy (values, state.getData(), sizeof (values));
            expectWithinAbsoluteError (values[0], 0.25f, 1.0e-6f, "level comes back");
            expectWithinAbsoluteError (values[1], 7.0f, 1.0e-6f, "the non-parameter part of the state comes back too");
        }

        expectWithinAbsoluteError (renderUntilGainApplied (*restarted, 0.25f), 0.25f, 1.0e-2f,
                                   "the restored state should reach the DSP");
        restarted->releaseResources();
    }
};

static PluginSandboxTests pluginSandboxTests;

} // namespace loom
