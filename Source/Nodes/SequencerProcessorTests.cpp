#include "SequencerProcessor.h"
#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <vector>

namespace loom
{

namespace
{
    struct RecordedEvent
    {
        int samplePosition;
        bool isNoteOn;
        int pitch;
        float velocity = 0.0f;
    };

    std::vector<RecordedEvent> collect (const juce::MidiBuffer& buffer)
    {
        std::vector<RecordedEvent> events;
        for (const auto metadata : buffer)
        {
            const auto msg = metadata.getMessage();
            if (msg.isNoteOn())
                events.push_back ({ metadata.samplePosition, true, msg.getNoteNumber(), msg.getFloatVelocity() });
            else if (msg.isNoteOff())
                events.push_back ({ metadata.samplePosition, false, msg.getNoteNumber(), 0.0f });
        }
        return events;
    }
}

/**
    An offline, deterministic harness for SequencerProcessor, mirroring
    PianoRollProcessorTests.cpp's own approach (same rationale: manual
    listening isn't a CI-safe correctness test for sample-accurate MIDI
    timing, see §2.3). Most of the timing math is shared verbatim with
    PianoRollProcessor (same windowing/loop-wrap algorithm), so this focuses
    on the cases specific to SequencerProcessor: single-voice step
    triggering, and the fixed-C3-pitch guarantee that's this node's whole
    reason to exist.

    Drives TransportState directly, same precedent as
    PianoRollProcessorTests.cpp - the timing math under test only depends on
    AudioProcessor::getPlayHead(); live-graph wiring is covered separately in
    GraphModelTests.cpp's runSequencerMidiWiringTest.
*/
class SequencerProcessorTests final : public juce::UnitTest
{
public:
    SequencerProcessorTests() : juce::UnitTest ("SequencerProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a step emits a sample-accurate note-on and note-off, one loop, no wrap");
        runSingleStepTest();

        beginTest ("Pitch Mod offsets every step, and a pitch change on a re-sounding step closes the old voice");
        runPitchModTest();

        beginTest ("a block spanning the loop point splits into two windows and both fire correctly");
        runLoopWrapTest();

        beginTest ("changing the pattern mid-gate sends a note-off for the step that was left sounding");
        runPatternChangeStuckStepTest();

        beginTest ("a live pattern edit keeps the sounding voice while its step survives, with the step's new gate");
        runLivePatternEditKeepsVoiceTest();

        beginTest ("stopping the transport releases a sounding step once and then stays silent, not retriggering it");
        runStopReleasesAndStaysSilentTest();

        beginTest ("playing again after a stop restarts the pattern from the top");
        runPlayAfterStopRestartsFromTopTest();

        beginTest ("Decay Mod is locked in at a step's own note-on, not re-sampled while it's still sounding");
        runDecayModLockedAtTriggerTest();

        beginTest ("a trigger mid-pattern cuts the sounding note and restarts from step 0 at the trigger's own sample, in Loop mode");
        runTriggerRestartsLoopModeTest();

        beginTest ("One-Shot with no trigger wired plays exactly one pass from transport start, then stays silent, and re-arms on the next Play");
        runOneShotNoTriggerSinglePassTest();

        beginTest ("One-Shot with a trigger wired: a trigger alone (no Play) starts a fresh one-shot pass after the previous one finished");
        runOneShotTriggerStartsFreshPassTest();

        beginTest ("Transport Stop mid-pass releases the sounding note and re-arms a One-Shot instance for its next Play, even mid-pass");
        runOneShotStopMidPassRearmsTest();

        beginTest ("a One-Shot pass whose note is still sounding when the pattern length is reached gets a forced note-off, never left stuck");
        runOneShotForcedNoteOffAtBoundaryTest();

        beginTest ("a step's Chance skips passes repeatably, and Chance Mod offsets it, clamped to [0, 1]");
        runStepChanceProcessorTest();

        beginTest ("a step's Chance round-trips through save/load and the bridge; Chance 1 writes nothing");
        runStepChancePersistenceTest();

        beginTest ("an older Decay Mod range of +-1.2 loads widened to +-2.0, value kept");
        runDecayModRangeMigrationTest();

        beginTest ("Swing delays odd slots by Swing times half a step, Swing 0 plays on the grid");
        runSwingTest();

        beginTest ("Ratchet fires evenly spaced hits inside the step, each with its share of the gate");
        runRatchetTest();

        beginTest ("Condition picks passes: 1:2, 2:2, 3:4, First and Not first");
        runConditionTest();

        beginTest ("Direction: Reverse and Ping-Pong order the steps, Random repeats per seed");
        runDirectionTest();

        beginTest ("Scale snaps each step's pitch to the scale rooted at Key, lower tone on a tie");
        runScaleTest();

        beginTest ("the live step follows Direction and is -1 when stopped");
        runLiveStepTest();

        beginTest ("Ratchet and Condition round-trip through save/load and the bridge; defaults write nothing");
        runGroovePersistenceTest();

        beginTest ("an older Sequencer loads Swing, Direction and Scale at their silent defaults");
        runGrooveParamBackfillTest();

        beginTest ("Tie holds into the next step: same pitch keeps the voice, another pitch overlaps legato");
        runTieTest();

        beginTest ("Link round-trips, no link writes nothing, the retired Gate and Value outs are stripped on load");
        runBeyondMidiPersistenceTest();

        beginTest ("First and Not first count from where playback starts, not from song beat 0");
        runConditionFirstFromPlayStartTest();
    }

private:
    static constexpr double sampleRate = 800.0;   // chosen so beats land on whole samples - see file comment
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;           // samplesPerBeat = 800 at this rate/tempo

