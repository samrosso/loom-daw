#pragma once

#include "../Graph/TransportState.h"
#include "MidiClockFollower.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <vector>

namespace loom
{

class LinkSession;
class MidiClockInput;

/**
    Settings > Sync: what leads Loom's tempo and transport. Internal (the
    project tempo map, the default), Ableton Link, or an external MIDI
    clock. One source at a time. Message thread only; SyncBridge owns it and
    ticks it at 30Hz.

    DESIGN NOTE, the external tempo overrides, never edits: a leading source
    plays the whole song at its tempo through
    TransportState::setTempoOverride. The project tempo and its tempo points
    are untouched and come back the moment the source is Internal again.

    DESIGN NOTE, phase lock from the message thread: ExternalSync compares
    the master's beat with Loom's at the same host time. Loom's comes from
    the anchor the device callback stamps (TransportState::stampSyncAnchor,
    output latency included), the master's from Link's timeline or from
    MidiClockFollower's fit. SyncPll turns the difference into a small tempo
    nudge, or a seek when it is large. The audio thread never sees anything
    but a tempo map and the odd seek, both of which it already handles.

    Ableton Link: tempo follows the session, and a tempo typed into Loom is
    proposed to it. Phase is locked per bar (quantum = the bar at the play
    head in quarter notes, 3.5 in 7/8), so a ruler click or a loop wrap
    that breaks the bar phase is pulled back onto it. A Play waits for the session's next
    matching phase (the start gate, see TransportState::play). With Start/
    Stop sync on, Loom and the session start and stop each other.

    MIDI clock: tempo from the pulses, Start, Continue and Stop drive the
    transport, Song Position Pointer seeks while stopped, and the absolute
    song beat is locked, so the loop wrap and the song end are suspended
    while it leads (the master owns the position).
*/
class ExternalSync
{
public:
    enum class Source { internal, link, midiClock };

    // ProjectController's play and stop, so a sync start or stop prepares
    // and finalizes takes exactly like the buttons.
    struct Hooks
    {
        std::function<void()> play;
        std::function<void()> stop;
    };

    ExternalSync (TransportState& transportToUse, Hooks hooksToUse);
    ~ExternalSync();

    void setSource (Source source);
    [[nodiscard]] Source getSource() const noexcept { return source; }

    void setLinkStartStopSync (bool enabled);
    [[nodiscard]] bool isLinkStartStopSync() const noexcept { return linkStartStopSync; }

    // The device MIDI clock is followed from. Opened only while the source
    // is MIDI clock. False when it would not open.
    bool setMidiClockInput (const juce::String& identifier);
    [[nodiscard]] const juce::String& getMidiClockInput() const noexcept { return midiClockInputId; }

    // ~30Hz. `hostNow` is Time::getMillisecondCounterHiRes() / 1000. True
    // when the transport started or stopped on sync's account, so the
    // caller tells the UI.
    bool tick (double hostNow);

    // The MIDI clock half of tick, fed directly by tests.
    bool processMidiClock (const std::vector<MidiClockEvent>& events, double hostNow);

    struct Status
    {
        Source source = Source::internal;
        double tempo = 0.0;            // the tempo the source sets, 0 when none
        int linkPeers = 0;
        bool linkPlaying = false;
        bool midiInputOpen = false;
        bool midiReceiving = false;    // pulses arriving
        bool midiRunning = false;      // master between Start and Stop
    };

    [[nodiscard]] Status getStatus (double hostNow) const;

    [[nodiscard]] static juce::String sourceToString (Source s);
    [[nodiscard]] static Source sourceFromString (const juce::String& s);

private:
    bool tickLink (double hostNow);
    void applyMidiCorrection (double hostNow);
    void startTransportAt (double audibleHostSeconds);
    [[nodiscard]] double audibleLead() const;
    [[nodiscard]] double currentBeat() const;
    [[nodiscard]] TempoMap::BarPosition currentBar() const;
    [[nodiscard]] bool loomActive() const { return transport.isPlaying() || transport.isStartPending(); }

    TransportState& transport;
    Hooks hooks;

    Source source = Source::internal;
    bool linkStartStopSync = true;
    juce::String midiClockInputId;

    std::unique_ptr<LinkSession> link;
    double lastProjectTempo = 0.0;
    bool lastSessionPlaying = false;
    bool lastLoomActive = false;

    std::unique_ptr<MidiClockInput> midiInput;
    MidiClockFollower follower;
    std::vector<MidiClockEvent> pendingEvents;
    bool masterStartPending = false;

    // No phase correction until a seek has had time to reach the anchor.
    double correctionHoldUntil = 0.0;

    JUCE_DECLARE_NON_COPYABLE (ExternalSync)
};

} // namespace loom
