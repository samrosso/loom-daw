#include "NodeKindTraits.h"
#include "MacroProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
// Starts with one knob; addMacroKnob mints more.
// No inputs. Names are user-editable.
void buildMacro (NodeDescriptor& d)
{
    d.name = "Macro";
    // Port and param share controlSourceRange.
    const auto knobRange = controlSourceRange (NodeKind::Macro);
    // false = sumsWiderSources, as for Envelope.
    d.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                          false, knobRange.getStart(), knobRange.getEnd() });
    d.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, knobRange, true });
    // No Quality param: a flat source needs none.
}

// One router cell per declared knob.
void restoreMacro (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    auto* macro = dynamic_cast<MacroProcessor*> (&processor);
    if (macro == nullptr)
        return;

    for (const auto& port : d.ports)
    {
        if (port.kind != PortKind::Control || port.direction != PortDirection::Out)
            continue;

        macro->setOutputCell ((int) port.id, router.getOrCreateSourceValueCell (d.id, port.id));
    }
}
} // namespace

const NodeKindTraits& macroTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Macro,
        .wireName = "macro",
        .buildDescriptor = &buildMacro,
        .createProcessor = &makeNodeProcessor<MacroProcessor>,
        .restoreLiveState = &restoreMacro,
        .nameDerivedLogTaper = false,
    };
    return traits;
}

} // namespace loom
