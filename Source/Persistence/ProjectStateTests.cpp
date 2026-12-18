#include "ProjectState.h"
#include "ProjectStateIds.h"
#include "../Graph/GraphModel.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/NodeTraitsSupport.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/DelayProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/NoiseModulatorProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <set>

namespace loom
{

namespace
{
    // Ids match ProjectController::buildDescriptor's Gain case.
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
}

class ProjectStateTests final : public juce::UnitTest
{
public:
    ProjectStateTests() : juce::UnitTest ("ProjectState", "Loom") {}

    void runTest() override
    {
        beginTest ("Indexed mutators (setNodePosition/setParam/setEdgeAmount) write to the correct node/edge");
        runIndexedMutatorsRoundtripTest();

        beginTest ("Undoing a node removal restores its index entry, not just the tree child");
        runUndoResurrectsIndexEntryTest();

        beginTest ("Gain units pass: an old project's linear gains load as dB, Group mirrors follow, a dB save is untouched");
        runLinearGainMigrationTest();

        beginTest ("Legacy params: CurveLfo/Noise synced Rate index loads as beats, Delay Dry/Wet loads as Mix");
        runSyncLengthAndNameMigrationTest();

        beginTest ("Sampler: a node saved before the added params gets them back at their defaults");
        runMissingSamplerParamsTest();

        beginTest ("Envelope: a node saved before Velocity gets it at 0");
        {
            NodeDescriptor e;
            e.id = 1;
            e.kind = NodeKind::Envelope;
            e.params.push_back ({ EnvelopeProcessor::sustainLevelParamId, "Sustain", 0.5f, { 0.0f, 1.0f }, true });
            ProjectState saved;
            saved.addNode (e);

            auto tree = juce::ValueTree::fromXml (saved.toXmlString());
            expectEquals (ProjectState::migrateLegacyParams (tree), 1, "Velocity is backfilled");
            expectEquals (ProjectState::migrateLegacyParams (tree), 0, "a second pass is a no-op");
            bool found = false;
            for (const auto& node : tree)
                if (node.getType() == VT::Node)
                    found = node.getChildWithProperty (VT::paramId, (int) EnvelopeProcessor::velocityParamId).isValid();
            expect (found, "the Velocity param exists");
        }

        beginTest ("Old Saturation: loads as the current Saturation in Soft mode, every reference renumbered");
        runRetiredSaturationMigrationTest();

        beginTest ("Mixer port collision: the mod port moves off the input id, edges follow by source kind");
        runMixerPortCollisionTest();

        beginTest ("Switch Sequence steps: free lengths round-trip, steps saved in Grid units load as beats");
        runSwitchStepLengthMigrationTest();

        beginTest ("Meter display params are view state: saved, never an undo step");
        runMeterViewStateParamTest();

        beginTest ("Seven-view Meter: views remap to five, Spectrogram opens as Spectrum Sono, ranges and missing params fixed");
        runMeterSevenViewMigrationTest();
    }

private:
    void runMeterViewStateParamTest()
    {
        NodeDescriptor meter;
        meter.id = 7;
        meter.kind = NodeKind::Meter;
        meter.params.push_back ({ kMeterViewParamId, "View", 0.0f, { 0.0f, 6.0f }, false });
        meter.params.push_back ({ kMeterScaleParamId, "Scale", 0.0f, { 0.0f, 3.0f }, false });

        ProjectState state;
        state.addNode (meter);
        state.undo();   // undo the add, then redo
        expect (! state.canUndo(), "the add must be the only undo step");
        state.redo();
        expect (state.canUndo(), "redo brings the add back");

        state.setParam (7, kMeterViewParamId, 3.0f);
        state.setParam (7, kMeterScaleParamId, 2.0f);
        state.undo();
        expect (! state.canUndo(), "two display param writes must add no undo step: one undo removes the add");

        state.redo();
        GraphModel model;
        state.loadInto (model);
        const auto* node = model.getNodeDescriptor (7);
        expect (node != nullptr && node->params.size() == 2, "meter node reloads");
        if (node != nullptr && node->params.size() == 2)
        {
            expectEquals (node->params[0].defaultValue, 3.0f, "View is saved");
            expectEquals (node->params[1].defaultValue, 2.0f, "Scale is saved");
        }

        // The same id on Gain stays undoable.
        ProjectState other;
        auto gain = makeGainNode (8);
        gain.params.push_back ({ kMeterViewParamId, "Fake", 0.0f, { 0.0f, 6.0f }, true });
        other.addNode (gain);
        other.setParam (8, kMeterViewParamId, 1.0f);
        other.undo();
        expect (other.canUndo(), "a non-Meter param at id 603 is still an undo step");
    }

