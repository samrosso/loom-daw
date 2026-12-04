#include "GraphModel.h"
#include "../App/LoomAudioEngine.h"
#include "../App/ProjectController.h"
#include "../Nodes/LfoProcessor.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <iostream>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace loom
{

namespace
{
    NodeDescriptor makeInputNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Input;
        d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        return d;
    }

    // Port/param ids match ProjectController::buildDescriptor's own Gain
    // case exactly, same precedent GraphModelTests.cpp already established
    // for testing GraphModel directly without going through ProjectController.
    NodeDescriptor makeGainNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Gain;
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        d.params.push_back ({ 1, "Gain", 0.8f, { 0.0f, 1.0f }, true });
        return d;
    }

    NodeDescriptor makeMixerNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Mixer;
        d.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 3, "Audio In 2", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        // dB fader pass: Level is dB now (0 = unity), not a raw 0..1 linear
        // gain — matches ProjectController::buildDescriptor's real Mixer
        // descriptor; this synthetic fixture only cares about topology/
        // timing, not the exact gain applied, but keeping it in sync avoids
        // a misleading stale range here.
        d.params.push_back ({ 1, "Level 1", 0.0f, { -60.0f, 3.0f }, true });
        d.params.push_back ({ 2, "Level 2", 0.0f, { -60.0f, 3.0f }, true });
        return d;
    }

    NodeDescriptor makeOutputNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Output;
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        return d;
    }

    // Port/param ids match ProjectController::buildDescriptor's NodeKind::Lfo
    // case exactly - mirrors GraphModelTests.cpp's own makeLfoNode. The two
    // test files don't share fixtures, so this is a deliberate duplicate,
    // not drift.
    NodeDescriptor makeLfoNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Lfo;
        d.ports.push_back ({ LfoProcessor::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
        d.ports.push_back ({ 2, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
        d.params.push_back ({ LfoProcessor::rateHzParamId, "Rate", 6.0f, { 0.01f, 20.0f }, true });
        d.params.push_back ({ LfoProcessor::waveformParamId, "Waveform", 0.0f, { 0.0f, 4.0f }, true, std::nullopt, true });
        d.params.push_back ({ LfoProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
        d.params.push_back ({ LfoProcessor::syncDivisionParamId, "Rate", 1.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
        return d;
    }
}

/**
    M10 (§8 "performance pass"): a deterministic, offline regression guard
    against an accidental O(n^2) creeping into GraphModel's edge-wiring path
    or its AudioProcessorGraph usage as a project's graph grows — not a
    micro-benchmark, and not exercised via manual listening (§2.3's own
    rule). Builds a genuinely wide/deep synthetic graph — one Input fanning
    out to ~128 Gain nodes, reduced back down through a binary tree of Mixer
    nodes into one Output — and asserts rendering it stays comfortably
    within a generous wall-clock bound.
*/
class PerformanceTests final : public juce::UnitTest
{
public:
    PerformanceTests() : juce::UnitTest ("Performance", "Loom") {}

    void runTest() override
    {
        beginTest ("rendering a wide/deep synthetic graph stays within a generous real-time-multiple bound");
        runWideGraphTest();

        beginTest ("An illegal cycle in a hand-corrupted project is rejected on batch restore");
        runIllegalCycleRejectedOnBatchRestoreTest();

        beginTest ("ProjectState::loadInto() completes quickly for a wide graph (P1 #3 regression guard)");
        runLoadIntoTimingTest();

        beginTest ("LoomAudioEngine's sub-block render loop stays within a generous real-time-multiple bound, on and off");
        runSubBlockRenderOverheadTest();

    }

private:
    //==========================================================================
    // Parallel audio graph rendering, Phase 0 (the removed spec 2026-11-09-parallel-audio-graph-design (git history)). Three reference shapes,
    // built through ProjectController so every node gets its real
    // descriptor, rendered through LoomAudioEngine::renderGraphPasses (the
    // device callback's own loop). Each run logs one "PERF" line to
    // loom.log; the spec records the numbers. Bounds are generous
    // regression guards, never tight budgets.

    static constexpr double perfSampleRate = 48000.0;
    static constexpr int perfBlockSize = 512;
    static constexpr int perfCallbacks = 200;

    void runWideGraphTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;
        constexpr int numLeaves = 128;
        constexpr int numBlocks = 200;

        GraphModel model;
        NodeId nextId = 1;
        int totalNodes = 0;

        const auto inputId = nextId++;
        model.addNode (makeInputNode (inputId));
        ++totalNodes;

        std::vector<std::pair<NodeId, PortId>> sources;
        sources.reserve (numLeaves);

        for (int i = 0; i < numLeaves; ++i)
        {
            const auto gainId = nextId++;
            model.addNode (makeGainNode (gainId));
            ++totalNodes;
            expect (model.connect (inputId, 1, gainId, 1) != invalidEdgeId, "input -> gain fan-out should connect");
            sources.push_back ({ gainId, 2 });
        }

        // Binary reduction tree: repeatedly pair up sources through a Mixer
        // node until exactly one remains.
        while (sources.size() > 1)
        {
            std::vector<std::pair<NodeId, PortId>> nextLevel;
            nextLevel.reserve ((sources.size() + 1) / 2);

            for (size_t i = 0; i < sources.size(); i += 2)
            {
                const auto mixerId = nextId++;
                model.addNode (makeMixerNode (mixerId));
                ++totalNodes;

                expect (model.connect (sources[i].first, sources[i].second, mixerId, 1) != invalidEdgeId,
                       "leaf/intermediate -> mixer input 1 should connect");

                if (i + 1 < sources.size())
                    expect (model.connect (sources[i + 1].first, sources[i + 1].second, mixerId, 3) != invalidEdgeId,
                           "leaf/intermediate -> mixer input 2 should connect");

                nextLevel.push_back ({ mixerId, 2 });
            }

            sources = std::move (nextLevel);
        }

        const auto outputId = nextId++;
        model.addNode (makeOutputNode (outputId));
        ++totalNodes;
        expect (model.connect (sources[0].first, sources[0].second, outputId, 1) != invalidEdgeId,
               "final mixer -> output should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (2, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        const auto start = juce::Time::getMillisecondCounterHiRes();

        for (int block = 0; block < numBlocks; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }

        const auto elapsedMs = juce::Time::getMillisecondCounterHiRes() - start;
        const auto audioDurationMs = numBlocks * (static_cast<double> (blockSize) / sampleRate) * 1000.0;

        graph.releaseResources();

        // Generous on purpose - this is a regression guard against a
        // pathological blowup, not a tight performance budget that would
        // make this test flaky on a loaded CI machine. Rendering ~260
        // trivial nodes should take a tiny fraction of the equivalent audio
        // duration; failing at 5x that duration means something is
        // structurally wrong, not just "this machine is a bit slow today".
        expect (elapsedMs < audioDurationMs * 5.0,
               "rendering " + juce::String (numBlocks) + " blocks through " + juce::String (totalNodes)
                   + " nodes took " + juce::String (elapsedMs, 1) + "ms, more than 5x the "
                   + juce::String (audioDurationMs, 1) + "ms of audio it represents");
    }

    void runIllegalCycleRejectedOnBatchRestoreTest()
    {
        // A hand-edited/corrupted .loomproj can contain an edge set
        // GraphModel::connect() would never have allowed - ProjectState::
        // connect() itself does no cycle validation at all (that gate lives
        // entirely in GraphModel), so three connect() calls forming a cycle is
        // exactly the shape a corrupted file's Edge children would take.
        // loadInto() must still reject them, just via one batch Tarjan pass
        // instead of one per restored edge (see
        // GraphModel::rejectIllegalCyclesAfterBatchRestore).
        ProjectState state;
        state.addNode (makeGainNode (1));
        state.addNode (makeGainNode (2));
        state.addNode (makeGainNode (3));

        // 1 -> 2 -> 3 -> 1: a 3-node cycle with no FeedbackDelay anywhere in
        // it, illegal per §4.2.
        state.connect (101, 1, 2, 2, 1);
        state.connect (102, 2, 2, 3, 1);
        state.connect (103, 3, 2, 1, 1);

        GraphModel model;
        state.loadInto (model);

        expectEquals ((int) model.getAllNodes().size(), 3,
                      "all three nodes should still load - only the illegal edges are rejected");
        expect (model.containsEdge (101) && model.containsEdge (102),
                "1->2 and 2->3 close no loop on their own and must stay");
        expect (! model.containsEdge (103), "edge 3->1, restored last, closes the cycle and must be rejected");
    }

    void runLoadIntoTimingTest()
    {
        // Regression guard closing a real gap: the wide-graph fixture above
        // only times steady-state graph.processBlock() rendering -
        // ProjectState::loadInto() (the exact cost P1 #3 fixed - previously a
        // full Tarjan rebuild per restored edge, O(E x (V+E))) was entirely
        // outside any timed region. Reuses this file's own node builders and
        // topology so both tests describe the same reference shape.
        constexpr int numLeavesForTiming = 128;

        ProjectState state;
        NodeId nextId = 1;
        EdgeId nextEdgeIdForFixture = 1;

        const auto inputId = nextId++;
        state.addNode (makeInputNode (inputId));

        std::vector<std::pair<NodeId, PortId>> sources;
        sources.reserve (numLeavesForTiming);

        for (int i = 0; i < numLeavesForTiming; ++i)
        {
            const auto gainId = nextId++;
            state.addNode (makeGainNode (gainId));
            state.connect (nextEdgeIdForFixture++, inputId, 1, gainId, 1);
            sources.push_back ({ gainId, 2 });
        }

        while (sources.size() > 1)
        {
            std::vector<std::pair<NodeId, PortId>> nextLevel;
            nextLevel.reserve ((sources.size() + 1) / 2);

            for (size_t i = 0; i < sources.size(); i += 2)
            {
                const auto mixerId = nextId++;
                state.addNode (makeMixerNode (mixerId));

                state.connect (nextEdgeIdForFixture++, sources[i].first, sources[i].second, mixerId, 1);

                if (i + 1 < sources.size())
                    state.connect (nextEdgeIdForFixture++, sources[i + 1].first, sources[i + 1].second, mixerId, 3);

                nextLevel.push_back ({ mixerId, 2 });
            }

            sources = std::move (nextLevel);
        }

        const auto outputId = nextId++;
        state.addNode (makeOutputNode (outputId));
        state.connect (nextEdgeIdForFixture++, sources[0].first, sources[0].second, outputId, 1);

        GraphModel model;

        const auto start = juce::Time::getMillisecondCounterHiRes();
        state.loadInto (model);
        const auto elapsedMs = juce::Time::getMillisecondCounterHiRes() - start;

        // Generous on purpose, same philosophy as runWideGraphTest's own bound
        // - a regression guard against a pathological blowup (e.g. a future
        // change reintroducing a per-edge Tarjan rebuild), not a tight
        // performance budget that would make this flaky on a loaded CI machine.
        expect (elapsedMs < 200.0,
               "loading " + juce::String ((int) model.getAllNodes().size()) + " nodes / "
                   + juce::String ((int) model.getAllEdges().size()) + " edges took "
                   + juce::String (elapsedMs, 1) + "ms - possible O(E x (V+E)) regression in loadInto()'s cycle check");
    }

    // Builds the SAME wide/deep synthetic graph runWideGraphTest builds
    // (one Input fanned to numLeaves Gain nodes, reduced through a Mixer
    // binary tree to one Output) PLUS real Control-rate modulation routes
    // on top: numLfos Lfo nodes, each fanned out to targetsPerLfo Gain
    // nodes' own Gain param via setControlTarget/connect - the same
    // pattern GraphModelTests.cpp's own modulation tests use. Without any
    // live routes ModulationRouter::deliverBlock()'s cost is near zero, so
    // this is what makes the measurement below mean anything about the
    // sub-block loop's real per-pass overhead. Wires a real LoomAudioEngine
    // around the result (same "construct engine, drive
    // audioDeviceIOCallbackWithContext offline" pattern
    // Source/App/LoomAudioEngineTests.cpp already establishes) and drives
    // numCallbacks device callbacks at the given modulationBlockSize,
    // returning the wall-clock elapsed milliseconds.
    double runEngineCallbacks (double sampleRate, int deviceBufferSize, int numLeaves, int numLfos,
                               int targetsPerLfo, int numCallbacks, int modulationBlockSize)
    {
        GraphModel model;
        model.getTransportState().setSampleRate (sampleRate);
        NodeId nextId = 1;

        const auto inputId = nextId++;
        model.addNode (makeInputNode (inputId));

        std::vector<std::pair<NodeId, PortId>> sources;
        sources.reserve ((size_t) numLeaves);
        std::vector<NodeId> gainIds;
        gainIds.reserve ((size_t) numLeaves);

        for (int i = 0; i < numLeaves; ++i)
        {
            const auto gainId = nextId++;
            model.addNode (makeGainNode (gainId));
            expect (model.connect (inputId, 1, gainId, 1) != invalidEdgeId, "input -> gain fan-out should connect");
            sources.push_back ({ gainId, 2 });
            gainIds.push_back (gainId);
        }

        while (sources.size() > 1)
        {
            std::vector<std::pair<NodeId, PortId>> nextLevel;
            nextLevel.reserve ((sources.size() + 1) / 2);

            for (size_t i = 0; i < sources.size(); i += 2)
            {
                const auto mixerId = nextId++;
                model.addNode (makeMixerNode (mixerId));
                expect (model.connect (sources[i].first, sources[i].second, mixerId, 1) != invalidEdgeId,
                       "leaf/intermediate -> mixer input 1 should connect");

                if (i + 1 < sources.size())
                    expect (model.connect (sources[i + 1].first, sources[i + 1].second, mixerId, 3) != invalidEdgeId,
                           "leaf/intermediate -> mixer input 2 should connect");

                nextLevel.push_back ({ mixerId, 2 });
            }

            sources = std::move (nextLevel);
        }

        const auto outputId = nextId++;
        model.addNode (makeOutputNode (outputId));
        expect (model.connect (sources[0].first, sources[0].second, outputId, 1) != invalidEdgeId,
               "final mixer -> output should connect");

        // Real modulation routes: several Lfo sources, each modulating
        // several Gain nodes' Gain param - see this method's own comment.
        int gainIndex = 0;
        for (int lfo = 0; lfo < numLfos; ++lfo)
        {
            const auto lfoId = nextId++;
            model.addNode (makeLfoNode (lfoId));

            for (int t = 0; t < targetsPerLfo && gainIndex < (int) gainIds.size(); ++t, ++gainIndex)
            {
                const auto targetGainId = gainIds[(size_t) gainIndex];
                const auto port = model.setControlTarget (targetGainId, 1, true);
                expect (port.has_value(), "setControlTarget should succeed enabling a Control port on a Gain node");
                if (port.has_value())
                    expect (model.connect (lfoId, LfoProcessor::modOutPortId, targetGainId, port->id) != invalidEdgeId,
                           "lfo -> gain Control route should connect");
            }
        }

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (2, 2, sampleRate, deviceBufferSize);
        graph.prepareToPlay (sampleRate, deviceBufferSize);

        SamplePreviewPlayer preview;
        preview.prepareToPlay (sampleRate);

        LoomAudioEngine engine (graph, model.getTransportState(), model.getModulationRouter(), preview);
        engine.setModulationBlockSize (modulationBlockSize);

        juce::AudioBuffer<float> out (2, deviceBufferSize);
        float* channels[2] = { out.getWritePointer (0), out.getWritePointer (1) };

        const auto start = juce::Time::getMillisecondCounterHiRes();

        for (int cb = 0; cb < numCallbacks; ++cb)
        {
            out.clear();
            engine.audioDeviceIOCallbackWithContext (nullptr, 0, channels, 2, deviceBufferSize, {});
        }

        const auto elapsedMs = juce::Time::getMillisecondCounterHiRes() - start;

        graph.releaseResources();
        return elapsedMs;
    }

    /**
        Finding 1 fix from the sub-block-render plan's final whole-branch
        review: the plan's own "final full-system verification" promised
        this file would quantify the sub-block render loop's per-pass
        overhead, but runWideGraphTest above drives graph.processBlock()
        directly - it structurally never sees LoomAudioEngine's sub-block
        loop at all. This test drives a real LoomAudioEngine instead (see
        runEngineCallbacks above), comparing setModulationBlockSize(0)
        (off - one pass per callback, the pre-plan behaviour) against
        setModulationBlockSize(128) (the shipped default), on the same
        wide/deep graph shape runWideGraphTest uses plus real modulation
        routes so router.deliverBlock() has genuine work to do. Same
        generous-bound philosophy as runWideGraphTest's own 5x bound above
        - a regression guard against a pathological blowup, not a tight
        performance budget that would flake on a loaded CI machine. The
        128 setting gets a looser bound than the off setting since it
        genuinely does more work by design (transport.advance()/
        router.deliverBlock() run once per sub-block instead of once per
        callback - roughly 7x more often at 882/128).
    */
    void runSubBlockRenderOverheadTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int deviceBufferSize = 882;   // matches the shipped default's own reference device buffer
        constexpr int numLeaves = 128;
        constexpr int numLfos = 8;
        constexpr int targetsPerLfo = 4;
        constexpr int numCallbacks = 200;   // matches runWideGraphTest's own numBlocks

        const auto elapsedOffMs = runEngineCallbacks (sampleRate, deviceBufferSize, numLeaves, numLfos, targetsPerLfo,
                                                       numCallbacks, 0);
        const auto elapsedSubBlockedMs = runEngineCallbacks (sampleRate, deviceBufferSize, numLeaves, numLfos,
                                                             targetsPerLfo, numCallbacks, 128);

        const auto audioDurationMs = numCallbacks * (static_cast<double> (deviceBufferSize) / sampleRate) * 1000.0;
        const auto ratio = elapsedOffMs > 0.0 ? elapsedSubBlockedMs / elapsedOffMs : 0.0;

        expect (elapsedOffMs < audioDurationMs * 5.0,
               "modulation block OFF: rendering " + juce::String (numCallbacks) + " callbacks through "
                   + juce::String (numLeaves) + " Gain nodes / " + juce::String (numLfos) + " Lfo sources took "
                   + juce::String (elapsedOffMs, 1) + "ms, more than 5x the " + juce::String (audioDurationMs, 1)
                   + "ms of audio it represents");

        // Looser bound than the off setting above - sub-blocking at 128
        // genuinely reruns transport.advance()/router.deliverBlock() up to
        // ~7x more often per callback by design, not by accident. 15x is
        // still generous relative to that ~7x, leaving headroom for normal
        // machine variance while still catching a pathological blowup. The
        // overhead ratio vs. off is folded into the failure message so a
        // human can sanity-check it later even without re-running the test.
        expect (elapsedSubBlockedMs < audioDurationMs * 15.0,
               "modulation block 128: rendering " + juce::String (numCallbacks) + " callbacks took "
                   + juce::String (elapsedSubBlockedMs, 1) + "ms, more than 15x the " + juce::String (audioDurationMs, 1)
                   + "ms of audio it represents (overhead ratio vs. off: " + juce::String (ratio, 2) + "x - "
                   + juce::String (elapsedOffMs, 1) + "ms off, " + juce::String (elapsedSubBlockedMs, 1) + "ms at 128)");
    }
};

static PerformanceTests performanceTests;

} // namespace loom
