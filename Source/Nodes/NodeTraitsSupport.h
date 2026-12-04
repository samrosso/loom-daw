#pragma once

#include "NodeKindTraits.h"
#include "../Persistence/ProjectStateIds.h"

#include <vector>

/*  Helpers shared by more than one <Kind>Traits.cpp: params two kinds both
    declare, and the save/load/bridge shapes a family of kinds shares
    (MIDI patterns, drawn curves, sample paths, switch schedules, tunnels). */

namespace loom
{

// --- Shared params -------------------------------------------------------

// The shared "Quality" (Low / High) stepped param every Control-rate
// modulation source carries, see kControlSourceQualityParamId. Low (0,
// default) keeps the router's auto delivery; High (1) forces per-sample
// delivery into the target and bypasses its smoothing.
[[nodiscard]] ParamDescriptor makeControlQualityParam();

// The Meter and Output nodes' shared AdvancedDbMeter widget params
// (ui/src/nodes/meterShared.tsx). See kMeterScaleParamId (GraphTypes.h) for
// why these ids are shared rather than declared per kind.
[[nodiscard]] ParamDescriptor makeMeterScaleParam();
[[nodiscard]] ParamDescriptor makeMeterBallisticsParam();
[[nodiscard]] ParamDescriptor makeMeterTargetParam();
[[nodiscard]] ParamDescriptor makeMeterViewParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumSlopeParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumHoldParam();
[[nodiscard]] ParamDescriptor makeMeterScopeWindowParam();
[[nodiscard]] ParamDescriptor makeMeterScopeSyncParam();
[[nodiscard]] ParamDescriptor makeMeterScopeDivisionParam();
[[nodiscard]] ParamDescriptor makeMeterScopeModParam();
[[nodiscard]] ParamDescriptor makeMeterScopeQualityParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumQualityParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumShapeParam();
[[nodiscard]] ParamDescriptor makeMeterLoudnessTargetParam();
[[nodiscard]] ParamDescriptor makeMeterResetOnPlayParam();
[[nodiscard]] ParamDescriptor makeMeterChannelModeParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumSpeedParam();
[[nodiscard]] ParamDescriptor makeMeterSpectrumRangeParam();

// --- MIDI pattern (PianoRoll, Sequencer, MidiRecorder) -------------------
// See NodeDescriptor::midiNotes: all three kinds share the field.

void savePatternState (const NodeDescriptor& d, juce::ValueTree& vt);

// `missingVelocity` is what a note saved without a velocity reads back as.
void loadPatternState (NodeDescriptor& d, const juce::ValueTree& vt, double missingVelocity);

// Piano Roll v2 lanes (GraphTypes.h PianoRollLane): ValueTree and bridge
// shapes. Every reader goes through sanitizePianoRollLanes, which keeps at
// most maxPianoRollLanes lanes with unique ids 1..max, sorted points
// clamped to range.
[[nodiscard]] juce::ValueTree pianoRollLaneToVT (const PianoRollLane& lane);
[[nodiscard]] std::vector<PianoRollLane> loadPianoRollLanes (const juce::ValueTree& vt);
[[nodiscard]] std::vector<PianoRollLane> sanitizePianoRollLanes (std::vector<PianoRollLane> lanes);
[[nodiscard]] juce::var pianoRollLanesToVar (const std::vector<PianoRollLane>& lanes);
[[nodiscard]] std::vector<PianoRollLane> pianoRollLanesFromVar (const juce::var& v);

void writePatternBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- Drawn curve points (CurveLfo, Oscillator's custom waveform) ---------

void saveCurvePoints (juce::ValueTree& vt, const juce::Identifier& elementType,
                      const std::vector<CurveLfoPoint>& points);

// Reads every `elementType` child. A point saved before curvePointTension
// existed carries the old Bezier bend; the whole curve converts once every
// point is read, since a segment's conversion needs its end point too.
[[nodiscard]] std::vector<CurveLfoPoint> loadCurvePoints (const juce::ValueTree& vt, const juce::Identifier& elementType);

[[nodiscard]] juce::var curvePointsToVar (const std::vector<CurveLfoPoint>& points);

// --- Sample path (every NodeKindTraits::holdsSample kind) ------------------
// See NodeDescriptor::samplePath: only the path persists, never the audio.

void saveSampleState (const NodeDescriptor& d, juce::ValueTree& vt);
void loadSampleState (NodeDescriptor& d, const juce::ValueTree& vt);
void writeSampleBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- Tunnel channel (TunnelIn, TunnelOut) ----------------------------------

void saveTunnelState (const NodeDescriptor& d, juce::ValueTree& vt);
void loadTunnelState (NodeDescriptor& d, const juce::ValueTree& vt);

// Always sent for a tunnel, empty included, so the UI can tell an unlinked
// tunnel from one whose field it has not heard about.
void writeTunnelBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- AudioLoop tracks ------------------------------------------------------

// One AudioLoopTrack child with its AudioLoopClip children. Shared by
// AudioLoop's saveState and ProjectState::setAudioLoopTracks(), so the two
// can never write different shapes. Names and colours are written only when
// set, so a project that never uses them reads as before.
[[nodiscard]] juce::ValueTree audioLoopTrackToVT (const AudioLoopTrackDescriptor& track);
[[nodiscard]] AudioLoopTrackDescriptor audioLoopTrackFromVT (const juce::ValueTree& trackVt);

// --- Switch schedule (MidiSwitch, AudioSwitch) ------------------------------
// Mode/Grid ride as ordinary Param children; these are the structured
// per-input fields a knob can't represent. Both kinds share the leaf
// property names and differ only in element types and descriptor fields.

template <typename Step, typename Weight>
void saveSwitchSchedule (juce::ValueTree& vt,
                         const juce::Identifier& activeProperty, const std::optional<PortId>& active,
                         const juce::Identifier& queuedProperty, const std::optional<PortId>& queued,
                         const juce::Identifier& stepType, const std::vector<Step>& steps,
                         const juce::Identifier& weightType, const std::vector<Weight>& weights)
{
    if (active.has_value())
        vt.setProperty (activeProperty, static_cast<int> (*active), nullptr);
    if (queued.has_value())
        vt.setProperty (queuedProperty, static_cast<int> (*queued), nullptr);

    for (const auto& step : steps)
    {
        juce::ValueTree svt { stepType };
        svt.setProperty (VT::rotationStepInputPort, static_cast<int> (step.inputPort), nullptr);
        svt.setProperty (VT::rotationStepLengthBeats, step.lengthBeats, nullptr);
        vt.appendChild (svt, nullptr);
    }

    for (const auto& weight : weights)
    {
        juce::ValueTree wvt { weightType };
        wvt.setProperty (VT::weightInputPort, static_cast<int> (weight.inputPort), nullptr);
        wvt.setProperty (VT::weightValue, static_cast<double> (weight.weight), nullptr);
        vt.appendChild (wvt, nullptr);
    }
}

// Returns true when a step was saved before free lengths (whole Grid units,
// rotationStepLengthBars): its lengthBeats then holds that unit COUNT, and the
// caller multiplies by the node's Grid once its params are reconciled
// (convertLegacySwitchStepLengths).
template <typename Step, typename Weight>
[[nodiscard]] bool loadSwitchSchedule (const juce::ValueTree& vt,
                         const juce::Identifier& activeProperty, std::optional<PortId>& active,
                         const juce::Identifier& queuedProperty, std::optional<PortId>& queued,
                         const juce::Identifier& stepType, std::vector<Step>& steps,
                         const juce::Identifier& weightType, std::vector<Weight>& weights)
{
    bool legacyLengths = false;

    if (vt.hasProperty (activeProperty))
        active = static_cast<PortId> (static_cast<int> (vt.getProperty (activeProperty)));
    if (vt.hasProperty (queuedProperty))
        queued = static_cast<PortId> (static_cast<int> (vt.getProperty (queuedProperty)));

    for (const auto& child : vt)
    {
        if (child.getType() == stepType)
        {
            Step step;
            step.inputPort = static_cast<PortId> (static_cast<int> (child.getProperty (VT::rotationStepInputPort, 0)));
            if (child.hasProperty (VT::rotationStepLengthBeats))
            {
                step.lengthBeats = snapSequenceStepBeats (static_cast<double> (child.getProperty (VT::rotationStepLengthBeats)));
            }
            else
            {
                step.lengthBeats = static_cast<double> (juce::jmax (1, static_cast<int> (child.getProperty (VT::rotationStepLengthBars, 1))));
                legacyLengths = true;
            }
            steps.push_back (step);
        }
        else if (child.getType() == weightType)
        {
            Weight weight;
            weight.inputPort = static_cast<PortId> (static_cast<int> (child.getProperty (VT::weightInputPort, 0)));
            weight.weight = static_cast<float> (static_cast<double> (child.getProperty (VT::weightValue, 1.0)));
            weights.push_back (weight);
        }
    }

    return legacyLengths;
}

// The second half of loadSwitchSchedule's legacy path: Grid units to beats.
template <typename Step>
void convertLegacySwitchStepLengths (std::vector<Step>& steps, const NodeDescriptor& d, uint32_t gridParamId)
{
    double gridBeats = 4.0;
    for (const auto& param : d.params)
        if (param.id == gridParamId)
            gridBeats = static_cast<double> (param.defaultValue);

    for (auto& step : steps)
        step.lengthBeats = snapSequenceStepBeats (step.lengthBeats * gridBeats);
}

// Persisted "last known" values, not live state. The live-resolved
// active/pending input reaches the frontend via the midi-switch-update /
// audio-switch-update push events. Both kinds use the same generic wire keys
// ("activeInput"/"queuedInput"/"rotation"/"weights"), so the frontend reuses
// one set of NodeDescriptor fields.
template <typename Step, typename Weight>
void writeSwitchBridgeState (juce::DynamicObject& obj, const std::optional<PortId>& active,
                             const std::optional<PortId>& queued, const std::vector<Step>& steps,
                             const std::vector<Weight>& weights)
{
    if (active.has_value())
        obj.setProperty ("activeInput", static_cast<int> (*active));
    if (queued.has_value())
        obj.setProperty ("queuedInput", static_cast<int> (*queued));

    juce::Array<juce::var> rotation;
    for (const auto& step : steps)
    {
        auto* stepObj = new juce::DynamicObject();
        stepObj->setProperty ("inputPort", static_cast<int> (step.inputPort));
        stepObj->setProperty ("lengthBeats", step.lengthBeats);
        rotation.add (juce::var (stepObj));
    }
    obj.setProperty ("rotation", rotation);

    juce::Array<juce::var> weightArray;
    for (const auto& w : weights)
    {
        auto* weightObj = new juce::DynamicObject();
        weightObj->setProperty ("inputPort", static_cast<int> (w.inputPort));
        weightObj->setProperty ("weight", static_cast<double> (w.weight));
        weightArray.add (juce::var (weightObj));
    }
    obj.setProperty ("weights", weightArray);
}

// Appends a param with the given id at the given defaults when a project
// saved before that param existed carries no child for it. Reconciles to
// current code on load, self-heals on the next save.
void addParamIfMissing (NodeDescriptor& d, uint32_t id, const juce::String& name, float defaultValue,
                        juce::Range<float> range, bool stepped = false);

// A synced length param that used to be a stepped fixed-division index and
// is now a direct beat count (MidiSwitch/AudioSwitch Grid, Lfo's synced
// Rate). range/stepped are persisted, so a project saved before that
// migration still carries the old {0,3}/{0,9} stepped range, which would
// clamp every later edit. Reconciled to {0.25, 64} continuous on every
// load. The raw value is deliberately left as-is: an old index now reads as
// that many beats, a one-time cost the migration accepted.
void reconcileBeatLengthParam (NodeDescriptor& d, uint32_t paramId);

// The port with this id and direction, or nullptr.
[[nodiscard]] const PortDescriptor* findNodePort (const NodeDescriptor& d, PortId portId, PortDirection direction);

} // namespace loom
