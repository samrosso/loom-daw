#include "LiveStateBridge.h"
#include "BridgeArgs.h"

namespace loom
{

using namespace bridge;

namespace
{
    // Rounding for the biggest 30Hz payloads. Smaller script strings.
    // It also lets the identical-payload skip fire.
    //
    // levelValue: 4 significant digits, so -60dB stays smooth.
    // unitValue: 3 decimals, for bounded values drawn on screen.
    // Zero, NaN and infinities pass through.
    double levelValue (double v)
    {
        if (v == 0.0 || ! std::isfinite (v))
            return v;
        // Tiny values overflow the scale into NaN.
        if (std::abs (v) < 1.0e-30)
            return 0.0;
        const auto scale = std::pow (10.0, 3.0 - std::floor (std::log10 (std::abs (v))));
        return std::round (v * scale) / scale;
    }

    double unitValue (double v)
    {
        if (! std::isfinite (v))
            return v;
        return std::round (v * 1000.0) / 1000.0;
    }
}

void LiveStateBridge::projectChanged (ProjectChange change)
{
    // New ids: back to sending everything until the canvas reports.
    if (change == ProjectChange::replaced)
    {
        liveVisibility.reset();
        forceFullMeters = true;
    }
}

void LiveStateBridge::tick (BridgeTick& tick)
{
    const auto& nodeState = tick.nodeState;

    pushMeterUpdateEvent (tick.ticksSinceBatchResync == 0);
    tick.mark ("meters");

    pushModulationUpdateEvent (nodeState.modulatedValueChanges);
    tick.mark ("modulation");

    pushLfoPhaseUpdateEvent (nodeState.lfoPhaseChanges);
    tick.mark ("lfoPhase");

    pushEnvelopePhaseUpdateEvent (nodeState.envelopePhaseChanges);
    tick.mark ("envelopePhase");

    pushCurveLfoPhaseUpdateEvent (nodeState.curveLfoPhaseChanges);
    tick.mark ("curveLfoPhase");

    pushNoiseScopeUpdateEvent (nodeState.noiseScopeChanges);
    tick.mark ("noiseScope");

    pushMidiSwitchUpdateEvent (nodeState.midiSwitchStateChanges);
    tick.mark ("midiSwitch");

    pushAudioSwitchUpdateEvent (nodeState.audioSwitchStateChanges);
    tick.mark ("audioSwitch");

    pushSamplerPlaybackEvent (nodeState.samplerPlaybackChanges);
    tick.mark ("samplerPlayback");

    pushMidiClockLedEvent (nodeState.midiClockLeds);
    tick.mark ("midiClockLed");

    pushMidiToControlEvent (nodeState.midiToControlChanges);
    tick.mark ("midiToControl");

    pushMidiNoteActivityEvent (nodeState.midiNoteActivityChanges);
    tick.mark ("midiNoteActivity");

    pushLooperEvent (nodeState.looperStates);
    tick.mark ("looper");

    pushAudioLoopPlaybackEvent (nodeState.audioLoopPlaybackChanges);
    tick.mark ("audioLoopPlayback");

    pushSequencerAnchorEvent (nodeState.sequencerAnchorChanges);
    tick.mark ("sequencerAnchor");

    pushDrumKitUpdateEvent (nodeState.drumKitChanges);
    tick.mark ("drumKit");

    pushCompressorGainReductionEvent (nodeState.compressorGainReductionChanges);
    tick.mark ("compressorGr");

    // The Filter spectrum is large and already smoothed.
    // Sent every other tick, always on full resync ticks.
    // A view change forces it.
    if ((tick.ticksSinceBatchResync & 1) == 0 || forceFilterSpectrumNextTick)
    {
        pushFilterSpectrumEvent (nodeState.filterSpectrumChanges);
        pushParametricEqSpectrumEvent (nodeState.parametricEqSpectrumChanges);
    }
    forceFilterSpectrumNextTick = false;
    tick.mark ("filterSpectrum");

    pushVocoderBandEvent (nodeState.vocoderBandChanges);
    tick.mark ("vocoderBands");

    pushMeterNodeUpdateEvent (nodeState.meterNodeChanges);
    tick.mark ("meterNode");

    pushSaturationStateEvent (nodeState.saturationStates);
    pushSaturationCurveEvent (nodeState.saturationCurves);
    tick.mark ("saturation");

    pushArpeggiatorStateEvent (nodeState.arpeggiatorChanges);
    tick.mark ("arpeggiatorState");

    pushChordStateEvent (nodeState.chordChanges);
    tick.mark ("chordState");

    pushGranularStateEvent (nodeState.granularChanges);
    tick.mark ("granularState");

    pushPitchTrackerStateEvent (nodeState.pitchTrackerChanges);
    tick.mark ("pitchTrackerState");

    pushEnvelopeFollowerEvent (nodeState.envelopeFollowerChanges);
    tick.mark ("envelopeFollower");

    pushStereoUtilityEvent (nodeState.stereoUtilityChanges);
    tick.mark ("stereoUtility");

    pushRecorderStateEvent (nodeState.recorderStates);
    tick.mark ("recorderState");

    pushHardwareInputStateEvent (nodeState.hardwareInputStates);
    tick.mark ("hardwareInputState");

    pushMixerRecordStateEvent (nodeState.mixerRecordStates);
    tick.mark ("mixerRecordState");

    pushMidiRecorderStateEvent (nodeState.midiRecorderStates);
    tick.mark ("midiRecorderState");

    pushResamplerStateEvent (nodeState.resamplerStates);
    tick.mark ("resamplerState");
}

void LiveStateBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    // Reported by the canvas as the view moves.
    r.add ("setLiveVisibility", this, &LiveStateBridge::handleSetLiveVisibility);
    r.add ("getEdgeLevels", this, &LiveStateBridge::handleGetEdgeLevels);
    r.add ("getModulatedValues", this, &LiveStateBridge::handleGetModulatedValues);
}

