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

    // Writes the play head's sample position, scaled, into every channel
    // while the transport plays. A captured sample therefore says which song
    // sample it came from. `latency` is only reported, never applied, so the
    // capture's latency skip shows up as a shifted first value.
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

    // Counts every sample it renders while playing, whatever the play head
    // says: material that never repeats, like a free-running oscillator.
    class CounterSource final : public juce::AudioPluginInstance
    {
    public:
        CounterSource() : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        const juce::String getName() const override { return "CounterSource"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        void prepareToPlay (double, int) override { counter = 0; }
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
        {
            b.clear();
            auto* ph = getPlayHead();
            const auto pos = ph != nullptr ? ph->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
            if (! pos.hasValue() || ! pos->getIsPlaying())
                return;
            for (int i = 0; i < b.getNumSamples(); ++i, ++counter)
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                    b.setSample (ch, i, (float) counter);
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
        int64_t counter = 0;
    };

    // PositionSource plus a MIDI Out and a Control Out. A note starts on
    // every beat for half a beat, and the Control cell carries the song
    // sample, scaled, like the audio.
    class EventSource final : public juce::AudioPluginInstance
    {
    public:
        EventSource() : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        const juce::String getName() const override { return "EventSource"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) override
        {
            b.clear();
            midi.clear();
            auto* ph = getPlayHead();
            const auto pos = ph != nullptr ? ph->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
            if (! pos.hasValue() || ! pos->getIsPlaying())
                return;

            const auto start = pos->getTimeInSamples().orFallback (0);
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const auto t = start + i;
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                    b.setSample (ch, i, (float) ((double) t * scale));
                if (cell != nullptr)
                    cell->samples[(size_t) i] = (float) ((double) t * scale);
                if (t % 22050 == 0)
                    midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), i);
                if (t % 22050 == 11025)
                    midi.addEvent (juce::MidiMessage::noteOff (1, 60), i);
            }
            if (cell != nullptr)
                cell->numSamples = b.getNumSamples();
        }
        using juce::AudioProcessor::processBlock;
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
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

        SourceValueBlock* cell = nullptr;
    };

    class FixedPlayHead final : public juce::AudioPlayHead
    {
    public:
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            info.setIsPlaying (playing);
            info.setPpqPosition (ppq);
            info.setBpm (bpm);
            return info;
        }

        bool playing = true;
        double ppq = 0.0;
        double bpm = 120.0;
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

    // planFreeze, a blocking render and commitFreeze: the bridge's flow with
    // no device to detach.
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
        runPlayerTest();
        runRenderTest();
        runPlayerRewireTest();
        runControllerTest();
        runSeamTest();
        runStretchTest();
        runMidiReplayTest();
        runEventRenderTest();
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

    void runPlayerTest()
    {
        beginTest ("the player loops its buffer locked to the transport");

        // 4 beats at 120 bpm and 44.1 kHz: 88200 samples, a ramp.
        constexpr int length = 88200;
        juce::AudioBuffer<float> audio (2, length);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < length; ++i)
                audio.setSample (ch, i, (float) i);

        FreezePlayerProcessor player (std::move (audio), 44100.0, 4.0, 4.0);
        FixedPlayHead head;
        player.setPlayHead (&head);
        player.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> out (2, 512);
        juce::MidiBuffer midi;

        // One beat into the loop. A start does not fade in.
        head.ppq = 5.0;
        player.processBlock (out, midi);
        expectEquals (out.getSample (0, 0), 22050.0f, "the first sample plays at full level");
        head.ppq = 5.0 + 512.0 / 22050.0;
        player.processBlock (out, midi);
        expectEquals (out.getSample (0, 0), (float) (22050 + 512), "song beat 5 plays loop sample 22050");
        expectEquals (out.getSample (1, 511), (float) (22050 + 1023));

        // Song beat 8 + 1 is beat 1 of the next pass.
        head.ppq = 9.0;
        player.processBlock (out, midi);
        head.ppq = 9.0 + 512.0 / 22050.0;
        player.processBlock (out, midi);
        expectEquals (out.getSample (0, 0), (float) (22050 + 512), "the loop repeats every 4 beats");

        // Before the start beat the phase still lines up.
        head.ppq = 1.0;
        player.processBlock (out, midi);
        head.ppq = 1.0 + 512.0 / 22050.0;
        player.processBlock (out, midi);
        expectEquals (out.getSample (0, 0), (float) (22050 + 512), "beat 1 is beat 5 a loop earlier");

        // Stopped: one declick ramp, then silence.
        head.playing = false;
        player.processBlock (out, midi);
        player.processBlock (out, midi);
        expectEquals (out.getMagnitude (0, 512), 0.0f, "silent once stopped");

        // Another tempo keeps the loop beat locked: covered with real
        // material by runStretchTest, since a ramp has no pitch to keep.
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

            // Sample k of the file is song sample 88200 + latency + k, which
            // wraps back to the loop start for the last `latency` samples.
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

    void runPlayerRewireTest()
    {
        beginTest ("a player takes over the target's outgoing wires and gives them back");

        GraphModel model;
        NodeDescriptor d;
        d.id = 1;
        d.kind = NodeKind::PluginInstance;
        d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addPluginNode (d, std::make_unique<PositionSource>());

        NodeDescriptor gain;
        gain.id = 2;
        gain.kind = NodeKind::Gain;
        gain.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        gain.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        gain.params.push_back ({ 1, "Gain", 0.0f, { -60.0f, 12.0f }, true });
        model.addNode (gain);

        const auto edge = model.connect (1, 1, 2, 1);
        expect (edge != invalidEdgeId);

        auto& graph = model.getAudioProcessorGraph();
        const auto sourceId = model.getFreezeSource (1)->graphId;
        const auto player = GraphModel::toFreezePlayerGraphNodeId (1);
        const auto outgoing = [&graph] (juce::AudioProcessorGraph::NodeID id)
        {
            int count = 0;
            for (const auto& connection : graph.getConnections())
                if (connection.source.nodeID == id)
                    ++count;
            return count;
        };
        expectEquals (outgoing (sourceId), 2);

        model.setFreezePlayer (1, std::make_unique<FreezePlayerProcessor> (juce::AudioBuffer<float> (2, 100), 44100.0, 0.0, 4.0));
        expect (model.hasFreezePlayer (1));
        expectEquals (outgoing (player), 2, "the wire now starts at the player");
        expectEquals (outgoing (sourceId), 0);

        model.setNodeFrozenBy (1, 1);
        expect (model.getLiveProcessor (1)->isSuspended(), "a frozen member is suspended");

        model.setFreezePlayer (1, nullptr);
        model.setNodeFrozenBy (1, invalidNodeId);
        expect (! model.hasFreezePlayer (1));
        expectEquals (outgoing (sourceId), 2, "the wire is back on the source");
        expect (! model.getLiveProcessor (1)->isSuspended());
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

        // Undo the two adds and the wire after the freeze, then the freeze.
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
    void runSeamTest()
    {
        beginTest ("material that never repeats wraps onto its true continuation, not a click");

        GraphModel model;
        model.getTransportState().setTempo (120.0);
        NodeDescriptor d;
        d.id = 1;
        d.kind = NodeKind::PluginInstance;
        d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addPluginNode (d, std::make_unique<CounterSource>());

        FreezeRenderSettings s;
        s.target = 1;
        s.file = tempTarget();
        s.sampleRate = 44100.0;
        s.startBeats = 0.0;
        s.lengthBeats = 4.0;

        FreezeRenderer renderer (model);
        const auto result = renderer.runBlocking (s, 0, 2);
        expect (result.ok, result.error);

        const auto audio = readWav (s.file);
        constexpr int length = 88200;
        const int seam = (int) std::lround (FreezeRenderer::seamSeconds * 44100.0);
        expectEquals (audio.getNumSamples(), length);

        // Pass two counts length..2*length-1, pass three starts at 2*length.
        expectEquals (audio.getSample (0, length - 1), (float) (2 * length - 1), "the loop ends on pass two");
        expectEquals (audio.getSample (0, 0), (float) (2 * length), "and wraps onto pass three's first sample");
        expectEquals (audio.getSample (1, seam + 10), (float) (length + seam + 10), "past the seam it is pass two again");

        float largestStep = 0.0f;
        for (int k = 1; k < seam; ++k)
            largestStep = juce::jmax (largestStep, std::abs (audio.getSample (0, k) - audio.getSample (0, k - 1)));
        expect (largestStep < (float) length * 0.01f, "the crossfade moves smoothly, largest step " + juce::String (largestStep));

        s.file.deleteFile();
    }

    // Zero crossings upward over [from, to) of channel 0, as a frequency.
    static double measuredFrequency (const juce::AudioBuffer<float>& audio, int from, int to, double rate)
    {
        int first = -1, last = -1, crossings = 0;
        for (int i = juce::jmax (1, from); i < to; ++i)
            if (audio.getSample (0, i - 1) < 0.0f && audio.getSample (0, i) >= 0.0f)
            {
                if (first < 0)
                    first = i;
                last = i;
                ++crossings;
            }
        return crossings > 1 ? (double) (crossings - 1) * rate / (double) (last - first) : 0.0;
    }

    void runStretchTest()
    {
        beginTest ("another tempo keeps the loop beat locked at its own pitch");

        // 4 beats at 120 bpm, 44.1 kHz. Beat 0 holds a 441 Hz tone (100
        // samples a cycle, so it fits the beat exactly), beats 1 to 4 are
        // silent.
        constexpr int length = 88200, beat = 22050;
        juce::AudioBuffer<float> audio (2, length);
        audio.clear();
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < beat; ++i)
                audio.setSample (ch, i, 0.5f * std::sin (juce::MathConstants<float>::twoPi * (float) i / 100.0f));

        for (const double bpm : { 90.0, 160.0, 120.0 * 1.0001 * 1.01 })
        {
            FreezePlayerProcessor player (juce::AudioBuffer<float> (audio), 44100.0, 4.0, 4.0);
            FixedPlayHead head;
            head.bpm = bpm;
            player.setPlayHead (&head);
            player.prepareToPlay (44100.0, 512);

            // One loop pass from the start beat, block by block.
            const int devicePerBeat = (int) std::lround (44100.0 * 60.0 / bpm);
            const int total = 4 * devicePerBeat;
            juce::AudioBuffer<float> rendered (2, total + 512);
            juce::AudioBuffer<float> out (2, 512);
            juce::MidiBuffer midi;
            for (int done = 0; done < total; done += 512)
            {
                head.ppq = 4.0 + (double) done * bpm / 60.0 / 44100.0;
                player.processBlock (out, midi);
                for (int ch = 0; ch < 2; ++ch)
                    rendered.copyFrom (ch, done, out, ch, 0, 512);
            }

            const auto label = juce::String (bpm, 2) + " bpm";
            const int margin = 2048;   // a grain and its search either side
            const double frequency = measuredFrequency (rendered, margin, devicePerBeat - margin, 44100.0);
            expectWithinAbsoluteError (frequency, 441.0, 441.0 * 0.01, "the tone keeps its pitch at " + label);

            const float toneRms = rendered.getRMSLevel (0, margin, devicePerBeat - 2 * margin);
            expectWithinAbsoluteError (toneRms, 0.5f / std::sqrt (2.0f), 0.05f, "and its level at " + label);

            const float silenceRms = rendered.getRMSLevel (0, devicePerBeat + margin, 2 * devicePerBeat);
            expect (silenceRms < 0.01f, "the tone stays on beat 0, not smeared over beat 1, at " + label);
        }
    }

    void runMidiReplayTest()
    {
        beginTest ("the player replays MIDI beat locked and releases what it holds");

        FreezeLoop loop;
        loop.audio.setSize (2, 88200);
        loop.audio.clear();
        loop.sampleRate = 44100.0;
        loop.startBeats = 4.0;
        loop.lengthBeats = 4.0;
        loop.midi = { { 0.0, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100) },
                      { 1.0, juce::MidiMessage::noteOff (1, 60) },
                      { 2.0, juce::MidiMessage::noteOn (2, 62, (juce::uint8) 90) },
                      { 3.5, juce::MidiMessage::noteOff (2, 62) } };

        for (const double bpm : { 120.0, 60.0 })
        {
            FreezePlayerProcessor player { FreezeLoop (loop) };
            FixedPlayHead head;
            head.bpm = bpm;
            player.setPlayHead (&head);
            player.prepareToPlay (44100.0, 512);

            juce::AudioBuffer<float> out (2, 512);
            juce::MidiBuffer midi;
            std::vector<std::pair<int64_t, juce::MidiMessage>> heard;
            const double samplesPerBeat = 44100.0 * 60.0 / bpm;

            // Five beats from the start beat: the loop and one beat past its wrap.
            for (int64_t clock = 0; clock < (int64_t) (5.0 * samplesPerBeat); clock += 512)
            {
                head.ppq = 4.0 + (double) clock / samplesPerBeat;
                player.processBlock (out, midi);
                for (const auto m : midi)
                    heard.emplace_back (clock + m.samplePosition, m.getMessage());
            }

            const auto label = juce::String (bpm) + " bpm";
            expectEquals ((int) heard.size(), 6, "four events, then the loop's first two again, at " + label);
            if (heard.size() == 6)
            {
                const double expected[] = { 0.0, 1.0, 2.0, 3.5, 4.0, 5.0 };
                for (size_t k = 0; k < 6; ++k)
                    expect (std::abs ((double) heard[k].first - expected[k] * samplesPerBeat) <= 1.0,
                            "event " + juce::String ((int) k) + " on its beat at " + label);
                expect (heard[2].second.isNoteOn() && heard[2].second.getChannel() == 2);
            }

            // Inside the held note on beat 2 of the next pass, stop: it is
            // released, once.
            head.ppq = 4.0 + 6.5;
            player.processBlock (out, midi);   // jumps onto beat 2.5: nothing held yet after the jump
            head.ppq = 4.0 + 6.0;
            player.processBlock (out, midi);   // jump back onto beat 2: the note starts
            bool started = false;
            for (const auto m : midi)
                started = started || m.getMessage().isNoteOn();
            expect (started, "a jump lands on the note's start");

            head.playing = false;
            player.processBlock (out, midi);
            int offs = 0;
            for (const auto m : midi)
                if (m.getMessage().isNoteOff() && m.getMessage().getNoteNumber() == 62)
                    ++offs;
            expectEquals (offs, 1, "stopping releases the held note at " + label);
            player.processBlock (out, midi);
            expect (midi.isEmpty(), "and only once");
        }
    }

    void runEventRenderTest()
    {
        beginTest ("a render records the target's MIDI Out and Control Out beside the audio");

        GraphModel model;
        model.getTransportState().setTempo (120.0);

        NodeDescriptor d;
        d.id = 1;
        d.kind = NodeKind::PluginInstance;
        d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        d.ports.push_back ({ 3, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
        auto source = std::make_unique<EventSource>();
        auto* raw = source.get();
        model.addPluginNode (d, std::move (source));

        const auto cells = model.getFreezeControlCells (1);
        expectEquals ((int) cells.size(), 1);
        raw->cell = cells.empty() ? nullptr : cells.front();
        expectEquals ((int) model.getFreezeMidiSources (1).size(), 1);

        FreezeRenderSettings s;
        s.target = 1;
        s.file = tempTarget();
        s.sampleRate = 44100.0;
        s.startBeats = 4.0;
        s.lengthBeats = 4.0;

        FreezeRenderer renderer (model);
        const auto result = renderer.runBlocking (s, 0, 2);
        expect (result.ok, result.error);
        expectEquals (result.numControlChannels, 1);
        expectEquals (result.numMidiEvents, 8);

        const auto events = FreezeRenderer::readMidiSidecar (s.file, 4.0);
        expectEquals ((int) events.size(), 8, "a note on every beat, off half a beat later");
        for (size_t k = 0; k < events.size(); ++k)
        {
            expectWithinAbsoluteError (events[k].beat, 0.5 * (double) k, 1.0e-4);
            expect (events[k].message.isNoteOn() == (k % 2 == 0));
        }

        const auto control = FreezeRenderer::readControlSidecar (s.file);
        expectEquals (control.getNumSamples(), 88200);
        bool controlMatches = control.getNumSamples() == 88200;
        for (int k = 0; k < control.getNumSamples() && controlMatches; ++k)
            controlMatches = std::abs (control.getSample (0, k) - (float) ((double) (88200 + k) * scale)) < 1.0e-6f;
        expect (controlMatches, "the Control recording is pass two, sample for sample");

        // The player stands in for the MIDI source too.
        model.setFreezePlayer (1, std::make_unique<FreezePlayerProcessor> (juce::AudioBuffer<float> (2, 100), 44100.0, 4.0, 4.0));
        expect (model.hasFreezePlayer (1));

        // A render with neither removes stale sidecars.
        model.setFreezePlayer (1, nullptr);
        GraphModel plain;
        plain.getTransportState().setTempo (120.0);
        NodeDescriptor p;
        p.id = 1;
        p.kind = NodeKind::PluginInstance;
        p.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        plain.addPluginNode (p, std::make_unique<PositionSource>());
        FreezeRenderer plainRenderer (plain);
        expect (plainRenderer.runBlocking (s, 0, 2).ok);
        expect (! FreezeRenderer::midiFileFor (s.file).existsAsFile(), "the stale MIDI sidecar is gone");
        expect (! FreezeRenderer::controlFileFor (s.file).existsAsFile(), "the stale Control sidecar is gone");

        s.file.deleteFile();
    }
};

static FreezeTests freezeTests;

} // namespace loom
