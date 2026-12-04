#include "ArrangementJson.h"

namespace loom
{

namespace
{
    juce::String kindToString (ArrangementSegmentKind kind)
    {
        switch (kind)
        {
            case ArrangementSegmentKind::Input: return "input";
            case ArrangementSegmentKind::Off:   return "off";
            case ArrangementSegmentKind::Auto:  break;
        }
        return "auto";
    }

    ArrangementSegmentKind kindFromString (const juce::String& s)
    {
        if (s == "input") return ArrangementSegmentKind::Input;
        if (s == "off")   return ArrangementSegmentKind::Off;
        return ArrangementSegmentKind::Auto;
    }

    double asDouble (const juce::var& v, double fallback)
    {
        return (v.isDouble() || v.isInt() || v.isInt64()) ? static_cast<double> (v) : fallback;
    }

    int64_t asInt (const juce::var& v, int64_t fallback)
    {
        return (v.isDouble() || v.isInt() || v.isInt64()) ? static_cast<int64_t> (static_cast<double> (v)) : fallback;
    }
}

juce::var arrangementToVar (const ArrangementState& state)
{
    auto* root = new juce::DynamicObject();

    juce::Array<juce::var> lanes;
    for (const auto& lane : state.lanes)
    {
        auto* lo = new juce::DynamicObject();
        lo->setProperty ("kind", lane.isAutomation()  ? "automation"
                             : lane.isAudioLoop() ? "audioLoop"
                             : lane.isPianoRoll() ? "pianoRoll"
                                                  : "switch");
        lo->setProperty ("nodeId", static_cast<juce::int64> (lane.nodeId));
        lo->setProperty ("paramId", static_cast<juce::int64> (lane.paramId));
        lo->setProperty ("height", lane.heightPx);
        lo->setProperty ("collapsed", lane.collapsed);
        lo->setProperty ("colour", lane.colour);

        juce::Array<juce::var> clips;
        for (const auto& c : lane.clips)
        {
            auto* co = new juce::DynamicObject();
            co->setProperty ("id", static_cast<juce::int64> (c.id));
            co->setProperty ("name", c.name);
            co->setProperty ("colour", c.colour);
            co->setProperty ("start", c.startBeats);
            co->setProperty ("length", c.lengthBeats);
            co->setProperty ("kind", kindToString (c.kind));
            co->setProperty ("port", static_cast<int> (c.inputPort));

            juce::Array<juce::var> points;
            for (const auto& p : c.points)
            {
                auto* po = new juce::DynamicObject();
                po->setProperty ("offset", p.offsetBeats);
                po->setProperty ("value", static_cast<double> (p.value));
                po->setProperty ("tension", static_cast<double> (p.tension));
                points.add (juce::var (po));
            }
            co->setProperty ("points", points);
            clips.add (juce::var (co));
        }
        lo->setProperty ("clips", clips);
        lanes.add (juce::var (lo));
    }
    root->setProperty ("lanes", lanes);

    juce::Array<juce::var> markers;
    for (const auto& m : state.markers)
    {
        auto* mo = new juce::DynamicObject();
        mo->setProperty ("id", static_cast<juce::int64> (m.id));
        mo->setProperty ("name", m.name);
        mo->setProperty ("colour", m.colour);
        mo->setProperty ("start", m.startBeats);
        markers.add (juce::var (mo));
    }
    root->setProperty ("markers", markers);

    juce::Array<juce::var> tempoPoints;
    for (const auto& p : state.tempoPoints)
    {
        auto* po = new juce::DynamicObject();
        po->setProperty ("id", static_cast<juce::int64> (p.id));
        po->setProperty ("start", p.startBeats);
        po->setProperty ("bpm", p.bpm);
        po->setProperty ("ramp", p.ramp);
        tempoPoints.add (juce::var (po));
    }
    root->setProperty ("tempoPoints", tempoPoints);

    juce::Array<juce::var> meters;
    for (const auto& m : state.meterChanges)
    {
        auto* mo = new juce::DynamicObject();
        mo->setProperty ("id", static_cast<juce::int64> (m.id));
        mo->setProperty ("bar", m.bar);
        mo->setProperty ("numerator", m.numerator);
        mo->setProperty ("denominator", m.denominator);
        meters.add (juce::var (mo));
    }
    root->setProperty ("meterChanges", meters);
    root->setProperty ("beatsPerBar", state.beatsPerBar);
    root->setProperty ("beatUnit", state.beatUnit);
    root->setProperty ("tempoLaneShown", state.tempoLaneShown);
    root->setProperty ("meterRowShown", state.meterRowShown);

    root->setProperty ("songEnd", state.songEndBeats);
    root->setProperty ("loopEnabled", state.loopEnabled);
    root->setProperty ("loopStart", state.loopStartBeats);
    root->setProperty ("loopEnd", state.loopEndBeats);
    root->setProperty ("snap", state.snap);
    root->setProperty ("nextId", static_cast<juce::int64> (state.nextId));
    return juce::var (root);
}

ArrangementState arrangementFromVar (const juce::var& value)
{
    ArrangementState state;
    if (! value.isObject())
        return state;

    if (const auto* lanes = value["lanes"].getArray())
    {
        for (const auto& lv : *lanes)
        {
            ArrangementLane lane;
            const auto kind = lv["kind"].toString();
            lane.kind = kind == "automation"  ? ArrangementLaneKind::Automation
                      : kind == "audioLoop"   ? ArrangementLaneKind::AudioLoop
                      : kind == "pianoRoll"   ? ArrangementLaneKind::PianoRoll
                                              : ArrangementLaneKind::Switch;
            lane.nodeId = static_cast<NodeId> (asInt (lv["nodeId"], 0));
            lane.paramId = static_cast<uint32_t> (asInt (lv["paramId"], 0));
            lane.heightPx = static_cast<int> (asInt (lv["height"], 0));
            lane.collapsed = static_cast<bool> (lv["collapsed"]);
            lane.colour = arrangementColourFromVar (lv["colour"], lane.colour);
            if (const auto* clips = lv["clips"].getArray())
            {
                for (const auto& cv : *clips)
                {
                    ArrangementClip c;
                    c.id = static_cast<ArrangementItemId> (asInt (cv["id"], 0));
                    c.name = cv["name"].toString();
                    c.colour = arrangementColourFromVar (cv["colour"], lane.colour);
                    c.startBeats = asDouble (cv["start"], 0.0);
                    c.lengthBeats = asDouble (cv["length"], 0.0);
                    c.kind = kindFromString (cv["kind"].toString());
                    c.inputPort = static_cast<PortId> (asInt (cv["port"], 0));
                    if (const auto* points = cv["points"].getArray())
                        for (const auto& pv : *points)
                            c.points.push_back ({ asDouble (pv["offset"], 0.0),
                                                  static_cast<float> (asDouble (pv["value"], 0.5)),
                                                  static_cast<float> (asDouble (pv["tension"], 0.0)) });
                    lane.clips.push_back (std::move (c));
                }
            }
            state.lanes.push_back (std::move (lane));
        }
    }

    if (const auto* markers = value["markers"].getArray())
    {
        for (const auto& mv : *markers)
        {
            ArrangementMarker m;
            m.id = static_cast<ArrangementItemId> (asInt (mv["id"], 0));
            m.name = mv["name"].toString();
            m.colour = arrangementColourFromVar (mv["colour"], m.colour);
            m.startBeats = asDouble (mv["start"], 0.0);
            state.markers.push_back (std::move (m));
        }
    }

    if (const auto* points = value["tempoPoints"].getArray())
        for (const auto& pv : *points)
            state.tempoPoints.push_back ({ static_cast<ArrangementItemId> (asInt (pv["id"], 0)), asDouble (pv["start"], 0.0),
                                           asDouble (pv["bpm"], 120.0), static_cast<bool> (pv["ramp"]) });

    if (const auto* meters = value["meterChanges"].getArray())
        for (const auto& mv : *meters)
            state.meterChanges.push_back ({ static_cast<ArrangementItemId> (asInt (mv["id"], 0)),
                                            static_cast<int> (asInt (mv["bar"], 0)),
                                            static_cast<int> (asInt (mv["numerator"], arrangementDefaultBeatsPerBar)),
                                            static_cast<int> (asInt (mv["denominator"], 4)) });
    state.beatsPerBar = static_cast<int> (asInt (value["beatsPerBar"], arrangementDefaultBeatsPerBar));
    state.beatUnit = static_cast<int> (asInt (value["beatUnit"], 4));
    state.tempoLaneShown = static_cast<bool> (value["tempoLaneShown"]);
    state.meterRowShown = static_cast<bool> (value["meterRowShown"]);

    state.songEndBeats = asDouble (value["songEnd"], 0.0);
    state.loopEnabled = static_cast<bool> (value["loopEnabled"]);
    state.loopStartBeats = asDouble (value["loopStart"], 0.0);
    state.loopEndBeats = asDouble (value["loopEnd"], 0.0);
    state.snap = static_cast<int> (asInt (value["snap"], 0));
    state.nextId = static_cast<ArrangementItemId> (asInt (value["nextId"], 1));
    return state;
}

} // namespace loom
