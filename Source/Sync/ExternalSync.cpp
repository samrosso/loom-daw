#include "ExternalSync.h"

#include "../Graph/DeviceOutputLatency.h"
#include "LinkSession.h"
#include "MidiClockInput.h"

namespace loom
{

namespace
{
    // How far ahead of "now" a start or a seek is aimed: the output latency
    // (the audio a callback renders now is heard that much later) plus a
    // margin for the next callback to come round.
    constexpr double startMarginSeconds = 0.02;

    // A seek reaches the anchor one callback later at the earliest.
    constexpr double correctionHoldSeconds = 0.15;
}

ExternalSync::ExternalSync (TransportState& transportToUse, Hooks hooksToUse)
    : transport (transportToUse), hooks (std::move (hooksToUse))
{
    pendingEvents.reserve (256);
}

ExternalSync::~ExternalSync()
{
    setSource (Source::internal);
}

juce::String ExternalSync::sourceToString (Source s)
{
    switch (s)
    {
        case Source::link:      return "link";
        case Source::midiClock: return "midiClock";
        case Source::internal:  break;
    }
    return "internal";
}

ExternalSync::Source ExternalSync::sourceFromString (const juce::String& s)
{
    if (s == "link")      return Source::link;
    if (s == "midiClock") return Source::midiClock;
    return Source::internal;
}

void ExternalSync::setSource (Source next)
{
    if (next == source)
        return;

    // Leaving whatever led before.
    if (source == Source::link)
    {
        link.reset();
        transport.setStartGate (false);
        // A Play still waiting on the gate starts now rather than never.
        if (transport.consumeStartRequest())
            transport.playNow();
    }
    else if (source == Source::midiClock)
    {
        midiInput.reset();
        follower.reset();
        masterStartPending = false;
        transport.setSongRegionSuspended (false);
    }

    source = next;
    transport.setTempoOverride (0.0);
    correctionHoldUntil = 0.0;

    if (source == Source::link)
    {
        lastProjectTempo = transport.getTempo();
        link = std::make_unique<LinkSession> (lastProjectTempo);
        link->setStartStopSync (linkStartStopSync);
        link->setEnabled (true);
        lastSessionPlaying = false;
        lastLoomActive = loomActive();
        transport.setStartGate (true);
        juce::Logger::writeToLog ("ExternalSync: following Ableton Link");
    }
    else if (source == Source::midiClock)
    {
        midiInput = std::make_unique<MidiClockInput>();
        midiInput->open (midiClockInputId);
        transport.setSongRegionSuspended (true);
        juce::Logger::writeToLog ("ExternalSync: following MIDI clock");
    }
    else
    {
        juce::Logger::writeToLog ("ExternalSync: internal clock");
    }
}

void ExternalSync::setLinkStartStopSync (bool enabled)
{
    linkStartStopSync = enabled;
    if (link != nullptr)
        link->setStartStopSync (enabled);
}

bool ExternalSync::setMidiClockInput (const juce::String& identifier)
{
    midiClockInputId = identifier;
    follower.reset();
    masterStartPending = false;
    if (midiInput == nullptr)
        return true;
    return midiInput->open (identifier);
}

double ExternalSync::audibleLead() const
{
    return DeviceOutputLatency::get() + startMarginSeconds;
}

double ExternalSync::currentBeat() const
{
    return transport.ppqAtSample (transport.getSamplePosition());
}

TempoMap::BarPosition ExternalSync::currentBar() const
{
    return transport.getActiveTempoMap().barAt (currentBeat(), 0.0);
}

// Through ProjectController's play, so armed recorders get their takes
// ready, then held at the gate and armed for the exact moment.
void ExternalSync::startTransportAt (double audibleHostSeconds)
{
    if (transport.isPlaying())
        return;

    const bool gate = transport.isStartGateOn();
    transport.setStartGate (true);
    if (hooks.play)
        hooks.play();
    (void) transport.consumeStartRequest();
    transport.setStartGate (gate);
    transport.armStartAt (audibleHostSeconds);
}

bool ExternalSync::tick (double hostNow)
{
    bool changed = transport.consumeAutoStarted();

    if (source == Source::link)
    {
        changed = tickLink (hostNow) || changed;
    }
    else if (source == Source::midiClock)
    {
        // Reasserted every tick: an offline render clears it for its run.
        transport.setSongRegionSuspended (true);

        pendingEvents.clear();
        if (midiInput != nullptr)
            midiInput->drain (pendingEvents);
        changed = processMidiClock (pendingEvents, hostNow) || changed;
    }

    return changed;
}

bool ExternalSync::tickLink (double hostNow)
{
    bool changed = false;
    const auto bar = currentBar();
    const double quantum = juce::jmax (0.25, bar.lengthBeats);
    auto state = link->capture (hostNow, quantum);

    // A tempo typed into Loom goes to the session.
    if (const double projectTempo = transport.getTempo(); projectTempo != lastProjectTempo)
    {
        lastProjectTempo = projectTempo;
        link->proposeTempo (projectTempo, hostNow);
        state = link->capture (hostNow, quantum);
    }

    // Loom stopped by its own Stop: tell the session.
    const bool activeNow = loomActive();
    if (linkStartStopSync && lastLoomActive && ! activeNow && state.playing)
    {
        link->proposeStop (hostNow);
        state.playing = false;
    }

    const double earliest = hostNow + audibleLead();
    const auto loomPhase = [&] { const auto b = currentBar(); return currentBeat() - b.startBeat; };

    // Loom's own Play, held at the gate: start on the session's phase.
    if (transport.consumeStartRequest())
    {
        const bool startSession = linkStartStopSync && ! state.playing;
        transport.armStartAt (link->alignStart (loomPhase(), earliest, quantum, startSession));
        if (startSession)
            state.playing = true;
    }
    // The session started or stopped from another peer.
    else if (linkStartStopSync && state.playing != lastSessionPlaying)
    {
        if (state.playing && ! loomActive())
        {
            const double from = juce::jmax (earliest, state.playingChangedAt);
            startTransportAt (link->alignStart (loomPhase(), from, quantum, false));
            changed = true;
        }
        else if (! state.playing && loomActive())
        {
            if (hooks.stop)
                hooks.stop();
            changed = true;
        }
    }

    lastSessionPlaying = state.playing;
    lastLoomActive = loomActive();

    // Tempo, and the phase lock while Loom plays.
    double bpm = state.bpm;
    double loomBeat = 0.0;
    if (transport.isPlaying() && hostNow >= correctionHoldUntil && transport.beatAtHostTime (hostNow, loomBeat))
    {
        const auto& map = transport.getActiveTempoMap();
        const auto loomBar = map.barAt (loomBeat, 0.0);
        const double q = juce::jmax (0.25, loomBar.lengthBeats);
        const auto master = link->capture (hostNow, q);
        const auto c = SyncPll::correct (master.bpm, master.beat, loomBeat - loomBar.startBeat, q);
        bpm = c.bpm;

        if (c.seek)
        {
            // Aimed at when the seek will be heard, not at now.
            const double at = hostNow + audibleLead();
            double atBeat = loomBeat;
            (void) transport.beatAtHostTime (at, atBeat);
            const auto atBar = map.barAt (atBeat, 0.0);
            const auto ahead = link->capture (at, q);
            const double target = atBeat + SyncPll::wrapToQuantum (ahead.beat - (atBeat - atBar.startBeat), q);
            transport.requestSeekBeats (juce::jmax (0.0, target));
            correctionHoldUntil = hostNow + correctionHoldSeconds;
            bpm = master.bpm;
        }
    }

    transport.setTempoOverride (bpm);
    return changed;
}

bool ExternalSync::processMidiClock (const std::vector<MidiClockEvent>& events, double hostNow)
{
    bool changed = false;
    bool sppMoved = false;

    for (const auto& e : events)
    {
        follower.handle (e);

        switch (e.type)
        {
            case MidiClockEvent::Type::start:
            case MidiClockEvent::Type::resume:
                masterStartPending = true;
                break;

            case MidiClockEvent::Type::stop:
                masterStartPending = false;
                if (loomActive())
                {
                    if (hooks.stop)
                        hooks.stop();
                    changed = true;
                }
                break;

            case MidiClockEvent::Type::songPosition:
                sppMoved = ! follower.isRunning();
                break;

            case MidiClockEvent::Type::pulse:
                break;
        }
    }

    // Stopped master moved its song position: so does Loom's play head.
    if (sppMoved && ! masterStartPending && ! transport.isPlaying())
        transport.requestSeekBeats (follower.getPosition());

    if (masterStartPending && follower.isRunning())
    {
        masterStartPending = false;
        const double at = hostNow + audibleLead();
        const double firstPulse = follower.firstPulseDueAt();

        if (firstPulse > at)
        {
            // The master's first beat is still ahead: start right on it.
            transport.requestSeekBeats (follower.getPosition());
            startTransportAt (firstPulse);
        }
        else
        {
            transport.requestSeekBeats (juce::jmax (0.0, follower.beatAt (at)));
            startTransportAt (at);
        }
        correctionHoldUntil = hostNow + correctionHoldSeconds;
        changed = true;
    }

    applyMidiCorrection (hostNow);
    return changed;
}

void ExternalSync::applyMidiCorrection (double hostNow)
{
    // No pulses yet: the project tempo stands. Pulses gone quiet: the last
    // tempo holds, so playback carries on rather than lurching.
    if (! follower.hasTempo())
        return;

    double bpm = follower.getBpm();
    double loomBeat = 0.0;
    if (follower.isRunning() && transport.isPlaying() && hostNow >= correctionHoldUntil
        && follower.isReceiving (hostNow) && transport.beatAtHostTime (hostNow, loomBeat))
    {
        const auto c = SyncPll::correct (bpm, follower.beatAt (hostNow), loomBeat, 0.0);
        bpm = c.bpm;
        if (c.seek)
        {
            transport.requestSeekBeats (juce::jmax (0.0, follower.beatAt (hostNow + audibleLead())));
            correctionHoldUntil = hostNow + correctionHoldSeconds;
            bpm = follower.getBpm();
        }
    }

    transport.setTempoOverride (bpm);
}

ExternalSync::Status ExternalSync::getStatus (double hostNow) const
{
    Status s;
    s.source = source;
    s.tempo = transport.getTempoOverride();

    if (link != nullptr)
    {
        s.linkPeers = (int) link->getNumPeers();
        s.linkPlaying = lastSessionPlaying;
    }

    if (source == Source::midiClock)
    {
        s.midiInputOpen = midiInput != nullptr && midiInput->isOpen();
        s.midiReceiving = follower.isReceiving (hostNow);
        s.midiRunning = follower.isRunning();
    }
    return s;
}

} // namespace loom
