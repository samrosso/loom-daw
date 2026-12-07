#include "NodeKindTraits.h"
#include "MidiClockProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Both Rate params share one UI slot, toggled by Sync.
void buildMidiClock (NodeDescriptor& d)
{
    using P = MidiClockProcessor;
    d.ports.push_back ({ P::resetPortId, "Reset In", PortKind::Midi, PortDirection::In, 0 });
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

// ms Rate sweeps logarithmically; the name heuristic misses it.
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
