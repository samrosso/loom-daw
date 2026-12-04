#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MidiOutputProcessor.h"

namespace loom
{

namespace
{
// A hardware MIDI destination: one "MIDI In" port, no outputs. Spawns with
// no device chosen; the user picks one afterward via setMidiOutputDevice(),
// same flow as PianoInput. See MidiOutputProcessor.h.
void buildMidiOutput (NodeDescriptor& d)
{
    using P = MidiOutputProcessor;
    d.ports.push_back ({ P::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    // Stepped, so none of these can be a modulation target.
    d.params.push_back ({ P::channelParamId, "Channel", 0.0f, { 0.0f, 16.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::clockParamId, "Clock", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::panicParamId, "Panic on Stop", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back (P::makeOffsetParam());   // ms, also ProjectState's backfill
}

// Only once a device has actually been chosen.
void saveMidiOutput (const NodeDescriptor& d, juce::ValueTree& vt)
{
    if (d.midiOutputDeviceId.isEmpty())
        return;

    vt.setProperty (VT::midiOutputDeviceId, d.midiOutputDeviceId, nullptr);
    vt.setProperty (VT::midiOutputDeviceName, d.midiOutputDeviceName, nullptr);
}

void loadMidiOutput (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.midiOutputDeviceId = vt.getProperty (VT::midiOutputDeviceId).toString();
    d.midiOutputDeviceName = vt.getProperty (VT::midiOutputDeviceName).toString();
}

void writeMidiOutputBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("midiOutputDeviceId", d.midiOutputDeviceId);
    obj.setProperty ("midiOutputDeviceName", d.midiOutputDeviceName);
}
} // namespace

const NodeKindTraits& midiOutputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiOutput,
        .wireName = "midiOutput",
        .buildDescriptor = &buildMidiOutput,
        .createProcessor = &makeNodeProcessor<MidiOutputProcessor>,
        .saveState = &saveMidiOutput,
        .loadState = &loadMidiOutput,
        .writeBridgeState = &writeMidiOutputBridge,
        // Same as PianoInput: the delta undo path can't reopen a device.
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
