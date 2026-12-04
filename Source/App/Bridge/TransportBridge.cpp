#include "TransportBridge.h"
#include "BridgeArgs.h"
#include "../LoomAudioEngine.h"
#include "../../Arrangement/ArrangementJson.h"

namespace loom
{

using namespace bridge;

namespace
{
    juce::var arrangementResult (bool ok, const ArrangementState& state)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("ok", ok);
        obj->setProperty ("arrangement", arrangementToVar (state));
        return juce::var (obj);
    }
}

void TransportBridge::tick (BridgeTick& tick)
{
    // Automation record: close takes at a loop wrap or song-end stop the
    // audio thread made, before the auto-stop's own Stop work below.
    controller.pollArrangementRecording();

    // Arrangement panel: the song end stopped playback on the audio thread.
    // Run the same message-thread Stop work a user Stop does (finalize
    // takes, reattach every lane), then tell the UI.
    if (controller.getTransportState().consumeAutoStopped())
    {
        controller.handleTransportAutoStopped();
        ctx.pushTransportState();
    }

    pushTransportPositionEvent();
    pushArrangementLiveEvent (tick.ticksSinceBatchResync);
    pushArrangementRecordingEvent();
    tick.mark ("transport");
}

void TransportBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getArrangement", this, &TransportBridge::handleGetArrangement);
    r.add ("setArrangement", this, &TransportBridge::handleSetArrangement);
    r.add ("setArrangementAndAudioLoops", this, &TransportBridge::handleSetArrangementAndAudioLoops);
    r.add ("seekTransport", this, &TransportBridge::handleSeekTransport);
    r.add ("resumeArrangementLane", this, &TransportBridge::handleResumeArrangementLane);
    r.add ("setNodeInArrangement", this, &TransportBridge::handleSetNodeInArrangement);
    r.add ("setParamInArrangement", this, &TransportBridge::handleSetParamInArrangement);
    r.add ("resumeAutomationLane", this, &TransportBridge::handleResumeAutomationLane);
    r.add ("setArrangementLive", this, &TransportBridge::handleSetArrangementLive);
    r.add ("setArrangementRecord", this, &TransportBridge::handleSetArrangementRecord);
    r.add ("setTempo", this, &TransportBridge::handleSetTempo);
    r.add ("play", this, &TransportBridge::handlePlay);
    r.add ("stop", this, &TransportBridge::handleStop);
    r.add ("pause", this, &TransportBridge::handlePause);
    r.add ("resume", this, &TransportBridge::handleResume);
    r.add ("getMetronomeEnabled", this, &TransportBridge::handleGetMetronomeEnabled);
    r.add ("setMetronomeEnabled", this, &TransportBridge::handleSetMetronomeEnabled);
}

juce::var TransportBridge::handleGetMetronomeEnabled() const
{
    return juce::var (ctx.audioEngine.isMetronomeEnabled());
}

// Allowed during a song export: the click never reaches an exported file
// (see Metronome.h), so there is nothing to refuse.
juce::var TransportBridge::handleSetMetronomeEnabled (const juce::Array<juce::var>& args)
{
    if (hasArgs (args, 1))
    {
        const bool enabled = static_cast<bool> (args[0]);
        ctx.appSettings.setMetronomeEnabled (enabled);
        ctx.audioEngine.setMetronomeEnabled (enabled);
    }
    return handleGetMetronomeEnabled();
}

juce::var TransportBridge::handleGetArrangement() const
{
    // `live` rides along here only: getArrangement is what the UI refetches
    // after a load, undo or New Project, the moments Live can change.
    auto result = arrangementResult (true, controller.getArrangement());
    result.getDynamicObject()->setProperty ("live", controller.isArrangementLive());
    return result;
}

juce::var TransportBridge::handleSetArrangement (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return arrangementResult (false, controller.getArrangement());

    const bool ok = controller.setArrangement (arrangementFromVar (args[0]));
    return arrangementResult (ok, controller.getArrangement());
}

juce::var TransportBridge::handleSetArrangementAndAudioLoops (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return arrangementResult (false, controller.getArrangement());

    std::vector<ProjectController::AudioLoopTracksEdit> edits;
    if (const auto* editsArray = args[1].getArray())
    {
        for (const auto& editVar : *editsArray)
        {
            ProjectController::AudioLoopTracksEdit edit;
            edit.id = static_cast<NodeId> (static_cast<int64_t> (editVar.getProperty ("nodeId", 0)));
            edit.tracks = audioLoopTracksFromVar (editVar.getProperty ("tracks", juce::var()));
            edit.loopLengthBeats = static_cast<double> (editVar.getProperty ("loopLengthBeats", 0.0));
            edits.push_back (std::move (edit));
        }
    }

    const bool ok = controller.setArrangementAndAudioLoops (arrangementFromVar (args[0]), edits);
    return arrangementResult (ok, controller.getArrangement());
}

