#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MeterProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// An "advanced" dB meter, see GraphTypes.h's NodeKind::Meter and
// MeterNode.tsx. Plain audio in -> out, same shape every M11 effect
// node above declares. Nothing here is a knob the user tunes DSP
// with; every param is display-only (exposed=false), read by the
// bespoke widget rather than DeviceNode's generic one-knob-per-row
// list. View additionally selects which of the seven tab-strip views
// MeterProcessor's live analysis feeds.
void buildMeter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back (makeMeterViewParam());
    d.params.push_back (makeMeterScaleParam());
    d.params.push_back (makeMeterBallisticsParam());
    d.params.push_back (makeMeterTargetParam());
    d.params.push_back (makeMeterSpectrumSlopeParam());
    d.params.push_back (makeMeterSpectrumHoldParam());
    d.params.push_back (makeMeterScopeWindowParam());
    d.params.push_back (makeMeterLoudnessTargetParam());
    d.params.push_back (makeMeterScopeSyncParam());
    d.params.push_back (makeMeterScopeDivisionParam());
    d.params.push_back (makeMeterScopeModParam());
    d.params.push_back (makeMeterScopeQualityParam());
    d.params.push_back (makeMeterSpectrumQualityParam());
    d.params.push_back (makeMeterSpectrumShapeParam());
    d.params.push_back (makeMeterResetOnPlayParam());
    d.params.push_back (makeMeterChannelModeParam());
    d.params.push_back (makeMeterSpectrumSpeedParam());
    d.params.push_back (makeMeterSpectrumRangeParam());
}

void pollMeter (const NodePollContext& ctx)
{
    auto* meter = dynamic_cast<MeterProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (meter == nullptr)
        return;

    MeterNodeChange change { ctx.id, meter->getPeakLeft(), meter->getPeakRight(),
                             meter->getRmsLeft(), meter->getRmsRight(),
                             meter->getTruePeakLeft(), meter->getTruePeakRight(),
                             meter->getTruePeakMax(),
                             meter->getLevelLeft(), meter->getLevelRight(),
                             meter->getClipCount(),
                             meter->getMomentaryLufs(), meter->getShortTermLufs(),
                             meter->getIntegratedLufs(), meter->getLoudnessRange(),
                             meter->getCorrelation(), meter->getWidth(),
                             std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt };

    const auto view = meter->getActiveView();
    if (view == (int) MeterProcessor::View::Spectrum)
    {
        std::array<float, (size_t) kMeterSpectrumBandCount> bands {};
        meter->copySpectrumBands (bands.data());
        change.bands = bands;
        if (meter->isMidSide())
        {
            std::array<float, (size_t) kMeterSpectrumBandCount> side {};
            meter->copySpectrumBandsSide (side.data());
            change.bandsSide = side;
        }
    }
    else if (view == (int) MeterProcessor::View::Scope)
    {
        // Length is ScopeQuality-dependent (128 or 512) - copyScopeFrame
        // always writes exactly this many, so sizing the vectors from it up
        // front means no resize/reallocation happens mid-copy.
        const int frameCount = meter->getScopeFrameCount();
        std::vector<float> scopeMin ((size_t) frameCount), scopeMax ((size_t) frameCount);
        meter->copyScopeFrame (scopeMin.data(), scopeMax.data());
        change.scopeMin = std::move (scopeMin);
        change.scopeMax = std::move (scopeMax);
    }
    else if (view == (int) MeterProcessor::View::Stereo)
    {
        std::array<float, (size_t) kMeterGoniometerPointCount> gonioX {}, gonioY {};
        meter->copyGoniometerPoints (gonioX.data(), gonioY.data());
        change.gonioX = gonioX;
        change.gonioY = gonioY;
    }

    ctx.snapshot.meterNodeChanges.push_back (change);
}

void saveMeter (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::meterWidth, static_cast<double> (d.meterWidth), nullptr);
    vt.setProperty (VT::meterHeight, static_cast<double> (d.meterHeight), nullptr);
}

void loadMeter (NodeDescriptor& d, const juce::ValueTree& vt)
{
    if (vt.hasProperty (VT::meterWidth))
        d.meterWidth = static_cast<float> (static_cast<double> (vt.getProperty (VT::meterWidth)));
    if (vt.hasProperty (VT::meterHeight))
        d.meterHeight = static_cast<float> (static_cast<double> (vt.getProperty (VT::meterHeight)));
}

void writeMeterBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("meterWidth", static_cast<double> (d.meterWidth));
    obj.setProperty ("meterHeight", static_cast<double> (d.meterHeight));
}
} // namespace

const NodeKindTraits& meterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Meter,
        .wireName = "meter",
        .buildDescriptor = &buildMeter,
        .createProcessor = &makeNodeProcessor<MeterProcessor>,
        .pollState = &pollMeter,
        .saveState = &saveMeter,
        .loadState = &loadMeter,
        .writeBridgeState = &writeMeterBridge,
    };
    return traits;
}

} // namespace loom
