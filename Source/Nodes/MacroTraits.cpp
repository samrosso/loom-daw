#include "NodeKindTraits.h"
#include "MacroProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
// A bank of plain user-driven control knobs, see MacroProcessor.h.
// Starts with exactly ONE knob; the user adds more (up to
// MacroProcessor::maxKnobs) explicitly via addMacroKnob, which mints
// each subsequent port/param pair itself rather than declaring them
// all up front. Unlike Mixer's pre-allocated-at-max-width live bus,
// a Control Out port has no "always there but unconnected" cost to
// amortize. No input ports of ANY kind: this node has nothing to
// react to, only knobs to drag. Every knob's name is user-editable
// afterwards (renameMacroKnob), which is why the default name here is
// a plain positional "Macro 1".
void buildMacro (NodeDescriptor& d)
{
    d.name = "Macro";
    // Port and param share the same declared range; see
    // PortDescriptor::controlRangeMin/Max for why the port needs one
    // at all, and MacroProcessor.h's "bipolar [-1,1]" DESIGN NOTE
    // for why it's controlSourceRange's value rather than an
    // independent literal that could drift from it.
    const auto knobRange = controlSourceRange (NodeKind::Macro);
    // false = sumsWiderSources; see the matching comment on
    // NodeKind::Envelope's Control port above.
    d.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                          false, knobRange.getStart(), knobRange.getEnd() });
    d.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, knobRange, true });
    // No "Quality" param here: a Macro is a deliberately flat source
    // (processBlock fills the whole block with one repeated value,
    // see MacroProcessor.h), so forcing per-sample delivery would
    // just resolve a constant curve. The four genuinely per-sample
    // sources (Lfo/NoiseModulator/Envelope/CurveLfo) carry it.
}

// One router-owned cell per declared knob (knob N == port id N == param id
// N), so a node reloaded with N knobs wires exactly N cells. GraphModel::
// maybeGrowMacroKnob wires each later-grown knob the same way.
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
