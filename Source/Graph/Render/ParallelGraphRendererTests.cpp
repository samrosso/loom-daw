#include "LoomProcessorGraph.h"
#include "RenderPlanBuilder.h"
#include "../../App/LoomAudioEngine.h"
#include "../../App/ProjectController.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <cstring>
#include <vector>

namespace loom
{

namespace
{
    constexpr double fuzzSampleRate = 48000.0;
    constexpr int fuzzMaxBlock = 512;
    constexpr int fuzzPasses = 200;

    // Every native kind whose output is deterministic for a given input.
    // Left out: NoiseModulator (seeds itself from the clock), Recorder,
    // MidiRecorder and AudioLoop (file I/O), Note and Group (no audio).
    constexpr NodeKind fuzzKinds[] = {
        NodeKind::Gain, NodeKind::Pan, NodeKind::Mixer, NodeKind::Lfo, NodeKind::Envelope, NodeKind::CurveLfo,
        NodeKind::PianoRoll, NodeKind::Sequencer, NodeKind::Sampler, NodeKind::Oscillator, NodeKind::Filter,
        NodeKind::Compressor, NodeKind::Saturation, NodeKind::Chorus, NodeKind::Reverb, NodeKind::StereoUtility,
        NodeKind::Meter, NodeKind::MidiSwitch, NodeKind::MidiTranspose, NodeKind::MidiVelocity, NodeKind::MidiClock, NodeKind::ScaleFit, NodeKind::Macro,
        NodeKind::Delay, NodeKind::BandSplitter, NodeKind::AudioSwitch, NodeKind::ButtonMacro,
        NodeKind::StereoSplitter, NodeKind::StereoMerger, NodeKind::PianoInput, NodeKind::MidiOutput, NodeKind::MidiSplitter, NodeKind::Fade, NodeKind::Resampler,
        NodeKind::ParametricEq, NodeKind::Arpeggiator, NodeKind::Granular, NodeKind::Math,
        NodeKind::HardwareInput,   // silence here: no device callback publishes an input
        NodeKind::Limiter, NodeKind::Gate, NodeKind::PitchTracker, NodeKind::EnvelopeFollower, NodeKind::MidiToControl,
        NodeKind::Phaser, NodeKind::Flanger, NodeKind::Vocoder, NodeKind::PitchShifter, NodeKind::ModSwitch,
        NodeKind::TunnelIn, NodeKind::TunnelOut
    };

    std::vector<PortId> portsOf (const ProjectController& controller, NodeId id, PortKind kind, PortDirection dir)
    {
        std::vector<PortId> result;
        if (const auto* desc = controller.getGraphModel().getNodeDescriptor (id))
            for (const auto& port : desc->ports)
                if (port.kind == kind && port.direction == dir)
                    result.push_back (port.id);
        return result;
    }

    NodeId findKind (const ProjectController& controller, NodeKind kind)
    {
        NodeId best = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.kind == kind && (best == invalidNodeId || id < best))
                best = id;
        return best;
    }