    // An old Meter <Node> holding `view`. Old ranges.
    static juce::ValueTree makeSevenViewMeter (NodeId id, float view)
    {
        juce::ValueTree node { VT::Node };
        node.setProperty (VT::id, (int) id, nullptr);
        node.setProperty (VT::kind, (int) NodeKind::Meter, nullptr);
        const auto param = [] (uint32_t pid, float value, float end)
        {
            juce::ValueTree p { VT::Param };
            p.setProperty (VT::paramId, (int) pid, nullptr);
            p.setProperty (VT::paramDefault, (double) value, nullptr);
            p.setProperty (VT::paramReset, 0.0, nullptr);
            p.setProperty (VT::paramRangeStart, 0.0, nullptr);
            p.setProperty (VT::paramRangeEnd, (double) end, nullptr);
            p.setProperty (VT::paramStepped, true, nullptr);
            return p;
        };
        node.appendChild (param (kMeterViewParamId, view, 6.0f), nullptr);
        node.appendChild (param (kMeterSpectrumShapeParamId, 1.0f, 1.0f), nullptr);
        return node;
    }

    void runMeterSevenViewMigrationTest()
    {
        juce::ValueTree root { "Root" };
        // Old views: Level, Spectrum, Spectrogram, Loudness, Scope, Correlation, Gonio.
        const float expected[] = { 0, 1, 1, 2, 4, 3, 3 };
        for (int v = 0; v < 7; ++v)
            root.appendChild (makeSevenViewMeter ((NodeId) (10 + v), (float) v), nullptr);

        expectEquals (ProjectState::migrateMeterParams (root), 7, "every old Meter is brought up to date");
        expectEquals (ProjectState::migrateMeterParams (root), 0, "a second pass is a no-op");

        NodeDescriptor current;
        current.kind = NodeKind::Meter;
        nodeKindTraits (NodeKind::Meter).buildDescriptor (current);

        for (int v = 0; v < 7; ++v)
        {
            const auto node = root.getChild (v);
            float view = -1.0f, viewEnd = -1.0f, shape = -1.0f, shapeEnd = -1.0f;
            int params = 0;
            for (const auto& child : node)
            {
                if (child.getType() != VT::Param)
                    continue;
                ++params;
                const auto pid = (uint32_t) (int) child.getProperty (VT::paramId);
                if (pid == kMeterViewParamId)
                {
                    view = (float) (double) child.getProperty (VT::paramDefault);
                    viewEnd = (float) (double) child.getProperty (VT::paramRangeEnd);
                }
                else if (pid == kMeterSpectrumShapeParamId)
                {
                    shape = (float) (double) child.getProperty (VT::paramDefault);
                    shapeEnd = (float) (double) child.getProperty (VT::paramRangeEnd);
                }
            }
            expectEquals (view, expected[v], "old view " + juce::String (v) + " remaps");
            expectEquals (viewEnd, 4.0f, "View range is 0..4");
            expectEquals (shapeEnd, 2.0f, "Shape range is 0..2");
            expectEquals (shape, v == 2 ? 2.0f : 1.0f, "only the old Spectrogram opens as Sono; Bars stays Bars");
            expectEquals (params, (int) current.params.size(), "missing params appended");
        }
    }

