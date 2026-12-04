#include "NodeKindTraits.h"
#include "MidiClockProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Internal clock pulse generator, see MidiClockProcessor.h. Both Rate
// params are named "Rate" on purpose, like Lfo: MidiClockNode.tsx shows
// one or the other in the same slot, toggled by Sync. The synced one is a
// beat length picked with SyncLengthRow, same range as Lfo's.
void buildMidiClock (NodeDescriptor& d)
{
    using P = MidiClockProcessor;
    d.ports.push_back ({ P::resetPortId, "Reset", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ P::midiOutPortId, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ P::syncParamId, "Sync", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::rateMsParamId, "Rate", P::defaultRateMs, { P::minRateMs, P::maxRateMs }, true });
    d.params.push_back ({ P::rateBeatsParamId, "Rate", P::defaultRateBeats, { P::minRateBeats, P::maxRateBeats },
                           true, std::nullopt, false });
    d.params.push_back ({ P::gateParamId, "Gate", P::defaultGate, { P::minGate, P::maxGate }, true });
    d.params.push_back ({ P::pitchParamId, "Pitch", (float) P::defaultPitch, { 0.0f, 127.0f }, true });
    d.params.push_back ({ P::velocityParamId, "Velocity", (float) P::defaultVelocity,
                           { (float) P::minVelocity, (float) P::maxVelocity }, true });
}

// The ms Rate spans 10 ms to 5 s, so it sweeps logarithmically. Its name
// says nothing to the name heuristic, hence this hook.
void deriveMidiClockParamFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (p.id == MidiClockProcessor::rateMsParamId)
            p.logarithmic = true;
}

void pollMidiClock (const NodePollContext& ctx)
{
    if (auto* clock = dynamic_cast<MidiClockProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiClockLeds.push_back ({ ctx.id, clock->isLedLit() });
}
} // namespace

const NodeKindTraits& midiClockTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiClock,
        .wireName = "midiClock",
        .buildDescriptor = &buildMidiClock,
        .deriveParamFlags = &deriveMidiClockParamFlags,
        .createProcessor = &makeNodeProcessor<MidiClockProcessor>,
        .pollState = &pollMidiClock,
    };
    return traits;
}

} // namespace loom