    /** A seeded random graph. Same seed, same API calls, same graph, so two
        controllers built from one seed hold identical graphs and identical
        node state, which is what lets two renderers be compared. Edges only
        run from an earlier node to a later one, plus explicit FeedbackDelay
        loops, so every graph is legal. */
    void buildFuzzGraph (ProjectController& controller, int seed, bool withPlugins)
    {
        juce::Random rng (seed);
        std::vector<NodeId> nodes;

        const auto input = controller.addNode (NodeKind::Input, {});
        nodes.push_back (input);

        const auto connectAny = [&] (NodeId from, NodeId to, PortKind kind)
        {
            const auto outs = portsOf (controller, from, kind, PortDirection::Out);
            const auto ins = portsOf (controller, to, kind, PortDirection::In);
            if (outs.empty() || ins.empty())
                return false;
            return controller.connectEdge (from, outs[(size_t) rng.nextInt ((int) outs.size())],
                                           to, ins[(size_t) rng.nextInt ((int) ins.size())]) != invalidEdgeId;
        };

        const int count = 8 + rng.nextInt (14);
        for (int i = 0; i < count; ++i)
        {
            NodeId id = invalidNodeId;

            if (withPlugins && rng.nextInt (8) == 0)
            {
                // LoomTestPlugin reports 128 samples of latency, so plugin
                // graphs exercise the compensation delay lines.
                auto loaded = controller.loadPlugin (LOOM_TEST_PLUGIN_VST3_PATH, fuzzSampleRate, fuzzMaxBlock, {});
                id = loaded.id;
            }

            if (id == invalidNodeId)
                id = controller.addNode (fuzzKinds[rng.nextInt ((int) std::size (fuzzKinds))], {});
            if (id == invalidNodeId)
                continue;

            // One to three inputs from earlier nodes: fan-in, Mixer sums,
            // shared sources.
            const int inputs = 1 + rng.nextInt (3);
            for (int k = 0; k < inputs; ++k)
            {
                const auto from = nodes[(size_t) rng.nextInt ((int) nodes.size())];
                if (! connectAny (from, id, PortKind::Audio))
                    connectAny (from, id, PortKind::Midi);
            }

            nodes.push_back (id);

            // A FeedbackDelay loop around this node.
            if (rng.nextInt (6) == 0)
            {
                const auto fd = controller.addNode (NodeKind::FeedbackDelay, {});
                connectAny (id, fd, PortKind::Audio);
                connectAny (fd, id, PortKind::Audio);
            }
        }

        // A group around two nodes adds GroupInput/GroupOutput passthroughs.
        if (nodes.size() > 3 && rng.nextBool())
            controller.createGroup ({ nodes[nodes.size() - 1], nodes[nodes.size() - 2] }, "Fuzz");

        // Several nodes into the Output (fan-in of three or more on its pins).
        const auto output = findKind (controller, NodeKind::Output);
        const int sinks = 2 + rng.nextInt (4);
        for (int k = 0; k < sinks; ++k)
            connectAny (nodes[(size_t) rng.nextInt ((int) nodes.size())], output, PortKind::Audio);
    }

    struct RenderResult
    {
        std::vector<float> samples;
        int planLatency = 0;
        int juceLatency = 0;
        int graphNodes = 0;
        std::uint64_t parallelPasses = 0;
        std::uint64_t phasedSegments = 0;
        std::int64_t workerBusyTicks = 0;
    };

    struct RenderConfig
    {
        bool juce = false;
        int threads = 1;
        bool shuffle = false;

        // Phased rendering on. Off for every comparison with JUCE, whose
        // renderer cuts every node at every pass: a FeedbackDelay (a
        // sub-block node) would render the rest of the graph in whole
        // segments, which is the point, and differs from JUCE for any node
        // whose output depends on its block size.
        bool phased = false;
    };

