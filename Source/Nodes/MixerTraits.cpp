#include "NodeKindTraits.h"
#include "MixerProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
void buildMixer (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 3, "Audio In 2", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    // dB fader pass: Level is dB now, not a raw 0..1 linear gain.
    // 0dB (unity) default, MixerProcessor::minLevelDb/maxLevelDb
    // range; see that class's comment for why.
    d.params.push_back ({ 1, "Level 1", 0.0f, { MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb }, true });
    d.params.push_back ({ 2, "Level 2", 0.0f, { MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb }, true });
    // Mute buttons (ui/src/nodes/MixerNode.tsx): one boolean per
    // input pair, id'd at MixerProcessor::muteParamBase+N rather
    // than sharing Level's 1..maxInputs range so a mute toggle can
    // never collide with a level knob. `exposed = false`: unlike
    // Level, these don't show up as a generic auto-knob
    // (DeviceNode.tsx's `params.filter(p => p.exposed)` list);
    // MixerNode.tsx renders them as dedicated buttons, the same way
    // it renders Level's knob inline with each input row.
    d.params.push_back ({ MixerProcessor::muteParamBase + 1, "Mute 1", 0.0f, { 0.0f, 1.0f }, false,
                           std::nullopt, true });
    d.params.push_back ({ MixerProcessor::muteParamBase + 2, "Mute 2", 0.0f, { 0.0f, 1.0f }, false,
                           std::nullopt, true });
    // Record buttons, same shape as Mute: MixerProcessor::
    // recordArmParamBase+N, hidden from the generic knob list.
    d.params.push_back ({ MixerProcessor::recordArmParamBase + 1, "Rec 1", 0.0f, { 0.0f, 1.0f }, false,
                           std::nullopt, true });
    d.params.push_back ({ MixerProcessor::recordArmParamBase + 2, "Rec 2", 0.0f, { 0.0f, 1.0f }, false,
                           std::nullopt, true });
}

void pollMixer (const NodePollContext& ctx)
{
    // Which channels are recording, and which are armed and waiting for a
    // bar line. Bit N is input pair N+1.
    auto* mixer = dynamic_cast<MixerProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (mixer == nullptr)
        return;

    MixerRecordState state { ctx.id, 0, 0, 0 };
    for (int pair = 0; pair < MixerProcessor::maxInputs; ++pair)
    {
        if (mixer->isChannelRecording (pair))
            state.recordingMask |= 1 << pair;
        if (mixer->isChannelRecordArmed (pair) && mixer->isChannelWaitingForBar (pair))
            state.waitingForBarMask |= 1 << pair;
        if (mixer->isChannelMuteWaitingForBar (pair))
            state.muteWaitingMask |= 1 << pair;
    }
    ctx.snapshot.mixerRecordStates.push_back (state);
}
} // namespace

const NodeKindTraits& mixerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Mixer,
        .wireName = "mixer",
        .buildDescriptor = &buildMixer,
        .createProcessor = &makeNodeProcessor<MixerProcessor>,
        .pollState = &pollMixer,
    };
    return traits;
}

} // namespace loom
