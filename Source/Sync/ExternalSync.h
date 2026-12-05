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
    Settings > Sync: Internal, Ableton Link or MIDI clock leads.
    Message thread only. SyncBridge owns it and ticks at 30Hz.

    DESIGN NOTE: external tempo overrides, never edits the project.
    DESIGN NOTE: phase locks on the message thread via SyncPll.
    The audio thread only sees a tempo map and seeks.

    Link: typed tempo is proposed back. Phase locks per bar.
    Play waits at the start gate, see TransportState::play.
    MIDI clock: locks absolute beats, suspending loop and song end.
*/
class ExternalSync
{
public:
    enum class Source { internal, link, midiClock };

    // ProjectController's play and stop, so takes prepare and finalize.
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

    // Opened only while MIDI clock leads. False if it fails.
    bool setMidiClockInput (const juce::String& identifier);
    [[nodiscard]] const juce::String& getMidiClockInput() const noexcept { return midiClockInputId; }

    // ~30Hz. `hostNow` is getMillisecondCounterHiRes() / 1000.
    // True when sync started or stopped the transport.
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

    // No phase correction until a seek reaches the anchor.
    double correctionHoldUntil = 0.0;

    JUCE_DECLARE_NON_COPYABLE (ExternalSync)
};

} // namespace loom
