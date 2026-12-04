#include "NodeTraitsSupport.h"

#include "CurveLfoProcessor.h"

namespace loom
{

// The shared "Quality" (Low / High) stepped param every Control-rate
// modulation source carries, see kControlSourceQualityParamId. Low (0,
// default) keeps the router's auto delivery; High (1) forces per-sample
// delivery into the target and bypasses its smoothing.
ParamDescriptor makeControlQualityParam()
{
    return { kControlSourceQualityParamId, "Quality", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
}

// Shared by MeterTraits.cpp and OutputTraits.cpp: one shared AdvancedDbMeter widget (ui/src/nodes/meterShared.tsx)
// reads the same three param ids regardless of which node kind it's
// rendering for. See kMeterScaleParamId's comment (GraphTypes.h) for why
// these ids are shared rather than declared per-kind.
ParamDescriptor makeMeterScaleParam()
{
    // 4 choices: -60, -90, -48, -36. Stepped index 0..3, labels owned
    // frontend-side (meterShared.tsx), same "backend just carries the index"
    // convention every other labeled stepped param uses. (The design spec's
    // original list had three K-System scales at indices 2..4; those were
    // dropped for -48/-36, index 0 kept as "-60" so an existing project's
    // saved index 0 still resolves.)
    return { kMeterScaleParamId, "Scale", 0.0f, { 0.0f, 3.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterBallisticsParam()
{
    // 3 choices: Digital, VU, PPM. Real on the Meter node: MeterProcessor
    // integrates the gauge level per sample (VU as an average, PPM as a
    // quasi-peak), see its processBlock. The Output node declares the id
    // for its shared widget but shows the plain peak. Defaults to index 2
    // (PPM, user-reported preference), so a fresh Meter opens in PPM; an
    // existing project's saved index is unaffected.
    return { kMeterBallisticsParamId, "Ballistics", 2.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterTargetParam()
{
    // The draggable dB reference line: a continuous value across this app's
    // fixed dBFS span (kMeterFloorDb/kMeterCeilingDb), defaulting to -18dB
    // to match the design spec's mockup.
    return { kMeterTargetParamId, "Target", -18.0f, { kMeterFloorDb, kMeterCeilingDb }, false };
}

// NodeKind::Meter only, see makeMeterViewParam's comment. Output never
// declares this id (no tab strip, per the design spec's scope cut).
ParamDescriptor makeMeterViewParam()
{
    // 5 choices: Level, Spectrum, Loudness, Stereo, Scope. Stepped index
    // 0..4, labels owned frontend-side (ui/src/nodes/meter/MeterViewTabs.tsx),
    // same "backend just carries the index" convention every other labeled
    // stepped param uses. A project saved with the old seven views (0..6)
    // is remapped on load: ProjectState::migrateMeterParams.
    return { kMeterViewParamId, "View", 0.0f, { 0.0f, 4.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only, same scope cut as makeMeterViewParam, see
// GraphTypes.h's kMeterSpectrumSlopeParamId comment. Both purely frontend
// re-shapings of the already-pushed `bands` array (ui/src/nodes/meter/
// SpectrumView.tsx), no backend DSP.
ParamDescriptor makeMeterSpectrumSlopeParam()
{
    // 4 choices: 0, 3, 4.5, 6 dB/oct. Stepped index 0..3, labels
    // frontend-side.
    return { kMeterSpectrumSlopeParamId, "Spectrum Slope", 0.0f, { 0.0f, 3.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterSpectrumHoldParam()
{
    // 2 choices: Off, On. Stepped index 0..1, labels frontend-side.
    return { kMeterSpectrumHoldParamId, "Spectrum Hold", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only, same scope cut as makeMeterViewParam, Phase 4
// ("Remaining views"). Unlike every other Meter param, this one has real
// backend behaviour: MeterProcessor::setParamValue forwards it straight to
// ScopeCapture::setWindowMs while ScopeSync is Off (see that class's comment
// for the clamp range this mirrors, raised 500 -> 2000 in Meter node polish
// round 2 so a tempo-synced 1/1 window at 120bpm still fits).
ParamDescriptor makeMeterScopeWindowParam()
{
    return { kMeterScopeWindowParamId, "Scope Window", 30.0f, { 5.0f, 2000.0f }, false };
}

// Meter node polish round 2 (user-reported): Scope tempo sync. The same
// Sync/Division/Mod trio DelayProcessor's params establish
// (ui/src/lib/length/lengthUnits.ts's NOTE_DIVISIONS_BEATS/
// NOTE_MOD_MULTIPLIER tables). Real backend behaviour, see
// kMeterScopeSyncParamId's GraphTypes.h comment. Defaults to On/"1/4"/
// Straight so a freshly-dropped Meter node's Scope view opens tempo-synced,
// matching MeterProcessor's scopeSyncEnabled/scopeDivision/scopeMod field
// defaults.
ParamDescriptor makeMeterScopeSyncParam()
{
    return { kMeterScopeSyncParamId, "Scope Sync", 1.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterScopeDivisionParam()
{
    // 10 choices, 1/32..16/1. Stepped index 0..9, labels frontend-side
    // (ui/src/lib/length/lengthUnits.ts's NOTE_DIVISION_LABELS). Defaults to
    // index 3 ("1/4").
    return { kMeterScopeDivisionParamId, "Scope Division", 3.0f, { 0.0f, 9.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterScopeModParam()
{
    // 3 choices: Straight, Dotted, Triplet. Stepped index 0..2.
    return { kMeterScopeModParamId, "Scope Mod", 0.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// Meter node polish round 2: forwarded to ScopeCapture::setResolution (see
// that class's comment for the 128/512 point counts this selects).
ParamDescriptor makeMeterScopeQualityParam()
{
    // 2 choices: Low, High. Stepped index 0..1.
    return { kMeterScopeQualityParamId, "Scope Quality", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// Meter node polish round 2: selects which of MeterProcessor's two
// SpectrumAnalyzer instances (order 11/2048-point, order 13/8192-point) is
// fed/read, see kMeterSpectrumQualityParamId's GraphTypes.h comment.
ParamDescriptor makeMeterSpectrumQualityParam()
{
    // 2 choices: Low, High. Stepped index 0..1.
    return { kMeterSpectrumQualityParamId, "Spectrum Quality", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// Meter node polish round 2: purely a frontend redraw of the
// already-published `bands` array (ui/src/nodes/meter/SpectrumView.tsx),
// same "known id, deliberately no-op" contract SpectrumSlope/SpectrumHold
// use. Defaults to Curve (user-reported preference).
ParamDescriptor makeMeterSpectrumShapeParam()
{
    // 3 choices: Curve, Bars, Sono (the scrolling spectrogram, once its own
    // view). Stepped index 0..2, appended so saved indices keep their meaning.
    return { kMeterSpectrumShapeParamId, "Spectrum Shape", 0.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only, same scope cut as makeMeterViewParam. Purely a
// display target line for LoudnessView.tsx; LoudnessMeter's integration
// runs unconditionally regardless of which target the user is comparing it
// against, so this carries no backend DSP, same "known id, deliberately
// no-op" contract Scale/Ballistics/Target use.
ParamDescriptor makeMeterLoudnessTargetParam()
{
    // 4 choices: -14, -16, -23, -24 LUFS (streaming, Apple, EBU R128,
    // ATSC A/85). Stepped index 0..3, labels and each target's true-peak
    // ceiling frontend-side; -24 was appended so saved indices keep their
    // meaning. Defaults to index 2 (-23 LUFS, the EBU R128 broadcast
    // reference and the value MeterProcessorTests/LoudnessMeterTests' -23
    // LUFS fixture targets).
    return { kMeterLoudnessTargetParamId, "Loudness Target", 2.0f, { 0.0f, 3.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only. See GraphTypes.h's kMeterChannelModeParamId.
ParamDescriptor makeMeterChannelModeParam()
{
    // 2 choices: Stereo, Mid/Side.
    return { kMeterChannelModeParamId, "Channel Mode", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only. See GraphTypes.h's kMeterSpectrumSpeedParamId.
ParamDescriptor makeMeterSpectrumSpeedParam()
{
    // 3 choices: Fast, Medium, Slow. Fast is the analyzer's old fixed fall.
    return { kMeterSpectrumSpeedParamId, "Spectrum Speed", 0.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only. See GraphTypes.h's kMeterSpectrumRangeParamId.
ParamDescriptor makeMeterSpectrumRangeParam()
{
    // 3 choices: 60, 80, 100 dB. 100 is the old fixed floor.
    return { kMeterSpectrumRangeParamId, "Spectrum Range", 2.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// NodeKind::Meter only. See GraphTypes.h's kMeterResetOnPlayParamId.
ParamDescriptor makeMeterResetOnPlayParam()
{
    // 2 choices: Off, On. Off by default: a long session keeps integrating.
    return { kMeterResetOnPlayParamId, "Reset On Play", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

juce::ValueTree audioLoopTrackToVT (const AudioLoopTrackDescriptor& track)
{
    juce::ValueTree trackVt { VT::AudioLoopTrack };
    trackVt.setProperty (VT::trackMuted, track.muted, nullptr);
    trackVt.setProperty (VT::trackSoloed, track.soloed, nullptr);
    if (track.name.isNotEmpty())
        trackVt.setProperty (VT::trackName, track.name, nullptr);
    if (track.colour.isNotEmpty())
        trackVt.setProperty (VT::trackColour, track.colour, nullptr);

    for (const auto& clip : track.clips)
    {
        juce::ValueTree clipVt { VT::AudioLoopClip };
        clipVt.setProperty (VT::clipSamplePath, clip.samplePath, nullptr);
        clipVt.setProperty (VT::clipStartBeat, clip.startBeat, nullptr);
        clipVt.setProperty (VT::clipLengthBeats, clip.lengthBeats, nullptr);
        clipVt.setProperty (VT::clipSourceOffsetSeconds, clip.sourceOffsetSeconds, nullptr);
        clipVt.setProperty (VT::clipStretchMode, static_cast<int> (clip.stretchMode), nullptr);
        clipVt.setProperty (VT::clipStretchBpm, clip.stretchBpm, nullptr);
        clipVt.setProperty (VT::clipReversed, clip.reversed, nullptr);
        if (clip.pitchSemitones != 0.0)
            clipVt.setProperty (VT::clipPitchSemitones, clip.pitchSemitones, nullptr);
        clipVt.setProperty (VT::clipGainDb, clip.gainDb, nullptr);
        clipVt.setProperty (VT::clipFadeInBeats, clip.fadeInBeats, nullptr);
        clipVt.setProperty (VT::clipFadeInCurve, clip.fadeInCurve, nullptr);
        clipVt.setProperty (VT::clipFadeOutBeats, clip.fadeOutBeats, nullptr);
        clipVt.setProperty (VT::clipFadeOutCurve, clip.fadeOutCurve, nullptr);
        clipVt.setProperty (VT::clipMuted, clip.muted, nullptr);
        if (clip.name.isNotEmpty())
            clipVt.setProperty (VT::clipName, clip.name, nullptr);
        if (clip.colour.isNotEmpty())
            clipVt.setProperty (VT::clipColour, clip.colour, nullptr);
        trackVt.appendChild (clipVt, nullptr);
    }

    return trackVt;
}

AudioLoopTrackDescriptor audioLoopTrackFromVT (const juce::ValueTree& trackVt)
{
    AudioLoopTrackDescriptor track;
    track.muted = static_cast<bool> (trackVt.getProperty (VT::trackMuted, false));
    track.soloed = static_cast<bool> (trackVt.getProperty (VT::trackSoloed, false));
    track.name = trackVt.getProperty (VT::trackName).toString();
    track.colour = trackVt.getProperty (VT::trackColour).toString();

    for (auto clipChild : trackVt)
    {
        if (clipChild.getType() != VT::AudioLoopClip)
            continue;

        AudioLoopClipDescriptor clip;
        clip.samplePath = clipChild.getProperty (VT::clipSamplePath).toString();
        clip.startBeat = static_cast<double> (clipChild.getProperty (VT::clipStartBeat, 0.0));
        clip.lengthBeats = static_cast<double> (clipChild.getProperty (VT::clipLengthBeats, 4.0));
        clip.sourceOffsetSeconds = static_cast<double> (clipChild.getProperty (VT::clipSourceOffsetSeconds, 0.0));
        clip.stretchMode = static_cast<StretchMode> (juce::jlimit (0, 3,
            static_cast<int> (clipChild.getProperty (VT::clipStretchMode, 0))));
        clip.stretchBpm = static_cast<double> (clipChild.getProperty (VT::clipStretchBpm, 0.0));
        clip.reversed = static_cast<bool> (clipChild.getProperty (VT::clipReversed, false));
        clip.pitchSemitones = juce::jlimit (-24.0, 24.0,
            static_cast<double> (clipChild.getProperty (VT::clipPitchSemitones, 0.0)));
        clip.gainDb = static_cast<double> (clipChild.getProperty (VT::clipGainDb, 0.0));
        clip.fadeInBeats = static_cast<double> (clipChild.getProperty (VT::clipFadeInBeats, 0.0));
        clip.fadeInCurve = static_cast<double> (clipChild.getProperty (VT::clipFadeInCurve, 0.0));
        clip.fadeOutBeats = static_cast<double> (clipChild.getProperty (VT::clipFadeOutBeats, 0.0));
        clip.fadeOutCurve = static_cast<double> (clipChild.getProperty (VT::clipFadeOutCurve, 0.0));
        clip.muted = static_cast<bool> (clipChild.getProperty (VT::clipMuted, false));
        clip.name = clipChild.getProperty (VT::clipName).toString();
        clip.colour = clipChild.getProperty (VT::clipColour).toString();
        track.clips.push_back (clip);
    }

    return track;
}


void savePatternState (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::patternLength, d.patternLengthBeats, nullptr);

    for (const auto& note : d.midiNotes)
    {
        juce::ValueTree nvt { VT::MidiNote };
        nvt.setProperty (VT::notePitch, note.pitch, nullptr);
        nvt.setProperty (VT::noteStart, note.startBeat, nullptr);
        nvt.setProperty (VT::noteLength, note.lengthBeats, nullptr);
        nvt.setProperty (VT::noteVelocity, static_cast<double> (note.velocity), nullptr);
        // Absent means 1, so a pattern without Chance saves exactly as before.
        if (note.chance < 1.0f)
            nvt.setProperty (VT::noteChance, static_cast<double> (note.chance), nullptr);
        if (note.ratchet != 1)
            nvt.setProperty (VT::noteRatchet, note.ratchet, nullptr);
        if (note.condition != 0)
            nvt.setProperty (VT::noteCondition, note.condition, nullptr);
        if (note.link != 0)
            nvt.setProperty (VT::noteLink, note.link, nullptr);
        if (note.id != 0)
            nvt.setProperty (VT::noteId, note.id, nullptr);
        vt.appendChild (nvt, nullptr);
    }
}

void loadPatternState (NodeDescriptor& d, const juce::ValueTree& vt, double missingVelocity)
{
    for (const auto& child : vt)
    {
        if (child.getType() != VT::MidiNote)
            continue;

        MidiNoteDescriptor note;
        note.pitch = static_cast<int> (child.getProperty (VT::notePitch, 60));
        note.startBeat = static_cast<double> (child.getProperty (VT::noteStart, 0.0));
        note.lengthBeats = static_cast<double> (child.getProperty (VT::noteLength, 0.25));
        note.velocity = static_cast<float> (static_cast<double> (child.getProperty (VT::noteVelocity, missingVelocity)));
        note.chance = juce::jlimit (0.0f, 1.0f, static_cast<float> (static_cast<double> (child.getProperty (VT::noteChance, 1.0))));
        note.ratchet = static_cast<int> (child.getProperty (VT::noteRatchet, 1));
        note.condition = static_cast<int> (child.getProperty (VT::noteCondition, 0));
        note.link = static_cast<int> (child.getProperty (VT::noteLink, 0));
        note.id = static_cast<int> (child.getProperty (VT::noteId, 0));
        d.midiNotes.push_back (note);
    }

    d.patternLengthBeats = static_cast<double> (vt.getProperty (VT::patternLength, 16.0));
}

juce::ValueTree pianoRollLaneToVT (const PianoRollLane& lane)
{
    juce::ValueTree lvt { VT::PianoRollLaneVT };
    lvt.setProperty (VT::laneId, lane.id, nullptr);
    lvt.setProperty (VT::laneKind, static_cast<int> (lane.kind), nullptr);
    lvt.setProperty (VT::laneCc, lane.cc, nullptr);
    for (const auto& p : lane.points)
    {
        juce::ValueTree pvt { VT::PianoRollLanePointVT };
        pvt.setProperty (VT::lanePointBeat, p.beat, nullptr);
        pvt.setProperty (VT::lanePointValue, static_cast<double> (p.value), nullptr);
        if (p.tension != 0.0f)
            pvt.setProperty (VT::lanePointTension, static_cast<double> (p.tension), nullptr);
        lvt.appendChild (pvt, nullptr);
    }
    return lvt;
}

std::vector<PianoRollLane> loadPianoRollLanes (const juce::ValueTree& vt)
{
    std::vector<PianoRollLane> lanes;
    for (const auto& child : vt)
    {
        if (child.getType() != VT::PianoRollLaneVT)
            continue;
        PianoRollLane lane;
        lane.id = static_cast<int> (child.getProperty (VT::laneId, 1));
        lane.kind = static_cast<PianoRollLaneKind> (juce::jlimit (0, 2, static_cast<int> (child.getProperty (VT::laneKind, 0))));
        lane.cc = juce::jlimit (0, 127, static_cast<int> (child.getProperty (VT::laneCc, 1)));
        for (const auto& pvt : child)
        {
            if (pvt.getType() != VT::PianoRollLanePointVT)
                continue;
            PianoRollLanePoint p;
            p.beat = static_cast<double> (pvt.getProperty (VT::lanePointBeat, 0.0));
            p.value = static_cast<float> (static_cast<double> (pvt.getProperty (VT::lanePointValue, 0.0)));
            p.tension = static_cast<float> (static_cast<double> (pvt.getProperty (VT::lanePointTension, 0.0)));
            lane.points.push_back (p);
        }
        lanes.push_back (std::move (lane));
    }
    return sanitizePianoRollLanes (std::move (lanes));
}

std::vector<PianoRollLane> sanitizePianoRollLanes (std::vector<PianoRollLane> lanes)
{
    std::vector<PianoRollLane> out;
    std::array<bool, maxPianoRollLanes + 1> used {};
    for (auto& lane : lanes)
    {
        if ((int) out.size() >= maxPianoRollLanes || lane.id < 1 || lane.id > maxPianoRollLanes || used[(size_t) lane.id])
            continue;
        used[(size_t) lane.id] = true;
        lane.cc = juce::jlimit (0, 127, lane.cc);
        for (auto& p : lane.points)
        {
            p.beat = juce::jmax (0.0, p.beat);
            p.value = juce::jlimit (0.0f, 1.0f, p.value);
            p.tension = juce::jlimit (-1.0f, 1.0f, p.tension);
        }
        std::stable_sort (lane.points.begin(), lane.points.end(), [] (const auto& a, const auto& b) { return a.beat < b.beat; });
        if ((int) lane.points.size() > maxPianoRollLanePoints)
            lane.points.resize ((size_t) maxPianoRollLanePoints);
        out.push_back (std::move (lane));
    }
    return out;
}

juce::var pianoRollLanesToVar (const std::vector<PianoRollLane>& lanes)
{
    juce::Array<juce::var> arr;
    for (const auto& lane : lanes)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("id", lane.id);
        obj->setProperty ("kind", static_cast<int> (lane.kind));
        obj->setProperty ("cc", lane.cc);
        juce::Array<juce::var> points;
        for (const auto& p : lane.points)
        {
            auto* po = new juce::DynamicObject();
            po->setProperty ("beat", p.beat);
            po->setProperty ("value", static_cast<double> (p.value));
            if (p.tension != 0.0f)
                po->setProperty ("tension", static_cast<double> (p.tension));
            points.add (juce::var (po));
        }
        obj->setProperty ("points", points);
        arr.add (juce::var (obj));
    }
    return arr;
}

std::vector<PianoRollLane> pianoRollLanesFromVar (const juce::var& v)
{
    std::vector<PianoRollLane> lanes;
    if (const auto* arr = v.getArray())
    {
        for (const auto& lv : *arr)
        {
            PianoRollLane lane;
            lane.id = static_cast<int> (lv.getProperty ("id", 1));
            lane.kind = static_cast<PianoRollLaneKind> (juce::jlimit (0, 2, static_cast<int> (lv.getProperty ("kind", 0))));
            lane.cc = static_cast<int> (lv.getProperty ("cc", 1));
            if (const auto* points = lv.getProperty ("points", juce::var()).getArray())
                for (const auto& pv : *points)
                    lane.points.push_back ({ static_cast<double> (pv.getProperty ("beat", 0.0)),
                                             static_cast<float> (static_cast<double> (pv.getProperty ("value", 0.0))),
                                             static_cast<float> (static_cast<double> (pv.getProperty ("tension", 0.0))) });
            lanes.push_back (std::move (lane));
        }
    }
    return sanitizePianoRollLanes (std::move (lanes));
}

void writePatternBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj)
{
    obj.setProperty ("patternLengthBeats", d.patternLengthBeats);

    juce::Array<juce::var> notes;
    for (const auto& n : d.midiNotes)
    {
        auto* noteObj = new juce::DynamicObject();
        noteObj->setProperty ("pitch", n.pitch);
        noteObj->setProperty ("startBeat", n.startBeat);
        noteObj->setProperty ("lengthBeats", n.lengthBeats);
        noteObj->setProperty ("velocity", static_cast<double> (n.velocity));
        if (n.chance < 1.0f)
            noteObj->setProperty ("chance", static_cast<double> (n.chance));
        if (n.ratchet != 1)
            noteObj->setProperty ("ratchet", n.ratchet);
        if (n.condition != 0)
            noteObj->setProperty ("condition", n.condition);
        if (n.link != 0)
            noteObj->setProperty ("link", n.link);
        if (n.id != 0)
            noteObj->setProperty ("id", n.id);
        notes.add (juce::var (noteObj));
    }
    obj.setProperty ("notes", notes);
}

void saveCurvePoints (juce::ValueTree& vt, const juce::Identifier& elementType, const std::vector<CurveLfoPoint>& points)
{
    for (const auto& point : points)
    {
        juce::ValueTree pvt { elementType };
        pvt.setProperty (VT::curvePointX, static_cast<double> (point.x), nullptr);
        pvt.setProperty (VT::curvePointY, static_cast<double> (point.y), nullptr);
        pvt.setProperty (VT::curvePointTension, static_cast<double> (point.curve), nullptr);
        vt.appendChild (pvt, nullptr);
    }
}

std::vector<CurveLfoPoint> loadCurvePoints (const juce::ValueTree& vt, const juce::Identifier& elementType)
{
    std::vector<CurveLfoPoint> points;
    bool legacy = false;

    for (const auto& child : vt)
    {
        if (child.getType() != elementType)
            continue;

        CurveLfoPoint point;
        point.x = static_cast<float> (static_cast<double> (child.getProperty (VT::curvePointX, 0.0)));
        point.y = static_cast<float> (static_cast<double> (child.getProperty (VT::curvePointY, 0.0)));
        if (child.hasProperty (VT::curvePointTension))
            point.curve = static_cast<float> (static_cast<double> (child.getProperty (VT::curvePointTension)));
        else
        {
            point.curve = static_cast<float> (static_cast<double> (child.getProperty (VT::curvePointCurve, 0.0)));
            legacy = true;
        }
        points.push_back (point);
    }

    if (legacy)
        migrateLegacyCurve (points);

    return points;
}

juce::var curvePointsToVar (const std::vector<CurveLfoPoint>& points)
{
    juce::Array<juce::var> result;
    for (const auto& p : points)
    {
        auto* pointObj = new juce::DynamicObject();
        pointObj->setProperty ("x", static_cast<double> (p.x));
        pointObj->setProperty ("y", static_cast<double> (p.y));
        pointObj->setProperty ("curve", static_cast<double> (p.curve));
        result.add (juce::var (pointObj));
    }
    return result;
}

void saveSampleState (const NodeDescriptor& d, juce::ValueTree& vt)
{
    if (d.samplePath.isEmpty())
        return;

    vt.setProperty (VT::samplePath, d.samplePath, nullptr);
    vt.setProperty (VT::sampleFileName, d.sampleFileName, nullptr);
}

void loadSampleState (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.samplePath = vt.getProperty (VT::samplePath).toString();
    d.sampleFileName = vt.getProperty (VT::sampleFileName).toString();
}

void writeSampleBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj)
{
    // Empty on a freshly-added, not-yet-picked node, same "no sample yet"
    // empty-state contract as PluginDeviceNode.tsx's `!data.pluginIdentifier`.
    obj.setProperty ("samplePath", d.samplePath);
    obj.setProperty ("sampleFileName", d.sampleFileName);
}

void saveTunnelState (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::tunnelChannel, d.tunnelChannel, nullptr);
}

void loadTunnelState (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.tunnelChannel = vt.getProperty (VT::tunnelChannel).toString();
}

void writeTunnelBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj)
{
    obj.setProperty ("tunnelChannel", d.tunnelChannel);
}

void addParamIfMissing (NodeDescriptor& d, uint32_t id, const juce::String& name, float defaultValue,
                        juce::Range<float> range, bool stepped)
{
    for (const auto& p : d.params)
        if (p.id == id)
            return;

    ParamDescriptor param;
    param.id = id;
    param.name = name;
    param.defaultValue = defaultValue;
    param.resetValue = defaultValue;
    param.range = range;
    param.exposed = true;
    param.stepped = stepped;
    d.params.push_back (param);
}

void reconcileBeatLengthParam (NodeDescriptor& d, uint32_t paramId)
{
    for (auto& p : d.params)
    {
        if (p.id == paramId)
        {
            p.range = { 0.25f, 64.0f };
            p.stepped = false;
        }
    }
}

const PortDescriptor* findNodePort (const NodeDescriptor& d, PortId portId, PortDirection direction)
{
    for (const auto& p : d.ports)
        if (p.id == portId && p.direction == direction)
            return &p;
    return nullptr;
}

} // namespace loom
