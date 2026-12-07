#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "PianoInputProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// Spawns with no device selected.
void buildPianoInput (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back (PianoInputProcessor::makeTimingParam());   // also the load backfill
}

// Saved only once a device is chosen.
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

// Empty means no device chosen.
void writePianoInputBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("midiInputDeviceId", d.midiInputDeviceId);
    obj.setProperty ("midiInputDeviceName", d.midiInputDeviceName);
}
void pollPianoInput (const NodePollContext& ctx)
{
    if (auto* piano = dynamic_cast<PianoInputProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        piano->logDroppedMessages();
}
} // namespace

const NodeKindTraits& pianoInputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PianoInput,
        .wireName = "pianoInput",
        .buildDescriptor = &buildPianoInput,
        .createProcessor = &makeNodeProcessor<PianoInputProcessor>,
        .pollState = &pollPianoInput,
        .saveState = &savePianoInput,
        .loadState = &loadPianoInput,
        .writeBridgeState = &writePianoInputBridge,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
