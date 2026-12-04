#include "ExternalSync.h"
#include "MidiClockFollower.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <vector>

namespace loom
{

/**
    Settings > Sync: the MIDI clock follower's tempo and song position,
    the shared phase lock, the transport's start gate, armed start, tempo
    override and suspended song region, and ExternalSync driving the
    transport from MIDI Start, Stop and Song Position Pointer. Ableton Link
    itself is not exercised here: it opens network sockets.
*/
class ExternalSyncTests final : public juce::UnitTest
{
public:
    ExternalSyncTests() : juce::UnitTest ("ExternalSync", "Loom") {}

    static MidiClockEvent pulse (double t) { return { MidiClockEvent::Type::pulse, 0, t }; }
    static MidiClockEvent ev (MidiClockEvent::Type type, double t, int spp = 0) { return { type, spp, t }; }

    // `count` pulses at `bpm` from `t0`, each stamp off by up to `jitter`
    // seconds (deterministic). Returns the time of the next pulse.
    static double feedPulses (MidiClockFollower& f, double t0, double bpm, int count, double jitter = 0.0)
    {
        const double interval = 60.0 / (bpm * 24.0);
        juce::Random rng (42);
        for (int i = 0; i < count; ++i)
            f.handle (pulse (t0 + i * interval + (rng.nextDouble() * 2.0 - 1.0) * jitter));
        return t0 + count * interval;
    }

