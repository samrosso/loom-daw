#include "NodeKindTraits.h"
#include "DrumSynthLayout.h"
#include "DrumSynthProcessor.h"

namespace loom
{

namespace
{
using namespace drumsynth;

void buildDrumSynth (NodeDescriptor& d)
{
    d.ports.push_back ({ midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ chokeInPortId, "Choke In", PortKind::Midi, PortDirection::In, 0 });

    const auto& kick = typeSpecs[0];
    constexpr bool stepped = true;
    d.params.push_back ({ typeParamId, "Type", 0.0f, { 0.0f, (float) (numTypes - 1) }, true, std::nullopt, stepped });
    d.params.push_back ({ levelParamId, "Output Gain", 0.0f, { minLevelDb, maxLevelDb }, true });
    d.params.push_back ({ panParamId, "Pan", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ velocityParamId, "Velocity", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ rootParamId, "Root", (float) kick.root, { 0.0f, 127.0f }, true });
    d.params.push_back ({ listenParamId, "Listen", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, stepped });
    d.params.push_back ({ keyTrackParamId, "Key Track", kick.keyTrack, { 0.0f, 1.0f }, true });
    d.params.push_back ({ tuneParamId, "Tune", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ voicesParamId, "Voices", (float) kick.voices, { 1.0f, (float) maxVoices }, true });
    d.params.push_back ({ bendRangeParamId, "Bend Range", 2.0f, { 0.0f, 24.0f }, true });
    for (auto& p : DrumSynthProcessor::makeAddedParams())
        d.params.push_back (std::move (p));

    // Every Type is stored. Only the current one is exposed.
    for (int type = 0; type < numTypes; ++type)
    {
        const auto& spec = typeSpecs[(size_t) type];
        for (int local = 0; local < spec.numKnobs; ++local)
        {
            const auto& knob = spec.knobs[(size_t) local];
            d.params.push_back ({ soundParamId (type, local), knob.name, knob.defaultValue, { knob.min, knob.max }, type == 0 });
        }
    }
}

void deriveDrumSynthFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (const auto decoded = decodeSoundParamId (p.id))
            p.logarithmic = typeSpecs[(size_t) decoded->type].knobs[(size_t) decoded->local].logarithmic;
}
} // namespace

const NodeKindTraits& drumSynthTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::DrumSynth,
        .wireName = "drumSynth",
        .buildDescriptor = &buildDrumSynth,
        .deriveParamFlags = &deriveDrumSynthFlags,
        .createProcessor = &makeNodeProcessor<DrumSynthProcessor>,
        // Knob names repeat across Types: tapers come from the spec.
        .nameDerivedLogTaper = false,
    };
    return traits;
}

} // namespace loom