    void runIndexedMutatorsRoundtripTest()
    {
        // Mutations by id must land on the right node.
        ProjectState state;
        state.addNode (makeGainNode (1));
        state.addNode (makeGainNode (2));
        state.addNode (makeGainNode (3));

        state.setNodePosition (2, { 10.0f, 20.0f });
        state.setParam (3, 1, 0.42f);

        state.connect (501, 1, 2, 2, 1);
        state.connect (502, 2, 2, 3, 1);
        state.setEdgeAmount (501, 0.6f);
        state.setEdgeAmount (502, -0.3f);

        GraphModel model;
        state.loadInto (model);

        const auto* node2 = model.getNodeDescriptor (2);
        expect (node2 != nullptr, "node 2 should exist after reload");
        if (node2 != nullptr)
            expect (node2->canvasPosition.x == 10.0f && node2->canvasPosition.y == 20.0f,
                   "setNodePosition(2, ...) must move node 2, not node 1 or 3");

        const auto* node3 = model.getNodeDescriptor (3);
        expect (node3 != nullptr && ! node3->params.empty() && node3->params[0].defaultValue == 0.42f,
               "setParam(3, ...) must set node 3's param, not node 1 or 2's");

        const auto* edge501 = model.getEdge (501);
        const auto* edge502 = model.getEdge (502);
        expect (edge501 != nullptr && edge501->amount == 0.6f, "setEdgeAmount(501, ...) must set edge 501's amount");
        expect (edge502 != nullptr && edge502->amount == -0.3f,
               "setEdgeAmount(502, ...) must set edge 502's amount, not edge 501's");
    }

    void runUndoResurrectsIndexEntryTest()
    {
        // UndoManager bypasses the index bookkeeping.
        // undo() and redo() must rebuild the indices.
        ProjectState state;
        state.addNode (makeGainNode (1));
        state.addNode (makeGainNode (2));

        state.removeNode (1);
        state.undo();   // node 1 returns, indexed

        state.setNodePosition (1, { 55.0f, 66.0f });

        GraphModel model;
        state.loadInto (model);

        const auto* node1 = model.getNodeDescriptor (1);
        expect (node1 != nullptr, "node 1 should be restored by undo");
        if (node1 != nullptr)
            expect (node1->canvasPosition.x == 55.0f && node1->canvasPosition.y == 66.0f,
                   "setNodePosition after undoing a removal must actually persist - "
                   "a stale/missing index entry would silently no-op this");
    }

    void runMixerPortCollisionTest()
    {
        // Input 3 later took Level 2 Mod's id.
        NodeDescriptor mixer;
        mixer.id = 1;
        mixer.kind = NodeKind::Mixer;
        nodeKindTraits (NodeKind::Mixer).buildDescriptor (mixer);
        mixer.ports.push_back ({ 4, "Level 1 Mod", PortKind::Control, PortDirection::In, 0 });
        mixer.ports.push_back ({ 5, "Level 2 Mod", PortKind::Control, PortDirection::In, 0 });
        mixer.ports.push_back ({ 5, "Audio In 3", PortKind::Audio, PortDirection::In, 2 });
        mixer.params[0].mappedControlPort = 4;
        mixer.params[1].mappedControlPort = 5;
        mixer.params.push_back ({ 3, "Level 3", 0.0f, { MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb }, true });

        NodeDescriptor lfo;
        lfo.id = 3;
        lfo.kind = NodeKind::Lfo;
        lfo.ports.push_back ({ 1, "Out", PortKind::Control, PortDirection::Out, 0 });

        ProjectState saved;
        saved.addNode (mixer);
        saved.addNode (makeGainNode (2));
        saved.addNode (lfo);
        saved.connect (10, 2, 2, 1, 5);
        saved.connect (11, 3, 1, 1, 5);
        saved.connect (12, 3, 1, 1, 4);

        ProjectState loaded;
        expect (loaded.fromXmlString (saved.toXmlString()), "the old project should parse");

        auto tree = loaded.getTree();
        expectEquals (ProjectState::repairMixerPortCollisions (tree), 0, "a second pass is a no-op");

        GraphModel model;
        loaded.loadInto (model);

        const auto* desc = model.getNodeDescriptor (1);
        expect (desc != nullptr, "the Mixer loads");
        if (desc == nullptr)
            return;

        std::set<std::pair<PortId, PortDirection>> seen;
        for (const auto& p : desc->ports)
            expect (seen.insert ({ p.id, p.direction }).second, "port " + juce::String (p.id) + " is unique");

        const auto movedId = (PortId) (2 * MixerProcessor::maxInputs);
        expect (desc->params[1].mappedControlPort == movedId, "Level 2 follows its mod port");
        expect (desc->params[0].mappedControlPort == (PortId) 4, "Level 1 keeps its mod port");

        const auto* audio = model.getEdge (10);
        const auto* control = model.getEdge (11);
        expect (audio != nullptr && audio->toPort == 5, "the audio edge stays on input 3");
        expect (control != nullptr && control->toPort == movedId, "the LFO edge follows the mod port");
        expect (model.getEdge (12) != nullptr, "the untouched mod edge still loads");
    }