    RenderResult renderFuzz (int seed, bool withPlugins, const RenderConfig& config)
    {
        ProjectController controller;
        auto& graph = controller.getAudioProcessorGraph();

        // Before the build: an Input node's channel count follows the
        // graph's, and a connection to a channel that does not exist yet
        // is silently refused.
        graph.setPlayConfigDetails (2, 2, fuzzSampleRate, fuzzMaxBlock);
        buildFuzzGraph (controller, seed, withPlugins);

        auto& renderer = graph.getRenderer();
        auto& transport = controller.getTransportState();

        renderer.setEngine (config.juce ? render::ParallelGraphRenderer::Engine::juce
                                        : render::ParallelGraphRenderer::Engine::loom);
        renderer.setThreadCount (config.threads);
        renderer.setForceParallel (config.threads > 1);
        renderer.setMidiLatencyCompensation (false);   // JUCE has none to match
        renderer.setPhasingEnabled (config.phased);
        if (config.shuffle)
            renderer.setSchedulingShuffle (true, 40.0);

        transport.setSampleRate (fuzzSampleRate);
        graph.prepareToPlay (fuzzSampleRate, fuzzMaxBlock);
        transport.play();

        RenderResult result;
        result.planLatency = renderer.getLatencySamples();
        result.juceLatency = renderer.getJuceLatencySamples();
        result.graphNodes = graph.getNumNodes();

        juce::Random rng (seed * 7919 + 13);
        juce::AudioBuffer<float> buffer (2, fuzzMaxBlock);
        juce::MidiBuffer midi;
        result.samples.reserve ((size_t) fuzzPasses * fuzzMaxBlock * 2);

        for (int pass = 0; pass < fuzzPasses; ++pass)
        {
            const int n = 1 + rng.nextInt (fuzzMaxBlock);
            const int sub = rng.nextBool() ? 0 : 32 + rng.nextInt (200);

            // The pass buffer is also the graph's audio input.
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                    buffer.setSample (ch, i, rng.nextFloat() * 2.0f - 1.0f);

            LoomAudioEngine::renderGraphPasses (graph, transport, controller.getModulationRouter(),
                                                buffer.getArrayOfWritePointers(), 2, n, sub, midi);

            for (int ch = 0; ch < 2; ++ch)
                result.samples.insert (result.samples.end(), buffer.getReadPointer (ch), buffer.getReadPointer (ch) + n);
        }

        render::ParallelGraphRenderer::Stats stats;
        renderer.getStats (stats);
        result.parallelPasses = stats.parallelPasses;
        result.phasedSegments = stats.phasedSegments;
        for (int i = 1; i < render::AudioWorkerPool::maxThreads; ++i)
            result.workerBusyTicks += stats.threadBusyTicks[i];

        graph.releaseResources();
        renderer.setThreadCount (1);
        return result;
    }

    // Records which thread destroys it. The plan must only ever drop the
    // last reference to a processor on the message thread.
    std::atomic<int> probesDestroyedOffMessageThread { 0 };

    class DestructorProbe final : public juce::AudioProcessor
    {
    public:
        DestructorProbe()
            : juce::AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                     .withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        ~DestructorProbe() override
        {
            if (! juce::MessageManager::existsAndIsCurrentThread())
                probesDestroyedOffMessageThread.fetch_add (1);
        }

        const juce::String getName() const override { return "DestructorProbe"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override { buffer.applyGain (0.5f); }
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}
    };

    // Records every thread it renders on. Heavy enough that idle workers
    // would always grab some of them if they were allowed to.
    class ThreadRecorder final : public juce::AudioProcessor
    {
    public:
        ThreadRecorder()
            : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        const juce::String getName() const override { return "ThreadRecorder"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            const auto self = juce::Thread::getCurrentThreadId();
            if (self != expectedThread.load())
                offThreadBlocks.fetch_add (1);
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int i = 0; i < buffer.getNumSamples(); ++i)
                    buffer.setSample (ch, i, std::sin ((float) i * 0.01f) * 0.1f);
        }
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

