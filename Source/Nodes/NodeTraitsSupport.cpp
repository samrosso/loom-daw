#include "NodeTraitsSupport.h"

#include "CurveLfoProcessor.h"

namespace loom
{

// Shared Control-rate Quality param. High forces per-sample.
ParamDescriptor makeControlQualityParam()
{
    return { kControlSourceQualityParamId, "Quality", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
}

// Meter and Output share these widget param ids.
ParamDescriptor makeMeterScaleParam()
{
    // Index 0 stays -60 for saved projects.
    return { kMeterScaleParamId, "Scale", 0.0f, { 0.0f, 3.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterBallisticsParam()
{
    // Only MeterProcessor applies it. Defaults to PPM.
    return { kMeterBallisticsParamId, "Ballistics", 2.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterTargetParam()
{
    // Draggable reference line, default -18dB.
    return { kMeterTargetParamId, "Target", -18.0f, { kMeterFloorDb, kMeterCeilingDb }, false };
}

// Meter only; Output has no tabs.
ParamDescriptor makeMeterViewParam()
{
    // Old seven views remap in migrateMeterParams.
    return { kMeterViewParamId, "View", 0.0f, { 0.0f, 4.0f }, false, std::nullopt, true };
}

// Frontend-only reshaping of `bands`.
ParamDescriptor makeMeterSpectrumSlopeParam()
{
    // 0, 3, 4.5, 6 dB/oct.
    return { kMeterSpectrumSlopeParamId, "Spectrum Slope", 0.0f, { 0.0f, 3.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterSpectrumHoldParam()
{
    // 2 choices: Off, On. Stepped index 0..1, labels frontend-side.
    return { kMeterSpectrumHoldParamId, "Spectrum Hold", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// Forwarded to ScopeCapture while ScopeSync is Off.
ParamDescriptor makeMeterScopeWindowParam()
{
    return { kMeterScopeWindowParamId, "Scope Window", 30.0f, { 5.0f, 2000.0f }, false };
}

// Scope tempo sync, like Delay's. Defaults to 1/4.
ParamDescriptor makeMeterScopeSyncParam()
{
    return { kMeterScopeSyncParamId, "Scope Sync", 1.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterScopeDivisionParam()
{
    // 1/32..16/1, default "1/4".
    return { kMeterScopeDivisionParamId, "Scope Division", 3.0f, { 0.0f, 9.0f }, false, std::nullopt, true };
}

ParamDescriptor makeMeterScopeModParam()
{
    // 3 choices: Straight, Dotted, Triplet. Stepped index 0..2.
    return { kMeterScopeModParamId, "Scope Mod", 0.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// Selects 128 or 512 scope points.
ParamDescriptor makeMeterScopeQualityParam()
{
    // 2 choices: Low, High. Stepped index 0..1.
    return { kMeterScopeQualityParamId, "Scope Quality", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// Selects the 2048 or 8192 point analyzer.
ParamDescriptor makeMeterSpectrumQualityParam()
{
    // 2 choices: Low, High. Stepped index 0..1.
    return { kMeterSpectrumQualityParamId, "Spectrum Quality", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true };
}

// Frontend-only, defaults to Curve.
ParamDescriptor makeMeterSpectrumShapeParam()
{
    // Appended Sono keeps saved indices.
    return { kMeterSpectrumShapeParamId, "Spectrum Shape", 0.0f, { 0.0f, 2.0f }, false, std::nullopt, true };
}

// Display-only target line.
ParamDescriptor makeMeterLoudnessTargetParam()
{
    // -14, -16, -23, -24 LUFS. Default -23.
    // -24 appended to keep saved indices.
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
        // Absent means 1, keeping old saves identical.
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
    // Empty until a sample is picked.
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

void reconcileBeatLengthParam (NodeDescriptor& d, uint32_t paramId, float maxBeats)
{
    for (auto& p : d.params)
    {
        if (p.id == paramId)
        {
            p.range = { 0.25f, maxBeats };
            p.stepped = false;
        }
    }
}

void widenParamRange (NodeDescriptor& d, uint32_t paramId, juce::Range<float> range)
{
    for (auto& p : d.params)
        if (p.id == paramId)
            p.range = p.range.getUnionWith (range);
}

void widenModRateParams (NodeDescriptor& d, uint32_t rateHzParamId, uint32_t lengthBeatsParamId)
{
    widenParamRange (d, rateHzParamId, { minModRateHz, minModRateHz });
    widenParamRange (d, lengthBeatsParamId, { maxModLengthBeats, maxModLengthBeats });
}

const PortDescriptor* findNodePort (const NodeDescriptor& d, PortId portId, PortDirection direction)
{
    for (const auto& p : d.ports)
        if (p.id == portId && p.direction == direction)
            return &p;
    return nullptr;
}

} // namespace loom