    void runRetiredSaturationMigrationTest()
    {
        using S = SaturationProcessor;

        // The old tanh Saturation, with Mix modulated.
        NodeDescriptor old;
        old.id = 1;
        old.kind = NodeKind::RetiredSaturation;
        old.canvasPosition = { 120.0f, 80.0f };
        old.name = "Warm";
        old.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        old.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        old.ports.push_back ({ 3, "Mix Mod", PortKind::Control, PortDirection::In, 0 });
        old.params.push_back ({ 1, "Drive", 4.0f, { 1.0f, 20.0f }, true });
        ParamDescriptor oldMix { 2, "Mix", 0.5f, { 0.0f, 1.0f }, true };
        oldMix.mappedControlPort = 3;
        old.params.push_back (oldMix);
        old.params.push_back ({ 3, "Output Gain", 0.5f, { 0.0f, 2.0f }, true });
        old.params.push_back ({ 4, "Oversample", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });

        NodeDescriptor group;
        group.id = 2;
        group.kind = NodeKind::Group;
        ParamDescriptor mirror = old.params[0];
        mirror.id = 7;
        mirror.groupExposedFromNode = 1;
        mirror.groupExposedFromParam = 1;
        group.params.push_back (mirror);

        ProjectState saved;
        saved.addNode (old);
        saved.addNode (group);
        saved.addNode (makeGainNode (3));
        saved.addNode (makeGainNode (4));
        saved.connect (10, 3, 2, 1, 1);    // into Saturation
        saved.connect (11, 1, 2, 4, 1);
        saved.connect (12, 3, 9, 1, 3);    // Control -> Mix Mod

        ProjectState::PersistedMidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = 1;
        mapping.targetParamId = 1;
        saved.setMidiMappings ({ mapping });

        ProjectState::PersistedArrangement arrangement;
        ProjectState::PersistedArrangement::Lane lane;
        lane.kind = 1;
        lane.nodeId = 1;
        lane.paramId = 3;
        arrangement.lanes.push_back (lane);
        saved.setArrangement (arrangement);

        ProjectState loaded;
        expect (loaded.fromXmlString (saved.toXmlString()), "the old project should parse");

        auto tree = loaded.getTree();
        expectEquals (ProjectState::migrateRetiredSaturationNodes (tree), 0, "a second pass is a no-op");

        GraphModel model;
        loaded.loadInto (model);

        const auto* sat = model.getNodeDescriptor (1);
        expect (sat != nullptr && sat->kind == NodeKind::Saturation, "the node should load as the current Saturation");
        if (sat == nullptr)
            return;

        expect (sat->name == "Warm" && sat->canvasPosition == juce::Point<float> { 120.0f, 80.0f },
                "name and position carry over");
        expect (sat->curvePoints.size() >= 2, "the default Custom curve is written");

        const auto valueOf = [sat] (uint32_t id)
        {
            for (const auto& p : sat->params)
                if (p.id == id)
                    return p.defaultValue;
            return -1000.0f;
        };
        const auto paramOf = [sat] (uint32_t id) -> const ParamDescriptor*
        {
            for (const auto& p : sat->params)
                if (p.id == id)
                    return &p;
            return nullptr;
        };

        expectEquals (sat->params.size(), S::paramSpecs.size(), "every current param is present");
        expectEquals (valueOf (S::modeAParamId), 0.0f, "Mode A is Soft");
        expectEquals (valueOf (S::autoGainParamId), 0.0f, "Auto Gain is off");
        expectEquals (valueOf (S::oversamplingParamId), 2.0f, "Oversample on becomes 4x");
        expectEquals (valueOf (S::mixParamId), 0.5f, "Mix carries over");
        expectWithinAbsoluteError (valueOf (S::driveParamId), juce::Decibels::gainToDecibels (4.0f), 1.0e-3f,
                                   "Drive 4 linear becomes 12 dB");

        // Output Gain: old 0.5 is -6 dB, plus make-up.
        const float shaped = S::shape (S::Mode::Soft, 4.0f, valueOf (S::shapeAParamId), nullptr);
        expectWithinAbsoluteError (valueOf (S::outputGainParamId),
                                   juce::Decibels::gainToDecibels (0.5f) - juce::Decibels::gainToDecibels (shaped), 1.0e-3f,
                                   "Output Gain is the old level plus the make-up");
        expectWithinAbsoluteError (shaped, std::tanh (4.0f), 0.02f, "Soft at the chosen Shape is close to tanh");

        const auto* mix = paramOf (S::mixParamId);
        expect (mix != nullptr && mix->mappedControlPort.has_value() && *mix->mappedControlPort > S::audioOutPortId,
                "Mix keeps its control port, renumbered past the fixed ports");

        // The model would refuse the stand-in Control edge.
        const auto edgePort = [&tree] (int edgeId, const char* prop)
        {
            for (const auto& child : tree)
                if (child.hasType ("Edge") && (int) child.getProperty ("edgeId") == edgeId)
                    return (int) child.getProperty (prop);
            return -1;
        };
        expect (mix != nullptr && edgePort (12, "toPort") == (int) mix->mappedControlPort.value_or (0),
                "the Control edge follows the renumbered port");
        expectEquals (edgePort (11, "fromPort"), (int) S::audioOutPortId, "Audio Out moves from port 2 to port 3");
        expectEquals (edgePort (10, "toPort"), (int) S::audioInPortId, "Audio In stays port 1");
        expectEquals (edgePort (10, "fromPort"), 2, "the other end of an edge is untouched");

        const auto* groupNode = model.getNodeDescriptor (2);
        expect (groupNode != nullptr && groupNode->params.size() == 1
                    && groupNode->params[0].groupExposedFromParam == S::driveParamId
                    && groupNode->params[0].range.getEnd() == 48.0f,
                "the Group knob points at the new Drive and takes its range");

        const auto mappings = loaded.getMidiMappings();
        expect (mappings.size() == 1 && mappings[0].targetParamId == S::driveParamId, "the MIDI mapping follows Drive");

        const auto lanes = loaded.getArrangement().lanes;
        expect (lanes.size() == 1 && lanes[0].paramId == S::outputGainParamId, "the automation lane follows Output Gain");
    }