        static inline std::atomic<juce::Thread::ThreadID> expectedThread { nullptr };
        static inline std::atomic<int> offThreadBlocks { 0 };
    };

    // Renders passes back to back on its own thread, like a device callback.
    class RenderThread final : public juce::Thread
    {
    public:
        explicit RenderThread (juce::AudioProcessorGraph& g) : juce::Thread ("churn render"), graph (g) {}

        void run() override
        {
            juce::AudioBuffer<float> buffer (2, 256);
            juce::MidiBuffer midi;
            while (! threadShouldExit())
            {
                for (int ch = 0; ch < 2; ++ch)
                    juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 0.5f, 256);
                graph.processBlock (buffer, midi);
                passes.fetch_add (1);
                lastPassAudible.store (buffer.getMagnitude (0, 0, 256) > 1.0e-4f);
            }
        }

        juce::AudioProcessorGraph& graph;
        std::atomic<int> passes { 0 };
        std::atomic<bool> lastPassAudible { false };
    };

    // A bare processor with no editor, programs or state, for the MIDI
    // latency tests below.
    class TestProcessor : public juce::AudioProcessor
    {
    public:
        using juce::AudioProcessor::AudioProcessor;
        const juce::String getName() const override { return "TestProcessor"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        double getTailLengthSeconds() const override { return 0.0; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}
    };

    // Sends one Note On and, `gap` samples later, its Note Off, from
    // absolute sample `at`.
    class NoteSource final : public TestProcessor
    {
    public:
        NoteSource (juce::int64 at, juce::int64 gap) : TestProcessor (BusesProperties()), onAt (at), offAt (at + gap) {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return true; }
        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
        {
            midi.clear();
            const int n = buffer.getNumSamples();
            if (onAt >= clock && onAt < clock + n)
                midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), (int) (onAt - clock));
            if (offAt >= clock && offAt < clock + n)
                midi.addEvent (juce::MidiMessage::noteOff (1, 60), (int) (offAt - clock));
            clock += n;
        }
        juce::int64 onAt, offAt, clock = 0;
    };

    // Silent stereo audio out with a reported latency.
    class LatentSource final : public TestProcessor
    {
    public:
        explicit LatentSource (int latency)
            : TestProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo()))
        {
            setLatencySamples (latency);
        }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override { buffer.clear(); }
    };

    // Records the absolute sample of every MIDI event it receives.
    class MidiArrivalSink final : public TestProcessor
    {
    public:
        MidiArrivalSink()
            : TestProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                              .withOutput ("Out", juce::AudioChannelSet::stereo())) {}
        bool acceptsMidi() const override { return true; }
        bool producesMidi() const override { return false; }
        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
        {
            for (const auto meta : midi)
                arrivals.push_back ({ clock + meta.samplePosition, meta.getMessage().isNoteOn() });
            clock += buffer.getNumSamples();
        }
        struct Arrival { juce::int64 at; bool noteOn; };
        std::vector<Arrival> arrivals;
        juce::int64 clock = 0;
    };

    // Index of the first sample whose bits differ, or -1.
    long long firstMismatch (const std::vector<float>& a, const std::vector<float>& b)
    {
        if (a.size() != b.size())
            return 0;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::memcmp (&a[i], &b[i], sizeof (float)) != 0)
                return (long long) i;
        return -1;
    }

    bool anyNonZero (const std::vector<float>& s)
    {
        for (const auto v : s)
            if (v != 0.0f)
                return true;
        return false;
    }
}

/**
    Parallel audio graph rendering (the removed spec 2026-11-09-parallel-audio-graph-design (git history)): the Loom renderer against
    JUCE's own, bit for bit, on seeded random graphs.
*/
class ParallelGraphRendererTests final : public juce::UnitTest
{
public:
    ParallelGraphRendererTests() : juce::UnitTest ("ParallelGraphRenderer", "Loom") {}

    void runTest() override
    {
        beginTest ("Equivalence fuzzer: Loom renderer matches JUCE bit for bit, and so does latency");
        runEquivalenceFuzzer();

        beginTest ("Equivalence at 2, 4 and 8 threads: every sample matches JUCE");
        runThreadCountEquivalence();

        beginTest ("Phased rendering at 2, 4 and 8 threads matches phased serial");
        runPhasedThreadEquivalence();

        beginTest ("Topology churn while a render thread runs: no crash, no silence, no leak, no off-thread destructor");
        runTopologyChurnTest();

        beginTest ("Audio thread only: flagged nodes never render on a worker");
        runAudioThreadOnlyTest();

        beginTest ("MIDI latency compensation: MIDI from a faster path waits for the slowest input, across block sizes and a rebuild");
        runMidiLatencyCompensationTest();

        beginTest ("A cycle that reaches the graph never makes a dependency the worker pool waits on forever");
        runCycleHasNoBackwardDependencyTest();

        beginTest ("A mutation through GraphModel reaches the live plan before the call returns");
        runSynchronousRebuildTest();
    }

private:
    void runEquivalenceFuzzer()
    {
        int compared = 0, audible = 0, maxLatency = 0;

        for (int seed = 1; seed <= 24; ++seed)
        {
            const bool withPlugins = seed % 3 == 0;
            const auto reference = renderFuzz (seed, withPlugins, { true });
            const auto loom = renderFuzz (seed, withPlugins, { false });

            expectEquals (loom.planLatency, loom.juceLatency,
                          "seed " + juce::String (seed) + ": plan latency must equal JUCE's");

            const auto mismatch = firstMismatch (reference.samples, loom.samples);
            expect (mismatch < 0, "seed " + juce::String (seed) + " (" + juce::String (loom.graphNodes)
                                     + " graph nodes): first differing sample at " + juce::String (mismatch));

            maxLatency = juce::jmax (maxLatency, loom.planLatency);
            ++compared;
            if (anyNonZero (reference.samples))
                ++audible;
        }

        expect (maxLatency > 0, "at least one plugin graph should exercise latency compensation");

        // Guard against a fuzzer that only ever renders silence.
        expect (audible >= compared / 2, juce::String (audible) + " of " + juce::String (compared)
                                             + " fuzz graphs were audible");
    }

