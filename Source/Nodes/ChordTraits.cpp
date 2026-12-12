#include "NodeKindTraits.h"
#include "ChordProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
void buildChord (NodeDescriptor& d)
{
    d.ports.push_back ({ ChordProcessor::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ ChordProcessor::midiOutPortId, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.ports.push_back ({ ChordProcessor::keyInPortId, "Key In", PortKind::Midi, PortDirection::In, 0 });
    d.params = ChordProcessor::makeParams();
}

// The processor rounds these with hysteresis.
void deriveChordFlags (NodeDescriptor& d)
{
    using P = ChordProcessor;
    constexpr uint32_t ids[] { P::rootParamId, P::shapeParamId, P::sizeParamId, P::stackParamId,
                               P::inversionParamId, P::voicingParamId, P::stepParamId, P::shiftParamId };
    for (auto& p : d.params)
        p.quantized = std::find (std::begin (ids), std::end (ids), p.id) != std::end (ids);
}

int paramValue (const NodeDescriptor& d, uint32_t id)
{
    for (const auto& p : d.params)
        if (p.id == id)
            return juce::roundToInt (p.defaultValue);
    return 0;
}

// Learn results become params on the message thread.
// So a capture is an undo step.
void pollChord (const NodePollContext& ctx)
{
    auto* processor = dynamic_cast<ChordProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (processor == nullptr)
        return;
    ctx.snapshot.chordChanges.push_back ({ ctx.id, processor->getDisplayState() });

    ChordProcessor::LearnResult result;
    if (! processor->takeLearnResult (result))
        return;

    const auto set = [&ctx] (uint32_t id, int value) { ctx.applyPluginParamChange (ctx.id, id, (float) value); };
    if (result.target < 0)
    {
        set (ChordProcessor::learnMaskParamId, chord::learnMask (result.notes));
        return;
    }

    const auto key = chord::makeKey (paramValue (ctx.descriptor, ChordProcessor::rootParamId),
                                     paramValue (ctx.descriptor, ChordProcessor::scaleParamId));
    const auto slot = chord::learnSlot (result.notes, key);
    const int n = juce::jlimit (0, chord::numSlots - 1, result.target);
    set (ChordProcessor::slotParamId (n, ChordProcessor::slotDegree), slot.degree);
    set (ChordProcessor::slotParamId (n, ChordProcessor::slotAlter), slot.alter);
    set (ChordProcessor::slotParamId (n, ChordProcessor::slotChord), slot.chord);
    set (ChordProcessor::slotParamId (n, ChordProcessor::slotMask), slot.mask);
}
} // namespace

const NodeKindTraits& chordTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Chord,
        .wireName = "chord",
        .buildDescriptor = &buildChord,
        .deriveParamFlags = &deriveChordFlags,
        .createProcessor = &makeNodeProcessor<ChordProcessor>,
        .pollState = &pollChord,
    };
    return traits;
}

} // namespace loom