    void runLinearGainMigrationTest()
    {
        // Old linear Gain, mirrored by a Group knob.
        NodeDescriptor oldGain;
        oldGain.id = 1;
        oldGain.kind = NodeKind::Gain;
        oldGain.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        oldGain.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        ParamDescriptor oldParam { 1, "Gain", 0.5f, { 0.0f, 5.0f }, true };
        oldParam.resetValue = 0.8f;
        oldGain.params.push_back (oldParam);

        NodeDescriptor group;
        group.id = 2;
        group.kind = NodeKind::Group;
        ParamDescriptor mirror = oldParam;
        mirror.groupExposedFromNode = 1;
        mirror.groupExposedFromParam = 1;
        group.params.push_back (mirror);

        // Already dB: a current build's save must not be converted again.
        NodeDescriptor newGain = oldGain;
        newGain.id = 3;
        newGain.params[0].defaultValue = -6.0f;
        newGain.params[0].resetValue = 0.0f;
        newGain.params[0].range = { -60.0f, 12.0f };

        ProjectState saved;
        saved.addNode (oldGain);
        saved.addNode (group);
        saved.addNode (newGain);

        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        expectEquals (ProjectState::migrateLegacyParams (tree), 2, "the Gain param and its Group mirror convert");
        expectEquals (ProjectState::migrateLegacyParams (tree), 0, "a second pass is a no-op");

        const auto paramOf = [&tree] (int nodeId)
        {
            for (const auto& node : tree)
                if ((int) node.getProperty ("id") == nodeId)
                    return node.getChildWithName ("Param");
            return juce::ValueTree{};
        };

        const auto mirrored = paramOf (2);
        expectWithinAbsoluteError ((float) (double) mirrored.getProperty ("paramDefault"),
                                   juce::Decibels::gainToDecibels (0.5f), 1.0e-4f,
                                   "the Group mirror should follow its member's converted value");
        expectEquals ((float) (double) mirrored.getProperty ("paramRangeStart"), -60.0f, "the mirror's range follows too");

        ProjectState loaded;
        expect (loaded.fromXmlString (saved.toXmlString()), "the old project should parse");
        GraphModel model;
        loaded.loadInto (model);

        const auto* gain = model.getNodeDescriptor (1);
        expect (gain != nullptr, "the old Gain node should load");
        if (gain != nullptr)
        {
            expectWithinAbsoluteError (gain->params[0].defaultValue, juce::Decibels::gainToDecibels (0.5f), 1.0e-4f,
                                       "linear 0.5 should load as -6.02 dB");
            expectWithinAbsoluteError (gain->params[0].resetValue, juce::Decibels::gainToDecibels (0.8f), 1.0e-4f,
                                       "the reset value converts too");
            expectEquals (gain->params[0].range.getStart(), -60.0f, "range start becomes the dB floor");
            expectEquals (gain->params[0].range.getEnd(), 12.0f, "range end becomes the dB ceiling");
            expect (! gain->params[0].logarithmic, "a dB gain knob is not given a log curve");
        }

        const auto* untouched = model.getNodeDescriptor (3);
        expect (untouched != nullptr && untouched->params[0].defaultValue == -6.0f,
                "a param already saved in dB must load unchanged");
    }

