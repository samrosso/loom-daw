#include "LoomAudioEngine.h"
#include "../Graph/GraphModel.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int deviceBuffer = 512;

    // Every probe logs each block it renders (length, play head position,
    // playing) and keeps its own sample counter, so its output depends on
    // the timeline only, never on how the timeline was cut into blocks.
    // That is what lets a phased render be compared bit for bit with the
    // old per-pass one.
    class Probe : public juce::AudioProcessor
    {
    public:
        explicit Probe (BusesProperties buses) : juce::AudioProcessor (buses) {}

        struct Block { int length; juce::int64 position; bool playing; };
        std::vector<Block> blocks;
        std::vector<juce::int64> midiTimes;   // absolute (own counter) times of every event seen
        juce::int64 counter = 0;

        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) override
        {
            Block block { b.getNumSamples(), -1, false };
            if (auto* ph = getPlayHead())
                if (const auto pos = ph->getPosition(); pos.hasValue())
                {
                    block.position = pos->getTimeInSamples().orFallback (-1);
                    block.playing = pos->getIsPlaying();
                }
            blocks.push_back (block);

            for (const auto meta : midi)
                midiTimes.push_back (counter + meta.samplePosition);

            render (b, midi);
            counter += b.getNumSamples();
        }

        virtual void render (juce::AudioBuffer<float>&, juce::MidiBuffer&) {}

        using juce::AudioProcessor::processBlock;
        const juce::String getName() const override { return "Probe"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return true; }
        bool producesMidi() const override { return true; }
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

    // A sine by its own counter, and a note every 100 samples.
    class Source final : public Probe
    {
    public:
        Source() : Probe (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        void render (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) override
        {
            midi.clear();
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const auto t = counter + i;
                const auto v = (float) std::sin ((double) t * 0.01);
                b.setSample (0, i, v);
                b.setSample (1, i, -v);
                if (t % 100 == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60, 0.5f), i);
            }
        }
    };

    // Scales by a factor that steps with its own counter, passes MIDI on.
    class Effect final : public Probe
    {
    public:
        explicit Effect (float g) : Probe (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                             .withOutput ("Out", juce::AudioChannelSet::stereo())),
                                    gain (g) {}

        void render (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
        {
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                for (int i = 0; i < b.getNumSamples(); ++i)
                    b.setSample (ch, i, b.getSample (ch, i) * gain + (float) ((counter + i) % 7) * 0.001f);
        }

        float gain;
    };

    struct RunLog
    {
        std::map<std::uint32_t, std::vector<Probe::Block>> blocks;
        std::map<std::uint32_t, std::vector<juce::int64>> midi;
        std::vector<float> output;
    };

    // Topology, by graph uid:
    //   1 Source -> 2 Effect -> 3 Effect -> 4 Effect -> 5 Effect -> Output
    // plus 6 Effect fed by 3, also into Output. MIDI follows the same
    // cables. `seeds` are the sub-block families; `family` optionally
    // maps a uid to another's family (a hidden helper).
    RunLog run (int setting, std::unordered_set<std::uint32_t> seeds, bool parallel,
                std::uint32_t (*family) (std::uint32_t) = nullptr, int callbacks = 40)
    {
        GraphModel model;
        auto& transport = model.getTransportState();
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        // Loop 0 to 0.3 beats (6615 samples): wraps land inside callbacks.
        transport.setSongRegion (false, 0.0, true, 0.0, 0.3);
        transport.play();

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, deviceBuffer);

        using NodeID = juce::AudioProcessorGraph::NodeID;
        std::map<std::uint32_t, Probe*> probes;
        const auto add = [&] (std::uint32_t uid, std::unique_ptr<Probe> p)
        {
            probes[uid] = p.get();
            graph.addNode (std::move (p), NodeID { uid });
        };

        add (1, std::make_unique<Source>());
        add (2, std::make_unique<Effect> (0.9f));
        add (3, std::make_unique<Effect> (0.8f));
        add (4, std::make_unique<Effect> (0.7f));
        add (5, std::make_unique<Effect> (0.6f));
        add (6, std::make_unique<Effect> (0.5f));
        using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
        graph.addNode (std::make_unique<IO> (IO::audioOutputNode), NodeID { 1000 });

        const auto wire = [&] (std::uint32_t from, std::uint32_t to)
        {
            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { NodeID { from }, ch }, { NodeID { to }, ch } });
            if (to != 1000)
                graph.addConnection ({ { NodeID { from }, juce::AudioProcessorGraph::midiChannelIndex },
                                       { NodeID { to }, juce::AudioProcessorGraph::midiChannelIndex } });
        };
        wire (1, 2); wire (2, 3); wire (3, 4); wire (4, 5); wire (5, 1000); wire (3, 6); wire (6, 1000);

        auto& renderer = graph.getRenderer();
        renderer.setFamilyFunction (family);
        renderer.setSubBlockFamilies (std::move (seeds));
        if (parallel)
        {
            renderer.setThreadCount (4);
            renderer.setForceParallel (true);
        }

        graph.prepareToPlay (sampleRate, deviceBuffer);

        // A route must exist for sub-blocking to engage. An empty one is
        // skipped by deliverBlock(), as LoomAudioEngineTests does.
        ModulationSnapshot snapshot;
        snapshot.count = 1;
        model.getModulationRouter().publish (std::move (snapshot));
        model.getModulationRouter().deliverBlock();

        RunLog log;
        juce::AudioBuffer<float> out (2, deviceBuffer);
        float* channels[2] = { out.getWritePointer (0), out.getWritePointer (1) };
        juce::MidiBuffer midi;

        for (int c = 0; c < callbacks; ++c)
        {
            out.clear();
            LoomAudioEngine::renderGraphPasses (graph, transport, model.getModulationRouter(),
                                                channels, 2, deviceBuffer, setting, midi);
            for (int i = 0; i < deviceBuffer; ++i)
                log.output.push_back (out.getSample (0, i));
        }

        for (auto& [uid, p] : probes)
        {
            log.blocks[uid] = p->blocks;
            log.midi[uid] = p->midiTimes;
        }

        graph.releaseResources();
        return log;
    }

    bool sameBlocks (const std::vector<Probe::Block>& a, const std::vector<Probe::Block>& b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].length != b[i].length || a[i].position != b[i].position || a[i].playing != b[i].playing)
                return false;
        return true;
    }

    std::uint32_t helperOfFive (std::uint32_t uid) noexcept { return uid == 3 ? 5u : uid; }
}

