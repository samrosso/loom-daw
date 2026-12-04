#include "NodeKindTraits.h"
#include "MidiSplitterProcessor.h"

namespace loom
{

namespace
{
// Starts with two outputs, split at 60 and velocity 64.
// Hidden outputs are wired after the main node.
void buildMidiSplitter (NodeDescriptor& d)
{
    using P = MidiSplitterProcessor;
    d.ports.push_back ({ P::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back (P::makeOutputPort (1));
    d.ports.push_back (P::makeOutputPort (2));

    ParamDescriptor modeParam { P::modeParamId, "Mode", (float) P::Mode::Key, { 0.0f, 3.0f }, true };
    modeParam.stepped = true;
    d.params.push_back (modeParam);

    for (const auto& p : P::makeOutputParams (1, 0, 1, 1))
        d.params.push_back (p);
    for (const auto& p : P::makeOutputParams (2, 60, 64, 2))
        d.params.push_back (p);
}
} // namespace

const NodeKindTraits& midiSplitterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiSplitter,
        .wireName = "midiSplitter",
        .buildDescriptor = &buildMidiSplitter,
        .createProcessor = &makeNodeProcessor<MidiSplitterProcessor>,
    };
    return traits;
}

} // namespace loom