    void runThreadCountEquivalence()
    {
        std::int64_t workerTicks = 0;
        for (int seed = 101; seed <= 112; ++seed)
        {
            const bool withPlugins = seed % 4 == 0;
            const auto reference = renderFuzz (seed, withPlugins, { true, 1, false });

            for (const int threads : { 2, 4, 8 })
            {
                const auto loom = renderFuzz (seed, withPlugins, { false, threads, false });
                const auto mismatch = firstMismatch (reference.samples, loom.samples);
                expect (mismatch < 0, "seed " + juce::String (seed) + " at " + juce::String (threads)
                                         + " threads: first differing sample at " + juce::String (mismatch));
                expect (loom.parallelPasses > 0, "forced parallel should actually render in parallel");
                workerTicks += loom.workerBusyTicks;
            }
        }

        expect (workerTicks > 0, "workers should have rendered some tasks");
    }

    // Phased rendering (ParallelGraphRenderer's DESIGN NOTE). Every
    // FeedbackDelay in a fuzz graph is a sub-block node, so most graphs
    // here render in phases: the per-phase task runs, the offset buffers
    // and the cross-phase MIDI, on any thread count, must give the serial
    // phased render's samples exactly.
    void runPhasedThreadEquivalence()
    {
        int phasedGraphs = 0;
        for (int seed = 101; seed <= 112; ++seed)
        {
            const bool withPlugins = seed % 4 == 0;
            const auto reference = renderFuzz (seed, withPlugins, { false, 1, false, true });
            if (reference.phasedSegments > 0)
                ++phasedGraphs;

            for (const int threads : { 2, 4, 8 })
            {
                const auto loom = renderFuzz (seed, withPlugins, { false, threads, threads == 4, true });
                const auto mismatch = firstMismatch (reference.samples, loom.samples);
                expect (mismatch < 0, "seed " + juce::String (seed) + " at " + juce::String (threads)
                                         + " threads: first differing sample at " + juce::String (mismatch));
                expectEquals ((int) loom.phasedSegments, (int) reference.phasedSegments,
                              "seed " + juce::String (seed) + ": the same segments must render in phases");
            }
        }

        expect (phasedGraphs >= 4, juce::String (phasedGraphs) + " of 12 fuzz graphs rendered in phases");
    }

