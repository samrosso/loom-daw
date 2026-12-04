#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MidiToControlProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
using P = MidiToControlProcessor;

// MIDI to Control, see MidiToControlProcessor.h. MIDI In, five Control
// Outs. Bend is the one bipolar output, so the ranges are per port.
juce::Range<float> midiToControlPortRange (PortId port)
{
    return port == P::portIdFor (P::bend) ? juce::Range<float> { -1.0f, 1.0f } : juce::Range<float> { 0.0f, 1.0f };
}

void buildMidiToControl (NodeDescriptor& d)
{
    d.ports.push_back ({ P::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });

    static constexpr const char* names[P::numOutputs] = { "Pitch", "Velocity", "CC", "Aftertouch", "Bend" };
    for (int o = 0; o < P::numOutputs; ++o)
    {
        const auto id = P::portIdFor ((P::Output) o);
        const auto range = midiToControlPortRange (id);
        d.ports.push_back ({ id, names[o], PortKind::Control, PortDirection::Out, 0,
                              false, range.getStart(), range.getEnd() });
    }

    // CC Number is stepped, so the node shows a select of controller
    // numbers. Low/High Note are plain knobs shown as note names
    // (paramFormat.ts), rounded by the processor, like MIDI Clock's Pitch.
    d.params.push_back ({ P::ccNumberParamId, "CC Number", (float) P::defaultCcNumber, { 0.0f, 127.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::lowNoteParamId, "Low Note", (float) P::defaultLowNote, { 0.0f, 127.0f }, true });
    d.params.push_back ({ P::highNoteParamId, "High Note", (float) P::defaultHighNote, { 0.0f, 127.0f }, true });
    d.params.push_back ({ P::smoothParamId, "Smooth", P::defaultSmoothMs, { 0.0f, P::maxSmoothMs }, true });
    d.params.push_back (makeControlQualityParam());
}

// One router-owned cell per output, like Macro's one per knob.
void restoreMidiToControl (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    auto* node = dynamic_cast<P*> (&processor);
    if (node == nullptr)
        return;

    for (int o = 0; o < P::numOutputs; ++o)
        if (const auto* port = findNodePort (d, P::portIdFor ((P::Output) o), PortDirection::Out))
            node->setOutputCell ((P::Output) o, router.getOrCreateSourceValueCell (d.id, port->id));
}

void pollMidiToControl (const NodePollContext& ctx)
{
    if (auto* node = dynamic_cast<P*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiToControlChanges.push_back ({ ctx.id, node->getDisplayValues() });
}
} // namespace

const NodeKindTraits& midiToControlTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiToControl,
        .wireName = "midiToControl",
        .buildDescriptor = &buildMidiToControl,
        .createProcessor = &makeNodeProcessor<MidiToControlProcessor>,
        .restoreLiveState = &restoreMidiToControl,
        .pollState = &pollMidiToControl,
        .controlRange = juce::Range<float> { 0.0f, 1.0f },
        .portControlRange = &midiToControlPortRange,
    };
    return traits;
}

} // namespace loom
