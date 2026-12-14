#pragma once

#include "NodeKindTraits.h"
#include "ModRateLimits.h"
#include "../Persistence/ProjectStateIds.h"

#include <vector>

// Helpers shared by several <Kind>Traits.cpp files.

namespace loom
{

// --- Shared params -------------------------------------------------------

// Shared Control-rate Quality param. High forces per-sample.
[[nodiscard]] ParamDescriptor makeControlQualityParam();

// Shared Meter and Output widget params.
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

// --- MIDI pattern, see NodeDescriptor::midiNotes -------------------------

void savePatternState (const NodeDescriptor& d, juce::ValueTree& vt);

// `missingVelocity` is the default for unsaved velocity.
void loadPatternState (NodeDescriptor& d, const juce::ValueTree& vt, double missingVelocity);

// Piano Roll lanes. Readers use sanitizePianoRollLanes.
[[nodiscard]] juce::ValueTree pianoRollLaneToVT (const PianoRollLane& lane);
[[nodiscard]] std::vector<PianoRollLane> loadPianoRollLanes (const juce::ValueTree& vt);
[[nodiscard]] std::vector<PianoRollLane> sanitizePianoRollLanes (std::vector<PianoRollLane> lanes);
[[nodiscard]] juce::var pianoRollLanesToVar (const std::vector<PianoRollLane>& lanes);
[[nodiscard]] std::vector<PianoRollLane> pianoRollLanesFromVar (const juce::var& v);

void writePatternBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- Drawn curve points ---

void saveCurvePoints (juce::ValueTree& vt, const juce::Identifier& elementType,
                      const std::vector<CurveLfoPoint>& points);

// Legacy Bezier curves convert after reading all points.
[[nodiscard]] std::vector<CurveLfoPoint> loadCurvePoints (const juce::ValueTree& vt, const juce::Identifier& elementType);

[[nodiscard]] juce::var curvePointsToVar (const std::vector<CurveLfoPoint>& points);

// --- Sample path ---
// Only the path persists, never audio.

void saveSampleState (const NodeDescriptor& d, juce::ValueTree& vt);
void loadSampleState (NodeDescriptor& d, const juce::ValueTree& vt);
void writeSampleBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- Tunnel channel ---

void saveTunnelState (const NodeDescriptor& d, juce::ValueTree& vt);
void loadTunnelState (NodeDescriptor& d, const juce::ValueTree& vt);

// Sent even when empty, marking it unlinked.
void writeTunnelBridgeState (const NodeDescriptor& d, juce::DynamicObject& obj);

// --- AudioLoop tracks ------------------------------------------------------

// Shared by saveState and setAudioLoopTracks().
// Names and colours are written only when set.
[[nodiscard]] juce::ValueTree audioLoopTrackToVT (const AudioLoopTrackDescriptor& track);
[[nodiscard]] AudioLoopTrackDescriptor audioLoopTrackFromVT (const juce::ValueTree& trackVt);

// --- Switch schedule, both switches ---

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

// Returns true for legacy step lengths in Grid units.
// Caller converts with convertLegacySwitchStepLengths.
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

// Legacy Grid units to beats.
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

// Persisted last values; live ones arrive by push events.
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

// Backfills params older projects lack.
void addParamIfMissing (NodeDescriptor& d, uint32_t id, const juce::String& name, float defaultValue,
                        juce::Range<float> range, bool stepped = false);

// Resets the old stepped range, which would clamp edits.
// Old index values now read as beats.
void reconcileBeatLengthParam (NodeDescriptor& d, uint32_t paramId, float maxBeats = 64.0f);

// Saved ranges load as written, so widen old ones.
void widenParamRange (NodeDescriptor& d, uint32_t paramId, juce::Range<float> range);

// Hz floor to minModRateHz, length cap to maxModLengthBeats.
void widenModRateParams (NodeDescriptor& d, uint32_t rateHzParamId, uint32_t lengthBeatsParamId);

// The port with this id and direction, or nullptr.
[[nodiscard]] const PortDescriptor* findNodePort (const NodeDescriptor& d, PortId portId, PortDirection direction);

} // namespace loom
