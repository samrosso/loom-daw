#include "FreezeRenderer.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "ProjectController.h"
#include "../Nodes/FreezeProcessors.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <memory>

namespace loom
{
namespace
{
    constexpr double scale = 1.0e-6;

    // Writes scaled play-head position, identifying song samples.
    // `latency` is reported only, never applied.
    class PositionSource final : public juce::AudioPluginInstance
    {
    public:
        explicit PositionSource (int latency = 0)
            : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
              reportedLatency (latency)
        {
            setLatencySamples (latency);
        }

        const juce::String getName() const override { return "PositionSource"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        void prepareToPlay (double, int) override { setLatencySamples (reportedLatency); }
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
        {
            b.clear();
            auto* ph = getPlayHead();
            const auto pos = ph != nullptr ? ph->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
            if (! pos.hasValue() || ! pos->getIsPlaying())
                return;

            const auto start = pos->getTimeInSamples().orFallback (0);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                for (int i = 0; i < b.getNumSamples(); ++i)
                    b.setSample (ch, i, (float) ((double) (start + i) * scale));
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

    private:
        int reportedLatency = 0;
    };

    juce::File tempTarget()
    {
        return juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getNonexistentChildFile ("LoomFreezeTest", ".wav");
    }

    juce::AudioBuffer<float> readWav (const juce::File& file)
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (new juce::FileInputStream (file), true));
        if (reader == nullptr)
            return {};
        juce::AudioBuffer<float> audio ((int) reader->numChannels, (int) reader->lengthInSamples);
        reader->read (&audio, 0, audio.getNumSamples(), 0, true, true);
        return audio;
    }

    bool contains (const std::vector<NodeId>& ids, NodeId id)
    {
        return std::find (ids.begin(), ids.end(), id) != ids.end();
    }

    // The bridge's freeze flow, without a device.
    bool freezeBlocking (ProjectController& c, NodeId target, int startBar, int bars,
                         juce::String& error, std::vector<juce::File>& files)
    {
        const auto plan = c.planFreeze (target, startBar, bars, error);
        if (! plan.has_value())
            return false;

        files.push_back (plan->file);

        FreezeRenderSettings s;
        s.target = target;
        s.file = plan->file;
        s.sampleRate = 44100.0;
        s.startBeats = plan->startBeats;
        s.lengthBeats = plan->lengthBeats;

        const auto result = c.getFreezeRenderer().runBlocking (s, 0, 2);
        if (! result.ok)
        {
            error = result.error;
            return false;
        }
        return c.commitFreeze (*plan, error);
    }
}

class FreezeTests final : public juce::UnitTest
{
public:
    FreezeTests() : juce::UnitTest ("SubgraphFreeze", "Loom") {}

    void runTest() override
    {
        runFreezeSetTest();
        runRenderTest();
        runControllerTest();
    }

private:
    void runFreezeSetTest()
    {
        beginTest ("the freeze set holds the target and only exclusive upstream");

        ProjectController c;
        const auto osc1 = c.addNode (NodeKind::Oscillator, { 0.0f, 0.0f });
        const auto osc2 = c.addNode (NodeKind::Oscillator, { 0.0f, 100.0f });
        const auto gain = c.addNode (NodeKind::Gain, { 200.0f, 0.0f });
        const auto other = c.addNode (NodeKind::Gain, { 200.0f, 200.0f });
        const auto lfoOnly = c.addNode (NodeKind::Lfo, { 0.0f, 300.0f });
        const auto lfoShared = c.addNode (NodeKind::Lfo, { 0.0f, 400.0f });

        expect (c.connectEdge (osc1, 2, gain, 1) != invalidEdgeId);
        expect (c.connectEdge (osc2, 2, gain, 1) != invalidEdgeId);

        const auto gainParam = c.getGraphModel().getNodeDescriptor (gain)->params[0].id;
        const auto otherParam = c.getGraphModel().getNodeDescriptor (other)->params[0].id;
        const auto gainControl = c.setControlTarget (gain, gainParam, true);
        const auto otherControl = c.setControlTarget (other, otherParam, true);
        expect (gainControl.has_value() && otherControl.has_value());

        expect (c.connectEdge (lfoOnly, 1, gain, gainControl->id) != invalidEdgeId);
        expect (c.connectEdge (lfoShared, 1, gain, gainControl->id) != invalidEdgeId);
        expect (c.connectEdge (lfoShared, 1, other, otherControl->id) != invalidEdgeId);

        const auto set = c.getGraphModel().computeFreezeSet (gain);
        expect (! set.empty() && set.front() == gain, "the target comes first");
        expect (contains (set, osc1) && contains (set, osc2), "both sources feed only the target");
        expect (contains (set, lfoOnly), "a modulator of the target alone is frozen with it");
        expect (! contains (set, lfoShared), "a modulator also driving another node stays live");
        expect (! contains (set, other));
        expectEquals ((int) set.size(), 4);
    }

