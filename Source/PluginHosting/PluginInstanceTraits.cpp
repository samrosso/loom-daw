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

// Writes back params the plugin's editor moved.
// Skips modulated, mapped or automated ones: Loom drives those.
void pollPluginInstance (const NodePollContext& ctx)
{
    auto* processor = ctx.graph.getLiveProcessor (ctx.id);
    if (processor == nullptr)
        return;

    const auto& liveParams = processor->getParameters();
    const bool routed = ctx.graph.hasRouteTarget (ctx.id);

    for (const auto& param : ctx.descriptor.params)
    {
        if (! param.exposed)
            continue;
        if (param.mappedControlPort.has_value()
            || (routed && (ctx.graph.isMidiModulationTarget (ctx.id, param.id)
                           || ctx.graph.isAutomationTarget (ctx.id, param.id))))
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
    // Empty until a plugin is picked. The UI checks that.
    obj.setProperty ("pluginIdentifier", d.pluginIdentifier);
    obj.setProperty ("pluginName", d.pluginName);
    obj.setProperty ("pluginVendor", d.pluginVendor);
    obj.setProperty ("pluginFormat", pluginFormatToString (d.pluginFormat));

    // `crashed` is read fresh, so full refreshes show it.
    obj.setProperty ("sandboxed", d.sandboxed);
    if (d.audioThreadOnly)
        obj.setProperty ("audioThreadOnly", true);
    obj.setProperty ("crashed", d.sandboxed && crashed);

    // Only when the plugin has extra input buses.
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
