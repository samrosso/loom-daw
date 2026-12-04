#include "LoomAudioEngine.h"
#include "../Graph/GraphModel.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <numeric>
#include <vector>

namespace loom
{

namespace
{
    // Records the sample count of every processBlock call so a test can
    // reconstruct exactly how LoomAudioEngine subdivided one device
    // callback. Two audio outputs, no inputs - matches the app's own
    // 0-in / 2-out device convention (initialiseWithDefaultDevices(0, 2)).
    class CountingStub final : public juce::AudioProcessor
    {
    public:
        CountingStub()
            : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        const juce::String getName() const override { return "CountingStub"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
        {
            blockSizes.push_back (b.getNumSamples());

            int64_t start = -1;
            if (auto* ph = getPlayHead())
                if (const auto pos = ph->getPosition(); pos.hasValue())
                    start = pos->getTimeInSamples().orFallback (-1);
            blockStarts.push_back (start);
        }
        using juce::AudioProcessor::processBlock;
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

        std::vector<int> blockSizes;
        std::vector<int64_t> blockStarts;
    };

    struct CallbackResult
    {
        std::vector<int> passes;      // one entry per processBlock call, in order
        std::vector<int64_t> starts;  // the play head's sample position seen by each pass
        juce::int64 transportAdvanced = 0;
        bool playingAfter = true;
    };

    // Builds a graph of { CountingStub -> audio output }, drives exactly one
    // device callback of `deviceBuffer` samples through a LoomAudioEngine set
    // to `modulationBlockSize`, and reports what happened. `configure` runs
    // on the transport before the callback (arrangement panel tests use it
    // to set a loop or a song end).
    CallbackResult runOneCallback (int deviceBuffer, int modulationBlockSize, bool withRoute = true,
                                   std::function<void (TransportState&)> configure = {})
    {
        constexpr double sampleRate = 44100.0;

        GraphModel model;
        model.getTransportState().setSampleRate (sampleRate);
        if (configure)
            configure (model.getTransportState());

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, deviceBuffer);
        graph.prepareToPlay (sampleRate, deviceBuffer);

        auto stubHolder = std::make_unique<CountingStub>();
        auto* stub = stubHolder.get();
        auto* stubNode = graph.addNode (std::move (stubHolder)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { stubNode->nodeID, ch }, { outNode->nodeID, ch } });

        SamplePreviewPlayer preview;
        preview.prepareToPlay (sampleRate);

        LoomAudioEngine engine (graph, model.getTransportState(), model.getModulationRouter(), preview);
        engine.setModulationBlockSize (modulationBlockSize);

        // Sub-blocking only applies while a route exists. A default route
        // (null sourceValue) is skipped safely by deliverBlock(); one call
        // makes the audio side claim the published snapshot.
        if (withRoute)
        {
            ModulationSnapshot snapshot;
            snapshot.count = 1;
            model.getModulationRouter().publish (std::move (snapshot));
            model.getModulationRouter().deliverBlock();
        }

        juce::AudioBuffer<float> out (2, deviceBuffer);
        out.clear();
        float* channels[2] = { out.getWritePointer (0), out.getWritePointer (1) };

        engine.audioDeviceIOCallbackWithContext (nullptr, 0, channels, 2, deviceBuffer, {});

        CallbackResult result;
        result.passes = stub->blockSizes;
        result.starts = stub->blockStarts;
        result.playingAfter = model.getTransportState().isPlaying();
        if (auto pos = model.getTransportState().getPosition())
            result.transportAdvanced = pos->getTimeInSamples().orFallback (0);

        graph.releaseResources();
        return result;
    }
}

/**
    Sub-block render pass (the removed spec 2026-08-29-sub-block-render-design (git history)).
    Drives LoomAudioEngine::audioDeviceIOCallbackWithContext directly against
    a real AudioProcessorGraph - no audio device - and checks how one device
    callback is carved into fixed-size passes.
*/
class LoomAudioEngineTests final : public juce::UnitTest
{
public:
    LoomAudioEngineTests() : juce::UnitTest ("LoomAudioEngine", "Loom") {}

    void runTest() override
    {
        beginTest ("a non-multiple device buffer is carved into full sub-blocks plus one remainder, summing to numSamples");
        {
            const auto r = runOneCallback (882, 128);
            expect (r.passes == std::vector<int> { 128, 128, 128, 128, 128, 128, 114 },
                    "882 with a 128-sample setting should give six 128s and a 114");
            expectEquals (std::accumulate (r.passes.begin(), r.passes.end(), 0), 882,
                          "the sub-block sizes must sum to the device buffer");
            expectEquals (r.transportAdvanced, (juce::int64) 882,
                          "the transport must advance by the whole device buffer across the callback");
        }

        beginTest ("a FeedbackDelay pass cap splits the callback even with no route and the setting off");
        {
            const auto r = runOneCallback (300, 0, false, [] (TransportState& t) { t.setMaxPassLength (128); });
            expect (r.passes == std::vector<int> { 128, 128, 44 }, "the cap alone must carve passes");
            expectEquals (r.transportAdvanced, (juce::int64) 300);
        }

        beginTest ("the setting 0 renders exactly one pass, byte-identical to the pre-sub-block behaviour");
        {
            const auto r = runOneCallback (882, 0);
            expect (r.passes == std::vector<int> { 882 }, "0 means off: one pass at the full device buffer");
            expectEquals (r.transportAdvanced, (juce::int64) 882);
        }

        // Arrangement panel. 44.1kHz at 147 BPM is exactly 18000 samples a
        // beat, so loop and song edges land on whole samples.
        beginTest ("a pass is clamped to end on loop end, and the next pass starts at loop start");
        {
            const auto r = runOneCallback (4096, 0, false, [] (TransportState& t)
            {
                t.setTempo (147.0);
                t.setSongRegion (true, 16.0, true, 0.0, 1.0);
                t.advance (18000 - 1000);   // 1000 samples before loop end
            });
            expect (r.passes == std::vector<int> { 1000, 3096 }, "split exactly at loop end");
            expect (r.starts == std::vector<int64_t> { 17000, 0 }, "the second pass must see loop start");
            expectEquals (r.transportAdvanced, (juce::int64) 3096);
        }

        beginTest ("a pass is clamped to end on song end, then the transport is stopped back at 0");
        {
            const auto r = runOneCallback (4096, 0, false, [] (TransportState& t)
            {
                t.setTempo (147.0);
                t.setSongRegion (true, 1.0, false, 0.0, 1.0);
                t.advance (18000 - 500);
            });
            expectEquals (r.passes.front(), 500, "the first pass must stop exactly on the song end");
            expectEquals (r.starts.front(), (int64_t) 17500);
            expect (! r.playingAfter, "song end must stop the transport");
            expectEquals (r.transportAdvanced, (juce::int64) 0, "and Stop returns to bar 1");
        }

        beginTest ("a pending seek lands at the start of the callback's first pass");
        {
            const auto r = runOneCallback (512, 0, false, [] (TransportState& t)
            {
                t.setTempo (147.0);
                t.requestSeekBeats (2.0);
            });
            expect (r.starts == std::vector<int64_t> { 36000 });
            expectEquals (r.transportAdvanced, (juce::int64) (36000 + 512));
        }
    }
};

static LoomAudioEngineTests loomAudioEngineTests;

} // namespace loom