    void runSyncLengthAndNameMigrationTest()
    {
        // Old synced Rate index: 5 is 1/1, 0 is 1/32.
        NodeDescriptor curve;
        curve.id = 1;
        curve.kind = NodeKind::CurveLfo;
        ParamDescriptor curveRate { CurveLfoProcessor::syncDivisionParamId, "Rate", 5.0f, { 0.0f, 9.0f }, true, std::nullopt, true };
        curveRate.resetValue = 3.0f;
        curve.params.push_back (curveRate);

        NodeDescriptor noise;
        noise.id = 2;
        noise.kind = NodeKind::NoiseModulator;
        ParamDescriptor noiseRate { NoiseModulatorProcessor::syncDivisionParamId, "Rate", 0.0f, { 0.0f, 9.0f }, true, std::nullopt, true };
        noiseRate.resetValue = 3.0f;
        noise.params.push_back (noiseRate);
        noise.ports.push_back ({ NoiseModulatorProcessor::outBPortId, "Out B", PortKind::Control, PortDirection::Out, 0 });

        NodeDescriptor delay;
        delay.id = 3;
        delay.kind = NodeKind::Delay;
        delay.params.push_back ({ DelayProcessor::dryWetParamId, "Dry/Wet", 0.35f, { 0.0f, 1.0f }, true });

        // A Group knob mirroring the CurveLfo's Rate follows it.
        NodeDescriptor group;
        group.id = 4;
        group.kind = NodeKind::Group;
        ParamDescriptor mirror = curveRate;
        mirror.groupExposedFromNode = 1;
        mirror.groupExposedFromParam = CurveLfoProcessor::syncDivisionParamId;
        group.params.push_back (mirror);

        ProjectState saved;
        saved.addNode (curve);
        saved.addNode (noise);
        saved.addNode (delay);
        saved.addNode (group);

        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        expectEquals (ProjectState::migrateLegacyParams (tree), 5, "two Rates, the Delay name, Out B and the mirror are rewritten");
        expectEquals (ProjectState::migrateLegacyParams (tree), 0, "a second pass is a no-op");

        NodeDescriptor resampler;
        resampler.id = 5;
        resampler.kind = NodeKind::Resampler;
        resampler.params.push_back ({ ResamplerCaptureProcessor::lengthParamId, "Length", 3.0f, { 0.0f, 5.0f }, true, std::nullopt, true });
        ProjectState oldResampler;
        oldResampler.addNode (resampler);
        auto resamplerTree = juce::ValueTree::fromXml (oldResampler.toXmlString());
        expectEquals (ProjectState::migrateLegacyParams (resamplerTree), 1, "the Resampler Length converts");
        const auto length = resamplerTree.getChildWithName (VT::Node).getChildWithName (VT::Param);
        expectEquals (static_cast<double> (length.getProperty (VT::paramDefault)), 16.0, "index 3 (4 bars) loads as 16 beats");
        expect (! static_cast<bool> (length.getProperty (VT::paramStepped)), "Length is continuous now");

        ProjectState loaded;
        expect (loaded.fromXmlString (saved.toXmlString()), "the old project should parse");
        GraphModel model;
        loaded.loadInto (model);

        const auto* c = model.getNodeDescriptor (1);
        // 1 saved param plus 9 backfilled.
        expect (c != nullptr && c->params.size() == 10, "the CurveLfo should load, with the newer params backfilled");
        if (c != nullptr && c->params.size() == 10)
        {
            expect (c->params[1].id == CurveLfoProcessor::oneShotParamId && c->params[1].defaultValue == 0.0f,
                    "One Shot is backfilled off, so an old curve still loops");
            expect (c->params[6].id == CurveLfoProcessor::amountParamId && c->params[6].defaultValue == 1.0f
                        && c->params[6].resetValue == 1.0f,
                    "Amount is backfilled at 1, its reset too, so an old curve keeps its level");
            expect (c->params[8].id == CurveLfoProcessor::slewMsParamId && c->params[8].logarithmic,
                    "Slew is backfilled at 0 with its log taper");
            expect (c->params[9].id == CurveLfoProcessor::unipolarParamId && c->params[9].stepped
                        && c->params[9].defaultValue == 0.0f,
                    "Unipolar is backfilled off, so an old curve stays bipolar");
            expectEquals (c->params[0].defaultValue, 4.0f, "index 5 (1/1) should load as 4 beats");
            expectEquals (c->params[0].resetValue, 1.0f, "reset index 3 (1/4) should load as 1 beat");
            expectEquals (c->params[0].range.getStart(), 0.25f, "range starts at a sixteenth");
            expectEquals (c->params[0].range.getEnd(), maxModLengthBeats, "range ends at 64 bars");
            expect (! c->params[0].stepped, "the Rate is continuous now");
        }

        const auto* n = model.getNodeDescriptor (2);
        // 1 saved param plus 24 backfilled.
        expect (n != nullptr && n->params.size() == 25 && n->params[0].defaultValue == 0.25f,
                "index 0 (1/32) is below the new floor and should clamp to a sixteenth");
        const auto* outB = n != nullptr ? findNodePort (*n, NoiseModulatorProcessor::outBPortId, PortDirection::Out) : nullptr;
        expect (outB != nullptr && outB->name == "Mod Out B", "Noise's Out B should load named Mod Out B");

        const auto* d = model.getNodeDescriptor (3);
        expect (d != nullptr && d->params.size() == 1 && d->params[0].name == "Mix",
                "Delay's Dry/Wet should load named Mix");

        const auto* g = model.getNodeDescriptor (4);
        expect (g != nullptr && g->params.size() == 1 && g->params[0].defaultValue == 4.0f && ! g->params[0].stepped,
                "the Group mirror should follow its member's new beat length");
    }

