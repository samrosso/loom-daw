#include "NodeKindTraits.h"
#include "MidiTransposeProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// Semitones is continuous, rounded by the processor.
void buildMidiTranspose (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ MidiTransposeProcessor::semitonesParamId, "Semitones", 0.0f,
                           { (float) MidiTransposeProcessor::minSemitones, (float) MidiTransposeProcessor::maxSemitones }, true });
}

// Reading consumes Note Ons: stay the only reader.
void pollMidiTranspose (const NodePollContext& ctx)
{
    if (auto* node = dynamic_cast<MidiTransposeProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiNoteActivityChanges.push_back ({ ctx.id, node->readNoteActivity() });
}
} // namespace

const NodeKindTraits& midiTransposeTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiTranspose,
        .wireName = "midiTranspose",
        .buildDescriptor = &buildMidiTranspose,
        .createProcessor = &makeNodeProcessor<MidiTransposeProcessor>,
        .pollState = &pollMidiTranspose,
    };
    return traits;
}

} // namespace loom
