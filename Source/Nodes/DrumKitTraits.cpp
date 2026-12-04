#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "DrumKitLayout.h"
#include "DrumKitProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

#include <algorithm>

namespace loom
{

namespace
{
    using DK = DrumKitProcessor;

    struct LocalParamSpec
    {
        uint32_t local;
        const char* suffix;
        float defaultValue;
        float min;
        float max;
        bool stepped;
    };

    // The 13 per-pad params, spec section 4. Order here is declaration order
    // on the descriptor.
    constexpr LocalParamSpec localParams[] = {
        { DK::gainLocal,     "Gain",     0.0f, DK::gainRange.minDb, DK::gainRange.maxDb, false },
        { DK::panLocal,      "Pan",      0.0f, -1.0f, 1.0f, false },
        { DK::tuneLocal,     "Tune",     0.0f, -DK::maxTuneSemitones, DK::maxTuneSemitones, false },
        { DK::startLocal,    "Start",    0.0f, 0.0f, 1.0f, false },
        { DK::endLocal,      "End",      1.0f, 0.0f, 1.0f, false },
        { DK::attackLocal,   "Attack",   0.0f, 0.0f, DK::maxAttackMs, false },
        { DK::decayLocal,    "Decay",    DK::decayOffMs, DK::minDecayMs, DK::decayOffMs, false },
        { DK::releaseLocal,  "Release",  DK::defaultReleaseMs, DK::minReleaseMs, DK::maxReleaseMs, false },
        { DK::velocityLocal, "Velocity", 1.0f, 0.0f, 1.0f, false },
        { DK::modeLocal,     "Mode",     0.0f, 0.0f, 1.0f, true },
        { DK::reverseLocal,  "Reverse",  0.0f, 0.0f, 1.0f, true },
        { DK::chokeLocal,    "Choke",    0.0f, 0.0f, (float) DK::numChokeGroups, true },
        { DK::outputLocal,   "Output",   0.0f, 0.0f, 1.0f, true },
    };

    const LocalParamSpec* specFor (uint32_t local)
    {
        for (const auto& s : localParams)
            if (s.local == local)
                return &s;
        return nullptr;
    }

    juce::String padPortName (const NodeDescriptor& d, int pad)
    {
        return drumPadDisplayName (d, pad) + " Out";
    }

