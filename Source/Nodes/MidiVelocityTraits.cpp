#include "NodeKindTraits.h"
#include "MidiVelocityProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// MIDI-in, MIDI-out velocity reshaper, see MidiVelocityProcessor.h. Four
// plain knobs. Offset/Min/Max are whole numbers, rounded by
// MidiVelocityProcessor::setParamValue and snapped by DeviceNode.tsx.
void buildMidiVelocity (NodeDescriptor& d)
{
    using P = MidiVelocityProcessor;
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ P::scaleParamId, "Scale", 1.0f, { 0.0f, P::maxScale }, true });
    d.params.push_back ({ P::offsetParamId, "Offset", 0.0f, { (float) -P::maxOffset, (float) P::maxOffset }, true });
    d.params.push_back ({ P::minParamId, "Min", (float) P::minVelocity,
                           { (float) P::minVelocity, (float) P::maxVelocity }, true });
    d.params.push_back ({ P::maxParamId, "Max", (float) P::maxVelocity,
                           { (float) P::minVelocity, (float) P::maxVelocity }, true });
}

// Reading consumes the Note Ons since the previous poll, so this must stay
// the only reader.
void pollMidiVelocity (const NodePollContext& ctx)
{
    if (auto* node = dynamic_cast<MidiVelocityProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiNoteActivityChanges.push_back ({ ctx.id, node->readNoteActivity() });
}
} // namespace

const NodeKindTraits& midiVelocityTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiVelocity,
        .wireName = "midiVelocity",
        .buildDescriptor = &buildMidiVelocity,
        .createProcessor = &makeNodeProcessor<MidiVelocityProcessor>,
        .pollState = &pollMidiVelocity,
    };
    return traits;
}

} // namespace loom