    void runMissingSamplerParamsTest()
    {
        // A Sampler from before Gate: eleven params, Loop and Gain among them.
        NodeDescriptor s;
        s.id = 1;
        s.kind = NodeKind::Sampler;
        s.params.push_back ({ SamplerProcessor::gainParamId, "Gain", -2.0f, { -60.0f, 6.0f }, true });
        s.params.push_back ({ SamplerProcessor::loopParamId, "Loop", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });

        ProjectState saved;
        saved.addNode (s);

        const int addedCount = (int) SamplerProcessor::makeAddedParams().size();
        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        expectEquals (ProjectState::addMissingSamplerParams (tree), addedCount, "every added param is backfilled");
        expectEquals (ProjectState::addMissingSamplerParams (tree), 0, "a second pass is a no-op");

        ProjectState loaded;
        expect (loaded.fromXmlString (saved.toXmlString()), "the old project should parse");
        GraphModel model;
        loaded.loadInto (model);

        const auto* d = model.getNodeDescriptor (1);
        expect (d != nullptr && (int) d->params.size() == 2 + addedCount, "the saved params plus the backfill");
        if (d == nullptr)
            return;

        expectEquals (d->params[1].defaultValue, 1.0f, "a saved value is left alone");
        for (const auto& p : d->params)
        {
            if (p.id == SamplerProcessor::rootParamId)
            {
                expectEquals (p.defaultValue, 60.0f, "Root starts where the old fixed root was");
                expectEquals (p.resetValue, 60.0f, "and a double-click resets it there, not to note 0");
            }
            if (p.id == SamplerProcessor::loopEndParamId)
            {
                expectEquals (p.defaultValue, 1.0f, "Loop End starts at the sample's end, the old loop");
                expectEquals (p.resetValue, 1.0f, "and resets there");
            }
        }
    }

