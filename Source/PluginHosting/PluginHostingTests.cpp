#include "PluginHost.h"
#include "PluginLoadPreparation.h"
#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    // Set by CMakeLists.txt via JUCE_PLUGIN_ARTEFACT_FILE on the
    // TestFixtures/LoomTestPlugin VST3 target — see the comment there.
    juce::String testPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }

    // The hosted plugin can expose more parameters than it declares (see the
    // DESIGN NOTE in runLoadFixtureTest()), so tests locate the one they
    // actually care about by name instead of assuming an index.
    const ParamDescriptor* findParamByName (const NodeDescriptor& desc, const juce::String& name)
    {
        for (const auto& p : desc.params)
            if (p.name == name)
                return &p;

        return nullptr;
    }

    // M11
    const PluginBusDescriptor* findBusByIndex (const NodeDescriptor& desc, int busIndex)
    {
        for (const auto& b : desc.pluginInputBuses)
            if (b.busIndex == busIndex)
                return &b;

        return nullptr;
    }

    const PortDescriptor* findPortByName (const NodeDescriptor& desc, const juce::String& name)
    {
        for (const auto& p : desc.ports)
            if (p.name == name)
                return &p;

        return nullptr;
    }
}

/**
    Offline, deterministic coverage of M5's plugin hosting (§5/§6.2) — no
    real audio device, no interactive file chooser, no manual GUI clicking.
    Loads the real LoomTestPlugin VST3 (TestFixtures/LoomTestPlugin) built as
    part of this same CMake configure, so this is exercising the actual
    AudioPluginFormatManager/VST3PluginFormat path end to end, not a mock.

    §8 M5's acceptance criterion "adjusting a mapped parameter in the
    plugin's own GUI updates the corresponding macro knob" is exercised via
    RangedAudioParameter::setValueNotifyingHost() directly on the live
    instance — the exact call LoomTestPluginEditor's SliderParameterAttachment
    makes when its slider is dragged (juce_ParameterAttachments.cpp), so this
    proves the real mechanism without needing pixel-level GUI automation.
*/
class PluginHostingTests final : public juce::UnitTest
{
public:
    PluginHostingTests() : juce::UnitTest ("PluginHosting", "Loom") {}

    void runTest() override
    {
        beginTest ("PluginHost::loadPlugin loads the real VST3 test fixture");
        runLoadFixtureTest();

        beginTest ("ProjectController::loadPlugin adds a PluginInstance node with correct ports/params");
        runLoadPluginNodeTest();

        beginTest ("syncPluginParams picks up a change made directly on the live parameter");
        runSyncPluginParamsTest();

        beginTest ("syncPluginParams ignores a modulated param's live value instead of stomping its cached base");
        runSyncPluginParamsIgnoresModulatedParamTest();

        beginTest ("showPluginGui/hidePluginGui drive the state-changed callback; removeNode is safe with an open editor");
        runPluginGuiLifecycleTest();

        beginTest ("finishInstantiatePlugin (the async bridge path's message-thread half) fills in the node "
                   "from an already-prepared load, same as instantiatePlugin");
        runFinishInstantiatePluginTest();

        beginTest ("undoing an instantiatePlugin reverts the node back to empty rather than removing it");
        runInstantiatePluginUndoTest();

        beginTest ("a plugin dropped from the catalogue is one undo step with its node, and undo reloads no other plugin");
        runDroppedPluginUndoTest();

        beginTest ("a full-rebuild undo/redo keeps every unchanged plugin instance, its editor, edges and live state");
        runFullRebuildUndoKeepsLivePluginsTest();

        // --- M11: sidechain / secondary plugin input buses ---
        beginTest ("setPluginBusEnabled adds/removes a port and reaches the live processor's actual channel count");
        runSetPluginBusEnabledTest();

        beginTest ("undo/redo round-trips a bus toggle through a full plugin reload");
        runSetPluginBusEnabledUndoRedoTest();

        beginTest ("a VST3 plugin's reported latency reaches getLatencySamples() (latency-compensation pass)");
        runLatencyReportedTest();
    }

private:
    void runLoadFixtureTest()
    {
        PluginHost host;
        const auto result = host.loadPlugin (testPluginPath(), "VST3", testSampleRate, testBlockSize);

        expect (result.instance != nullptr, "the fixture plugin should load: " + result.error);
        if (result.instance == nullptr)
            return;

        expectEquals (result.description.name, juce::String ("LoomTestPlugin"));

        // DESIGN NOTE: this is >= 1, not == 1, even though the fixture only
        // declares one parameter. First run asserted == 1 and failed — JUCE's
        // own VST3 client wrapper auto-adds a spec-mandated bypass parameter
        // to any plugin that doesn't declare one of its own
        // (juce_audio_plugin_client's VST3 wrapper), so the *hosted* plugin
        // legitimately exposes more parameters than its own source code
        // declares. Real finding, not a test bug: it's exactly why
        // buildPluginDescriptor()/syncPluginParams() locate a parameter by
        // id (== its live index) rather than ever assuming "index 0 is
        // whatever I declared first."
        expect (result.instance->getParameters().size() >= 1, "the fixture's own parameter should be present");
        expectEquals (result.instance->getTotalNumInputChannels(), 2);
        expectEquals (result.instance->getTotalNumOutputChannels(), 2);
    }

