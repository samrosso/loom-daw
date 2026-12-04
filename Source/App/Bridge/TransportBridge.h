#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Transport and the arrangement panel.
    Transport calls are refused during a song export. */
class TransportBridge final : public BridgeModule
{
public:
    explicit TransportBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;

private:
    // setArrangement returns { ok, arrangement }.
    // ok false means refused and unchanged.
    // setArrangementAndAudioLoops is one undo step.
    // setNodeInArrangement replies likewise.
    juce::var handleGetArrangement() const;
    juce::var handleSetArrangement (const juce::Array<juce::var>& args);
    juce::var handleSetArrangementAndAudioLoops (const juce::Array<juce::var>& args);
    juce::var handleSeekTransport (const juce::Array<juce::var>& args);
    juce::var handleResumeArrangementLane (const juce::Array<juce::var>& args);
    juce::var handleSetNodeInArrangement (const juce::Array<juce::var>& args);
    juce::var handleSetParamInArrangement (const juce::Array<juce::var>& args);
    juce::var handleResumeAutomationLane (const juce::Array<juce::var>& args);

    // { detachedNodeIds, currentSegment }. Only on change.
    void pushArrangementLiveEvent (int ticksSinceBatchResync);
    juce::String lastArrangementLivePayload;

    // Automation Record button and its push.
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

    // Metronome toggle, returns live state. Written to AppSettings.
    juce::var handleGetMetronomeEnabled() const;
    juce::var handleSetMetronomeEnabled (const juce::Array<juce::var>& args);

    // The "playhead" push, every tick, as position always moves.
    // The UI mirrors PianoRollProcessor's step arithmetic.
    void pushTransportPositionEvent();

    JUCE_DECLARE_NON_COPYABLE (TransportBridge)
};

} // namespace loom
