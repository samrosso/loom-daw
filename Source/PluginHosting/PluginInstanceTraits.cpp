#include "../Nodes/NodeKindTraits.h"
#include "../Graph/GraphModel.h"
#include "../Nodes/NodeStateSnapshot.h"

#include <cmath>

namespace loom
{

namespace
{
juce::String pluginFormatToString (NodeDescriptor::Format format)
{
    switch (format)
    {
        case NodeDescriptor::Format::VST3: return "VST3";
        case NodeDescriptor::Format::AU:   return "AU";
        case NodeDescriptor::Format::CLAP: return "CLAP";
    }
    return "VST3";
}

// Writes back any exposed param the plugin's own editor moved away from
// Loom's stored value. Params under modulation, MIDI mapping or automation
// are skipped: their live value is Loom's own, not the editor's.
void pollPluginInstance (const NodePollContext& ctx)
{
    auto* processor = ctx.graph.getLiveProcessor (ctx.id);
    if (processor == nullptr)
        return;

    const auto& liveParams = processor->getParameters();

    for (const auto& param : ctx.descriptor.params)
    {
        if (! param.exposed)
            continue;
        if (param.mappedControlPort.has_value() || ctx.graph.isMidiModulationTarget (ctx.id, param.id)
            || ctx.graph.isAutomationTarget (ctx.id, param.id))
            continue;

        const auto index = static_cast<int> (param.id);
        if (index < 0 || index >= liveParams.size())
            continue;

        const float liveValue = liveParams.getUnchecked (index)->getValue();
        if (std::abs (liveValue - param.defaultValue) < 1.0e-6f)
            continue;

        ctx.applyPluginParamChange (ctx.id, param.id, liveValue);
        ctx.snapshot.pluginParamChanges.push_back ({ ctx.id, param.id, liveValue });
    }
}

void writePluginInstanceBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool crashed)
{
    // §8, M10 polish: empty on a freshly-added, not-yet-picked node
    // (the palette's "Plugin" entry). PluginDeviceNode.tsx's
    // empty-state check is `!data.pluginIdentifier`.
    obj.setProperty ("pluginIdentifier", d.pluginIdentifier);
    obj.setProperty ("pluginName", d.pluginName);
    obj.setProperty ("pluginVendor", d.pluginVendor);
    obj.setProperty ("pluginFormat", pluginFormatToString (d.pluginFormat));

    // M9, §5.3/§8: sandboxed is static for the node's lifetime, set at
    // load time. `crashed` is read fresh from ProjectController::
    // hasPluginCrashed on every getGraphState call, so a full refresh
    // (e.g. right after loadProject()) shows the right state immediately.
    obj.setProperty ("sandboxed", d.sandboxed);
    if (d.audioThreadOnly)
        obj.setProperty ("audioThreadOnly", true);
    obj.setProperty ("crashed", d.sandboxed && crashed);

    // M11: only present when the plugin declares more than its main
    // input bus, see PluginBusDescriptor's comment.
    juce::Array<juce::var> buses;
    for (const auto& bus : d.pluginInputBuses)
    {
        auto* busObj = new juce::DynamicObject();
        busObj->setProperty ("busIndex", bus.busIndex);
        busObj->setProperty ("name", bus.name);
        busObj->setProperty ("defaultChannels", bus.defaultChannels);
        busObj->setProperty ("enabled", bus.enabled);
        buses.add (juce::var (busObj));
    }
    obj.setProperty ("pluginInputBuses", buses);
}
} // namespace

const NodeKindTraits& pluginInstanceTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PluginInstance,
        .wireName = "plugin",
        .pollState = &pollPluginInstance,
        .writeBridgeState = &writePluginInstanceBridge,
        .nameDerivedLogTaper = false,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
