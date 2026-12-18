#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MathProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
// "In N" params are born with mapped Control In ports.
// Op labels in DeviceNode.tsx follow MathProcessor::Op order.
void buildMath (NodeDescriptor& d)
{
    using M = MathProcessor;
    for (int i = 1; i <= M::minInputs; ++i)
    {
        const auto name = "In " + juce::String (i);
        d.ports.push_back ({ M::portIdForInput (i), name, PortKind::Control, PortDirection::In, 0 });
        ParamDescriptor in { M::paramIdForInput (i), name, 0.0f, { -1.0f, 1.0f }, true };
        in.mappedControlPort = M::portIdForInput (i);
        d.params.push_back (in);
    }
    d.ports.push_back ({ M::outPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.params.push_back ({ M::opParamId, "Op", 0.0f, { 0.0f, (float) M::numOps - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ M::scaleParamId, "Scale", 1.0f, { M::scaleMin, M::scaleMax }, true });
    d.params.push_back ({ M::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ M::stepsParamId, "Steps", 4.0f, { (float) M::stepsMin, (float) M::stepsMax }, true, std::nullopt, true });
    d.params.push_back (makeControlQualityParam());
}

// Output cell, plus the declared input count.
void restoreMath (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    auto* math = dynamic_cast<MathProcessor*> (&processor);
    if (math == nullptr)
        return;

    if (const auto* port = findNodePort (d, MathProcessor::outPortId, PortDirection::Out))
        math->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
    math->setInputCount (GraphModel::mathInputCount (d));
}
} // namespace

const NodeKindTraits& mathTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Math,
        .wireName = "math",
        .buildDescriptor = &buildMath,
        .createProcessor = &makeNodeProcessor<MathProcessor>,
        .restoreLiveState = &restoreMath,
    };
    return traits;
}

} // namespace loom