    void runSingleStepTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // samplesPerBeat = 800, blockBeats = 200/800 = 0.25. A half-beat
        // step starting at beat 0 lasts exactly one block (400 samples) -
        // note-on in block 0, nothing in block 1, note-off at the very
        // start of block 2, nothing in block 3.
        proc.setPattern ({ { 60, 0.0, 0.5, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 0 should contain exactly the note-on");
        if (! events.empty())
        {
            expect (events[0].isNoteOn && events[0].pitch == SequencerProcessor::fixedPitch);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        expect (midi.isEmpty(), "block 1 is entirely inside the sustained step - no new events");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 2 should contain exactly the note-off");
        if (! events.empty())
        {
            expect (! events[0].isNoteOn && events[0].pitch == SequencerProcessor::fixedPitch);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        expect (midi.isEmpty(), "block 3 is after the step ended - no events");
    }

    void runPitchModTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // One step whose gate (0.5 beats) outlasts the whole 0.25-beat loop,
        // so the same step re-sounds every block while still on.
        proc.setPattern ({ { 65, 0.0, 0.5, 1.0f } }, 0.25);
        proc.setParamValue (SequencerProcessor::pitchModParamId, -7.4f);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        proc.processBlock (buffer, midi);
        auto events = collect (midi);

        expectEquals ((int) events.size(), 1);
        if (! events.empty())
            expectEquals (events[0].pitch, SequencerProcessor::fixedPitch + 5 - 7,
                          "Pitch Mod adds to the step's own offset, rounded to a whole semitone");
        transport.advance (blockSize);

        // Change Pitch Mod while the step is still sounding: the re-sounding
        // note-on must be preceded by a note-off on the OLD pitch.
        proc.setParamValue (SequencerProcessor::pitchModParamId, 3.0f);
        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);

        const auto oldPitch = SequencerProcessor::fixedPitch + 5 - 7;
        const auto newPitch = SequencerProcessor::fixedPitch + 5 + 3;
        const bool closedOld = std::any_of (events.begin(), events.end(),
            [&] (const RecordedEvent& e) { return ! e.isNoteOn && e.pitch == oldPitch; });
        const bool openedNew = std::any_of (events.begin(), events.end(),
            [&] (const RecordedEvent& e) { return e.isNoteOn && e.pitch == newPitch; });
        expect (closedOld, "the old pitch's voice must get a note-off, never left hanging");
        expect (openedNew, "the step must re-sound at the new Pitch Mod offset");
    }

    void runLoopWrapTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // patternLengthBeats = 0.4, blockBeats = 0.25: block 0 covers
        // [0, 0.25), block 1 covers [0.25, 0.5) - which is past the loop
        // point, so it splits into [0.25, 0.4) (the tail of this pass) and
        // [0, 0.1) (the head of the next pass). Step A sits near the tail,
        // step B near the head, so block 1 should show all four of their
        // events; block 0 should show only step B's (its first pass).
        proc.setPattern ({ { 60, 0.35, 0.03, 1.0f },    // step A: end 0.38, in the tail window
                           { 60, 0.05, 0.03, 1.0f} },    // step B: end 0.08, in the head window (and block 0's first pass)
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 2, "block 0 (first pass through [0, 0.25)) should only see step B");
        if (events.size() == 2)
        {
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 40);    // 0.05 beats * 800
            expect (! events[1].isNoteOn);
            expectEquals (events[1].samplePosition, 64);    // 0.08 beats * 800
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 4, "block 1 spans the loop point - both steps' on/off should appear");
        if (events.size() == 4)
        {
            // Sorted by sample offset - step A's pair (tail window, offset
            // base 0) comes first, then step B's pair (head window, offset
            // base 120 = (0.4 - 0.25) beats * 800).
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 80);    // (0.35 - 0.25) * 800
            expect (! events[1].isNoteOn);
            expectEquals (events[1].samplePosition, 104);   // (0.38 - 0.25) * 800
            expect (events[2].isNoteOn);
            expectEquals (events[2].samplePosition, 160);   // 120 + 0.05 * 800
            expect (! events[3].isNoteOn);
            expectEquals (events[3].samplePosition, 184);   // 120 + 0.08 * 800
        }
    }

    void runPatternChangeStuckStepTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // A long step (2 beats, patternLength 4) that's still sounding when
        // the pattern is replaced out from under it.
        proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on
        expect (collect (midi).size() == 1);
        transport.advance (blockSize);

        // Replace the pattern entirely with a much shorter step that's
        // already finished by the time this block starts - nothing left
        // that would naturally emit the old step's note-off.
        proc.setPattern ({ { 60, 0.0, 0.01, 1.0f } }, 4.0);

        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);

        const bool sawStuckNoteOff = std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e)
        {
            return ! e.isNoteOn;
        });
        expect (sawStuckNoteOff, "swapping the pattern while a step was still sounding must send its note-off");
    }

    // Runs `numBlocks` blocks; returns each block's events, in order.
    static std::vector<std::vector<RecordedEvent>> runBlocks (SequencerProcessor& proc, TransportState& transport, int numBlocks)
    {
        std::vector<std::vector<RecordedEvent>> out;
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int b = 0; b < numBlocks; ++b)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            out.push_back (collect (midi));
            transport.advance (blockSize);
        }
        return out;
    }

    // Index of the first block holding a note-off, or -1.
    static int firstNoteOffBlock (const std::vector<std::vector<RecordedEvent>>& blocks)
    {
        for (size_t b = 0; b < blocks.size(); ++b)
            for (const auto& e : blocks[b])
                if (! e.isNoteOn)
                    return (int) b;
        return -1;
    }

    void runLivePatternEditKeepsVoiceTest()
    {
        // Blocks are 0.25 beats. A 2-beat gate on step 0 of a 4-beat
        // pattern sounds from block 0 and naturally ends at block 8.
        const auto start = [] (SequencerProcessor& proc, TransportState& transport, double startBeat, double gate)
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
            proc.setPattern ({ { 60, startBeat, gate, 1.0f } }, 4.0);
        };

        {
            // Turning on an unrelated step leaves the voice alone.
            TransportState transport;
            SequencerProcessor proc;
            start (proc, transport, 0.0, 2.0);
            runBlocks (proc, transport, 1);
            proc.setPattern ({ { 60, 0.0, 2.0, 1.0f }, { 60, 3.0, 0.25, 1.0f } }, 4.0);
            const auto blocks = runBlocks (proc, transport, 8);
            expectEquals (firstNoteOffBlock (blocks), 7, "the note-off stays at beat 2, block 8 overall");
            expectEquals ((int) blocks[7].size(), 1);
            if (! blocks[7].empty())
                expectEquals (blocks[7][0].samplePosition, 0);
        }

        {
            // Lengthening the sounding step's own gate moves its note-off.
            TransportState transport;
            SequencerProcessor proc;
            start (proc, transport, 0.0, 2.0);
            runBlocks (proc, transport, 1);
            proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);
            const auto blocks = runBlocks (proc, transport, 12);
            expectEquals (firstNoteOffBlock (blocks), 11, "the note-off moves to beat 3, block 12 overall");
        }

        {
            // Removing the sounding step cuts it at once.
            TransportState transport;
            SequencerProcessor proc;
            start (proc, transport, 0.0, 2.0);
            runBlocks (proc, transport, 1);
            proc.setPattern ({ { 60, 1.0, 0.25, 1.0f } }, 4.0);
            const auto blocks = runBlocks (proc, transport, 1);
            expectEquals ((int) blocks[0].size(), 1);
            if (! blocks[0].empty())
                expect (! blocks[0][0].isNoteOn && blocks[0][0].samplePosition == 0);
        }

        {
            // A pattern length change still cuts, positions no longer line up.
            TransportState transport;
            SequencerProcessor proc;
            start (proc, transport, 0.0, 2.0);
            runBlocks (proc, transport, 1);
            proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 8.0);
            const auto blocks = runBlocks (proc, transport, 1);
            expectEquals (firstNoteOffBlock (blocks), 0, "a new length must cut the voice");
        }

        {
            // A gate that started in the previous pass: step at 3.75, gate
            // 0.5, so at beat 4.0 (pass position 0) it is 0.25 beats in.
            // Shortening it to 0.2 must cut now, not wait a whole pass.
            TransportState transport;
            SequencerProcessor proc;
            start (proc, transport, 3.75, 0.5);
            runBlocks (proc, transport, 16);
            proc.setPattern ({ { 60, 3.75, 0.2, 1.0f } }, 4.0);
            const auto blocks = runBlocks (proc, transport, 1);
            expectEquals (firstNoteOffBlock (blocks), 0, "a gate already past its new length cuts across the loop point");
        }
    }

    void runStopReleasesAndStaysSilentTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // A long-sustained step (3 of the pattern's 4 beats) so it's still
        // sounding when playback stops mid-step.
        proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on, still playing
        auto startEvents = collect (midi);
        expect (! startEvents.empty() && startEvents[0].isNoteOn, "block 0 should start the step");
        transport.advance (blockSize);

        transport.stop();

        midi.clear();
        proc.processBlock (buffer, midi);   // first stopped block: release, once
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "the sounding step must be released exactly once when playback stops");
        if (! events.empty())
            expect (! events[0].isNoteOn);

        midi.clear();
        proc.processBlock (buffer, midi);   // second stopped block: must stay silent
        expect (collect (midi).empty(), "a stopped transport must not re-fire the note-off, let alone a note-on");

        transport.advance (blockSize);   // no-op while stopped - see TransportState::advance
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (collect (midi).empty(), "still silent after an advance() call that stop() made a no-op");
    }

    void runPlayAfterStopRestartsFromTopTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on
        transport.advance (blockSize);

        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);   // released by the stop
        expect (! collect (midi).empty());

        midi.clear();
        proc.processBlock (buffer, midi);   // a couple of silent stopped blocks
        expect (collect (midi).empty());

        transport.play();

        // stop() reset the sample clock to zero and play() doesn't move it
        // by itself - so the very next block should see ppq back at 0 and
        // retrigger the pattern's first step exactly as block 0 did the
        // first time round, not resume mid-sustain from wherever it was cut.
        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "resuming after stop must restart the pattern from the top");
        if (! events.empty())
        {
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 0);
        }
    }

    void runDecayModLockedAtTriggerTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Same 0.5-beat step as runSingleStepTest, but Decay Mod is set to
        // +1.0 (a full step's worth, stepLengthBeats = 0.25) BEFORE the
        // step's own note-on fires - its effective length locks in at
        // 0.5 + 0.25 = 0.75 beats, pushing the note-off from block 2 (the
        // unmodulated case) out to block 3.
        proc.setPattern ({ { 60, 0.0, 0.5, 1.0f } }, 4.0);
        proc.setParamValue (SequencerProcessor::decayModParamId, 1.0f);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) - note-on, locks in noteEnd = 0.75
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 0 should contain exactly the note-on");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: [0.25, 0.5) - still sustained
        expect (midi.isEmpty(), "block 1 is inside the extended sustain - no events");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 2: [0.5, 0.75) - still sustained (unmodulated case would fire here)
        expect (midi.isEmpty(),
                "block 2 must stay silent - the Decay Mod offset pushed the note-off out to block 3");
        transport.advance (blockSize);

        // Change the offset now, while the step is still sounding - a fresh
        // re-sample on the next block would compute noteEnd = 0.5 - 0.25 =
        // 0.25, a beat already in the past relative to block 3's window,
        // which would silently drop the note-off and leave the step stuck
        // on. The locked value from block 0 must be what block 3 actually
        // uses instead.
        proc.setParamValue (SequencerProcessor::decayModParamId, -1.0f);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 3: [0.75, 1.0) - the locked note-off must still fire here
        events = collect (midi);
        expectEquals ((int) events.size(), 1,
                      "the note-off must fire using the offset locked in at note-on, not one read fresh later");
        if (! events.empty())
        {
            expect (! events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 0);
        }
    }
    void runTriggerRestartsLoopModeTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // One long step (2 of the pattern's 4 beats) so it's still sounding
        // when the trigger arrives.
        proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) - note-on
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: [0.25, 0.5) - sustained
        expect (midi.isEmpty());
        transport.advance (blockSize);

        // Block 2 spans [0.5, 0.75). Inject a trigger 50 samples in
        // (absolute beat 0.5 + 50/800 = 0.5625) - well before the step's
        // own natural note-off (beat 2.0).
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 50);   // pitch/channel irrelevant to a trigger
        proc.processBlock (buffer, midi);
        auto events = collect (midi);

        expectEquals ((int) events.size(), 2,
                      "the old sounding note must be cut, then step 0 restarts immediately - the new anchor "
                      "places pattern-beat 0 exactly at the trigger's own sample");
        if (events.size() == 2)
        {
            expect (! events[0].isNoteOn, "the cut note-off must come first");
            expectEquals (events[0].samplePosition, 50);
            expectEquals (events[0].pitch, SequencerProcessor::fixedPitch);
            expect (events[1].isNoteOn, "step 0's restart note-on must follow, at the same sample");
            expectEquals (events[1].samplePosition, 50);
        }
    }

    void runOneShotNoTriggerSinglePassTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (SequencerProcessor::oneShotParamId, 1.0f);
        // Same pattern/length as runSingleStepTest - a half-beat step at
        // beat 0, so the first pass's own on/off shape is already known
        // (on@block0, off@block2).
        proc.setPattern ({ { 60, 0.0, 0.5, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1);
        expect (! events.empty() && events[0].isNoteOn);
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: sustained
        expect (midi.isEmpty());
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 2: note-off
        events = collect (midi);
        expectEquals ((int) events.size(), 1);
        expect (! events.empty() && ! events[0].isNoteOn);
        transport.advance (blockSize);

        // Blocks 3 through 17 span past the pattern's own loop point
        // (beat 4.0 = block 16) with no note anywhere near it - Loop mode
        // would retrigger the step again at the wrap; One-Shot must stay
        // silent through and past it.
        for (int block = 3; block < 18; ++block)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            expect (midi.isEmpty(), "One-Shot must never wrap back to step 0 on its own");
            transport.advance (blockSize);
        }

        // Re-arm: stop then play again - TransportState::play() after
        // stop() resets the sample clock to zero (same contract
        // runPlayAfterStopRestartsFromTopTest already relies on), so this
        // is a fresh block 0 in every sense.
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);   // released by the stop (nothing was sounding, so this is a no-op)
        expect (midi.isEmpty());
        transport.play();

        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 1, "One-Shot must re-arm and play a fresh pass on the next Play");
        if (! events.empty())
        {
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 0);
        }
    }

    void runOneShotTriggerStartsFreshPassTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (SequencerProcessor::oneShotParamId, 1.0f);
        proc.setPattern ({ { 60, 0.0, 0.5, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on (transport-start re-arm)
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: sustained
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);   // block 2: note-off - the first pass has now fully finished
        expect (! collect (midi).empty());
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 3: silent, first pass long over
        expect (midi.isEmpty());
        transport.advance (blockSize);

        // No Play involved this time - a trigger alone starts a fresh
        // one-shot pass while the transport just keeps running.
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 20);
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1,
                      "nothing was sounding, so the trigger only needs to start a fresh note-on, no cut first");
        if (! events.empty())
        {
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 20);
        }
    }

    void runOneShotStopMidPassRearmsTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (SequencerProcessor::oneShotParamId, 1.0f);
        // A long-sustained step (3 of the pattern's 4 beats), same numbers
        // as runStopReleasesAndStaysSilentTest, so it's still sounding
        // when playback stops mid-step.
        proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on (transport-start re-arm)
        expect (! collect (midi).empty());
        transport.advance (blockSize);

        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);   // released by the stop, mid-pass
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1);
        expect (! events.empty() && ! events[0].isNoteOn);

        midi.clear();
        proc.processBlock (buffer, midi);   // stays silent while stopped
        expect (midi.isEmpty());

        transport.play();
        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 1, "One-Shot must re-arm for a fresh pass even though the previous one was cut off mid-pass, not finished naturally");
        if (! events.empty())
        {
            expect (events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 0);
        }
    }

    void runOneShotForcedNoteOffAtBoundaryTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (SequencerProcessor::oneShotParamId, 1.0f);
        // A step whose own decay (10 beats) far outlasts the pattern's own
        // length (3.9 beats, deliberately NOT a multiple of one block's own
        // 0.25-beat span) - the only way this note ever gets a note-off in
        // One-Shot mode is the forced-note-off-at-the-pass-boundary path,
        // never its own natural decay.
        proc.setPattern ({ { 60, 0.0, 10.0, 1.0f } }, 3.9);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on (transport-start re-arm)
        expect (! collect (midi).empty());
        transport.advance (blockSize);

        // Blocks 1 through 14 (beatsSincePass 0.25 .. 3.5) stay sustained -
        // nothing near either the note's own (irrelevantly distant) decay
        // or the 3.9-beat pass boundary yet.
        for (int block = 1; block < 15; ++block)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            expect (midi.isEmpty());
            transport.advance (blockSize);
        }

        // Block 15 covers beatsSincePass [3.75, 4.0) - clamped to the
        // pattern's own 3.9-beat length, so the window actually used is
        // [3.75, 3.9). The pass ends 0.15 beats in (sample
        // round(0.15*800) = 120), where the still-sounding note must get
        // its forced note-off.
        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1,
                      "the note must get a forced note-off exactly at the pass's own length boundary, never left stuck");
        if (! events.empty())
        {
            expect (! events[0].isNoteOn);
            expectEquals (events[0].samplePosition, 120);
            expectEquals (events[0].pitch, SequencerProcessor::fixedPitch);
        }
    }

    // Plays `blocks` blocks of a 1-beat loop (4 blocks per pass) and returns
    // the sample-absolute position of every note-on.
    static std::vector<juce::int64> renderNoteOns (const std::vector<MidiNoteDescriptor>& pattern,
                                                   float chanceMod, int seed, int blocks)
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern (pattern, 1.0);
        proc.setParamValue (SequencerProcessor::chanceModParamId, chanceMod);
        proc.setParamValue (SequencerProcessor::seedParamId, (float) seed);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        std::vector<juce::int64> ons;

        for (int block = 0; block < blocks; ++block)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            for (const auto& e : collect (midi))
                if (e.isNoteOn)
                    ons.push_back ((juce::int64) block * blockSize + e.samplePosition);
            transport.advance (blockSize);
        }
        return ons;
    }

    void runStepChanceProcessorTest()
    {
        constexpr int passes = 200;
        constexpr int blocks = passes * 4;

        MidiNoteDescriptor certain { 60, 0.0, 0.25, 1.0f };
        MidiNoteDescriptor coinFlip { 60, 0.5, 0.25, 1.0f };
        coinFlip.chance = 0.5f;

        const auto ons = renderNoteOns ({ certain, coinFlip }, 0.0f, 42, blocks);
        int certainCount = 0, coinCount = 0;
        for (const auto pos : ons)
            ((pos % 800) == 0 ? certainCount : coinCount)++;

        expectEquals (certainCount, passes, "a Chance 1 step must play every pass");
        expect (coinCount > 70 && coinCount < 130, "a Chance 50% step must play about half the passes, got "
                                                   + juce::String (coinCount));

        expect (ons == renderNoteOns ({ certain, coinFlip }, 0.0f, 42, blocks),
                "the same Seed must skip exactly the same passes on a second render");
        expect (ons != renderNoteOns ({ certain, coinFlip }, 0.0f, 43, blocks),
                "a different Seed must skip different passes");

        // Chance Mod +1 lifts a Chance 0 step to always; -1 drops a Chance 1
        // step to never.
        MidiNoteDescriptor silent { 60, 0.0, 0.25, 1.0f };
        silent.chance = 0.0f;
        expect (renderNoteOns ({ silent }, 0.0f, 42, 40).empty(), "a Chance 0 step must never play");
        expectEquals ((int) renderNoteOns ({ silent }, 1.0f, 42, 40).size(), 10, "Chance Mod +1 must make it always play");
        expect (renderNoteOns ({ certain }, -1.0f, 42, 40).empty(), "Chance Mod -1 must silence a Chance 1 step");
    }

    void runStepChancePersistenceTest()
    {
        NodeDescriptor saved;
        saved.kind = NodeKind::Sequencer;
        saved.patternLengthBeats = 1.0;
        MidiNoteDescriptor partial { 62, 0.25, 0.125, 0.5f };
        partial.chance = 0.25f;
        saved.midiNotes = { MidiNoteDescriptor { 60, 0.0, 0.125, 1.0f }, partial };

        juce::ValueTree vt { VT::Node };
        savePatternState (saved, vt);
        expect (! vt.getChild (0).hasProperty (VT::noteChance), "Chance 1 must not be written, so old files stay identical");
        expect (vt.getChild (1).hasProperty (VT::noteChance));

        NodeDescriptor loaded;
        loadPatternState (loaded, vt, 0.0);
        expectEquals ((int) loaded.midiNotes.size(), 2);
        if (loaded.midiNotes.size() == 2)
        {
            expectEquals (loaded.midiNotes[0].chance, 1.0f, "a note saved without Chance must read back as 1");
            expectWithinAbsoluteError (loaded.midiNotes[1].chance, 0.25f, 1.0e-6f);
        }

        juce::DynamicObject obj;
        writePatternBridgeState (saved, obj);
        const auto* notes = obj.getProperty ("notes").getArray();
        expect (notes != nullptr && notes->size() == 2);
        if (notes != nullptr && notes->size() == 2)
        {
            expect (! notes->getReference (0).hasProperty ("chance"));
            expectWithinAbsoluteError ((float) (double) notes->getReference (1).getProperty ("chance", 1.0), 0.25f, 1.0e-6f);
        }
    }

    struct Hit
    {
        juce::int64 sample;
        bool on;
        int pitch;
    };

    // Plays `blocks` blocks from beat 0 and returns every note event at its
    // absolute sample. `setup` sets params before the first block.
    template <typename Setup>
    static std::vector<Hit> render (const std::vector<MidiNoteDescriptor>& pattern, double lengthBeats,
                                    int blocks, Setup&& setup)
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setup (proc);
        proc.setPattern (pattern, lengthBeats);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        std::vector<Hit> hits;
        for (int block = 0; block < blocks; ++block)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            for (const auto& e : collect (midi))
                hits.push_back ({ (juce::int64) block * blockSize + e.samplePosition, e.isNoteOn, e.pitch });
            transport.advance (blockSize);
        }
        return hits;
    }

    static std::vector<juce::int64> onsOf (const std::vector<Hit>& hits)
    {
        std::vector<juce::int64> out;
        for (const auto& h : hits)
            if (h.on)
                out.push_back (h.sample);
        return out;
    }

    static std::vector<int> pitchesOf (const std::vector<Hit>& hits)
    {
        std::vector<int> out;
        for (const auto& h : hits)
            if (h.on)
                out.push_back (h.pitch);
        return out;
    }

    static MidiNoteDescriptor step (int index, int pitchOffset = 0, double gateBeats = 0.1)
    {
        return { SequencerProcessor::fixedPitch + pitchOffset, index * 0.25, gateBeats, 1.0f };
    }

    void runSwingTest()
    {
        // 800 samples per beat, a step is 0.25 beat = 200 samples.
        const std::vector<MidiNoteDescriptor> pattern { step (0), step (1) };
        const auto straight = onsOf (render (pattern, 1.0, 4, [] (SequencerProcessor&) {}));
        expect (straight == std::vector<juce::int64> { 0, 200 }, "Swing 0 must not move any step");

        const auto swung = onsOf (render (pattern, 1.0, 4, [] (SequencerProcessor& p)
                                          { p.setParamValue (SequencerProcessor::swingParamId, 1.0f); }));
        expect (swung == std::vector<juce::int64> { 0, 300 }, "Swing 1 must delay the odd step by half a step");
    }

    void runRatchetTest()
    {
        auto ratcheted = step (0, 0, 0.2);   // 80% of a step
        ratcheted.ratchet = 4;
        const auto hits = render ({ ratcheted }, 1.0, 4, [] (SequencerProcessor&) {});

        std::vector<juce::int64> ons, offs;
        for (const auto& h : hits)
            (h.on ? ons : offs).push_back (h.sample);
        expect (ons == std::vector<juce::int64> { 0, 50, 100, 150 }, "four hits, a quarter step apart");
        expect (offs == std::vector<juce::int64> { 40, 90, 140, 190 }, "each hit keeps a quarter of the gate");

        // Every on has its off before the next on: no stuck voice.
        int open = 0;
        for (const auto& h : hits)
            open += h.on ? 1 : -1;
        expectEquals (open, 0);
    }

    void runConditionTest()
    {
        // A 1-beat loop is 4 blocks, so 8 passes are 32 blocks.
        const auto onsFor = [] (SequencerProcessor::Condition c)
        {
            auto s = step (0);
            s.condition = (int) c;
            return onsOf (render ({ s }, 1.0, 32, [] (SequencerProcessor&) {}));
        };
        using C = SequencerProcessor::Condition;
        expectEquals ((int) onsFor (C::always).size(), 8);
        expect (onsFor (C::oneOfTwo) == std::vector<juce::int64> { 0, 1600, 3200, 4800 }, "1:2 plays passes 0, 2, 4, 6");
        expect (onsFor (C::twoOfTwo) == std::vector<juce::int64> { 800, 2400, 4000, 5600 }, "2:2 plays passes 1, 3, 5, 7");
        expect (onsFor (C::threeOfFour) == std::vector<juce::int64> { 1600, 4800 }, "3:4 plays passes 2 and 6");
        expect (onsFor (C::first) == std::vector<juce::int64> { 0 }, "First plays only the first pass");
        expectEquals ((int) onsFor (C::notFirst).size(), 7, "Not first plays every pass but the first");
    }

    void runDirectionTest()
    {
        const std::vector<MidiNoteDescriptor> four { step (0, 0), step (1, 1), step (2, 2), step (3, 3) };
        const auto withDirection = [&four] (SequencerProcessor::Direction d, int seedValue, int blocks)
        {
            return render (four, 1.0, blocks, [d, seedValue] (SequencerProcessor& p)
            {
                p.setParamValue (SequencerProcessor::directionParamId, (float) d);
                p.setParamValue (SequencerProcessor::seedParamId, (float) seedValue);
            });
        };
        using D = SequencerProcessor::Direction;

        const auto reverse = withDirection (D::reverse, 1, 4);
        expect (pitchesOf (reverse) == std::vector<int> { 63, 62, 61, 60 }, "Reverse plays the steps back to front");
        expect (onsOf (reverse) == std::vector<juce::int64> { 0, 200, 400, 600 }, "on the same slots in time");

        const auto pingPong = pitchesOf (withDirection (D::pingPong, 1, 8));
        expect (pingPong == std::vector<int> { 60, 61, 62, 63, 62, 61, 60, 61 }, "Ping-Pong turns without repeating its ends");

        const auto random = pitchesOf (withDirection (D::random, 7, 40));
        expectEquals ((int) random.size(), 40, "Random still plays one step per slot");
        expect (random == pitchesOf (withDirection (D::random, 7, 40)), "Random must repeat for the same seed");
        expect (random != pitchesOf (withDirection (D::random, 8, 40)), "a different seed must pick differently");
        for (const auto p : random)
            expect (p >= 60 && p <= 63);

        for (int slot = 0; slot < 4; ++slot)
            expectEquals (SequencerProcessor::sourceStep (D::forward, slot, 5, 4, 1, 0.0), slot, "Forward is the identity");
    }

    void runScaleTest()
    {
        const std::vector<MidiNoteDescriptor> pattern { step (0, 1), step (1, 6), step (2, 4) };
        const auto off = pitchesOf (render (pattern, 1.0, 4, [] (SequencerProcessor&) {}));
        expect (off == std::vector<int> { 61, 66, 64 }, "Scale Off leaves every pitch alone");

        // Choice 1 is Major. C#, a tie between C and D, goes down to C; F#
        // between F and G goes down to F; E is in the scale.
        const auto major = pitchesOf (render (pattern, 1.0, 4, [] (SequencerProcessor& p)
                                              { p.setParamValue (SequencerProcessor::scaleParamId, 1.0f); }));
        expect (major == std::vector<int> { 60, 65, 64 }, "Major snaps to the nearest tone, lower on a tie");

        // Rooted at Key: D major has F# and C#, so D+1 (D#) snaps down to D,
        // D+6 (G#) snaps down to G, D+4 (F#) stays.
        const auto dMajor = pitchesOf (render (pattern, 1.0, 4, [] (SequencerProcessor& p)
        {
            p.setParamValue (SequencerProcessor::keyParamId, 2.0f);
            p.setParamValue (SequencerProcessor::scaleParamId, 1.0f);
        }));
        expect (dMajor == std::vector<int> { 62, 67, 66 }, "the scale is rooted at Key");
    }

    void runLiveStepTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        SequencerProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (SequencerProcessor::directionParamId, (float) SequencerProcessor::Direction::reverse);
        proc.setPattern ({ step (0) }, 1.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        proc.processBlock (buffer, midi);
        expectEquals (proc.getLiveStep(), 3, "slot 0 of a reversed 4-step pass is step 3");
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (proc.getLiveStep(), 2);

        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (proc.getLiveStep(), -1, "a stopped sequencer reports no step");
    }

    void runGroovePersistenceTest()
    {
        NodeDescriptor saved;
        saved.kind = NodeKind::Sequencer;
        saved.patternLengthBeats = 1.0;
        auto grooved = step (1);
        grooved.ratchet = 3;
        grooved.condition = (int) SequencerProcessor::Condition::twoOfTwo;
        saved.midiNotes = { step (0), grooved };

        juce::ValueTree vt { VT::Node };
        savePatternState (saved, vt);
        expect (! vt.getChild (0).hasProperty (VT::noteRatchet), "Ratchet 1 must not be written");
        expect (! vt.getChild (0).hasProperty (VT::noteCondition), "Condition Always must not be written");

        NodeDescriptor loaded;
        loadPatternState (loaded, vt, 0.0);
        expect (loaded.midiNotes.size() == 2);
        if (loaded.midiNotes.size() == 2)
        {
            expectEquals (loaded.midiNotes[0].ratchet, 1);
            expectEquals (loaded.midiNotes[0].condition, 0);
            expectEquals (loaded.midiNotes[1].ratchet, 3);
            expectEquals (loaded.midiNotes[1].condition, (int) SequencerProcessor::Condition::twoOfTwo);
        }

        juce::DynamicObject obj;
        writePatternBridgeState (saved, obj);
        const auto* notes = obj.getProperty ("notes").getArray();
        expect (notes != nullptr && notes->size() == 2);
        if (notes != nullptr && notes->size() == 2)
        {
            expect (! notes->getReference (0).hasProperty ("ratchet"));
            expectEquals ((int) notes->getReference (1).getProperty ("ratchet", 1), 3);
            expectEquals ((int) notes->getReference (1).getProperty ("condition", 0), 2);
        }
    }

    void runGrooveParamBackfillTest()
    {
        NodeDescriptor d;
        d.kind = NodeKind::Sequencer;
        nodeKindTraits (NodeKind::Sequencer).loadState (d, juce::ValueTree { VT::Node });

        const auto find = [&d] (uint32_t id)
        {
            return std::find_if (d.params.begin(), d.params.end(), [id] (const ParamDescriptor& p) { return p.id == id; });
        };
        for (const auto id : { SequencerProcessor::swingParamId, SequencerProcessor::directionParamId, SequencerProcessor::scaleParamId })
        {
            const auto it = find (id);
            expect (it != d.params.end(), "param " + juce::String ((int) id) + " must be backfilled");
            if (it != d.params.end())
                expectEquals (it->defaultValue, 0.0f, "and default to the old sound");
        }
        const auto direction = find (SequencerProcessor::directionParamId);
        expect (direction != d.params.end() && direction->stepped, "Direction is a stepped choice");
    }

    void runTieTest()
    {
        // Steps 0 and 1 at the same pitch, step 0 tied: one note-on at 0,
        // no events at step 1's start, one note-off after step 1's gate.
        auto tied = step (0);
        tied.link = 1;
        const auto same = render ({ tied, step (1) }, 1.0, 4, [] (SequencerProcessor&) {});
        expectEquals ((int) onsOf (same).size(), 1, "a tie at the same pitch must not retrigger");
        if (! same.empty())
        {
            expect (same.front().on && same.front().sample == 0);
            expect (! same.back().on && same.back().sample == 200 + 80, "the voice ends with the tied-into step's own gate");
        }

        // Another pitch: legato, the new note-on before the old note-off.
        const auto legato = render ({ tied, step (1, 2) }, 1.0, 4, [] (SequencerProcessor&) {});
        expect (legato.size() == 4);
        if (legato.size() == 4)
        {
            expect (legato[1].on && legato[1].sample == 200 && legato[1].pitch == 62, "new note first");
            expect (! legato[2].on && legato[2].sample == 200 && legato[2].pitch == 60, "then the old one closes");
        }

        // Tied into a rest: the note ends a hair after the boundary.
        const auto rest = render ({ tied }, 1.0, 4, [] (SequencerProcessor&) {});
        expect (rest.size() == 2);
        if (rest.size() == 2)
            expect (! rest[1].on && rest[1].sample >= 200 && rest[1].sample <= 203, "a tie into a rest ends at the boundary");
    }

    void runConditionFirstFromPlayStartTest()
    {
        // Play from beat 2 of a 1-beat loop: song pass 2 is the first one
        // heard, so First plays there and Not first plays every later pass.
        const auto onsFrom = [] (SequencerProcessor::Condition c, double startBeats)
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            transport.requestSeekBeats (startBeats);
            transport.applyPendingSeek();

            SequencerProcessor proc;
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
            auto s = step (0);
            s.condition = (int) c;
            proc.setPattern ({ s }, 1.0);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            std::vector<juce::int64> ons;
            for (int block = 0; block < 16; ++block)
            {
                midi.clear();
                proc.processBlock (buffer, midi);
                for (const auto& e : collect (midi))
                    if (e.isNoteOn)
                        ons.push_back ((juce::int64) block * blockSize + e.samplePosition);
                transport.advance (blockSize);
            }
            return ons;
        };
        using C = SequencerProcessor::Condition;
        expect (onsFrom (C::first, 2.0) == std::vector<juce::int64> { 0 }, "First plays on the first pass heard");
        expect (onsFrom (C::notFirst, 2.0) == std::vector<juce::int64> { 800, 1600, 2400 }, "Not first skips only that pass");
        expect (onsFrom (C::oneOfTwo, 3.0) == std::vector<juce::int64> { 800, 2400 },
                "1:2 stays locked to the song: from beat 3 it plays song passes 4 and 6");
    }

    void runBeyondMidiPersistenceTest()
    {
        NodeDescriptor saved;
        saved.kind = NodeKind::Sequencer;
        saved.patternLengthBeats = 1.0;
        auto linked = step (0);
        linked.link = 1;
        saved.midiNotes = { step (1), linked };

        juce::ValueTree vt { VT::Node };
        savePatternState (saved, vt);
        expect (! vt.getChild (0).hasProperty (VT::noteLink), "no link must not be written");

        NodeDescriptor loaded;
        loadPatternState (loaded, vt, 0.0);
        expect (loaded.midiNotes.size() == 2);
        if (loaded.midiNotes.size() == 2)
        {
            expectEquals (loaded.midiNotes[0].link, 0);
            expectEquals (loaded.midiNotes[1].link, 1);
        }

        // A Sequencer saved while Gate and Value existed loses them on load
        // and keeps its MIDI ports.
        NodeDescriptor old;
        old.kind = NodeKind::Sequencer;
        old.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        old.ports.push_back ({ 2, "Trigger", PortKind::Midi, PortDirection::In, 0 });
        old.ports.push_back ({ SequencerProcessor::retiredGateOutPortId, "Gate", PortKind::Control, PortDirection::Out, 0, false, 0.0f, 1.0f });
        old.ports.push_back ({ SequencerProcessor::retiredValueOutPortId, "Value", PortKind::Control, PortDirection::Out, 0, false, 0.0f, 1.0f });
        nodeKindTraits (NodeKind::Sequencer).loadState (old, juce::ValueTree { VT::Node });
        expect (findNodePort (old, SequencerProcessor::retiredGateOutPortId, PortDirection::Out) == nullptr, "Gate must be stripped");
        expect (findNodePort (old, SequencerProcessor::retiredValueOutPortId, PortDirection::Out) == nullptr, "Value must be stripped");
        expectEquals ((int) old.ports.size(), 2, "MIDI Out and Trigger stay");

        // A fresh node has no Control outs at all.
        NodeDescriptor fresh;
        fresh.kind = NodeKind::Sequencer;
        nodeKindTraits (NodeKind::Sequencer).buildDescriptor (fresh);
        for (const auto& port : fresh.ports)
            expect (port.kind != PortKind::Control || port.direction != PortDirection::Out, "a new Sequencer has no Control out");
    }

    void runDecayModRangeMigrationTest()
    {
        // A project or default preset saved before the 200% Decay change
        // stores Decay Mod's range as +-1.2. Loading must widen it.
        NodeDescriptor d;
        d.kind = NodeKind::Sequencer;
        ParamDescriptor decayMod;
        decayMod.id = SequencerProcessor::decayModParamId;
        decayMod.name = "Decay Mod";
        decayMod.defaultValue = 0.75f;
        decayMod.range = { -1.2f, 1.2f };
        d.params.push_back (decayMod);

        nodeKindTraits (NodeKind::Sequencer).loadState (d, juce::ValueTree { VT::Node });

        const auto it = std::find_if (d.params.begin(), d.params.end(),
                                      [] (const ParamDescriptor& p) { return p.id == SequencerProcessor::decayModParamId; });
        expect (it != d.params.end());
        if (it != d.params.end())
        {
            expectEquals (it->range.getStart(), -2.0f);
            expectEquals (it->range.getEnd(), 2.0f);
            expectEquals (it->defaultValue, 0.75f, "the stored value must survive the widening");
        }
    }
};

static SequencerProcessorTests sequencerProcessorTests;

} // namespace loom