    void runTest() override
    {
        beginTest ("the follower reads tempo through millisecond jitter");
        {
            MidiClockFollower f;
            expect (! f.hasTempo());
            feedPulses (f, 100.0, 120.0, 96, 0.001);
            expect (f.hasTempo());
            expectWithinAbsoluteError (f.getBpm(), 120.0, 0.15);

            MidiClockFollower g;
            feedPulses (g, 100.0, 87.5, 96);
            expectWithinAbsoluteError (g.getBpm(), 87.5, 1.0e-6);
        }

        beginTest ("Start puts beat 0 on the first pulse after it, each pulse adds 1/24");
        {
            MidiClockFollower f;
            const double interval = 60.0 / (120.0 * 24.0);
            double t = feedPulses (f, 10.0, 120.0, 48);   // free-running clock while stopped
            expect (! f.isRunning());

            f.handle (ev (MidiClockEvent::Type::start, t - interval * 0.5));
            expect (f.isRunning());
            expectWithinAbsoluteError (f.firstPulseDueAt(), t, 1.0e-6);
            expectWithinAbsoluteError (f.beatAt (t - interval), -1.0 / 24.0, 1.0e-6);

            t = feedPulses (f, t, 120.0, 25);   // beats 0 .. 1
            expect (f.firstPulseDueAt() < 0.0);
            expectWithinAbsoluteError (f.getPosition(), 1.0, 1.0e-9);
            expectWithinAbsoluteError (f.beatAt (t), 1.0 + 1.0 / 24.0, 1.0e-6);
        }

        beginTest ("Stop parks on the next pulse, SPP moves a stopped master only, Continue resumes there");
        {
            MidiClockFollower f;
            double t = feedPulses (f, 0.0, 120.0, 24);
            f.handle (ev (MidiClockEvent::Type::start, t));
            t = feedPulses (f, t, 120.0, 12);   // beats 0 .. 11/24
            f.handle (ev (MidiClockEvent::Type::stop, t));
            expect (! f.isRunning());
            expectWithinAbsoluteError (f.getPosition(), 0.5, 1.0e-9);
            expectWithinAbsoluteError (f.beatAt (t + 5.0), 0.5, 1.0e-9);

            f.handle (ev (MidiClockEvent::Type::songPosition, t, 32));   // 32 sixteenths = 8 beats
            expectWithinAbsoluteError (f.getPosition(), 8.0, 1.0e-9);

            f.handle (ev (MidiClockEvent::Type::resume, t));
            f.handle (ev (MidiClockEvent::Type::songPosition, t, 0));     // ignored while running
            t = feedPulses (f, t, 120.0, 2);
            expectWithinAbsoluteError (f.getPosition(), 8.0 + 1.0 / 24.0, 1.0e-9);
        }

        beginTest ("a clock that goes quiet stops counting as received, and a gap restarts the fit");
        {
            MidiClockFollower f;
            const double t = feedPulses (f, 0.0, 120.0, 48);
            expect (f.isReceiving (t));
            expect (! f.isReceiving (t + 1.0));

            feedPulses (f, t + 2.0, 90.0, 48);
            expectWithinAbsoluteError (f.getBpm(), 90.0, 1.0e-6);
        }

        beginTest ("the phase lock nudges small errors, seeks big ones, wraps by the bar");
        {
            expectWithinAbsoluteError (SyncPll::wrapToQuantum (3.5, 4.0), -0.5, 1.0e-12);
            expectWithinAbsoluteError (SyncPll::wrapToQuantum (-2.5, 4.0), 1.5, 1.0e-12);
            expectWithinAbsoluteError (SyncPll::wrapToQuantum (9.0, 0.0), 9.0, 1.0e-12);

            auto c = SyncPll::correct (120.0, 10.0, 10.00001, 0.0);
            expect (! c.seek);
            expectEquals (c.bpm, 120.0);   // inside the dead band

            c = SyncPll::correct (120.0, 10.01, 10.0, 0.0);   // Loom 5 ms behind
            expect (! c.seek);
            expect (c.bpm > 120.0 && c.bpm <= 120.0 * 1.01);

            c = SyncPll::correct (120.0, 10.0, 10.01, 0.0);   // Loom 5 ms ahead
            expect (c.bpm < 120.0);

            c = SyncPll::correct (120.0, 12.0, 10.0, 0.0);
            expect (c.seek);
            expectWithinAbsoluteError (c.seekBeat, 12.0, 1.0e-12);

            // Link: a whole bar apart is in phase. Half a beat late seeks by
            // half a beat, not by a bar.
            c = SyncPll::correct (120.0, 4.0, 0.0, 4.0);
            expect (! c.seek);
            c = SyncPll::correct (120.0, 5.5, 1.0, 4.0);
            expect (c.seek);
            expectWithinAbsoluteError (c.seekBeat, 1.5, 1.0e-12);
        }

        beginTest ("the start gate parks Play until it is armed; Stop drops it; playNow skips it");
        {
            TransportState t;
            t.stop();
            t.setStartGate (true);
            t.play();
            expect (! t.isPlaying());
            expect (t.isStartPending());
            expect (t.consumeStartRequest());
            expect (! t.consumeStartRequest());

            t.play();
            t.stop();
            expect (! t.isStartPending());

            t.playNow();
            expect (t.isPlaying());
            t.stop();

            // No device driving: an armed start has nothing to aim at.
            t.armStartAt (1000.0);
            expect (t.isPlaying());
            expect (t.consumeAutoStarted());
        }

        beginTest ("an armed start lands on its own sample inside a callback");
        {
            TransportState t;
            t.setSampleRate (48000.0);
            t.stop();
            t.beginAudioThreadDriving();

            const double callbackAudible = 50.0;
            t.armStartAt (callbackAudible + 100.0 / 48000.0);

            t.serviceArmedStart (callbackAudible - 1.0, 512);   // a callback far earlier: not yet
            expect (! t.isPlaying());

            t.serviceArmedStart (callbackAudible, 512);
            expect (! t.isPlaying());
            expectEquals (t.samplesUntilBoundary (512), 100);
            t.advance (60);
            expect (! t.isPlaying());
            expectEquals (t.samplesUntilBoundary (452), 40);
            t.advance (40);
            expect (t.isPlaying());
            expectEquals ((int) t.getSamplePosition(), 0);
            t.advance (412);
            expectEquals ((int) t.getSamplePosition(), 412);
            expect (t.consumeAutoStarted());

            // A start already in the past plays from the first sample.
            t.stop();
            t.armStartAt (10.0);
            t.serviceArmedStart (callbackAudible, 512);
            expect (t.isPlaying());

            // Stop before the countdown runs out cancels it.
            t.stop();
            t.armStartAt (callbackAudible + 200.0 / 48000.0);
            t.serviceArmedStart (callbackAudible, 512);
            t.stop();
            t.advance (512);
            expect (! t.isPlaying());
            t.endAudioThreadDriving();
        }

        beginTest ("the tempo override replaces tempo and tempo points, and hands them back");
        {
            TransportState t;
            t.setSampleRate (48000.0);
            t.setTempo (100.0);
            t.setTempoMap ({ { 8.0, 160.0, false } }, 4, {});
            expect (! t.getActiveTempoMap().hasConstantTempo());

            t.setTempoOverride (133.0);
            expect (t.getActiveTempoMap().hasConstantTempo());
            expectEquals (t.getActiveTempoMap().bpmAtBeat (20.0), 133.0);
            expectEquals (t.getTempo(), 100.0);

            t.setTempoOverride (0.0);
            expectEquals (t.getActiveTempoMap().bpmAtBeat (20.0), 160.0);
            expectEquals (t.getActiveTempoMap().bpmAtBeat (2.0), 100.0);
        }

        beginTest ("a suspended song region neither wraps the loop nor stops at the song end");
        {
            TransportState t;
            t.setSampleRate (48000.0);
            t.setTempo (120.0);
            t.setSongRegion (true, 4.0, true, 0.0, 2.0);   // loop beats 0-2, end at 4
            t.play();
            t.setSongRegionSuspended (true);
            expectEquals (t.samplesUntilBoundary (100000), 100000);
            t.advance (60000);   // 2.5 beats
            t.handleBoundaryAfterAdvance (0);
            expectEquals ((int) t.getSamplePosition(), 60000);
            t.advance (60000);
            t.handleBoundaryAfterAdvance (60000);
            expect (t.isPlaying());
        }

        beginTest ("the sync anchor tells Loom's beat at a host time");
        {
            TransportState t;
            t.setSampleRate (48000.0);
            t.setTempo (120.0);
            double beat = -1.0;
            expect (! t.beatAtHostTime (5.0, beat));

            t.play();
            t.advance (48000);   // one second = 2 beats
            t.stampSyncAnchor (5.0);
            expect (t.beatAtHostTime (5.5, beat));
            expectWithinAbsoluteError (beat, 3.0, 1.0e-9);
        }

        beginTest ("MIDI clock Start starts the transport at the master's beat and takes its tempo");
        {
            TransportState t;
            t.setSampleRate (48000.0);
            t.setTempo (100.0);
            t.stop();
            int plays = 0, stops = 0;
            ExternalSync sync (t, { [&] { ++plays; t.play(); }, [&] { ++stops; t.stop(); } });
            sync.setSource (ExternalSync::Source::midiClock);

            std::vector<MidiClockEvent> events;
            const double interval = 60.0 / (126.0 * 24.0);
            double now = 20.0;
            for (int i = 0; i < 48; ++i)
                events.push_back (pulse (now + i * interval));
            now += 48 * interval;
            expect (! sync.processMidiClock (events, now));
            expectWithinAbsoluteError (t.getActiveTempoMap().bpmAtBeat (0.0), 126.0, 1.0e-6);
            expect (! t.isPlaying());

            events = { ev (MidiClockEvent::Type::start, now) };
            expect (sync.processMidiClock (events, now));
            expectEquals (plays, 1);
            expect (t.isPlaying());   // no device: armed starts play at once

            events = { ev (MidiClockEvent::Type::stop, now + 1.0) };
            expect (sync.processMidiClock (events, now + 1.0));
            expectEquals (stops, 1);

            // SPP while stopped seeks the play head.
            events = { ev (MidiClockEvent::Type::songPosition, now + 1.1, 16) };
            sync.processMidiClock (events, now + 1.1);
            expect (t.applyPendingSeek());
            expectWithinAbsoluteError (t.ppqAtSample (t.getSamplePosition()), 4.0, 1.0e-3);

            // Back to internal: the project tempo returns, the region too.
            sync.setSource (ExternalSync::Source::internal);
            expectEquals (t.getActiveTempoMap().bpmAtBeat (0.0), 100.0);
        }
    }
};

static ExternalSyncTests externalSyncTests;

} // namespace loom