    void runLoadPluginNodeTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, { 10.0f, 20.0f });

        expect (result.id != invalidNodeId, "loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        const auto* desc = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (desc != nullptr, "the new node should be queryable through GraphModel");
        if (desc == nullptr)
            return;

        expect (desc->kind == NodeKind::PluginInstance);
        expectEquals (desc->pluginName, juce::String ("LoomTestPlugin"));
        expect (desc->pluginFormat == NodeDescriptor::Format::VST3);

        expectEquals (desc->ports.size(), (size_t) 2, "one Audio In + one Audio Out port; no MIDI (fixture doesn't accept it)");
        if (desc->ports.size() == 2)
        {
            expect (desc->ports[0].direction == PortDirection::In && desc->ports[0].kind == PortKind::Audio
                   && desc->ports[0].channels == 2);
            expect (desc->ports[1].direction == PortDirection::Out && desc->ports[1].kind == PortKind::Audio
                   && desc->ports[1].channels == 2);
        }

        // >= 1, not == 1 — see the DESIGN NOTE in runLoadFixtureTest(). Find
        // "Level" by name rather than assuming it's params[0].
        expect (! desc->params.empty(), "the fixture's own parameter should be present");
        const auto* levelParam = findParamByName (*desc, "Level");
        expect (levelParam != nullptr, "a param named \"Level\" should be in the descriptor");
        if (levelParam != nullptr)
        {
            expect (! levelParam->exposed, "params start unexposed until mapped");
            expectWithinAbsoluteError (levelParam->defaultValue, 0.5f, 1.0e-6f, "matches the fixture's declared default");
        }

        expect (controller.getGraphModel().getLiveProcessor (result.id) != nullptr,
               "a live AudioPluginInstance should be wired into the graph");
    }

    void runSyncPluginParamsTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId);
        const auto* levelParam = result.id != invalidNodeId ? findParamByName (result.descriptor, "Level") : nullptr;
        if (levelParam == nullptr)
            return;

        const auto paramId = levelParam->id;
        controller.mapParameter (result.id, paramId, true);

        // Nothing changed yet.
        expectEquals (controller.syncPluginParams().size(), (size_t) 0);

        // This is exactly what LoomTestPluginEditor's SliderParameterAttachment
        // calls when its slider is dragged (see class comment). paramId is the
        // live parameter's own index (see buildPluginDescriptor), so this
        // reaches the same "Level" parameter regardless of where the VST3
        // wrapper's auto-added bypass parameter landed.
        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.75f);

        const auto changes = controller.syncPluginParams();
        expectEquals (changes.size(), (size_t) 1, "exactly one exposed param changed");
        if (changes.size() == 1)
        {
            expectEquals (changes[0].nodeId, result.id);
            expectEquals (changes[0].paramId, paramId);
            expectWithinAbsoluteError (changes[0].value, 0.75f, 1.0e-3f);
        }

        expectWithinAbsoluteError (findParamByName (*controller.getGraphModel().getNodeDescriptor (result.id), "Level")->defaultValue,
                                   0.75f, 1.0e-3f,
                                   "the descriptor (what the frontend's macro knob reads) should reflect the new value");

        // Settled — nothing left to report.
        expectEquals (controller.syncPluginParams().size(), (size_t) 0);
    }

    /**
        Regression test for the modulation system's sync/router feedback
        loop: syncPluginParams() used to treat ANY live value that differed
        from the cached base as an external edit worth reporting (and, via
        setParam(), re-basing onto) - which is exactly wrong for a param
        that's a live modulation target, since ModulationRouter::
        deliverBlock() is *expected* to keep moving its live value away from
        the base every single block. Left unguarded, this ~30Hz poll would
        read that expected drift back through setParam() and stomp the
        cached base with it (and, since setParam() also reseeds
        ModulationRouter's own base cell whenever mappedControlPort is set,
        the next block's delivery would compound on top of an already-
        modulated base) - a runaway feedback loop, not a one-off glitch. This
        is what the "changing rate/waveform/amount doesn't seem to do
        anything" and "dragging a modulated knob behaves strangely" bug
        reports traced back to. See ProjectController::syncPluginParams's own
        comment for the fix (skip any param with mappedControlPort set).

        Doesn't need a real LFO/graph wiring to prove the guard: directly
        calling setValueNotifyingHost() on the live parameter is exactly what
        a plugin's own GUI does (see runSyncPluginParamsTest above) and
        exactly what ModulationRouter::deliverBlock() does too (both are just
        "the live value moved without going through setParam()") - the point
        of this test is that the *reason* it moved is irrelevant once the
        param is a modulation target; syncPluginParams() must ignore it
        either way.
    */
    void runSyncPluginParamsIgnoresModulatedParamTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId);
        const auto* levelParam = result.id != invalidNodeId ? findParamByName (result.descriptor, "Level") : nullptr;
        if (levelParam == nullptr)
            return;

        const auto paramId = levelParam->id;
        controller.mapParameter (result.id, paramId, true);

        const auto port = controller.setControlTarget (result.id, paramId, true);
        expect (port.has_value(), "Level (continuous, non-stepped) should be a valid modulation target");

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        processor->getParameters().getUnchecked (static_cast<int> (paramId))->setValueNotifyingHost (0.75f);

        expectEquals (controller.syncPluginParams().size(), (size_t) 0,
                      "a modulated param's live value diverging from its cached base is expected, not an "
                      "external edit to report");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (result.id);
        expectWithinAbsoluteError (findParamByName (*desc, "Level")->defaultValue, 0.5f, 1.0e-3f,
                                   "the cached base (Level's declared default) must not have been stomped by "
                                   "the live/modulated value");
    }

    /**
        Same regression as runSyncPluginParamsIgnoresModulatedParamTest above,
        for the second door into the identical hazard: a MIDI Learn mapping
        onto a CONTINUOUS target (M-MIDI.5) has no mappedControlPort at all
        (see GraphModel::MidiModulationRoute's own comment), so the guard
        above alone doesn't cover it - it needs its own
        GraphModel::isMidiModulationTarget check in syncPluginParams(). Left
        unguarded, this reproduced as "MIDI Learn on a plugin knob makes the
        knob keep moving by itself in the last direction the physical knob
        was turned" - every ~30Hz poll tick re-based the cached value onto
        the just-delivered modulated sample, so the next block's delivery
        compounded on top of an already-modulated base, walking the param
        into its range clamp within a second or two of turning the physical
        controller.

        syncMidiModulationRoutes() alone is enough to make
        isMidiModulationTarget() true for this param - it doesn't require an
        actual audio block to have run (see GraphModel::setMidiModulationRoutes),
        so this test doesn't need a real MIDI device or ModulationRouter
        delivery either, same "the live value moved without going through
        setParam(), the reason doesn't matter" simplification the sibling
        test above already uses.
    */
    void runPluginGuiLifecycleTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId);
        if (result.id == invalidNodeId)
            return;

        std::vector<std::pair<NodeId, bool>> events;
        controller.setPluginGuiStateCallback ([&events] (NodeId id, bool visible) { events.emplace_back (id, visible); });

        expect (controller.showPluginGui (result.id), "the fixture has a real editor and should open");
        expectEquals (events.size(), (size_t) 1);
        if (! events.empty())
            expect (events.back().first == result.id && events.back().second == true);

        controller.hidePluginGui (result.id);
        expectEquals (events.size(), (size_t) 2);
        if (events.size() == 2)
            expect (events.back().first == result.id && events.back().second == false);

        // Re-showing reuses the same window/editor rather than creating a
        // second one — see PluginGuiManager::showEditor.
        expect (controller.showPluginGui (result.id));

        // The real hazard this guards against: removeNode() must close the
        // editor *before* destroying the live processor it points at, or the
        // AudioProcessorEditor is left referencing freed memory. Not
        // crashing here is the actual assertion.
        controller.removeNode (result.id);
        expect (controller.getGraphModel().getNodeDescriptor (result.id) == nullptr);

        // A closed/unknown node's GUI calls are safe no-ops.
        expect (! controller.showPluginGui (result.id));
        controller.hidePluginGui (result.id);
    }

    // PluginBridge's real async bridge path runs prepareLoadPlugin() on a
    // background thread, then finishInstantiatePlugin() on the message
    // thread with the result — see PluginInstantiationWorkerTests.cpp for
    // the background-thread half. This test drives just the message-thread
    // half directly (prepareLoadPlugin() called synchronously here stands in
    // for "the background phase already finished"), proving
    // finishInstantiatePlugin() fills in the node exactly like
    // instantiatePlugin() does.
    void runFinishInstantiatePluginTest()
    {
        ProjectController controller;
        PluginScanner scanner;

        const auto id = controller.addNode (NodeKind::PluginInstance, { 30.0f, 40.0f });

        auto prepared = prepareLoadPlugin (testPluginPath(), false, testSampleRate, testBlockSize, scanner);
        expect (prepared.error.isEmpty(), "setup: the scan should succeed: " + prepared.error);

        const auto result = controller.finishInstantiatePlugin (id, testPluginPath(), false, testSampleRate,
                                                                 testBlockSize, std::move (prepared));
        expect (result.id == id, "finishInstantiatePlugin must fill in the existing node, not mint a new one: "
                                 + result.error);
        if (result.id != id)
            return;

        const auto* filled = controller.getGraphModel().getNodeDescriptor (id);
        expect (filled != nullptr && filled->kind == NodeKind::PluginInstance);
        expectEquals (filled->pluginName, juce::String ("LoomTestPlugin"));
        expect (controller.getGraphModel().getLiveProcessor (id) != nullptr, "a live processor should now be wired in");
    }

    void runInstantiatePluginUndoTest()
    {
        ProjectController controller;

        const auto id = controller.addNode (NodeKind::PluginInstance, {});
        const auto result = controller.instantiatePlugin (id, testPluginPath(), false, testSampleRate, testBlockSize);
        expect (result.id == id, "setup: instantiatePlugin should succeed: " + result.error);
        if (result.id != id)
            return;

        expect (controller.canUndo());
        controller.undo (testSampleRate, testBlockSize);

        // Back to empty — same node id, no exception taken to removing it
        // outright, matching addNode(PluginInstance)'s own "empty node" shape.
        const auto* reverted = controller.getGraphModel().getNodeDescriptor (id);
        expect (reverted != nullptr, "undo should revert to the empty node, not remove it");
        if (reverted == nullptr)
            return;

        expect (reverted->kind == NodeKind::PluginInstance);
        expect (reverted->pluginIdentifier.isEmpty(), "instantiatePlugin's fill-in should be exactly one undo step");
        expect (controller.getGraphModel().getLiveProcessor (id) == nullptr);

        controller.redo (testSampleRate, testBlockSize);
        const auto* redone = controller.getGraphModel().getNodeDescriptor (id);
        expect (redone != nullptr && redone->pluginIdentifier.isNotEmpty(), "redo should bring the plugin back");
    }

    void runDroppedPluginUndoTest()
    {
        ProjectController controller;
        PluginScanner scanner;

        // Stands in for a plugin already in the project: must survive the undo.
        const auto other = controller.addNode (NodeKind::PluginInstance, {});
        const auto otherResult = controller.instantiatePlugin (other, testPluginPath(), false, testSampleRate, testBlockSize);
        expect (otherResult.id == other, "setup: instantiatePlugin should succeed: " + otherResult.error);
        const auto& graph = controller.getGraphModel();
        const auto* otherLive = graph.getLiveProcessor (other);

        const auto id = controller.addNode (NodeKind::PluginInstance, {});
        auto prepared = prepareLoadPlugin (testPluginPath(), false, testSampleRate, testBlockSize, scanner);
        const auto result = controller.finishInstantiatePlugin (id, testPluginPath(), false, testSampleRate,
                                                                 testBlockSize, std::move (prepared), true);
        expect (result.id == id, "the load should succeed: " + result.error);

        controller.undo (testSampleRate, testBlockSize);
        expect (! graph.containsNode (id), "one undo should remove the plugin node, not just empty it");
        expect (graph.containsNode (other), "one undo should stop at the drop");
        expect (graph.getLiveProcessor (other) == otherLive, "undoing a drop must not reload another plugin");

        controller.redo (testSampleRate, testBlockSize);
        const auto* redone = graph.getNodeDescriptor (id);
        expect (redone != nullptr && redone->pluginIdentifier.isNotEmpty(), "redo should bring the loaded plugin back");
        expect (graph.getLiveProcessor (id) != nullptr, "redo should bring its live processor back");
    }

    // A rename is neither a param/position step nor a node/edge add/remove,
    // so it takes undoOrRedo()'s full rebuild. That rebuild used to
    // re-instantiate every plugin in the project. Now an unchanged plugin
    // keeps its running instance: same pointer, editor still open, edges
    // rewired, and live state the tree never saw (a param moved on the
    // plugin itself, not yet polled back) left alone.
    void runFullRebuildUndoKeepsLivePluginsTest()
    {
        ProjectController controller;
        const auto a = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        const auto b = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (a.id != invalidNodeId && b.id != invalidNodeId, "setup: both loads should succeed");
        if (a.id == invalidNodeId || b.id == invalidNodeId)
            return;

        const auto& graph = controller.getGraphModel();
        const auto findAudioPort = [] (const NodeDescriptor& d, PortDirection dir) -> const PortDescriptor*
        {
            for (const auto& p : d.ports)
                if (p.kind == PortKind::Audio && p.direction == dir)
                    return &p;
            return nullptr;
        };
        const auto* aOut = findAudioPort (*graph.getNodeDescriptor (a.id), PortDirection::Out);
        const auto* bIn = findAudioPort (*graph.getNodeDescriptor (b.id), PortDirection::In);
        expect (aOut != nullptr && bIn != nullptr, "setup: the fixture has audio in/out ports");
        if (aOut == nullptr || bIn == nullptr)
            return;

        const auto edgeId = controller.connectEdge (a.id, aOut->id, b.id, bIn->id);
        expect (edgeId != invalidEdgeId, "setup: wiring A into B should succeed");

        const auto* levelParam = findParamByName (b.descriptor, "Level");
        expect (levelParam != nullptr);
        if (levelParam == nullptr)
            return;
        const auto levelIndex = static_cast<int> (levelParam->id);

        auto* liveA = graph.getLiveProcessor (a.id);
        auto* liveB = graph.getLiveProcessor (b.id);
        expect (liveA != nullptr && liveB != nullptr);
        if (liveA == nullptr || liveB == nullptr)
            return;

        std::vector<std::pair<NodeId, bool>> guiEvents;
        controller.setPluginGuiStateCallback ([&guiEvents] (NodeId id, bool visible) { guiEvents.emplace_back (id, visible); });
        expect (controller.showPluginGui (a.id), "setup: the fixture's editor should open");
        guiEvents.clear();

        // Moved on the plugin itself: the tree never hears about it.
        liveB->getParameters().getUnchecked (levelIndex)->setValue (0.7f);

        expect (controller.renameNode (a.id, "Renamed"));

        const auto checkKept = [&] (const juce::String& when)
        {
            expect (graph.getLiveProcessor (a.id) == liveA, when + ": plugin A must keep its live instance");
            expect (graph.getLiveProcessor (b.id) == liveB, when + ": plugin B must keep its live instance");
            expect (graph.getAllEdges().count (edgeId) == 1, when + ": the A -> B edge must come back");
            expectWithinAbsoluteError (liveB->getParameters().getUnchecked (levelIndex)->getValue(), 0.7f, 1.0e-3f,
                                       when + ": an untouched plugin's live state must not be reset");
            expect (guiEvents.empty(), when + ": a kept plugin's editor must stay open");
        };

        controller.undo (testSampleRate, testBlockSize);
        expect (graph.getNodeDescriptor (a.id)->name != "Renamed", "undo should revert the rename");
        checkKept ("undo");

        controller.redo (testSampleRate, testBlockSize);
        expectEquals (graph.getNodeDescriptor (a.id)->name, juce::String ("Renamed"));
        checkKept ("redo");
    }

    // --- M11: sidechain / secondary plugin input buses ---

    void runSetPluginBusEnabledTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "setup: loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        expect (controller.setPluginBusEnabled (result.id, 1, true), "enabling the fixture's sidechain bus should succeed");

        const auto* enabledDesc = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (enabledDesc != nullptr);
        if (enabledDesc == nullptr)
            return;

        expectEquals (enabledDesc->ports.size(), (size_t) 3, "a new \"Sidechain\" audio-in port should appear");
        const auto* sidechainPort = findPortByName (*enabledDesc, "Sidechain");
        expect (sidechainPort != nullptr);
        if (sidechainPort != nullptr)
        {
            expect (sidechainPort->direction == PortDirection::In && sidechainPort->kind == PortKind::Audio);
            expectEquals (sidechainPort->channels, 2);
        }

        const auto* enabledBus = findBusByIndex (*enabledDesc, 1);
        expect (enabledBus != nullptr && enabledBus->enabled, "pluginInputBuses should reflect the new state too");

        // Reaches the *live* processor, not just the cached descriptor —
        // same "don't just update metadata" bar setParam()'s own regression
        // test (runSetParamReachesLivePluginTest) already holds this file to.
        expectEquals (processor->getTotalNumInputChannels(), 4, "main (2) + sidechain (2) channels");

        expect (controller.setPluginBusEnabled (result.id, 1, false), "disabling it again should succeed");

        const auto* disabledDesc = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (disabledDesc != nullptr);
        if (disabledDesc != nullptr)
        {
            expectEquals (disabledDesc->ports.size(), (size_t) 2, "the port should disappear again");
            expect (findPortByName (*disabledDesc, "Sidechain") == nullptr);
        }
        expectEquals (processor->getTotalNumInputChannels(), 2);
    }

    void runSetPluginBusEnabledUndoRedoTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "setup: loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        expect (controller.setPluginBusEnabled (result.id, 1, true), "setup: enabling the sidechain bus should succeed");
        expectEquals (controller.getGraphModel().getNodeDescriptor (result.id)->ports.size(), (size_t) 3);

        // undo()/redo() both go through reloadLivePluginNodes() — a full
        // teardown and fresh PluginHost::loadPlugin() of this node, not just
        // an in-place descriptor edit. This is what actually proves the
        // persisted bus-enabled state round-trips: a fresh instance starts
        // with every non-main bus at its format's own default (disabled),
        // so if ProjectController::reloadLivePluginNodes didn't reapply it,
        // the reloaded live processor's channel count would silently regress
        // to 2 even though the descriptor still claims a 3rd port.
        controller.undo (testSampleRate, testBlockSize);
        const auto* reverted = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (reverted != nullptr);
        if (reverted != nullptr)
        {
            expectEquals (reverted->ports.size(), (size_t) 2, "undo should revert the bus toggle");
            expect (findBusByIndex (*reverted, 1) != nullptr && ! findBusByIndex (*reverted, 1)->enabled);
        }
        auto* revertedProcessor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (revertedProcessor != nullptr && revertedProcessor->getTotalNumInputChannels() == 2);

        controller.redo (testSampleRate, testBlockSize);
        const auto* redone = controller.getGraphModel().getNodeDescriptor (result.id);
        expect (redone != nullptr);
        if (redone != nullptr)
        {
            expectEquals (redone->ports.size(), (size_t) 3, "redo should reapply the bus toggle");
            expect (findBusByIndex (*redone, 1) != nullptr && findBusByIndex (*redone, 1)->enabled);
        }

        // The real point of this test: the *reloaded* live instance (a
        // brand-new PluginHost::loadPlugin() call, not the original one)
        // must actually have the sidechain bus enabled too.
        auto* redoneProcessor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (redoneProcessor != nullptr);
        if (redoneProcessor != nullptr)
            expectEquals (redoneProcessor->getTotalNumInputChannels(), 4,
                         "reloadLivePluginNodes must reapply persisted bus state onto the fresh instance");
    }

    // LoomTestPluginProcessor::prepareToPlay() reports a fixed 128 samples
    // (see its own comment). This is JUCE's own VST3PluginInstance code
    // relaying it, not anything Loom's PluginHosting layer implements
    // itself - the point of this test is proving that relay genuinely
    // reaches Loom's plugin-loading pipeline for a real fixture, since
    // AudioProcessorGraph's own automatic delay compensation (see
    // juce_AudioProcessorGraph.cpp) is only as good as what
    // getLatencySamples() actually reports for every node in the graph.
    void runLatencyReportedTest()
    {
        ProjectController controller;
        const auto result = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, {});
        expect (result.id != invalidNodeId, "loadPlugin should succeed: " + result.error);
        if (result.id == invalidNodeId)
            return;

        auto* processor = controller.getGraphModel().getLiveProcessor (result.id);
        expect (processor != nullptr);
        if (processor == nullptr)
            return;

        // Offline test - nothing has called prepareToPlay() yet, so the
        // fixture's own setLatencySamples(128) call hasn't run.
        expectEquals (processor->getLatencySamples(), 0, "no latency reported before prepareToPlay");

        processor->prepareToPlay (testSampleRate, testBlockSize);
        expectEquals (processor->getLatencySamples(), 128, "should match the fixture's fixed latency value");

        processor->releaseResources();
    }
};

static PluginHostingTests pluginHostingTests;

} // namespace loom