    void runRenderTest()
    {
        beginTest ("the render keeps the second loop pass, minus the source latency");

        for (const int latency : { 0, 300 })
        {
            GraphModel model;
            model.getTransportState().setTempo (120.0);

            NodeDescriptor d;
            d.id = 1;
            d.kind = NodeKind::PluginInstance;
            d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
            model.addPluginNode (d, std::make_unique<PositionSource> (latency));

            const auto source = model.getFreezeSource (1);
            expect (source.has_value() && source->numChannels == 2);

            FreezeRenderSettings s;
            s.target = 1;
            s.file = tempTarget();
            s.sampleRate = 44100.0;
            s.startBeats = 4.0;
            s.lengthBeats = 4.0;

            FreezeRenderer renderer (model);
            const auto result = renderer.runBlocking (s, 0, 2);
            expect (result.ok, result.error);
            expectEquals (result.lengthSamples, 88200);
            expect (model.getAudioProcessorGraph().getNodeForId (GraphModel::freezeCaptureGraphNodeId()) == nullptr,
                    "the capture is gone afterwards");

            const auto audio = readWav (s.file);
            expectEquals (audio.getNumSamples(), 88200);
            expectEquals (audio.getNumChannels(), 2);

            // Sample k is song sample 88200 + latency + k, wrapping.
            bool allMatch = audio.getNumSamples() == 88200;
            for (int k = 0; k < audio.getNumSamples() && allMatch; ++k)
            {
                const int64_t songSample = 88200 + (int64_t) latency + k;
                const int64_t wrapped = songSample >= 176400 ? songSample - 88200 : songSample;
                allMatch = std::abs (audio.getSample (1, k) - (float) ((double) wrapped * scale)) < 1.0e-6f;
            }
            expect (allMatch, "every sample comes from the second pass at latency " + juce::String (latency));

            s.file.deleteFile();
        }
    }

    void runControllerTest()
    {
        beginTest ("freeze locks the set, survives a round trip, undoes and unfreezes");

        std::vector<juce::File> files;
        ProjectController c;
        const auto osc = c.addNode (NodeKind::Oscillator, { 0.0f, 0.0f });
        const auto gain = c.addNode (NodeKind::Gain, { 200.0f, 0.0f });
        const auto after = c.addNode (NodeKind::Gain, { 400.0f, 0.0f });
        expect (c.connectEdge (osc, 2, gain, 1) != invalidEdgeId);
        expect (c.connectEdge (gain, 2, after, 1) != invalidEdgeId);

        juce::String error;
        expect (! c.planFreeze (gain, 0, 0, error).has_value(), "zero bars is refused");
        expect (! c.planFreeze (c.addNode (NodeKind::Lfo, {}), 0, 1, error).has_value(), "no audio output is refused");

        error.clear();
        expect (freezeBlocking (c, gain, 1, 2, error, files), error);

        const auto& model = c.getGraphModel();
        const auto* target = model.getNodeDescriptor (gain);
        expect (target != nullptr && target->isFreezeTarget());
        expectEquals (target->freezeStartBar, 1);
        expectEquals (target->freezeBars, 2);
        expectEquals (target->freezeStartBeats, 4.0);
        expectEquals (target->freezeLengthBeats, 8.0);
        expect (c.isNodeFrozen (osc) && ! c.isNodeFrozen (after));
        expect (model.getLiveProcessor (osc)->isSuspended() && model.getLiveProcessor (gain)->isSuspended());
        expect (model.hasFreezePlayer (gain));

        // Locked: params, inbound wires, member outputs, deletes.
        const auto paramId = target->params[0].id;
        const auto before = target->params[0].defaultValue;
        c.setParam (gain, paramId, before + 3.0f);
        expectEquals (model.getNodeDescriptor (gain)->params[0].defaultValue, before, "a frozen param does not move");
        const auto spare = c.addNode (NodeKind::Oscillator, { 0.0f, 200.0f });
        expect (c.connectEdge (spare, 2, gain, 1) == invalidEdgeId, "no new input into a frozen node");
        expect (c.connectEdge (osc, 2, after, 1) == invalidEdgeId, "a member's output cannot leave the set");
        c.removeNode (osc);
        expect (model.getNodeDescriptor (osc) != nullptr, "a frozen node cannot be deleted");
        const auto spareGain = c.addNode (NodeKind::Gain, { 400.0f, 200.0f });
        expect (c.connectEdge (gain, 2, spareGain, 1) != invalidEdgeId, "the target's output stays free to wire");

        // Round trip.
        GraphModel reloaded;
        ProjectState state;
        expect (state.fromXmlString (c.dumpProjectXml()));
        state.loadInto (reloaded);
        const auto* back = reloaded.getNodeDescriptor (gain);
        expect (back != nullptr && back->isFreezeTarget() && back->freezeFile == target->freezeFile);
        expect (reloaded.getNodeDescriptor (osc)->frozenBy == gain);
        expect (reloaded.getLiveProcessor (osc)->isSuspended(), "a loaded frozen member comes back suspended");

        // Undo the post-freeze adds and wire, then freeze.
        for (int i = 0; i < 4; ++i)
            c.undo (44100.0, 512);
        expect (! c.isNodeFrozen (gain) && ! c.isNodeFrozen (osc), "undo unfreezes");
        expect (! model.getLiveProcessor (osc)->isSuspended() && ! model.hasFreezePlayer (gain));
        c.redo (44100.0, 512);
        expect (c.isNodeFrozen (gain) && c.isNodeFrozen (osc), "redo freezes again");
        expect (model.getLiveProcessor (osc)->isSuspended() && model.hasFreezePlayer (gain));

        expect (c.unfreezeNode (gain));
        expect (! c.isNodeFrozen (gain) && ! c.isNodeFrozen (osc));
        expect (! model.getLiveProcessor (gain)->isSuspended() && ! model.hasFreezePlayer (gain));
        expect (! c.unfreezeNode (gain), "unfreezing twice is refused");

        // A duplicate of a frozen node is never frozen.
        expect (freezeBlocking (c, gain, 0, 1, error, files), error);
        const auto copy = c.duplicateNode (gain, { 20.0f, 20.0f }, 44100.0, 512);
        expect (copy != invalidNodeId && ! c.isNodeFrozen (copy));

        for (const auto& f : files)
            f.deleteFile();
    }
};

static FreezeTests freezeTests;

} // namespace loom