    void runSwitchStepLengthMigrationTest()
    {
        // Audio Clips: 2-beat Grid, two steps.
        NodeDescriptor a;
        a.id = 1;
        a.kind = NodeKind::AudioSwitch;
        a.params.push_back ({ AudioSwitchProcessor::modeParamId, "Mode", 1.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
        a.params.push_back ({ AudioSwitchProcessor::gridDivisionParamId, "Grid", 2.0f, { 0.25f, 64.0f }, true });
        a.audioSwitchRotation = { { 1, 1.75 }, { 2, 0.25 } };

        ProjectState saved;
        saved.addNode (a);

        {
            ProjectState loaded;
            expect (loaded.fromXmlString (saved.toXmlString()), "the project should parse");
            GraphModel model;
            loaded.loadInto (model);
            const auto* d = model.getNodeDescriptor (1);
            expect (d != nullptr && d->audioSwitchRotation.size() == 2, "both steps load");
            if (d != nullptr && d->audioSwitchRotation.size() == 2)
            {
                expectEquals (d->audioSwitchRotation[0].lengthBeats, 1.75, "a free length survives the round trip");
                expectEquals (d->audioSwitchRotation[1].lengthBeats, 0.25, "so does the one-sixteenth minimum");
            }
        }

        // The same steps as an old project wrote them: whole Grid units.
        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        int units = 3;
        std::function<void (juce::ValueTree)> toLegacy = [&] (juce::ValueTree vt)
        {
            if (vt.hasProperty (VT::rotationStepLengthBeats))
            {
                vt.removeProperty (VT::rotationStepLengthBeats, nullptr);
                vt.setProperty (VT::rotationStepLengthBars, units--, nullptr);
            }
            for (auto child : vt)
                toLegacy (child);
        };
        toLegacy (tree);

        ProjectState legacy;
        expect (legacy.fromXmlString (tree.toXmlString()), "the old project should parse");
        GraphModel model;
        legacy.loadInto (model);
        const auto* d = model.getNodeDescriptor (1);
        expect (d != nullptr && d->audioSwitchRotation.size() == 2, "both old steps load");
        if (d != nullptr && d->audioSwitchRotation.size() == 2)
        {
            expectEquals (d->audioSwitchRotation[0].lengthBeats, 6.0, "3 Grid units of 2 beats load as 6 beats");
            expectEquals (d->audioSwitchRotation[1].lengthBeats, 4.0, "2 Grid units load as 4 beats");
        }
    }
};

static ProjectStateTests projectStateTests;

} // namespace loom
