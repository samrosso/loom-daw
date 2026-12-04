#include "NodeKindTraits.h"
#include "MixerProcessor.h"
#include "ScaleFitProcessor.h"

namespace loom
{

namespace
{
// MIDI-in, MIDI-out scale quantizer — see ScaleFitProcessor.h.
// Root/Scale are ordinary stepped params, matching Lfo's own
// Waveform/MidiSwitch's own Mode precedent — ui/src/nodes/
// DeviceNode.tsx's STEPPED_OPTION_LABELS["scaleFit"] must list both
// in the exact same order as ScaleFitProcessor.h's own Root
// numbering (C..B) and Scale enum. "Custom Notes" is the Custom
// scale's 12-bit note mask: not exposed (no auto-knob — the bespoke
// ui/src/nodes/ScaleFitNode.tsx keyboard strip edits it), stepped
// (never a modulation target), otherwise an ordinary param that the
// generic setParam path persists and undo-tracks. Same shape as
// MixerProcessor's own non-exposed stepped mute params above.
// Snap/Degrees are stepped like Root/Scale. Key and Chord are extra
// Midi-In ports, each backed by a hidden graph node (ScaleFitSideInputs).
void buildScaleFit (NodeDescriptor& d)
{
    d.ports.push_back ({ ScaleFitProcessor::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ ScaleFitProcessor::midiOutPortId, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    for (const auto& port : ScaleFitProcessor::makeSideInputPorts())
        d.ports.push_back (port);
    d.params.push_back ({ ScaleFitProcessor::rootParamId, "Root", 0.0f,
                           { 0.0f, (float) ScaleFitProcessor::numRoots - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ScaleFitProcessor::scaleParamId, "Scale", 0.0f,
                           { 0.0f, (float) ScaleFitProcessor::numScales - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ ScaleFitProcessor::customMaskParamId, "Custom Notes",
                           (float) ScaleFitProcessor::customMaskAllNotes,
                           { 0.0f, (float) ScaleFitProcessor::customMaskAllNotes }, false, std::nullopt, true });
    for (const auto& param : ScaleFitProcessor::makeSnapAndDegreeParams())
        d.params.push_back (param);
}
} // namespace

const NodeKindTraits& scaleFitTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::ScaleFit,
        .wireName = "scaleFit",
        .buildDescriptor = &buildScaleFit,
        .createProcessor = &makeNodeProcessor<ScaleFitProcessor>,
    };
    return traits;
}

} // namespace loom