    void runTopologyChurnTest()
    {
        probesDestroyedOffMessageThread.store (0);
        const int plansBefore = render::RenderPlan::liveCount();

        {
            ProjectController controller;
            auto& graph = controller.getAudioProcessorGraph();
            auto& renderer = graph.getRenderer();
            graph.setPlayConfigDetails (2, 2, fuzzSampleRate, 256);
            renderer.setThreadCount (4);
            renderer.setForceParallel (true);
            graph.prepareToPlay (fuzzSampleRate, 256);

            // A stable audible path the churn never touches.
            const auto input = controller.addNode (NodeKind::Input, {});
            const auto mixer = findKind (controller, NodeKind::Mixer);
            expect (controller.connectEdge (input, 1, mixer, 1) != invalidEdgeId);

            RenderThread thread (graph);
            thread.startThread();

            juce::Random rng (4242);
            std::vector<NodeId> added;
            std::vector<juce::AudioProcessorGraph::NodeID> probes;
            juce::uint32 nextProbe = 0x01000000u;

            for (int step = 0; step < 400; ++step)
            {
                switch (rng.nextInt (6))
                {
                    case 0:
                    case 1:
                    {
                        const auto id = controller.addNode (fuzzKinds[rng.nextInt ((int) std::size (fuzzKinds))], {});
                        if (id == invalidNodeId)
                            break;
                        const auto ins = portsOf (controller, id, PortKind::Audio, PortDirection::In);
                        const auto outs = portsOf (controller, id, PortKind::Audio, PortDirection::Out);
                        if (! ins.empty())
                            controller.connectEdge (input, 1, id, ins.front());
                        if (! outs.empty() && rng.nextBool())
                            controller.connectEdge (id, outs.front(), mixer, 3);
                        added.push_back (id);
                        break;
                    }

                    case 2:
                        if (! added.empty())
                        {
                            const auto at = (size_t) rng.nextInt ((int) added.size());
                            controller.removeNode (added[at]);
                            added.erase (added.begin() + (std::ptrdiff_t) at);
                        }
                        break;

                    case 3:
                        if (added.size() >= 2)
                        {
                            const auto a = added[(size_t) rng.nextInt ((int) added.size())];
                            const auto b = added[(size_t) rng.nextInt ((int) added.size())];
                            const auto outs = portsOf (controller, a, PortKind::Audio, PortDirection::Out);
                            const auto ins = portsOf (controller, b, PortKind::Audio, PortDirection::In);
                            if (a != b && ! outs.empty() && ! ins.empty())
                                controller.connectEdge (a, outs.front(), b, ins.front());
                        }
                        break;

                    case 4:
                    {
                        // Channel-count change under suspendProcessing: an AudioLoop track.
                        const auto loop = controller.addNode (NodeKind::AudioLoop, {});
                        if (loop != invalidNodeId)
                        {
                            juce::ignoreUnused (controller.addAudioLoopTrack (loop));
                            added.push_back (loop);
                        }
                        break;
                    }

                    case 5:
                    {
                        // Raw processors whose destructor checks its thread.
                        if (! probes.empty() && rng.nextBool())
                        {
                            graph.removeNode (probes.back());
                            probes.pop_back();
                        }
                        else
                        {
                            const juce::AudioProcessorGraph::NodeID probeId { nextProbe++ };
                            if (graph.addNode (std::make_unique<DestructorProbe>(), probeId) != nullptr)
                                probes.push_back (probeId);
                        }
                        break;
                    }
                }

                if (step % 8 == 0)
                    juce::MessageManager::getInstance()->runDispatchLoopUntil (2);
            }

            // Let the renderer settle on the final plan, then check sound.
            const int passesBefore = thread.passes.load();
            const auto deadline = juce::Time::getMillisecondCounter() + 2000;
            while (thread.passes.load() < passesBefore + 50 && juce::Time::getMillisecondCounter() < deadline)
                juce::MessageManager::getInstance()->runDispatchLoopUntil (5);

            thread.stopThread (5000);

            expect (thread.passes.load() > 100, "the render thread should have kept rendering: "
                                                   + juce::String (thread.passes.load()) + " passes");
            expect (thread.lastPassAudible.load(), "the stable path must still sound after the churn");

            for (const auto id : probes)
                graph.removeNode (id);

            graph.releaseResources();
            juce::MessageManager::getInstance()->runDispatchLoopUntil (600);   // retirement timer
        }

        expectEquals (probesDestroyedOffMessageThread.load(), 0, "a processor was destroyed off the message thread");
        expectEquals (render::RenderPlan::liveCount(), plansBefore, "every plan should be freed once its graph is gone");
    }