    void buildDrumKit (NodeDescriptor& d)
    {
        d.ports.push_back ({ DK::midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        d.ports.push_back ({ DK::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        appendDrumKitParams (d);
    }

    void pollDrumKit (const NodePollContext& ctx)
    {
        auto* kit = dynamic_cast<DrumKitProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
        if (kit == nullptr)
            return;

        DrumKitPadChange change;
        change.nodeId = ctx.id;
        for (int pad = 0; pad < DK::numPads; ++pad)
        {
            change.triggerCounts[(size_t) pad] = kit->getPadTriggerCount (pad);
            change.lastVelocities[(size_t) pad] = kit->getPadLastVelocity (pad);
            change.playbackFractions[(size_t) pad] = kit->getPadPlaybackFraction (pad);
        }
        ctx.snapshot.drumKitChanges.push_back (change);
    }

    void saveDrumKit (const NodeDescriptor& d, juce::ValueTree& vt)
    {
        for (int pad = 0; pad < kDrumKitPadCount; ++pad)
        {
            const auto& p = d.drumPads[(size_t) pad];
            if (p.samplePath.isEmpty() && p.name.isEmpty())
                continue;

            juce::ValueTree pvt { VT::DrumPad };
            pvt.setProperty (VT::drumPadIndex, pad, nullptr);
            pvt.setProperty (VT::drumPadPath, p.samplePath, nullptr);
            pvt.setProperty (VT::drumPadName, p.name, nullptr);
            vt.appendChild (pvt, nullptr);
        }
    }

    void loadDrumKit (NodeDescriptor& d, const juce::ValueTree& vt)
    {
        d.drumPads = {};
        for (const auto& child : vt)
        {
            if (child.getType() != VT::DrumPad)
                continue;

            const int pad = static_cast<int> (child.getProperty (VT::drumPadIndex, -1));
            if (pad < 0 || pad >= kDrumKitPadCount)
                continue;

            d.drumPads[(size_t) pad].samplePath = child.getProperty (VT::drumPadPath).toString();
            d.drumPads[(size_t) pad].name = child.getProperty (VT::drumPadName).toString();
        }
    }

    void writeDrumKitBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
    {
        juce::Array<juce::var> padsArray;
        for (int pad = 0; pad < kDrumKitPadCount; ++pad)
        {
            const auto& p = d.drumPads[(size_t) pad];
            auto* padObj = new juce::DynamicObject();
            padObj->setProperty ("index", pad);
            padObj->setProperty ("name", drumPadDisplayName (d, pad));
            padObj->setProperty ("customName", p.name);
            padObj->setProperty ("path", p.samplePath);
            padObj->setProperty ("fileName", p.samplePath.isEmpty() ? juce::String() : juce::File (p.samplePath).getFileName());
            padObj->setProperty ("missing", p.samplePath.isNotEmpty() && ! juce::File (p.samplePath).existsAsFile());
            padsArray.add (juce::var (padObj));
        }
        obj.setProperty ("drumPads", padsArray);
    }
} // namespace

juce::String drumPadDisplayName (const NodeDescriptor& d, int pad)
{
    if (pad < 0 || pad >= kDrumKitPadCount)
        return {};

    const auto& p = d.drumPads[(size_t) pad];
    if (p.name.trim().isNotEmpty())
        return p.name.trim();
    if (p.samplePath.isNotEmpty())
        return juce::File (p.samplePath).getFileNameWithoutExtension();
    return "Pad " + juce::String (pad + 1);
}

void appendDrumKitParams (NodeDescriptor& d)
{
    for (int pad = 0; pad < DK::numPads; ++pad)
    {
        const auto padName = drumPadDisplayName (d, pad);
        for (const auto& s : localParams)
        {
            ParamDescriptor param;
            param.id = DK::paramId (pad, s.local);
            param.name = padName + " " + s.suffix;
            param.defaultValue = s.defaultValue;
            param.range = { s.min, s.max };
            // Unexposed, like Mixer's Mute and Rec: DeviceNode would
            // otherwise list 208 knobs. DrumKitNode draws its own editor.
            param.exposed = false;
            param.stepped = s.stepped;
            d.params.push_back (param);
        }
    }
}

void applyDrumPadNames (NodeDescriptor& d)
{
    for (auto& param : d.params)
    {
        const auto decoded = DK::decodeParamId (param.id);
        if (! decoded.has_value())
            continue;
        if (const auto* s = specFor (decoded->local))
            param.name = drumPadDisplayName (d, decoded->pad) + " " + s->suffix;

        // A minted Control In is named "<param> Mod" (GraphModel::
        // setControlTarget), so it follows the rename too.
        if (param.mappedControlPort.has_value())
            for (auto& port : d.ports)
                if (port.id == *param.mappedControlPort && port.kind == PortKind::Control)
                    port.name = param.name + " Mod";
    }

    for (auto& port : d.ports)
        if (port.kind == PortKind::Audio && port.direction == PortDirection::Out
            && port.id >= DK::padPortBase && port.id < DK::padPortId (DK::numPads))
            port.name = padPortName (d, (int) (port.id - DK::padPortBase));
}

bool drumPadOnPort (const NodeDescriptor& d, int pad)
{
    const auto id = DK::paramId (pad, DK::outputLocal);
    const auto it = std::find_if (d.params.begin(), d.params.end(), [id] (const ParamDescriptor& p) { return p.id == id; });
    return it != d.params.end() && it->defaultValue >= 0.5f;
}

void syncDrumKitPadPorts (NodeDescriptor& d)
{
    const auto isPadPort = [] (const PortDescriptor& p)
    {
        return p.kind == PortKind::Audio && p.direction == PortDirection::Out
               && p.id >= DK::padPortBase && p.id < DK::padPortId (DK::numPads);
    };

    std::vector<PortDescriptor> padPorts;
    for (int pad = 0; pad < DK::numPads; ++pad)
        if (drumPadOnPort (d, pad))
            padPorts.push_back ({ DK::padPortId (pad), padPortName (d, pad), PortKind::Audio, PortDirection::Out, 2 });

    std::vector<PortDescriptor> ports;
    bool inserted = false;
    for (const auto& p : d.ports)
    {
        if (isPadPort (p))
            continue;
        ports.push_back (p);
        if (p.id == DK::audioOutPortId && p.direction == PortDirection::Out)
        {
            ports.insert (ports.end(), padPorts.begin(), padPorts.end());
            inserted = true;
        }
    }
    if (! inserted)
        ports.insert (ports.end(), padPorts.begin(), padPorts.end());

    d.ports = std::move (ports);
}

const NodeKindTraits& drumKitTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::DrumKit,
        .wireName = "drumKit",
        .buildDescriptor = &buildDrumKit,
        .createProcessor = &makeNodeProcessor<DrumKitProcessor>,
        .pollState = &pollDrumKit,
        .saveState = &saveDrumKit,
        .loadState = &loadDrumKit,
        .writeBridgeState = &writeDrumKitBridge,
        // Pad names are user text: "Q" or "Hz" in one says nothing about a
        // param's taper.
        .nameDerivedLogTaper = false,
        // Pad samples are side state the incremental add path can't
        // restore, the Sampler's precedent.
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