juce::var TransportBridge::handleSeekTransport (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1) || ctx.offlineRenderActive)
        return juce::var (false);

    controller.seekTransport (static_cast<double> (args[0]));
    return juce::var (true);
}

juce::var TransportBridge::handleResumeArrangementLane (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    controller.resumeArrangementLane (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return juce::var (true);
}

juce::var TransportBridge::handleSetNodeInArrangement (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return arrangementResult (false, controller.getArrangement());

    const bool ok = controller.setNodeInArrangement (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                                     static_cast<bool> (args[1]));
    return arrangementResult (ok, controller.getArrangement());
}

juce::var TransportBridge::handleSetParamInArrangement (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return arrangementResult (false, controller.getArrangement());

    const bool ok = controller.setParamInArrangement (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                                      static_cast<uint32_t> (static_cast<int64_t> (args[1])),
                                                      static_cast<bool> (args[2]));
    return arrangementResult (ok, controller.getArrangement());
}

juce::var TransportBridge::handleResumeAutomationLane (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    controller.resumeAutomationLane (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                     static_cast<uint32_t> (static_cast<int64_t> (args[1])));
    return juce::var (true);
}

void TransportBridge::pushArrangementLiveEvent (int ticksSinceBatchResync)
{
    juce::Array<juce::var> detached;
    for (const auto id : controller.getDetachedArrangementLanes())
        detached.add (static_cast<juce::int64> (id));

    // Automation lanes by "nodeId:paramId", the same lane key the panel uses.
    juce::Array<juce::var> detachedAutomation;
    for (const auto& [nodeId, paramId] : controller.getDetachedAutomationLanes())
        detachedAutomation.add (juce::String (nodeId) + ":" + juce::String (paramId));

    auto* current = new juce::DynamicObject();
    for (const auto& [laneKey, segmentId] : controller.getCurrentArrangementSegments())
        current->setProperty (juce::Identifier (laneKey), static_cast<juce::int64> (segmentId));

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("detachedNodeIds", detached);
    obj->setProperty ("detachedAutomation", detachedAutomation);
    obj->setProperty ("currentSegment", juce::var (current));
    const juce::var payload (obj);

    // Only when changed: the segment in effect moves a few times a song,
    // not 30 times a second. Forgotten once a second, with the tick batch,
    // so a reloaded page never waits on a change to learn the state.
    if (ticksSinceBatchResync == 0)
        lastArrangementLivePayload.clear();
    const auto text = juce::JSON::toString (payload, true);
    if (text == lastArrangementLivePayload)
        return;
    lastArrangementLivePayload = text;

    emitEvent ("arrangement-live", payload);
}

juce::var TransportBridge::handleSetArrangementLive (const juce::Array<juce::var>& args)
{
    if (hasArgs (args, 1))
        controller.setArrangementLive (static_cast<bool> (args[0]));

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("live", controller.isArrangementLive());
    obj->setProperty ("armed", controller.isArrangementRecordArmed());
    pushArrangementRecordingEvent();   // going Live may have punched out
    return juce::var (obj);
}

juce::var TransportBridge::handleSetArrangementRecord (const juce::Array<juce::var>& args)
{
    if (hasArgs (args, 1))
        controller.setArrangementRecord (static_cast<bool> (args[0]));

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("armed", controller.isArrangementRecordArmed());
    obj->setProperty ("live", controller.isArrangementLive());   // arming leaves Live
    pushArrangementRecordingEvent();   // a punch-out commit reaches the UI at once
    return juce::var (obj);
}

void TransportBridge::pushArrangementRecordingEvent()
{
    // Automation record: every 30Hz tick while takes are open, and once on
    // any change of the armed state, the commit count or a notice, so the
    // UI learns a run ended, a commit landed or Record went off on a load.
    const bool armed = controller.isArrangementRecordArmed();
    const auto commits = controller.getRecordingCommitCount();
    auto takes = controller.collectRecordingTakes();
    const auto notices = controller.consumeRecordingNotices();

    const auto takeCount = (int) takes.size();
    if (takes.empty() && notices.isEmpty() && armed == lastRecordingArmed && commits == lastRecordingCommits
        && takeCount == lastRecordingTakeCount)
        return;
    lastRecordingArmed = armed;
    lastRecordingCommits = commits;
    lastRecordingTakeCount = takeCount;

    juce::Array<juce::var> takeArray;
    for (const auto& take : takes)
    {
        auto* t = new juce::DynamicObject();
        t->setProperty ("id", static_cast<juce::int64> (take.id));
        t->setProperty ("lane", take.laneKey);
        t->setProperty ("kind", take.automation ? "automation" : "switch");
        t->setProperty ("start", take.startBeats);
        t->setProperty ("provisional", take.provisional);

        juce::Array<juce::var> points;
        for (const auto& [beats, value] : take.points)
            points.add (juce::Array<juce::var> { beats, value });
        t->setProperty ("points", points);

        juce::Array<juce::var> changes;
        for (const auto& [beats, port] : take.changes)
            changes.add (juce::Array<juce::var> { beats, static_cast<juce::int64> (port) });
        t->setProperty ("changes", changes);

        takeArray.add (juce::var (t));
    }

    juce::Array<juce::var> noticeArray;
    for (const auto& n : notices)
        noticeArray.add (n);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("armed", armed);
    obj->setProperty ("commits", static_cast<juce::int64> (commits));
    obj->setProperty ("takes", takeArray);
    obj->setProperty ("notices", noticeArray);
    emitEvent ("arrangement-recording", juce::var (obj));
}

juce::var TransportBridge::handlePlay()
{
    // The export worker owns the transport for the whole run.
    if (ctx.offlineRenderActive)
        return juce::var (false);

    controller.play();
    return juce::var (true);
}

// Returns whether stopping changed graph/arrangement data (see
// ProjectController::stop()). store.ts's stop() runs a full refresh() only
// when this is true, a cheap syncState() otherwise.
juce::var TransportBridge::handleStop() { return stopResult (false); }

juce::var TransportBridge::handlePause() { return stopResult (true); }

juce::var TransportBridge::handleResume()
{
    if (ctx.offlineRenderActive)
        return juce::var (false);

    controller.resume();
    return juce::var (true);
}

juce::var TransportBridge::stopResult (bool keepPosition)
{
    // { changed, patch }: `changed` as ProjectController::stop() reports it;
    // `patch` a NodePatch over every node stop() edited (MidiRecorder takes,
    // Resampler sections), or null when it edited none, so the frontend
    // patches those nodes plus the arrangement instead of refetching the
    // whole graph.
    auto* result = new juce::DynamicObject();
    result->setProperty ("changed", false);
    result->setProperty ("patch", juce::var());
    if (ctx.offlineRenderActive)
        return juce::var (result);

    const auto before = snapshotGraphTopology();
    std::vector<NodeId> changedNodeIds;
    const bool changed = keepPosition ? controller.pause (&changedNodeIds) : controller.stop (&changedNodeIds);
    result->setProperty ("changed", changed);
    if (! changedNodeIds.empty())
    {
        const std::vector<NodeId> extra (changedNodeIds.begin() + 1, changedNodeIds.end());
        auto patch = graphwire::nodePatchToVar (controller, changedNodeIds.front(), before, extra);
        if (patch.isObject())
            result->setProperty ("patch", patch);
    }
    return juce::var (result);
}

juce::var TransportBridge::handleSetTempo (const juce::Array<juce::var>& args)
{
    // A tempo change mid-export would move the range end the worker is
    // rendering toward, since the song end is stored in beats.
    if (! hasArgs (args, 1) || ctx.offlineRenderActive)
        return juce::var (false);

    controller.setTempo (static_cast<double> (args[0]));
    return juce::var (true);
}

void TransportBridge::pushTransportPositionEvent()
{
    const auto position = controller.getTransportState().getPosition();
    const auto ppq = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    if (! ppq.hasValue())
        return;

    // TransportState::getPosition() sets timeInSeconds in the same branch as
    // ppqPosition (both gated on sampleRate > 0), so this is present whenever
    // ppq is — real elapsed-sample-derived time, not ppq/tempo division, so
    // it stays exactly correct across a live tempo change mid-playback (see
    // TransportState.h's own getPosition() body). Frontend: BeatIndicator.tsx's
    // elapsed-time readout, added alongside its existing bar/beat one.
    const auto timeInSeconds = position->getTimeInSeconds();

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ppqPosition", *ppq);
    if (timeInSeconds.hasValue())
        obj->setProperty ("timeInSeconds", *timeInSeconds);
    pushEvent ("transport-position", juce::var (obj));
}

} // namespace loom
