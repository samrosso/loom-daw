#include "SyncBridge.h"
#include "BridgeArgs.h"

#include <cmath>

namespace loom
{

using namespace bridge;

namespace
{
    double hostNow() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }
}

SyncBridge::SyncBridge (BridgeContext& context)
    : BridgeModule (context),
      sync (context.controller.getTransportState(),
            ExternalSync::Hooks {
                [&c = context.controller] { c.play(); },
                [&c = context.controller] { (void) c.stop(); } })
{
    sync.setLinkStartStopSync (appSettings.isLinkStartStopSync());
    sync.setMidiClockInput (appSettings.getMidiClockInputIdentifier());
    sync.setSource (ExternalSync::sourceFromString (appSettings.getSyncSource()));
}

void SyncBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getSyncSettings", this, &SyncBridge::handleGetSyncSettings);
    r.add ("setSyncSettings", this, &SyncBridge::handleSetSyncSettings);
}

void SyncBridge::tick (BridgeTick& tick)
{
    if (! ctx.offlineRenderActive && sync.tick (hostNow()))
        ctx.pushTransportState();

    pushEvent ("sync-state", stateToVar());
    tick.mark ("sync");
}

juce::var SyncBridge::stateToVar() const
{
    const auto s = sync.getStatus (hostNow());
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("source", ExternalSync::sourceToString (s.source));
    // Two decimals: finer than any readout, coarse enough that the batch's
    // unchanged-payload skip holds while the phase lock breathes.
    obj->setProperty ("tempo", s.tempo > 0.0 ? std::round (s.tempo * 100.0) / 100.0 : 0.0);
    obj->setProperty ("linkPeers", s.linkPeers);
    obj->setProperty ("linkPlaying", s.linkPlaying);
    obj->setProperty ("midiInputOpen", s.midiInputOpen);
    obj->setProperty ("midiReceiving", s.midiReceiving);
    obj->setProperty ("midiRunning", s.midiRunning);
    return juce::var (obj);
}

juce::var SyncBridge::settingsToVar (bool ok) const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", ok);
    obj->setProperty ("source", ExternalSync::sourceToString (sync.getSource()));
    obj->setProperty ("linkStartStopSync", sync.isLinkStartStopSync());
    obj->setProperty ("midiClockInput", sync.getMidiClockInput());
    obj->setProperty ("state", stateToVar());
    return juce::var (obj);
}

juce::var SyncBridge::handleGetSyncSettings() const
{
    return settingsToVar (true);
}

juce::var SyncBridge::handleSetSyncSettings (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return settingsToVar (false);

    bool ok = true;
    const auto& request = args[0];

    if (request.hasProperty ("linkStartStopSync"))
    {
        const bool enabled = static_cast<bool> (request.getProperty ("linkStartStopSync", true));
        appSettings.setLinkStartStopSync (enabled);
        sync.setLinkStartStopSync (enabled);
    }

    if (request.hasProperty ("midiClockInput"))
    {
        const auto id = request.getProperty ("midiClockInput", juce::String()).toString();
        appSettings.setMidiClockInputIdentifier (id);
        ok = sync.setMidiClockInput (id) && ok;
    }

    if (request.hasProperty ("source"))
    {
        const auto source = ExternalSync::sourceFromString (request.getProperty ("source", "internal").toString());
        appSettings.setSyncSource (ExternalSync::sourceToString (source));
        sync.setSource (source);
        // Opening happens on the switch: report a device that would not.
        if (source == ExternalSync::Source::midiClock && sync.getMidiClockInput().isNotEmpty())
            ok = sync.getStatus (hostNow()).midiInputOpen && ok;
    }

    return settingsToVar (ok);
}

} // namespace loom