// Each edge carries only its own kind's fields.
// Audio under -120 dB reads 0, not denormal dust.
juce::var LiveStateBridge::handleGetEdgeLevels()
{
    const auto audio = [] (float v) { return std::abs (v) < 1.0e-6f ? 0.0 : levelValue (v); };

    juce::Array<juce::var> result;
    for (const auto& meter : controller.pollEdgeMeters())
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("edgeId", static_cast<int64_t> (meter.edgeId));
        obj->setProperty ("kind", graphwire::portKindToString (meter.kind));
        if (meter.kind == PortKind::Audio)
        {
            obj->setProperty ("level", audio (meter.level));
            obj->setProperty ("rms", audio (meter.rms));
            obj->setProperty ("peakL", audio (meter.peakLeft));
            obj->setProperty ("peakR", audio (meter.peakRight));
            obj->setProperty ("truePeakL", audio (meter.truePeakLeft));
            obj->setProperty ("truePeakR", audio (meter.truePeakRight));
            obj->setProperty ("clips", static_cast<int64_t> (meter.clipCount));
        }
        else if (meter.kind == PortKind::Control)
        {
            obj->setProperty ("control", levelValue (meter.controlValue));
        }
        else
        {
            obj->setProperty ("lastNote", meter.note);
        }
        result.add (juce::var (obj));
    }
    return juce::var (result);
}

juce::var LiveStateBridge::handleSetLiveVisibility (const juce::Array<juce::var>& args)
{
    std::optional<LiveVisibility> next;

    if (! args.isEmpty() && args[0].getDynamicObject() != nullptr)
    {
        LiveVisibility visibility;
        const auto readIds = [&args] (const char* key, auto& out)
        {
            if (const auto* list = args[0].getProperty (key, {}).getArray())
                for (const auto& v : *list)
                    out.insert (static_cast<typename std::decay_t<decltype (out)>::value_type> (static_cast<int64_t> (v)));
        };
        readIds ("nodes", visibility.nodes);
        readIds ("edges", visibility.edges);
        next = std::move (visibility);
    }

    const bool changed = next.has_value() != liveVisibility.has_value()
        || (next.has_value() && (next->nodes != liveVisibility->nodes || next->edges != liveVisibility->edges));
    if (! changed)
        return juce::var (true);

    liveVisibility = std::move (next);

    // Forget sent payloads, so newly visible items arrive now.
    ctx.events.forgetSent();
    forceFullMeters = true;
    forceFilterSpectrumNextTick = true;
    return juce::var (true);
}

namespace
{
    // Bit i of levelMask quantises value i with levelValue.
    template <typename Row, size_t N>
    bool rowChanged (Row& row, const std::array<double, N>& now, unsigned levelMask)
    {
        if (row.seen && row.raw == now)
            return false;

        std::array<double, N> q {};
        for (size_t i = 0; i < N; ++i)
            q[i] = ((levelMask >> i) & 1u) != 0 ? levelValue (now[i]) : now[i];

        row.raw = now;
        const bool same = row.seen && std::equal (q.begin(), q.end(), row.q.begin(), [] (double a, double b)
                                                  { return a == b || (std::isnan (a) && std::isnan (b)); });
        if (same)
            return false;

        row.q = q;
        row.seen = true;
        return true;
    }
}

