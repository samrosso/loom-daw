#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MidiRecorderProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// MIDI-in, MIDI-out capture tap — see MidiRecorderProcessor.h and
// NodeKind::MidiRecorder's own comment for the "freeze, don't loop"
// scope decision. Arm is the node's only param, same shape as
// Recorder's own Arm above; patternLengthBeats starts at a plain
// default (overwritten the moment a take is actually committed).
void buildMidiRecorder (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    d.params.push_back ({ MidiRecorderProcessor::armParamId, "Arm", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.patternLengthBeats = 8.0;
}

void pollMidiRecorder (const NodePollContext& ctx)
{
    if (auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiRecorderStates.push_back ({ ctx.id, midiRecorder->isArmed(), midiRecorder->isRecording(),
                                                     midiRecorder->getElapsedRecordSeconds(),
                                                     midiRecorder->getCapturedEventCount(),
                                                     midiRecorder->didOverflow() });
}

void loadMidiRecorder (NodeDescriptor& d, const juce::ValueTree& vt)
{
    loadPatternState (d, vt, 1.0);
}

void writeMidiRecorderBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writePatternBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& midiRecorderTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiRecorder,
        .wireName = "midiRecorder",
        .buildDescriptor = &buildMidiRecorder,
        .createProcessor = &makeNodeProcessor<MidiRecorderProcessor>,
        .pollState = &pollMidiRecorder,
        .saveState = &savePatternState,
        .loadState = &loadMidiRecorder,
        .writeBridgeState = &writeMidiRecorderBridge,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

} // namespace loom
