// Drum Synth, ProjectController's half.

#include "ProjectController.h"

#include "../Nodes/DrumSynthLayout.h"
#include "../Nodes/DrumSynthProcessor.h"
#include "../Nodes/DrumSynthVoice.h"

#include <cmath>

namespace loom
{

namespace
{
    using namespace drumsynth;

    constexpr float previewMaxSeconds = 2.2f;

    float paramValue (const NodeDescriptor& d, uint32_t id, float fallback)
    {
        for (const auto& p : d.params)
            if (p.id == id)
                return p.defaultValue;
        return fallback;
    }
}

bool ProjectController::setDrumSynthType (NodeId id, int type)
{
    if (refuseFrozenEdit (id, "setDrumSynthType"))
        return false;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumSynth || type < 0 || type >= numTypes)
        return false;

    if (juce::roundToInt (paramValue (*desc, typeParamId, 0.0f)) == type)
        return true;

    // Copied: the edits below reshape desc->params.
    std::vector<uint32_t> modulated;
    for (const auto& p : desc->params)
        if (const auto decoded = decodeSoundParamId (p.id); decoded && decoded->type != type && p.mappedControlPort)
            modulated.push_back (p.id);

    const auto& spec = typeSpecs[(size_t) type];
    const std::pair<uint32_t, float> values[] = {
        { typeParamId, (float) type },
        { rootParamId, (float) spec.root },
        { voicesParamId, (float) spec.voices },
        { keyTrackParamId, spec.keyTrack },
    };

    beginUndoGroup();

    for (const auto paramId : modulated)
        (void) setControlTarget (id, paramId, false);

    for (const auto& [paramId, value] : values)
    {
        graphModel.setParam (id, paramId, value);
        projectState.setParam (id, paramId, value);
    }

    std::vector<std::pair<uint32_t, bool>> exposure;
    if (const auto* updated = graphModel.getNodeDescriptor (id))
        for (const auto& p : updated->params)
            if (const auto decoded = decodeSoundParamId (p.id); decoded && p.exposed != (decoded->type == type))
                exposure.emplace_back (p.id, decoded->type == type);

    for (const auto& [paramId, exposed] : exposure)
        mapParameter (id, paramId, exposed);

    endUndoGroup();
    return true;
}

bool ProjectController::auditionDrumSynth (NodeId id, int note, float velocity)
{
    if (refuseFrozenEdit (id, "auditionDrumSynth"))
        return false;

    auto* synth = dynamic_cast<DrumSynthProcessor*> (graphModel.getLiveProcessor (id));
    if (synth == nullptr)
        return false;

    synth->pushAudition (note, velocity);
    return true;
}

std::vector<float> ProjectController::renderDrumSynthPreview (NodeId id, double sampleRate) const
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::DrumSynth)
        return {};

    const int type = clampType (juce::roundToInt (paramValue (*desc, typeParamId, 0.0f)));
    const auto& spec = typeSpecs[(size_t) type];
    Knobs knobs {};
    for (int local = 0; local < spec.numKnobs; ++local)
        knobs[(size_t) local] = paramValue (*desc, soundParamId (type, local), spec.knobs[(size_t) local].defaultValue);

    auto samples = renderPreview ((DrumType) type, knobs, (float) sampleRate, previewMaxSeconds);

    // Level capped at 0 dB: a boost never clips the view.
    const float db = juce::jmin (0.0f, paramValue (*desc, levelParamId, 0.0f));
    const float gain = DrumSynthProcessor::levelRange.toGain (db);
    for (auto& s : samples)
        s *= gain;
    return samples;
}

} // namespace loom