    void runAudioThreadOnlyTest()
    {
        LoomProcessorGraph graph;
        using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
        graph.setPlayConfigDetails (0, 2, fuzzSampleRate, 256);
        auto& renderer = graph.getRenderer();
        renderer.setThreadCount (4);
        renderer.setForceParallel (true);

        auto out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode));
        std::vector<std::uint32_t> recorders;
        for (int i = 0; i < 12; ++i)
        {
            auto node = graph.addNode (std::make_unique<ThreadRecorder>());
            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { node->nodeID, ch }, { out->nodeID, ch } });
            recorders.push_back (node->nodeID.uid);
        }

        for (const auto uid : recorders)
            renderer.setAudioThreadOnly (uid, true);

        graph.prepareToPlay (fuzzSampleRate, 256);
        ThreadRecorder::expectedThread.store (juce::Thread::getCurrentThreadId());
        ThreadRecorder::offThreadBlocks.store (0);

        juce::AudioBuffer<float> buffer (2, 256);
        juce::MidiBuffer midi;
        for (int pass = 0; pass < 100; ++pass)
            graph.processBlock (buffer, midi);

        expectEquals (ThreadRecorder::offThreadBlocks.load(), 0, "a flagged node rendered on a worker");

        // Control: unflagged, the workers do pick some of them up.
        for (const auto uid : recorders)
            renderer.setAudioThreadOnly (uid, false);
        for (int pass = 0; pass < 100; ++pass)
            graph.processBlock (buffer, midi);
        expect (ThreadRecorder::offThreadBlocks.load() > 0, "unflagged, workers should share the work");

        graph.releaseResources();
        renderer.setThreadCount (1);
    }

    void runMidiLatencyCompensationTest()
    {
        for (const bool rebuildMidFlight : { false, true })
        {
            LoomProcessorGraph graph;
            graph.setPlayConfigDetails (0, 2, fuzzSampleRate, 256);

            auto* source = new NoteSource (10, 30);
            auto* sink = new MidiArrivalSink();
            auto src = graph.addNode (std::unique_ptr<juce::AudioProcessor> (source));
            auto lat = graph.addNode (std::make_unique<LatentSource> (100));
            auto snk = graph.addNode (std::unique_ptr<juce::AudioProcessor> (sink));
            graph.addConnection ({ { src->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                   { snk->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { lat->nodeID, ch }, { snk->nodeID, ch } });

            graph.prepareToPlay (fuzzSampleRate, 256);

            juce::AudioBuffer<float> buffer (2, 256);
            juce::MidiBuffer midi;
            // Uneven pass lengths, like the engine's sub-blocks.
            const int lengths[] = { 64, 17, 200, 33, 128, 256 };
            for (int pass = 0; pass < 6; ++pass)
            {
                // The Note On is in flight (due at 110) after pass 1 (81
                // samples rendered): an unrelated node forces a new plan.
                if (rebuildMidFlight && pass == 2)
                    graph.addNode (std::make_unique<LatentSource> (0));

                juce::AudioBuffer<float> view (buffer.getArrayOfWritePointers(), 2, 0, lengths[pass]);
                midi.clear();
                graph.processBlock (view, midi);
            }

            const juce::String label = rebuildMidFlight ? " (rebuilt mid-flight)" : "";
            expectEquals ((int) sink->arrivals.size(), 2, "both events arrive" + label);
            if (sink->arrivals.size() == 2)
            {
                expect (sink->arrivals[0].noteOn && sink->arrivals[0].at == 110,
                        "the Note On waits the latent input's 100 samples" + label);
                expect (! sink->arrivals[1].noteOn && sink->arrivals[1].at == 140,
                        "and so does its Note Off" + label);
            }

            graph.releaseResources();
        }
    }

    // GraphModel's cycle check should keep cycles out of the live graph, and
    // juce::AudioProcessorGraph accepts one without complaint. If one slips
    // through, a dependency against serial order would leave a counter that
    // never reaches zero, and a parallel pass would spin forever on the
    // audio thread. Checked on the plan's structure first, so a regression
    // fails here instead of hanging the test run.
    void runCycleHasNoBackwardDependencyTest()
    {
        LoomProcessorGraph graph;
        using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
        graph.setPlayConfigDetails (0, 2, fuzzSampleRate, 256);

        auto out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode));
        auto a = graph.addNode (std::make_unique<MidiArrivalSink>());
        auto b = graph.addNode (std::make_unique<MidiArrivalSink>());
        auto c = graph.addNode (std::make_unique<MidiArrivalSink>());
        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { a->nodeID, ch }, { b->nodeID, ch } });
            graph.addConnection ({ { b->nodeID, ch }, { a->nodeID, ch } });   // the cycle
            graph.addConnection ({ { b->nodeID, ch }, { out->nodeID, ch } });
            graph.addConnection ({ { c->nodeID, ch }, { out->nodeID, ch } });
        }

        render::RenderPlanBuilder::Options options;
        options.sampleRate = fuzzSampleRate;
        options.blockSize = 256;
        options.fuseChains = false;
        const auto plan = render::RenderPlanBuilder::build (graph, options);

        bool forward = true;
        for (int t = 0; t < (int) plan->tasks.size(); ++t)
        {
            const auto& task = plan->tasks[(size_t) t];
            for (int i = 0; i < task.succCount; ++i)
                forward = forward && plan->successors[(size_t) (task.succBegin + i)] > t;
        }
        expect (forward, "every dependency must point forward in serial order");

        // Every task must become ready once its predecessors ran.
        std::vector<int> pending ((size_t) plan->tasks.size());
        for (size_t t = 0; t < pending.size(); ++t)
            pending[t] = plan->tasks[t].initialPending;
        std::vector<int> ready (plan->initialReady.begin(), plan->initialReady.end());
        int ran = 0;
        while (! ready.empty())
        {
            const int t = ready.back();
            ready.pop_back();
            ++ran;
            const auto& task = plan->tasks[(size_t) t];
            for (int i = 0; i < task.succCount; ++i)
            {
                const int s = plan->successors[(size_t) (task.succBegin + i)];
                if (--pending[(size_t) s] == 0)
                    ready.push_back (s);
            }
        }
        expectEquals (ran, (int) plan->tasks.size(), "every task must become ready");

        if (! forward || ran != (int) plan->tasks.size())
            return;   // rendering would hang

        auto& renderer = graph.getRenderer();
        renderer.setThreadCount (4);
        renderer.setForceParallel (true);
        graph.prepareToPlay (fuzzSampleRate, 256);

        juce::AudioBuffer<float> buffer (2, 256);
        juce::MidiBuffer midi;
        for (int pass = 0; pass < 50; ++pass)
            graph.processBlock (buffer, midi);

        render::ParallelGraphRenderer::Stats stats;
        renderer.getStats (stats);
        expect (stats.parallelPasses >= 50, "every pass over the cyclic graph ran parallel and returned");

        graph.releaseResources();
        renderer.setThreadCount (1);
    }

    void runSynchronousRebuildTest()
    {
        ProjectController controller;
        auto& graph = controller.getAudioProcessorGraph();
        graph.setPlayConfigDetails (2, 2, fuzzSampleRate, fuzzMaxBlock);
        graph.prepareToPlay (fuzzSampleRate, fuzzMaxBlock);

        const auto input = controller.addNode (NodeKind::Input, {});
        const auto mixer = findKind (controller, NodeKind::Mixer);
        expect (controller.connectEdge (input, 1, mixer, 1) != invalidEdgeId);

        // No message loop turn between the connect and the render.
        juce::AudioBuffer<float> buffer (2, 64);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 64; ++i)
                buffer.setSample (ch, i, 0.5f);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);

        expect (buffer.getMagnitude (0, 64) > 0.1f, "the input should already reach the output");
        graph.releaseResources();
    }
};

static ParallelGraphRendererTests parallelGraphRendererTests;

} // namespace loom
