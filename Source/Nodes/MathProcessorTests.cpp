#include "MathProcessor.h"

#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using Op = MathProcessor::Op;

    float apply (Op op, std::initializer_list<float> values, int steps = 4)
    {
        std::array<float, MathProcessor::maxInputs> in {};
        int n = 0;
        for (const auto v : values)
            in[(size_t) n++] = v;
        float held = 0.0f, prev = 0.0f;
        return MathProcessor::combine (op, in.data(), n, steps, held, prev);
    }

    int countInputs (const NodeDescriptor& d)
    {
        return GraphModel::mathInputCount (d);
    }

    const Edge* findEdge (const GraphModel& model, NodeId to, PortId toPort)
    {
        for (const auto& [id, e] : model.getAllEdges())
            if (e.toNode == to && e.toPort == toPort)
                return &e;
        return nullptr;
    }
}

class MathProcessorTests final : public juce::UnitTest
{
public:
    MathProcessorTests() : juce::UnitTest ("MathProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("combine: every op over 2 and 3 inputs");
        runCombineTest();

        beginTest ("combine: Sample & Hold latches In 1 on In 2's rising zero cross");
        runSampleAndHoldTest();

        beginTest ("processBlock: Scale/Offset after the op, output clamped to [-1, 1]");
        runProcessBlockTest();

        beginTest ("inputs: grow to 8, shrink to 2, removing the highest drops its wire, undo restores it");
        runGrowShrinkTest();

        beginTest ("chain: Macro -> Math (Multiply by a constant) -> output cell");
        runChainTest();
    }

private:
    void runCombineTest()
    {
        expectWithinAbsoluteError (apply (Op::Add, { 0.5f, 0.25f }), 0.75f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Add, { 0.5f, 0.25f, -0.5f }), 0.25f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Subtract, { 0.5f, 0.25f, 0.125f }), 0.125f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Multiply, { 0.5f, -0.5f }), -0.25f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Multiply, { 0.5f, 0.5f, 0.5f }), 0.125f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Min, { 0.5f, -0.25f, 0.1f }), -0.25f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Max, { 0.5f, -0.25f, 0.75f }), 0.75f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Average, { 0.5f, 0.0f, -0.2f }), 0.1f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Difference, { -0.25f, 0.5f }), 0.75f, 1.0e-6f, "|A - B| for two");
        expectWithinAbsoluteError (apply (Op::Difference, { 0.1f, -0.4f, 0.3f }), 0.7f, 1.0e-6f, "max - min for three");
        expectWithinAbsoluteError (apply (Op::Abs, { -0.25f, -0.25f }), 0.5f, 1.0e-6f, "abs of the sum");
        expectWithinAbsoluteError (apply (Op::Invert, { 0.25f, 0.5f }), -0.75f, 1.0e-6f, "negated sum");

        expectWithinAbsoluteError (apply (Op::Quantize, { 0.2f, 0.0f }, 2), 1.0f, 1.0e-6f, "2 steps is a sign");
        expectWithinAbsoluteError (apply (Op::Quantize, { -0.2f, 0.0f }, 2), -1.0f, 1.0e-6f);
        expectWithinAbsoluteError (apply (Op::Quantize, { 0.2f, 0.0f }, 3), 0.0f, 1.0e-6f, "3 steps snaps near 0 to 0");
        expectWithinAbsoluteError (apply (Op::Quantize, { 0.4f, 0.0f }, 5), 0.5f, 1.0e-6f, "5 steps: -1, -.5, 0, .5, 1");

        expectEquals (apply (Op::Compare, { 0.5f, 0.25f }), 1.0f);
        expectEquals (apply (Op::Compare, { 0.25f, 0.5f }), 0.0f);
        expectEquals (apply (Op::Compare, { 0.5f, 0.5f }), 0.0f, "equal is not above");
        expectEquals (apply (Op::Compare, { 0.5f, 0.25f, 0.75f }), 0.0f, "must beat every other input");
    }

    void runSampleAndHoldTest()
    {
        float held = 0.0f, prev = 0.0f;
        const auto step = [&held, &prev] (float a, float trigger)
        {
            const float in[2] { a, trigger };
            return MathProcessor::combine (Op::SampleAndHold, in, 2, 4, held, prev);
        };

        expectEquals (step (0.7f, -1.0f), 0.0f, "nothing latched before the first rise");
        expectEquals (step (0.3f, 0.5f), 0.3f, "rising through 0 latches In 1");
        expectEquals (step (0.9f, 1.0f), 0.3f, "staying high holds");
        expectEquals (step (-0.4f, -0.5f), 0.3f, "falling holds");
        expectEquals (step (-0.6f, 0.1f), -0.6f, "the next rise latches again");
    }

    // Runs enough blocks for the 20 ms knob smoothing to settle and returns
    // the output cell's last sample.
    float settle (MathProcessor& math, SourceValueBlock& cell)
    {
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int i = 0; i < 6; ++i)
            math.processBlock (buffer, midi);
        expectEquals (cell.numSamples, blockSize);
        return cell.last();
    }

    void runProcessBlockTest()
    {
        MathProcessor math;
        SourceValueBlock cell;
        math.setOutputCell (&cell);
        math.prepareToPlay (sampleRate, blockSize);

        math.setParamValue (MathProcessor::paramIdForInput (1), 0.5f);
        math.setParamValue (MathProcessor::paramIdForInput (2), 0.25f);
        expectWithinAbsoluteError (settle (math, cell), 0.75f, 1.0e-4f, "Add, Scale 1, Offset 0");

        math.setParamValue (MathProcessor::scaleParamId, -1.0f);
        expectWithinAbsoluteError (settle (math, cell), -0.75f, 1.0e-4f, "Scale -1 inverts");

        math.setParamValue (MathProcessor::scaleParamId, 2.0f);
        expectWithinAbsoluteError (settle (math, cell), 1.0f, 1.0e-4f, "1.5 clamps to 1");

        math.setParamValue (MathProcessor::scaleParamId, 1.0f);
        math.setParamValue (MathProcessor::offsetParamId, -0.5f);
        math.setParamValue (MathProcessor::opParamId, (float) Op::Multiply);
        expectWithinAbsoluteError (settle (math, cell), 0.125f - 0.5f, 1.0e-4f, "Multiply then Offset");
    }

    void runGrowShrinkTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        const auto math = controller.addNode (NodeKind::Math, {});
        const auto& model = controller.getGraphModel();

        for (int i = 3; i <= MathProcessor::maxInputs; ++i)
            expect (controller.addMathInput (math), "grow to input " + juce::String (i));
        expect (! controller.addMathInput (math), "8 is the cap");
        expectEquals (countInputs (*model.getNodeDescriptor (math)), 8);

        const auto wire = controller.connectEdge (macro, 1, math, MathProcessor::portIdForInput (8));
        expect (wire != invalidEdgeId);

        expect (controller.removeMathInput (math));
        expectEquals (countInputs (*model.getNodeDescriptor (math)), 7);
        expect (! model.containsEdge (wire), "the highest input's wire goes with it");

        controller.undo (sampleRate, blockSize);
        expectEquals (countInputs (*model.getNodeDescriptor (math)), 8, "undo restores the input");
        expect (findEdge (model, math, MathProcessor::portIdForInput (8)) != nullptr, "and its wire");

        for (int i = 8; i > MathProcessor::minInputs; --i)
            expect (controller.removeMathInput (math));
        expect (! controller.removeMathInput (math), "2 is the floor");
        expectEquals (countInputs (*model.getNodeDescriptor (math)), 2);

        auto* live = dynamic_cast<MathProcessor*> (model.getLiveProcessor (math));
        expect (live != nullptr && live->getInputCount() == 2, "the live processor follows");
    }

    void runChainTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        const auto math = controller.addNode (NodeKind::Math, {});
        const auto& model = controller.getGraphModel();

        controller.setParam (macro, 1, 0.5f);
        controller.setParam (math, MathProcessor::opParamId, (float) Op::Multiply);
        controller.setParam (math, MathProcessor::paramIdForInput (2), 0.5f);   // the unwired input is a constant
        expect (controller.connectEdge (macro, 1, math, MathProcessor::portIdForInput (1)) != invalidEdgeId);

        auto* macroLive = model.getLiveProcessor (macro);
        auto* mathLive = model.getLiveProcessor (math);
        expect (macroLive != nullptr && mathLive != nullptr);
        if (macroLive == nullptr || mathLive == nullptr)
            return;

        macroLive->prepareToPlay (sampleRate, blockSize);
        mathLive->prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int i = 0; i < 8; ++i)
        {
            macroLive->processBlock (buffer, midi);
            mathLive->processBlock (buffer, midi);
            controller.getModulationRouter().deliverBlock();
        }

        const auto* out = controller.getModulationRouter().getOrCreateSourceValueCell (math, MathProcessor::outPortId);
        expectWithinAbsoluteError (out->last(), 0.25f, 1.0e-3f, "0.5 (Macro, depth 1) x 0.5 (In 2 knob)");
    }
};

static MathProcessorTests mathProcessorTests;

} // namespace loom