void LiveStateBridge::pushMeterUpdateEvent (bool resyncTick)
{
    // Parallel arrays per group: repeated key names cost bytes.
    // Index i of a group's arrays is edge ids[i].
    const bool full = resyncTick || forceFullMeters;
    forceFullMeters = false;
    if (full)
        sentMeters.clear();

    const auto meters = controller.pollEdgeMeters ([this] (EdgeId id) { return isEdgeLive (id); });

    juce::Array<juce::var> aIds, aLevel, aRms, aRmsL, aRmsR, aTone;
    juce::Array<juce::var> mIds, mLevel, mNote;
    juce::Array<juce::var> cIds, cValue;
    juce::Array<juce::var> pIds, pPeakL, pPeakR, pTpL, pTpR, pClip;

    for (const auto& meter : meters)
    {
        auto& sent = sentMeters[meter.edgeId];
        const auto id = static_cast<int64_t> (meter.edgeId);

        if (meter.kind == PortKind::Audio)
        {
            if (rowChanged (sent.audio, std::array<double, 5> { meter.level, meter.rms, meter.rmsLeft, meter.rmsRight,
                                                                meter.dominantTone }, 0x1fu))
            {
                aIds.add (id);
                aLevel.add (sent.audio.q[0]);
                aRms.add (sent.audio.q[1]);
                aRmsL.add (sent.audio.q[2]);
                aRmsR.add (sent.audio.q[3]);
                aTone.add (sent.audio.q[4]);
            }

            if (meter.readsPeaks
                && rowChanged (sent.peak, std::array<double, 5> { meter.peakLeft, meter.peakRight, meter.truePeakLeft,
                                                                  meter.truePeakRight,
                                                                  static_cast<double> (meter.clipCount) }, 0x0fu))
            {
                pIds.add (id);
                pPeakL.add (sent.peak.q[0]);
                pPeakR.add (sent.peak.q[1]);
                pTpL.add (sent.peak.q[2]);
                pTpR.add (sent.peak.q[3]);
                pClip.add (static_cast<int64_t> (sent.peak.q[4]));
            }
        }
        else if (meter.kind == PortKind::Midi)
        {
            if (rowChanged (sent.midi, std::array<double, 2> { meter.level, static_cast<double> (meter.note) }, 0x1u))
            {
                mIds.add (id);
                mLevel.add (sent.midi.q[0]);
                mNote.add (static_cast<int> (sent.midi.q[1]));
            }
        }
        else if (rowChanged (sent.control, std::array<double, 1> { meter.controlValue }, 0x1u))
        {
            cIds.add (id);
            cValue.add (sent.control.q[0]);
        }
    }

    const auto group = [] (std::initializer_list<std::pair<const char*, juce::Array<juce::var>*>> arrays)
    {
        auto* g = new juce::DynamicObject();
        for (const auto& [name, array] : arrays)
            g->setProperty (name, *array);
        return juce::var (g);
    };

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("full", full);
    if (! aIds.isEmpty())
        obj->setProperty ("a", group ({ { "ids", &aIds }, { "level", &aLevel }, { "rms", &aRms }, { "rmsL", &aRmsL },
                                        { "rmsR", &aRmsR }, { "tone", &aTone } }));
    if (! mIds.isEmpty())
        obj->setProperty ("m", group ({ { "ids", &mIds }, { "level", &mLevel }, { "note", &mNote } }));
    if (! cIds.isEmpty())
        obj->setProperty ("c", group ({ { "ids", &cIds }, { "v", &cValue } }));
    if (! pIds.isEmpty())
        obj->setProperty ("p", group ({ { "ids", &pIds }, { "peakL", &pPeakL }, { "peakR", &pPeakR }, { "tpL", &pTpL },
                                        { "tpR", &pTpR }, { "clip", &pClip } }));

    const juce::var payload (obj);
    if (! full && obj->getProperties().size() == 1)
        return;
    pushEvent ("meter-update", payload);
}