/**
    Phased rendering (ParallelGraphRenderer's DESIGN NOTE): with the
    Modulation block on, only the sub-block nodes render per pass. A coarse
    node must see exactly the blocks, positions and playing state the
    Modulation block "off" setting gives it, a fine node exactly those of
    today's per-pass loop, and the output must not change by a bit.
*/
class PhasedRenderTests final : public juce::UnitTest
{
public:
    PhasedRenderTests() : juce::UnitTest ("PhasedRender", "Loom") {}

    void runTest() override
    {
        for (const bool parallel : { false, true })
        {
            const juce::String mode = parallel ? " (parallel)" : " (serial)";

            beginTest ("coarse nodes match setting 0, fine nodes match per-pass, output bit-identical" + mode);
            {
                // 4 is the seed. 2 and 3 are above it (pre), 5 below (post),
                // 6 hangs off 3 and reaches no seed (pre).
                const auto phased = run (128, { 4 }, parallel);
                const auto off = run (0, {}, parallel);
                const auto perPass = run (128, {}, parallel);

                for (const std::uint32_t uid : { 1u, 2u, 3u, 5u, 6u })
                    expect (sameBlocks (phased.blocks.at (uid), off.blocks.at (uid)),
                            "coarse node " + juce::String (uid) + " must see the setting-0 blocks");
                expect (sameBlocks (phased.blocks.at (4), perPass.blocks.at (4)),
                        "the fine node must see the per-pass blocks");
                expect (phased.blocks.at (4).size() > phased.blocks.at (5).size(),
                        "the fine node renders more often than the post node");

                expect (phased.output == perPass.output, "output must be bit-identical to the per-pass render");
                for (const std::uint32_t uid : { 2u, 3u, 4u, 5u, 6u })
                    expect (phased.midi.at (uid) == perPass.midi.at (uid),
                            "MIDI must reach node " + juce::String (uid) + " at the same times");
            }

            beginTest ("a node wedged between two sub-block nodes renders per pass" + mode);
            {
                const auto phased = run (128, { 2, 5 }, parallel);
                const auto perPass = run (128, {}, parallel);
                const auto off = run (0, {}, parallel);

                for (const std::uint32_t uid : { 2u, 3u, 4u, 5u })
                    expect (sameBlocks (phased.blocks.at (uid), perPass.blocks.at (uid)),
                            "node " + juce::String (uid) + " lies between the seeds: per-pass blocks");
                for (const std::uint32_t uid : { 1u, 6u })
                    expect (sameBlocks (phased.blocks.at (uid), off.blocks.at (uid)),
                            "node " + juce::String (uid) + " stays coarse");
                expect (phased.output == perPass.output, "output must be bit-identical");
            }

            beginTest ("a family member follows its sub-block owner into the fine phase" + mode);
            {
                // 3 is declared a helper of 5. Seeding 5 makes 3 fine, and
                // 4, between them, with it.
                const auto phased = run (128, { 5 }, parallel, &helperOfFive);
                const auto perPass = run (128, {}, parallel);
                for (const std::uint32_t uid : { 3u, 4u, 5u })
                    expect (sameBlocks (phased.blocks.at (uid), perPass.blocks.at (uid)),
                            "node " + juce::String (uid) + " must render per pass");
                expect (phased.output == perPass.output, "output must be bit-identical");
            }
        }

        beginTest ("no seed, or the Modulation block off, renders exactly as before");
        {
            const auto a = run (128, {}, false);
            const auto b = run (128, { 999 }, false);   // a seed matching no node
            expect (a.output == b.output);
            expect (sameBlocks (a.blocks.at (5), b.blocks.at (5)));

            const auto c = run (0, { 4 }, false);
            const auto d = run (0, {}, false);
            expect (c.output == d.output);
            expect (sameBlocks (c.blocks.at (4), d.blocks.at (4)), "setting 0 never splits, seeds or not");
        }
    }
};

static PhasedRenderTests phasedRenderTests;

} // namespace loom
