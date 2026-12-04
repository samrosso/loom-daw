#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "PianoInputProcessor.h"

namespace loom
{

namespace
{
// A hardware MIDI controller source: no inputs, one "MIDI Out" port,
// one stepped Timing param (Direct/Stable, PianoInputProcessor.h). Spawns with no device selected (empty midiInputDeviceId);
// the user picks one afterward via setPianoInputDevice(), same
// "spawns empty, filled in later" flow as Sampler/Plugin. See
// PianoInputProcessor.h.
void buildPianoInput (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back (PianoInputProcessor::makeTimingParam());   // also ProjectState's backfill
}

// Only once a device has actually been chosen.
void savePianoInput (const NodeDescriptor& d, juce::ValueTree& vt)
{
    if (d.midiInputDeviceId.isEmpty())
        return;

    vt.setProperty (VT::midiInputDeviceId, d.midiInputDeviceId, nullptr);
    vt.setProperty (VT::midiInputDeviceName, d.midiInputDeviceName, nullptr);
}

void loadPianoInput (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.midiInputDeviceId = vt.getProperty (VT::midiInputDeviceId).toString();
    d.midiInputDeviceName = vt.getProperty (VT::midiInputDeviceName).toString();
}

// Empty on a freshly-added node with no device chosen yet,
// PianoInputNode.tsx's empty state.
void writePianoInputBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("midiInputDeviceId", d.midiInputDeviceId);
    obj.setProperty ("midiInputDeviceName", d.midiInputDeviceName);
}
} // namespace

const NodeKindTraits& pianoInputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PianoInput,
        .wireName = "pianoInput",
        .buildDescriptor = &buildPianoInput,
        .createProcessor = &makeNodeProcessor<PianoInputProcessor>,
        .saveState = &savePianoInput,
        .loadState = &loadPianoInput,
        .writeBridgeState = &writePianoInputBridge,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