void LiveStateBridge::pushModulationUpdateEvent (const std::vector<ProjectController::ModulatedValueChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        // Group mirror knobs read the Group's own key.
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("paramId", static_cast<int> (change.paramId));
        valueObj->setProperty ("value", levelValue (static_cast<double> (change.value)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("modulation-update", juce::var (obj));
}

juce::var LiveStateBridge::handleGetModulatedValues()
{
    juce::Array<juce::var> result;
    for (const auto& change : controller.pollModulatedValues())
    {
        juce::Array<juce::var> row;
        row.add (static_cast<int64_t> (change.nodeId));
        row.add (static_cast<int> (change.paramId));
        row.add (levelValue (static_cast<double> (change.value)));
        result.add (juce::var (row));
    }
    return juce::var (result);
}

void LiveStateBridge::pushLfoPhaseUpdateEvent (const std::vector<ProjectController::LfoPhaseChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("phase", unitValue (static_cast<double> (change.phase)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("lfo-phase-update", juce::var (obj));
}

void LiveStateBridge::pushEnvelopePhaseUpdateEvent (const std::vector<ProjectController::EnvelopePhaseChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("phase", unitValue (static_cast<double> (change.phase)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("envelope-phase-update", juce::var (obj));
}

void LiveStateBridge::pushNoiseScopeUpdateEvent (const std::vector<ProjectController::NoiseScopeChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        const auto unitArray = [] (const auto& source)
        {
            juce::Array<juce::var> points;
            points.ensureStorageAllocated ((int) source.size());
            for (const auto v : source)
                points.add (unitValue (static_cast<double> (v)));
            return points;
        };

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("position", change.position);
        valueObj->setProperty ("first", change.first);
        valueObj->setProperty ("samplesPerCycle", change.samplesPerCycle);
        valueObj->setProperty ("pastOnly", change.pastOnly);
        valueObj->setProperty ("values", unitArray (change.values));
        valueObj->setProperty ("valuesB", unitArray (change.valuesB));
        valueObj->setProperty ("gates", unitArray (change.gates));
        valueObj->setProperty ("loopStarts", unitArray (change.loopStarts));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("noise-scope-update", juce::var (obj));
}

void LiveStateBridge::pushCurveLfoPhaseUpdateEvent (const std::vector<ProjectController::CurveLfoPhaseChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("phase", unitValue (static_cast<double> (change.phase)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("curve-lfo-phase-update", juce::var (obj));
}

void LiveStateBridge::pushMidiSwitchUpdateEvent (const std::vector<ProjectController::MidiSwitchStateChange>& changes)
{
    juce::Array<juce::var> states;
    for (const auto& change : changes)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        stateObj->setProperty ("activeInput", static_cast<int> (change.activeInput));
        stateObj->setProperty ("pendingInput", static_cast<int> (change.pendingInput));
        stateObj->setProperty ("live", change.live);
        states.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", states);
    pushEvent ("midi-switch-update", juce::var (obj));
}

void LiveStateBridge::pushAudioSwitchUpdateEvent (const std::vector<ProjectController::AudioSwitchStateChange>& changes)
{
    juce::Array<juce::var> states;
    for (const auto& change : changes)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        stateObj->setProperty ("activeInput", static_cast<int> (change.activeInput));
        stateObj->setProperty ("pendingInput", static_cast<int> (change.pendingInput));
        stateObj->setProperty ("live", change.live);
        states.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", states);
    pushEvent ("audio-switch-update", juce::var (obj));
}

void LiveStateBridge::pushSamplerPlaybackEvent (const std::vector<ProjectController::SamplerPlaybackChange>& changes)
{
    juce::Array<juce::var> positions;
    for (const auto& change : changes)
    {
        auto* positionObj = new juce::DynamicObject();
        positionObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        positionObj->setProperty ("position", static_cast<double> (change.position));
        positions.add (juce::var (positionObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("positions", positions);
    pushEvent ("sampler-playback", juce::var (obj));
}

void LiveStateBridge::pushMidiClockLedEvent (const std::vector<ProjectController::MidiClockLedChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("lit", change.lit);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("midi-clock-led", juce::var (obj));
}

void LiveStateBridge::pushMidiToControlEvent (const std::vector<MidiToControlChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> outputs;
        for (const float v : change.values)
            outputs.add (unitValue (static_cast<double> (v)));

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("values", outputs);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("midi-to-control-update", juce::var (obj));
}

void LiveStateBridge::pushMidiNoteActivityEvent (const std::vector<MidiNoteActivityChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        const auto& s = change.state;

        // Four ints per Note On, oldest first, max 32:
        // in note, in velocity, out note, out velocity.
        juce::Array<juce::var> events;
        events.ensureStorageAllocated (s.eventCount * 4);
        for (int i = 0; i < s.eventCount; ++i)
        {
            const auto& e = s.events[(size_t) i];
            events.add ((int) e.inNote);
            events.add ((int) e.inVelocity);
            events.add ((int) e.outNote);
            events.add ((int) e.outVelocity);
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        // Makes a repeated note still differ and mark.
        valueObj->setProperty ("seq", static_cast<int64_t> (s.eventsTotal));
        valueObj->setProperty ("events", events);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("midi-note-activity-update", juce::var (obj));
}

void LiveStateBridge::pushLooperEvent (const std::vector<LooperState>& states)
{
    juce::Array<juce::var> values;
    for (const auto& st : states)
    {
        if (! isNodeLive (st.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (st.nodeId));
        valueObj->setProperty ("state", st.state);
        valueObj->setProperty ("position", unitValue (static_cast<double> (st.position)));
        valueObj->setProperty ("lengthSeconds", static_cast<double> (st.lengthSeconds));
        valueObj->setProperty ("lengthBeats", static_cast<double> (st.lengthBeats));
        valueObj->setProperty ("canUndo", st.canUndo);
        valueObj->setProperty ("canRedo", st.canRedo);
        valueObj->setProperty ("synced", st.synced);
        valueObj->setProperty ("stopPending", st.stopPending);
        valueObj->setProperty ("targetBeats", static_cast<double> (st.targetBeats));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("looper-state-update", juce::var (obj));
}

void LiveStateBridge::pushAudioLoopPlaybackEvent (const std::vector<ProjectController::AudioLoopPlaybackChange>& changes)
{
    juce::Array<juce::var> positions;
    for (const auto& change : changes)
    {
        auto* positionObj = new juce::DynamicObject();
        positionObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        positionObj->setProperty ("position", static_cast<double> (change.position));
        positions.add (juce::var (positionObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("positions", positions);
    pushEvent ("audio-loop-playback", juce::var (obj));
}

void LiveStateBridge::pushSequencerAnchorEvent (const std::vector<ProjectController::SequencerAnchorChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("anchorPpq", change.anchorPpq);
        valueObj->setProperty ("step", change.step);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("sequencer-anchor-update", juce::var (obj));
}

void LiveStateBridge::pushDrumKitUpdateEvent (const std::vector<DrumKitPadChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> triggers, velocities, positions;
        for (int pad = 0; pad < kDrumKitPadCount; ++pad)
        {
            triggers.add (static_cast<int64_t> (change.triggerCounts[(size_t) pad]));
            velocities.add (static_cast<double> (change.lastVelocities[(size_t) pad]));
            positions.add (static_cast<double> (change.playbackFractions[(size_t) pad]));
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("triggers", triggers);
        valueObj->setProperty ("velocities", velocities);
        valueObj->setProperty ("positions", positions);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("drum-kit-update", juce::var (obj));
}

void LiveStateBridge::pushCompressorGainReductionEvent (const std::vector<ProjectController::CompressorGainReductionChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("gainReductionDb", levelValue (static_cast<double> (change.gainReductionDb)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("compressor-gain-reduction-update", juce::var (obj));
}

void LiveStateBridge::pushFilterSpectrumEvent (const std::vector<ProjectController::FilterSpectrumChange>& changes)
{
    const auto toVarArray = [] (const auto& bands)
    {
        juce::Array<juce::var> out;
        for (const float b : bands)
            out.add (unitValue (static_cast<double> (b)));
        return out;
    };

    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("inputBands", toVarArray (change.inputBands));
        valueObj->setProperty ("outputBands", toVarArray (change.outputBands));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("filter-spectrum-update", juce::var (obj));
}

void LiveStateBridge::pushParametricEqSpectrumEvent (const std::vector<ProjectController::ParametricEqSpectrumChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> bands;
        for (const float b : change.bands)
            bands.add (unitValue (static_cast<double> (b)));

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("bands", bands);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("eq-spectrum-update", juce::var (obj));
}

void LiveStateBridge::pushVocoderBandEvent (const std::vector<ProjectController::VocoderBandChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> bands;
        const auto count = juce::jlimit (0, (int) change.levels.size(), change.bandCount);
        for (int b = 0; b < count; ++b)
            bands.add (unitValue (static_cast<double> (change.levels[(size_t) b])));

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("bands", bands);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("vocoder-band-update", juce::var (obj));
}

void LiveStateBridge::pushArpeggiatorStateEvent (const std::vector<ProjectController::ArpeggiatorChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> pitches;
        for (int i = 0; i < change.state.count; ++i)
            pitches.add (change.state.pitches[(size_t) i]);

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("pitches", pitches);
        valueObj->setProperty ("step", change.state.heldIndex);
        valueObj->setProperty ("octave", change.state.octave);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("arpeggiator-state-update", juce::var (obj));
}

void LiveStateBridge::pushChordStateEvent (const std::vector<ProjectController::ChordChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        const auto& s = change.state;
        juce::Array<juce::var> notes;
        for (int i = 0; i < s.count; ++i)
        {
            notes.add (s.pitches[(size_t) i]);
            notes.add (s.velocities[(size_t) i]);
            notes.add (s.delayMs[(size_t) i]);
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("input", s.input);
        valueObj->setProperty ("root", s.root);
        valueObj->setProperty ("slot", s.slot);
        valueObj->setProperty ("rest", s.rest);
        valueObj->setProperty ("held", s.held);
        valueObj->setProperty ("keyRoot", s.keyRoot);
        valueObj->setProperty ("learn", s.learn);
        valueObj->setProperty ("clockSlot", s.clockSlot);
        valueObj->setProperty ("clockFraction", static_cast<double> (s.clockFraction));
        valueObj->setProperty ("notes", notes);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("chord-state-update", juce::var (obj));
}

void LiveStateBridge::pushGranularStateEvent (const std::vector<ProjectController::GranularChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        // Flat [position, level, ...], not one object per grain.
        juce::Array<juce::var> grains;
        for (int i = 0; i < change.state.count; ++i)
        {
            grains.add (change.state.grains[(size_t) i].position);
            grains.add (change.state.grains[(size_t) i].level);
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("grains", grains);
        valueObj->setProperty ("live", change.state.live);

        // The ring's peaks only matter to a Live-mode waveform.
        if (change.state.live)
        {
            juce::Array<juce::var> peaks;
            for (const auto peak : change.livePeaks)
                peaks.add (peak);
            valueObj->setProperty ("livePeaks", peaks);
        }

        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("granular-state-update", juce::var (obj));
}

void LiveStateBridge::pushPitchTrackerStateEvent (const std::vector<ProjectController::PitchTrackerChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        const auto& s = change.state;

        // Per hop, oldest first: fractional note and MIDI note.
        // -1 means none.
        juce::Array<juce::var> pitches;
        juce::Array<juce::var> notes;
        for (int i = 0; i < s.frameCount; ++i)
        {
            pitches.add (s.framePitch[(size_t) i]);
            notes.add (s.frameNote[(size_t) i]);
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("note", s.note);
        valueObj->setProperty ("confidence", s.confidence);
        valueObj->setProperty ("level", s.levelDb);
        valueObj->setProperty ("sounding", s.sounding);
        valueObj->setProperty ("fps", s.framesPerSecond);
        // Keeps identical silent hops from being deduped.
        valueObj->setProperty ("seq", static_cast<int64_t> (s.framesTotal));
        valueObj->setProperty ("pitches", pitches);
        valueObj->setProperty ("notes", notes);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("pitch-tracker-state-update", juce::var (obj));
}

void LiveStateBridge::pushEnvelopeFollowerEvent (const std::vector<EnvelopeFollowerChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        const auto& s = change.state;

        // Per hop, oldest first. Input in dB, floor -120.
        // Output in [0, 1].
        juce::Array<juce::var> input;
        juce::Array<juce::var> output;
        input.ensureStorageAllocated (s.frameCount);
        output.ensureStorageAllocated (s.frameCount);
        for (int i = 0; i < s.frameCount; ++i)
        {
            const auto amplitude = static_cast<double> (s.frameInput[(size_t) i]);
            const auto db = amplitude > 1.0e-6 ? 20.0 * std::log10 (amplitude) : -120.0;
            input.add (std::round (db * 10.0) / 10.0);
            output.add (unitValue (static_cast<double> (s.frameOutput[(size_t) i])));
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("fps", unitValue (static_cast<double> (s.framesPerSecond)));
        // Keeps silent hops scrolling the view.
        valueObj->setProperty ("seq", static_cast<int64_t> (s.framesTotal));
        valueObj->setProperty ("input", input);
        valueObj->setProperty ("output", output);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("envelope-follower-update", juce::var (obj));
}

void LiveStateBridge::pushStereoUtilityEvent (const std::vector<StereoUtilityChange>& changes)
{
    // DESIGN NOTE: half the 192 goniometer points, at 0.01.
    // The plot is tiny, so nothing visible is lost.
    // Rounding lets a stopped device's payload dedupe.
    constexpr int stride = 2;
    const auto hundredths = [] (float v) { return std::round (static_cast<double> (v) * 100.0) / 100.0; };

    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> x;
        juce::Array<juce::var> y;
        x.ensureStorageAllocated (kMeterGoniometerPointCount / stride);
        y.ensureStorageAllocated (kMeterGoniometerPointCount / stride);
        for (int i = 0; i < kMeterGoniometerPointCount; i += stride)
        {
            x.add (hundredths (change.gonioX[(size_t) i]));
            y.add (hundredths (change.gonioY[(size_t) i]));
        }

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("correlation", unitValue (static_cast<double> (change.correlation)));
        valueObj->setProperty ("width", levelValue (static_cast<double> (change.width)));
        valueObj->setProperty ("gonioX", x);
        valueObj->setProperty ("gonioY", y);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("stereo-utility-update", juce::var (obj));
}

void LiveStateBridge::pushSaturationStateEvent (const std::vector<ProjectController::SaturationStateChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("inputPeak", levelValue (static_cast<double> (change.inputPeak)));
        valueObj->setProperty ("outputPeak", levelValue (static_cast<double> (change.outputPeak)));
        valueObj->setProperty ("shaperPeak", levelValue (static_cast<double> (change.shaperPeak)));
        valueObj->setProperty ("autoGainDb", unitValue (static_cast<double> (change.autoGainDb)));
        valueObj->setProperty ("latencySamples", change.latencySamples);
        valueObj->setProperty ("latencyMs", unitValue (static_cast<double> (change.latencyMs)));
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("saturation-state-update", juce::var (obj));
}

void LiveStateBridge::pushSaturationCurveEvent (const std::vector<ProjectController::SaturationCurveChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        juce::Array<juce::var> curve;
        for (const float y : change.curve)
            curve.add (unitValue (static_cast<double> (y)));

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("curve", curve);
        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("saturation-curve-update", juce::var (obj));
}

void LiveStateBridge::pushMeterNodeUpdateEvent (const std::vector<ProjectController::MeterNodeChange>& changes)
{
    juce::Array<juce::var> values;
    for (const auto& change : changes)
    {
        if (! isNodeLive (change.nodeId))
            continue;

        auto* valueObj = new juce::DynamicObject();
        valueObj->setProperty ("nodeId", static_cast<int64_t> (change.nodeId));
        valueObj->setProperty ("peakL", levelValue (static_cast<double> (change.peakLeft)));
        valueObj->setProperty ("peakR", levelValue (static_cast<double> (change.peakRight)));
        valueObj->setProperty ("rmsL", levelValue (static_cast<double> (change.rmsLeft)));
        valueObj->setProperty ("rmsR", levelValue (static_cast<double> (change.rmsRight)));
        valueObj->setProperty ("truePeakL", levelValue (static_cast<double> (change.truePeakLeft)));
        valueObj->setProperty ("truePeakR", levelValue (static_cast<double> (change.truePeakRight)));
        valueObj->setProperty ("truePeakMax", levelValue (static_cast<double> (change.truePeakMax)));
        valueObj->setProperty ("levelL", levelValue (static_cast<double> (change.levelLeft)));
        valueObj->setProperty ("levelR", levelValue (static_cast<double> (change.levelRight)));
        valueObj->setProperty ("clipCount", static_cast<int64_t> (change.clipCount));
        // Full precision: tiny payload, and slow trails show jitter.
        valueObj->setProperty ("lufsM", static_cast<double> (change.lufsMomentary));
        valueObj->setProperty ("lufsS", static_cast<double> (change.lufsShortTerm));
        valueObj->setProperty ("lufsI", static_cast<double> (change.lufsIntegrated));
        valueObj->setProperty ("lra", static_cast<double> (change.loudnessRange));
        valueObj->setProperty ("correlation", static_cast<double> (change.correlation));
        valueObj->setProperty ("width", static_cast<double> (change.width));

        // Each is present only while its view is active.
        const auto addFloatArray = [&valueObj] (const char* key, const float* data, int count)
        {
            juce::Array<juce::var> arr;
            for (int i = 0; i < count; ++i)
                arr.add (unitValue (static_cast<double> (data[i])));
            valueObj->setProperty (key, arr);
        };

        if (change.bands.has_value())
            addFloatArray ("bands", change.bands->data(), (int) change.bands->size());
        if (change.bandsSide.has_value())
            addFloatArray ("bandsSide", change.bandsSide->data(), (int) change.bandsSide->size());
        if (change.scopeMin.has_value())
            addFloatArray ("scopeMin", change.scopeMin->data(), (int) change.scopeMin->size());
        if (change.scopeMax.has_value())
            addFloatArray ("scopeMax", change.scopeMax->data(), (int) change.scopeMax->size());
        if (change.gonioX.has_value())
            addFloatArray ("gonioX", change.gonioX->data(), (int) change.gonioX->size());
        if (change.gonioY.has_value())
            addFloatArray ("gonioY", change.gonioY->data(), (int) change.gonioY->size());

        values.add (juce::var (valueObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("values", values);
    pushEvent ("meter-node-update", juce::var (obj));
}

void LiveStateBridge::pushRecorderStateEvent (const std::vector<ProjectController::RecorderState>& states)
{
    juce::Array<juce::var> statesArray;
    for (const auto& state : states)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (state.nodeId));
        stateObj->setProperty ("armed", state.armed);
        stateObj->setProperty ("recording", state.recording);
        stateObj->setProperty ("elapsedSeconds", state.elapsedSeconds);
        stateObj->setProperty ("peakLevel", static_cast<double> (state.peakLevel));
        stateObj->setProperty ("rmsLevel", static_cast<double> (state.rmsLevel));
        stateObj->setProperty ("waveformBucketCount", state.waveformBucketCount);
        stateObj->setProperty ("waveformGeneration", state.waveformGeneration);
        stateObj->setProperty ("waitingForBar", state.waitingForBar);
        statesArray.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", statesArray);
    pushEvent ("recorder-state-update", juce::var (obj));
}

void LiveStateBridge::pushHardwareInputStateEvent (const std::vector<ProjectController::HardwareInputState>& states)
{
    juce::Array<juce::var> statesArray;
    for (const auto& state : states)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (state.nodeId));
        stateObj->setProperty ("peakLevel", static_cast<double> (state.peakLevel));
        stateObj->setProperty ("rmsLevel", static_cast<double> (state.rmsLevel));
        stateObj->setProperty ("sourcePresent", state.sourcePresent);
        statesArray.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", statesArray);
    pushEvent ("hardware-input-state-update", juce::var (obj));
}

void LiveStateBridge::pushMixerRecordStateEvent (const std::vector<ProjectController::MixerRecordState>& states)
{
    juce::Array<juce::var> statesArray;
    for (const auto& state : states)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (state.nodeId));
        stateObj->setProperty ("recordingMask", state.recordingMask);
        stateObj->setProperty ("waitingForBarMask", state.waitingForBarMask);
        stateObj->setProperty ("muteWaitingMask", state.muteWaitingMask);
        statesArray.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", statesArray);
    pushEvent ("mixer-record-state-update", juce::var (obj));
}

void LiveStateBridge::pushMidiRecorderStateEvent (const std::vector<ProjectController::MidiRecorderState>& states)
{
    juce::Array<juce::var> statesArray;
    for (const auto& state : states)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (state.nodeId));
        stateObj->setProperty ("armed", state.armed);
        stateObj->setProperty ("recording", state.recording);
        stateObj->setProperty ("elapsedSeconds", state.elapsedSeconds);
        stateObj->setProperty ("capturedEventCount", state.capturedEventCount);
        stateObj->setProperty ("overflowed", state.overflowed);
        statesArray.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", statesArray);
    pushEvent ("midi-recorder-state-update", juce::var (obj));
}

void LiveStateBridge::pushResamplerStateEvent (const std::vector<ProjectController::ResamplerLiveState>& states)
{
    juce::Array<juce::var> statesArray;
    for (const auto& state : states)
    {
        auto* stateObj = new juce::DynamicObject();
        stateObj->setProperty ("nodeId", static_cast<int64_t> (state.nodeId));
        stateObj->setProperty ("armed", state.armed);
        stateObj->setProperty ("capturing", state.capturing);
        stateObj->setProperty ("elapsedBeats", state.elapsedBeats);
        stateObj->setProperty ("limitBeats", state.limitBeats);
        stateObj->setProperty ("peakLevel", static_cast<double> (state.peakLevel));
        stateObj->setProperty ("rmsLevel", static_cast<double> (state.rmsLevel));
        stateObj->setProperty ("overran", state.overran);
        stateObj->setProperty ("waveformBucketCount", state.waveformBucketCount);
        stateObj->setProperty ("waveformGeneration", state.waveformGeneration);
        stateObj->setProperty ("waveformBucketsPerSegment", state.waveformBucketsPerSegment);
        stateObj->setProperty ("sectionCount", state.sectionCount);
        stateObj->setProperty ("selectedSection", state.selectedSection);
        stateObj->setProperty ("playbackPosition", static_cast<double> (state.playbackPosition));
        statesArray.add (juce::var (stateObj));
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("states", statesArray);
    pushEvent ("resampler-state-update", juce::var (obj));
}

} // namespace loom
