#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Play/stop, tempo, seek and the arrangement panel: its lanes, Live and
    Record state, plus the transport-position, arrangement-live and
    arrangement-recording pushes. Every transport call is refused while a
    song export owns the transport (BridgeContext::ctx.offlineRenderActive). */
class TransportBridge final : public BridgeModule
{
public:
    explicit TransportBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // Arrangement panel — see ProjectController's own doc comments.
    // getArrangement() / setArrangement(state) return
    // { ok, arrangement } (ok false = refused, arrangement unchanged);
    // setArrangementAndAudioLoops(state, [{ nodeId, tracks, loopLengthBeats }])
    // returns the same, one undo step for all of it;
    // seekTransport(ppq); resumeArrangementLane(nodeId);
    // setNodeInArrangement(nodeId, bool) returns { ok, arrangement } too.
    juce::var handleGetArrangement() const;
    juce::var handleSetArrangement (const juce::Array<juce::var>& args);
    juce::var handleSetArrangementAndAudioLoops (const juce::Array<juce::var>& args);
    juce::var handleSeekTransport (const juce::Array<juce::var>& args);
    juce::var handleResumeArrangementLane (const juce::Array<juce::var>& args);
    juce::var handleSetNodeInArrangement (const juce::Array<juce::var>& args);
    juce::var handleSetParamInArrangement (const juce::Array<juce::var>& args);
    juce::var handleResumeAutomationLane (const juce::Array<juce::var>& args);

    // 30Hz, only when changed: { detachedNodeIds, currentSegment: { [nodeId]: clipId } }.
    void pushArrangementLiveEvent (int ticksSinceBatchResync);
    juce::String lastArrangementLivePayload;

    // Automation record: the Record button, and the arrangement-recording
    // push (open takes' new points, commits, notices).
    juce::var handleSetArrangementLive (const juce::Array<juce::var>& args);
    juce::var handleSetArrangementRecord (const juce::Array<juce::var>& args);
    void pushArrangementRecordingEvent();
    bool lastRecordingArmed = false;
    uint32_t lastRecordingCommits = 0;
    int lastRecordingTakeCount = 0;
    juce::var handleSetTempo (const juce::Array<juce::var>& args);

    juce::var handlePlay();
    juce::var handleStop();

    // Ctrl+Space: pause() answers like stop(); resume() like play().
    juce::var handlePause();
    juce::var handleResume();
    juce::var stopResult (bool keepPosition);

    // The toolbar's click toggle: getMetronomeEnabled() / setMetronomeEnabled(bool),
    // both return the live state. Written through to AppSettings.
    juce::var handleGetMetronomeEnabled() const;
    juce::var handleSetMetronomeEnabled (const juce::Array<juce::var>& args);

    // M10 polish: §6.1's "playhead" push event, previously unimplemented
    // (see docs/agents/architecture.md's §4 note) — same 30Hz timerCallback
    // cadence as the param-changed/plugin-crashed polls above. Reads
    // TransportState::getPosition() directly (atomics, safe from the
    // message thread — see that class's own comment) rather than adding a
    // ProjectController accessor, since there's nothing to poll-for-change
    // here: position always moves, so it's pushed unconditionally every
    // tick. PianoRollNode.tsx derives its own highlighted step from
    // ppqPosition mod its patternLengthBeats — the same arithmetic
    // PianoRollProcessor::processBlock uses, so the highlight tracks
    // exactly what's audible rather than approximating it client-side.
    void pushTransportPositionEvent();

    JUCE_DECLARE_NON_COPYABLE (TransportBridge)
};

} // namespace loom
