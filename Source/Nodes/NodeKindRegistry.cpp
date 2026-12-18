#include "NodeKindTraits.h"
#include "ParamOptionLabels.h"

#include <array>

namespace loom
{

// Function-local statics: nothing built during static init.
const NodeKindTraits& gainTraits();
const NodeKindTraits& panTraits();
const NodeKindTraits& fadeTraits();
const NodeKindTraits& mixerTraits();
const NodeKindTraits& outputTraits();
const NodeKindTraits& inputTraits();
const NodeKindTraits& feedbackDelayTraits();
const NodeKindTraits& pluginInstanceTraits();
const NodeKindTraits& pianoRollTraits();
const NodeKindTraits& sequencerTraits();
const NodeKindTraits& pianoInputTraits();
const NodeKindTraits& samplerTraits();
const NodeKindTraits& oscillatorTraits();
const NodeKindTraits& filterTraits();
const NodeKindTraits& compressorTraits();
const NodeKindTraits& limiterTraits();
const NodeKindTraits& gateTraits();
const NodeKindTraits& pitchTrackerTraits();
const NodeKindTraits& chorusTraits();
const NodeKindTraits& reverbTraits();
const NodeKindTraits& stereoUtilityTraits();
const NodeKindTraits& meterTraits();
const NodeKindTraits& lfoTraits();
const NodeKindTraits& envelopeTraits();
const NodeKindTraits& curveLfoTraits();
const NodeKindTraits& midiSwitchTraits();
const NodeKindTraits& audioSwitchTraits();
const NodeKindTraits& noiseModulatorTraits();
const NodeKindTraits& macroTraits();
const NodeKindTraits& buttonMacroTraits();
const NodeKindTraits& midiTransposeTraits();
const NodeKindTraits& arpeggiatorTraits();
const NodeKindTraits& mathTraits();
const NodeKindTraits& granularTraits();
const NodeKindTraits& scaleFitTraits();
const NodeKindTraits& delayTraits();
const NodeKindTraits& bandSplitterTraits();
const NodeKindTraits& parametricEqTraits();
const NodeKindTraits& stereoSplitterTraits();
const NodeKindTraits& stereoMergerTraits();
const NodeKindTraits& recorderTraits();
const NodeKindTraits& midiRecorderTraits();
const NodeKindTraits& resamplerTraits();
const NodeKindTraits& audioLoopTraits();
const NodeKindTraits& groupTraits();
const NodeKindTraits& groupInputTraits();
const NodeKindTraits& groupOutputTraits();
const NodeKindTraits& noteTraits();
const NodeKindTraits& tunnelInTraits();
const NodeKindTraits& tunnelOutTraits();
const NodeKindTraits& saturationTraits();
const NodeKindTraits& midiVelocityTraits();
const NodeKindTraits& midiClockTraits();
const NodeKindTraits& envelopeFollowerTraits();
const NodeKindTraits& phaserTraits();
const NodeKindTraits& flangerTraits();
const NodeKindTraits& hardwareInputTraits();
const NodeKindTraits& drumKitTraits();
const NodeKindTraits& drumPatternTraits();
const NodeKindTraits& midiOutputTraits();
const NodeKindTraits& midiSplitterTraits();
const NodeKindTraits& midiToControlTraits();
const NodeKindTraits& looperTraits();
const NodeKindTraits& vocoderTraits();
const NodeKindTraits& pitchShifterTraits();
const NodeKindTraits& modSwitchTraits();
const NodeKindTraits& drumSynthTraits();
const NodeKindTraits& chordTraits();

namespace
{
    using TraitsTable = std::array<const NodeKindTraits*, (size_t) nodeKindCount>;

    TraitsTable buildTable()
    {
        const NodeKindTraits* all[] = {
            &gainTraits(), &panTraits(), &fadeTraits(), &mixerTraits(), &outputTraits(), &inputTraits(),
            &feedbackDelayTraits(), &pluginInstanceTraits(), &pianoRollTraits(), &sequencerTraits(),
            &pianoInputTraits(), &samplerTraits(), &oscillatorTraits(), &filterTraits(), &compressorTraits(),
            &limiterTraits(), &gateTraits(), &pitchTrackerTraits(), &chorusTraits(),
            &reverbTraits(), &stereoUtilityTraits(), &meterTraits(), &lfoTraits(), &envelopeTraits(),
            &curveLfoTraits(), &midiSwitchTraits(), &audioSwitchTraits(), &noiseModulatorTraits(),
            &macroTraits(), &buttonMacroTraits(), &midiTransposeTraits(), &arpeggiatorTraits(), &mathTraits(),
            &granularTraits(), &scaleFitTraits(), &delayTraits(), &bandSplitterTraits(), &parametricEqTraits(),
            &stereoSplitterTraits(), &stereoMergerTraits(), &recorderTraits(), &midiRecorderTraits(),
            &resamplerTraits(), &audioLoopTraits(), &groupTraits(), &groupInputTraits(), &groupOutputTraits(),
            &noteTraits(), &tunnelInTraits(), &tunnelOutTraits(), &saturationTraits(), &midiVelocityTraits(),
            &midiClockTraits(), &envelopeFollowerTraits(), &phaserTraits(), &flangerTraits(), &hardwareInputTraits(),
            &drumKitTraits(), &drumPatternTraits(), &midiOutputTraits(), &midiSplitterTraits(),
            &midiToControlTraits(), &looperTraits(), &vocoderTraits(), &pitchShifterTraits(), &modSwitchTraits(),
            &drumSynthTraits(), &chordTraits(),
        };

        TraitsTable table {};
        for (const auto* traits : all)
        {
            const auto index = (size_t) traits->kind;
            jassert (index < table.size());
            jassert (table[index] == nullptr);   // two entries claim one kind
            table[index] = traits;
        }
        return table;
    }

    const TraitsTable& table()
    {
        static const TraitsTable t = buildTable();
        return t;
    }
}

const NodeKindTraits& nodeKindTraits (NodeKind kind) noexcept
{
    static const NodeKindTraits unregistered {};
    const auto index = (size_t) kind;
    const auto& t = table();
    if (index < t.size() && t[index] != nullptr)
        return *t[index];
    return unregistered;
}

juce::String nodeKindWireName (NodeKind kind)
{
    const auto* name = nodeKindTraits (kind).wireName;
    return name != nullptr ? juce::String (name) : juce::String ("unknown");
}

std::optional<NodeKind> nodeKindFromWireName (const juce::String& name)
{
    for (const auto* traits : table())
        if (traits != nullptr && traits->creatableByName && traits->wireName != nullptr && name.equalsIgnoreCase (traits->wireName))
            return traits->kind;
    return std::nullopt;
}

juce::StringArray creatableWireNames()
{
    juce::StringArray names;
    for (const auto* traits : table())
        if (traits != nullptr && traits->creatableByName && traits->wireName != nullptr)
            names.add (traits->wireName);
    return names;
}

void applyDerivedParamFlags (NodeDescriptor& d)
{
    const auto& traits = nodeKindTraits (d.kind);

    const auto wireKind = traits.wireName != nullptr ? juce::String (traits.wireName) : juce::String();
    for (auto& p : d.params)
    {
        p.logarithmic = traits.nameDerivedLogTaper && isLogarithmicParamName (p.name, p.range.getStart());
        p.optionLabels = p.stepped ? paramOptionLabels (wireKind, p.name) : juce::StringArray();
    }

    if (traits.deriveParamFlags != nullptr)
        traits.deriveParamFlags (d);
}

} // namespace loom
