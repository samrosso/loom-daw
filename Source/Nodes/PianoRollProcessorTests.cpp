#include "PianoRollProcessor.h"
#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "../Graph/TransportState.h"
#include "../Graph/ModulationRouter.h"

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
    };

    std::vector<RecordedEvent> collect (const juce::MidiBuffer& buffer)
    {
        std::vector<RecordedEvent> events;
        for (const auto metadata : buffer)
        {
            const auto msg = metadata.getMessage();
            if (msg.isNoteOn())
                events.push_back ({ metadata.samplePosition, true, msg.getNoteNumber() });
            else if (msg.isNoteOff())
                events.push_back ({ metadata.samplePosition, false, msg.getNoteNumber() });
        }
        return events;
    }
}

/**
    §2.3: an offline, deterministic harness for PianoRollProcessor's own
    novel logic — sample-accurate MIDI timing derived from a playhead's ppq
    position, loop wraparound splitting a block into two windows, and the
    stuck-note guard when a pattern is edited mid-sustain. Manual listening
    is not a CI-safe correctness test for any of this (§2.3's own rule), and
    it's the riskiest new code M10 adds — reason enough for its own test
    file rather than folding a couple of cases into NodeProcessorTests.cpp.

    Drives TransportState directly (setPlayHead()/advance()) rather than
    going through GraphModel/AudioProcessorGraph — the timing math under
    test only depends on AudioProcessor::getPlayHead(), not on being
    scheduled inside a real graph (that live-wiring path is covered
    separately, in GraphModelTests.cpp's own MIDI-edge test).
*/
class PianoRollProcessorTests final : public juce::UnitTest
{
public:
    PianoRollProcessorTests() : juce::UnitTest ("PianoRollProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a note emits a sample-accurate note-on and note-off, one loop, no wrap");
        runSingleNoteTest();

        beginTest ("a block spanning the loop point splits into two windows and both fire correctly");
        runLoopWrapTest();

        beginTest ("changing the pattern mid-sustain sends a note-off for the note that was left sounding");
        runPatternChangeStuckNoteTest();

        beginTest ("a wrapping last note doesn't kill the first note of the same pitch as it wraps");
        runWrapSamePitchAsFirstNoteTest();

        beginTest ("a wrapping note that genuinely outlives the loop point doesn't kill the note that retriggers it");
        runWrapOverlapSamePitchTest();

        beginTest ("stopping the transport releases a sounding note once and then stays silent, not retriggering it");
        runStopReleasesAndStaysSilentTest();

        beginTest ("a note spanning the entire pattern retriggers cleanly at the loop point instead of sustaining through it");
        runFullPatternLengthNoteRetriggerTest();

        beginTest ("arrangement mode plays each note once at its song beat, past the pattern length too");
        runArrangementModePlaysOnceTest();

        beginTest ("note ids: missing and duplicate ids get fresh ones above the max, in order");
        runAssignMissingNoteIdsTest();

        beginTest ("note ids survive a save and load; an old file without ids gets them on load");
        runNoteIdPersistenceTest();

        beginTest ("audition notes play at sample 0 with the transport stopped, and release clears them");
        runPreviewTest();

        beginTest ("MIDI In passes through unarmed and is captured into notes while armed and playing");
        runInputCaptureTest();

        beginTest ("step input sees note-ons and the held-key count");
        runStepInputTest();

        beginTest ("a CC lane sends its value on change, a pitch-bend lane 14 bits, a mod lane fills its cell");
        runLanesTest();

        beginTest ("a bend lane's bend is centred on Stop and when the lane is removed");
        runBendRecentreTest();

        beginTest ("a note with chance 0 never plays, chance 1 always does");
        runChanceTest();

        beginTest ("lanes survive a save and load, sanitized");
        runLanePersistenceTest();
    }

    void runLanesTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern ({}, 4.0);

        PianoRollLane cc;
        cc.id = 1;
        cc.kind = PianoRollLaneKind::Cc;
        cc.cc = 74;
        cc.points = { { 0.0, 1.0f, 0.0f } };   // flat at 127
        PianoRollLane bend;
        bend.id = 2;
        bend.kind = PianoRollLaneKind::PitchBend;
        bend.points = { { 0.0, 0.5f, 0.0f } };   // centre
        PianoRollLane mod;
        mod.id = 3;
        mod.kind = PianoRollLaneKind::Mod;
        mod.points = { { 0.0, 0.0f, 0.0f }, { 4.0, 1.0f, 0.0f } };   // a ramp over the pattern
        proc.setLanes ({ cc, bend, mod });

        SourceValueBlock cell;
        proc.setLaneOutputCell (3, &cell);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        proc.processBlock (buffer, midi);

        int ccCount = 0, bendCount = 0;
        for (const auto meta : midi)
        {
            const auto msg = meta.getMessage();
            if (msg.isController() && msg.getControllerNumber() == 74 && msg.getControllerValue() == 127)
                ++ccCount;
            if (msg.isPitchWheel() && std::abs (msg.getPitchWheelValue() - 8192) <= 1)
                ++bendCount;
        }
        expectEquals (ccCount, 1, "a flat CC lane sends once");
        expectEquals (bendCount, 1, "a flat bend lane sends once");
        expectEquals (cell.numSamples, blockSize);
        // Block 0 covers beats [0, 0.25): the ramp is at 0 .. 1/16.
        expectWithinAbsoluteError (cell.samples[0], 0.0f, 1e-4f);
        expectWithinAbsoluteError (cell.samples[(size_t) blockSize - 1], (float) ((blockSize - 1) / 800.0 / 4.0), 1e-3f);

        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);
        int ccAgain = 0;
        for (const auto meta : midi)
            if (meta.getMessage().isController())
                ++ccAgain;
        expectEquals (ccAgain, 0, "an unchanged CC is not resent");
    }

    // Counts this buffer's pitch-bend messages; `last` gets the final value.
    static int countBends (const juce::MidiBuffer& midi, int& last)
    {
        int n = 0;
        for (const auto meta : midi)
        {
            const auto msg = meta.getMessage();
            if (msg.isPitchWheel())
            {
                ++n;
                last = msg.getPitchWheelValue();
            }
        }
        return n;
    }

    void runBendRecentreTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern ({}, 4.0);

        PianoRollLane bend;
        bend.id = 1;
        bend.kind = PianoRollLaneKind::PitchBend;
        bend.points = { { 0.0, 1.0f, 0.0f } };   // fully up
        proc.setLanes ({ bend });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        int last = -1;

        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 1);
        expectEquals (last, 16383, "the lane bends fully up");

        // Stop: centred once, then nothing.
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 1, "Stop sends one bend");
        expectEquals (last, 8192, "and it is centred");

        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 0, "a second stopped block sends nothing");

        // Play again: the lane bends up again. Then the lane is removed while
        // playing: centred, since nothing will ever move it back.
        transport.play();
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 1);
        expectEquals (last, 16383, "Play resends the lane's bend");

        proc.setLanes ({});
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 1, "removing the bend lane sends one bend");
        expectEquals (last, 8192, "and it is centred");

        // A lane that ends on centre leaves nothing to undo on Stop.
        bend.points = { { 0.0, 0.5f, 0.0f } };
        proc.setLanes ({ bend });
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);
        expectEquals (countBends (midi, last), 0, "a centred lane sends nothing on Stop");
    }

    void runChanceTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        MidiNoteDescriptor never { 60, 0.0, 0.1, 1.0f };
        never.chance = 0.0f;
        MidiNoteDescriptor always { 62, 0.0, 0.1, 1.0f };
        proc.setPattern ({ never, always }, 0.25);   // one pattern pass per block

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        int never60 = 0, always62 = 0;
        for (int pass = 0; pass < 16; ++pass)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            for (const auto& e : collect (midi))
                if (e.isNoteOn)
                    (e.pitch == 60 ? never60 : always62) += 1;
            transport.advance (blockSize);
        }
        expectEquals (never60, 0);
        expect (always62 >= 15, "a chance 1 note plays every pass");
    }

    void runLanePersistenceTest()
    {
        const auto& traits = nodeKindTraits (NodeKind::PianoRoll);
        NodeDescriptor saved;
        saved.kind = NodeKind::PianoRoll;
        PianoRollLane lane;
        lane.id = 2;
        lane.kind = PianoRollLaneKind::Mod;
        lane.points = { { 2.0, 0.25f, 0.5f }, { 1.0, 2.0f, 0.0f } };   // unsorted, one value out of range
        saved.pianoRollLanes = sanitizePianoRollLanes ({ lane });
        juce::ValueTree vt { "Node" };
        traits.saveState (saved, vt);

        NodeDescriptor loaded;
        loaded.kind = NodeKind::PianoRoll;
        traits.loadState (loaded, vt);
        expectEquals ((int) loaded.pianoRollLanes.size(), 1);
        if (loaded.pianoRollLanes.size() == 1)
        {
            const auto& l = loaded.pianoRollLanes[0];
            expect (l.kind == PianoRollLaneKind::Mod && l.id == 2);
            expectEquals ((int) l.points.size(), 2);
            expectWithinAbsoluteError (l.points[0].beat, 1.0, 1e-9);
            expectWithinAbsoluteError (l.points[0].value, 1.0f, 1e-6f);
            expectWithinAbsoluteError (l.points[1].tension, 0.5f, 1e-6f);
        }
    }

    void runPreviewTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        transport.stop();

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.queuePreview (64, 0.8f, true);
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1);
        expect (! events.empty() && events[0].isNoteOn && events[0].pitch == 64 && events[0].samplePosition == 0);

        midi.clear();
        proc.releasePreviews();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 1);
        expect (! events.empty() && ! events[0].isNoteOn && events[0].pitch == 64);

        midi.clear();
        proc.processBlock (buffer, midi);
        expect (midi.isEmpty(), "nothing left sounding after a release");
    }

    void runInputCaptureTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern ({}, 4.0);
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Unarmed: straight through, nothing captured.
        midi.addEvent (juce::MidiMessage::noteOn (1, 70, 0.5f), 10);
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expect (events.size() == 1 && events[0].isNoteOn && events[0].pitch == 70 && events[0].samplePosition == 10,
                "an unarmed roll passes its input through");
        expect (proc.takeCapturedNotes (1.0, true).empty(), "nothing captured unarmed");
        transport.advance (blockSize);

        // Armed: still passes through, and the note is captured. Block 1
        // starts at beat 0.25; sample 100 is beat 0.375. The off at block
        // 2's sample 0 is beat 0.5.
        proc.setParamValue (PianoRollProcessor::armParamId, 1.0f);
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 62, 0.75f), 100);
        proc.processBlock (buffer, midi);
        expectEquals ((int) collect (midi).size(), 1);
        transport.advance (blockSize);

        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 62), 0);
        proc.processBlock (buffer, midi);

        const auto notes = proc.takeCapturedNotes (0.75, true);
        expectEquals ((int) notes.size(), 1);
        if (notes.size() == 1)
        {
            expectEquals (notes[0].pitch, 62);
            expectWithinAbsoluteError (notes[0].startBeat, 0.375, 1e-9);
            expectWithinAbsoluteError (notes[0].lengthBeats, 0.125, 1e-9);
            expectWithinAbsoluteError (notes[0].velocity, 0.75f, 0.01f);
        }

        // After a take is read, the next block rewinds the capture.
        transport.advance (blockSize);
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (proc.takeCapturedNotes (1.0, true).empty(), "a read take is not read twice");
    }

    void runStepInputTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        transport.stop();

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, 1.0f), 0);
        midi.addEvent (juce::MidiMessage::noteOn (1, 64, 1.0f), 5);
        proc.processBlock (buffer, midi);
        auto input = proc.takeInputNotes();
        expectEquals ((int) input.size(), 2);
        expectEquals (proc.heldInputNotes(), 2);

        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
        midi.addEvent (juce::MidiMessage::noteOff (1, 64), 0);
        proc.processBlock (buffer, midi);
        expect (proc.takeInputNotes().empty());
        expectEquals (proc.heldInputNotes(), 0);
    }

private:
    static MidiNoteDescriptor noteWithId (int pitch, double start, int id)
    {
        MidiNoteDescriptor n;
        n.pitch = pitch;
        n.startBeat = start;
        n.id = id;
        return n;
    }

    void runAssignMissingNoteIdsTest()
    {
        std::vector<MidiNoteDescriptor> notes { noteWithId (60, 0.0, 0), noteWithId (62, 1.0, 7),
                                                noteWithId (64, 2.0, 7), noteWithId (65, 3.0, 0) };
        assignMissingNoteIds (notes);
        expectEquals (notes[0].id, 8);
        expectEquals (notes[1].id, 7);
        expectEquals (notes[2].id, 9);
        expectEquals (notes[3].id, 10);

        auto again = notes;
        assignMissingNoteIds (again);
        expect (again == notes, "a list with unique ids must stay untouched");
    }

    void runNoteIdPersistenceTest()
    {
        const auto& traits = nodeKindTraits (NodeKind::PianoRoll);

        NodeDescriptor saved;
        saved.kind = NodeKind::PianoRoll;
        saved.midiNotes = { noteWithId (60, 0.0, 3), noteWithId (67, 1.0, 11) };
        juce::ValueTree vt { "Node" };
        traits.saveState (saved, vt);

        NodeDescriptor loaded;
        loaded.kind = NodeKind::PianoRoll;
        traits.loadState (loaded, vt);
        expectEquals ((int) loaded.midiNotes.size(), 2);
        expectEquals (loaded.midiNotes[0].id, 3);
        expectEquals (loaded.midiNotes[1].id, 11);

        // An older file: no noteId properties at all.
        for (auto child : vt)
            child.removeProperty (VT::noteId, nullptr);
        NodeDescriptor old;
        old.kind = NodeKind::PianoRoll;
        traits.loadState (old, vt);
        expectEquals (old.midiNotes[0].id, 1);
        expectEquals (old.midiNotes[1].id, 2);
    }

    static constexpr double sampleRate = 800.0;   // chosen so beats land on whole samples - see file comment
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;           // samplesPerBeat = 800 at this rate/tempo

    void runSingleNoteTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // samplesPerBeat = 800, blockBeats = 200/800 = 0.25. A quarter-beat
        // note starting at beat 0 lasts exactly one block (400 samples) -
        // note-on in block 0, nothing in block 1, note-off at the very
        // start of block 2, nothing in block 3. patternLengthBeats (4) is
        // large enough that none of this wraps.
        proc.setPattern ({ { 60, 0.0, 0.5, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 0 should contain exactly the note-on");
        if (! events.empty())
        {
            expect (events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        expect (midi.isEmpty(), "block 1 is entirely inside the sustained note - no new events");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 2 should contain exactly the note-off");
        if (! events.empty())
        {
            expect (! events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        expect (midi.isEmpty(), "block 3 is after the note ended - no events");
    }

    void runLoopWrapTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // patternLengthBeats = 0.4, blockBeats = 0.25: block 0 covers
        // [0, 0.25), block 1 covers [0.25, 0.5) - which is past the loop
        // point, so it splits into [0.25, 0.4) (the tail of this pass) and
        // [0, 0.1) (the head of the next pass). Note A sits near the tail,
        // note B near the head, so block 1 should show all four of their
        // events; block 0 should show only note B's (its first pass).
        proc.setPattern ({ { 61, 0.35, 0.03, 1.0f },    // note A: end 0.38, in the tail window
                           { 62, 0.05, 0.03, 1.0f} },   // note B: end 0.08, in the head window (and block 0's first pass)
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        expectEquals ((int) events.size(), 2, "block 0 (first pass through [0, 0.25)) should only see note B");
        if (events.size() == 2)
        {
            expect (events[0].isNoteOn && events[0].pitch == 62);
            expectEquals (events[0].samplePosition, 40);    // 0.05 beats * 800
            expect (! events[1].isNoteOn && events[1].pitch == 62);
            expectEquals (events[1].samplePosition, 64);    // 0.08 beats * 800
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);
        events = collect (midi);
        expectEquals ((int) events.size(), 4, "block 1 spans the loop point - both notes' on/off should appear");
        if (events.size() == 4)
        {
            // Sorted by sample offset - note A's pair (tail window, offset
            // base 0) comes first, then note B's pair (head window, offset
            // base 120 = (0.4 - 0.25) beats * 800).
            expect (events[0].isNoteOn && events[0].pitch == 61);
            expectEquals (events[0].samplePosition, 80);    // (0.35 - 0.25) * 800
            expect (! events[1].isNoteOn && events[1].pitch == 61);
            expectEquals (events[1].samplePosition, 104);   // (0.38 - 0.25) * 800
            expect (events[2].isNoteOn && events[2].pitch == 62);
            expectEquals (events[2].samplePosition, 160);   // 120 + 0.05 * 800
            expect (! events[3].isNoteOn && events[3].pitch == 62);
            expectEquals (events[3].samplePosition, 184);   // 120 + 0.08 * 800
        }
    }

    void runPatternChangeStuckNoteTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // A long note (2 beats, patternLength 4) that's still sounding when
        // the pattern is replaced out from under it.
        proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on for 60
        expect (collect (midi).size() == 1);
        transport.advance (blockSize);

        // Replace the pattern entirely - the new one has no note 60 at all,
        // so there's nothing left that would naturally emit its note-off.
        proc.setPattern ({ { 72, 0.0, 0.1, 1.0f } }, 4.0);

        midi.clear();
        proc.processBlock (buffer, midi);
        auto events = collect (midi);

        const bool sawStuckNoteOff = std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e)
        {
            return ! e.isNoteOn && e.pitch == 60;
        });
        expect (sawStuckNoteOff, "swapping the pattern while note 60 was still sounding must send its note-off");
    }
    void runWrapSamePitchAsFirstNoteTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Regression test: the pattern's first note and its last note share
        // a pitch, and the last note is still sounding right as playback
        // wraps back to the first note's own start. patternLengthBeats =
        // 0.4, blockBeats = 0.25: block 1 spans the loop point, tail window
        // [0.25, 0.4) then head window [0, 0.1).
        proc.setPattern ({ { 60, 0.0, 0.05, 1.0f },    // first note: end 0.05, non-wrapping
                           { 60, 0.3, 0.1, 1.0f } },    // last note: end 0.4 -> wraps to phase 0.0
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) - first note's own on/off, unrelated to the wrap
        auto events = collect (midi);
        expectEquals ((int) events.size(), 2, "block 0 should show only the first note's own on/off");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: spans the loop point
        events = collect (midi);
        expectEquals ((int) events.size(), 4,
                       "the last note's on, an explicit steal-off closing it, the first note's retriggering on, "
                       "and the first note's own off - never a bare second note-on with no note-off in between, "
                       "which is what used to leave a voice stuck/gliding downstream on a mono-legato synth");
        if (events.size() == 4)
        {
            expect (events[0].isNoteOn && events[0].pitch == 60, "the last note's on must fire");
            expectEquals (events[0].samplePosition, 40);        // (0.3 - 0.25) * 800
            expect (! events[1].isNoteOn && events[1].pitch == 60,
                    "the last note must get an explicit steal-off before the first note retriggers it");
            expectEquals (events[1].samplePosition, 120);       // 120 + 0.0 * 800
            expect (events[2].isNoteOn && events[2].pitch == 60, "the first note's retriggering on must follow");
            expectEquals (events[2].samplePosition, 120);       // 120 + 0.0 * 800
            expect (! events[3].isNoteOn && events[3].pitch == 60, "the first note's own note-off must still fire");
            expectEquals (events[3].samplePosition, 160);       // 120 + 0.05 * 800
        }
    }

    void runWrapOverlapSamePitchTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Regression test for a variant runWrapSamePitchAsFirstNoteTest
        // didn't cover: the wrapping note (index 0 here, unlike that test)
        // ends *strictly after* the loop point (phase 0.05, not exactly
        // 0.0), so it's still genuinely sounding when the first note (index
        // 1) retriggers the same pitch. patternLengthBeats = 0.4, blockBeats
        // = 0.25, block 1 spans the loop point: tail window [0.25, 0.4),
        // head window [0, 0.1).
        proc.setPattern ({ { 60, 0.3, 0.15, 1.0f },    // wraps: end 0.45 -> phase 0.05, index 0
                           { 60, 0.0, 0.05, 1.0f } },   // first note: end 0.05, index 1
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) - only the first note's own on/off
        auto events = collect (midi);
        expectEquals ((int) events.size(), 2, "block 0 should show only the first note's own on/off");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: spans the loop point
        events = collect (midi);
        expectEquals ((int) events.size(), 4,
                       "the wrapping note's on, its own off (fired in this same window before the retrigger, "
                       "since its wrapped end lands here too), the first note's retriggering on, and the first "
                       "note's own off - never a bare second note-on with no note-off in between");
        if (events.size() == 4)
        {
            expect (events[0].isNoteOn && events[0].pitch == 60, "the wrapping note's on must fire");
            expectEquals (events[0].samplePosition, 40);         // (0.3 - 0.25) * 800
            expect (! events[1].isNoteOn && events[1].pitch == 60, "the wrapping note's own off must fire next");
            expectEquals (events[1].samplePosition, 120);        // 120 + 0.05 * 800... wrapped end lands at 0.05 phase
            expect (events[2].isNoteOn && events[2].pitch == 60, "the first note's retriggering on must follow");
            expectEquals (events[2].samplePosition, 120);        // 120 + 0.0 * 800
            expect (! events[3].isNoteOn && events[3].pitch == 60, "the first note's own note-off must still fire");
            expectEquals (events[3].samplePosition, 160);        // 120 + 0.05 * 800
        }
    }

    void runStopReleasesAndStaysSilentTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // A long-sustained note (3 of the pattern's 4 beats) so it's still
        // sounding when playback stops mid-note.
        proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on, still playing
        auto startEvents = collect (midi);
        expect (! startEvents.empty() && startEvents[0].isNoteOn, "block 0 should start the note");
        transport.advance (blockSize);

        transport.stop();

        // A frozen ppq position (stop() resets it to 0, and advance() no
        // longer moves it) must not make processBlock re-evaluate the same
        // window and re-fire note-ons every block - the whole reason
        // processBlock gates on getIsPlaying() rather than only reacting to
        // position no longer changing.
        midi.clear();
        proc.processBlock (buffer, midi);   // first stopped block: release, once
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "the sounding note must be released exactly once when playback stops");
        if (! events.empty())
            expect (! events[0].isNoteOn && events[0].pitch == 60);

        midi.clear();
        proc.processBlock (buffer, midi);   // second stopped block: must stay silent
        expect (collect (midi).empty(), "a stopped transport must not re-fire the note-off, let alone a note-on");

        transport.advance (blockSize);   // no-op while stopped - see TransportState::advance
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (collect (midi).empty(), "still silent after an advance() call that stop() made a no-op");
    }

    // Regression test for the reported bug: a note starting at beat 0 whose
    // lengthBeats equals the pattern's own lengthBeats spans the whole
    // pattern. Its wrapped end (see processBlock()'s "wraps onto its own
    // start" DESIGN NOTE) lands at exactly the same phase as its own start,
    // so the note-on and note-off checks both match in the very same
    // window/note iteration - naively that either drops the retrigger
    // entirely or emits it as a degenerate same-sample on-then-off pair a
    // downstream synth reads as an aborted attack, not a clean retrigger.
    // Manual listening reported this as "it just keeps playing like it
    // never stopped" rather than a glitch, which a same-sample on-then-off
    // is also consistent with once a synth's envelope release tail is
    // involved - either way, this test pins the actual wire contract:
    // sample-accurate off *before* on at the loop point, not merged, not
    // dropped, not reordered.
    //
    // patternLengthBeats = 0.4, blockBeats = 0.25 (same constants as
    // runLoopWrapTest above): block 0 is a plain, un-split [0, 0.25) pass -
    // just the note's own first note-on, nothing else (no note-off should
    // ever fire for a note that hasn't sounded before). Block 1 spans the
    // loop point (tail window [0.25, 0.4), head window [0, 0.1)) - the
    // note-off/note-on retrigger pair should land together at the head
    // window's first sample, 120 (= (0.4 - 0.25) beats * 800). Block 2 is
    // mid-pattern ([0.1, 0.35)) and must stay completely silent - the note
    // is still sustaining. Block 3 spans the loop point again (tail
    // [0.35, 0.4), head [0, 0.2)) to prove the retrigger recurs on every
    // pass, not just the first one, at offset 40 (= (0.4 - 0.35) * 800).
    void runFullPatternLengthNoteRetriggerTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        proc.setPattern ({ { 60, 0.0, 0.4, 1.0f } }, 0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) - the note's first-ever note-on
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 0 should contain only the note's first note-on, no spurious note-off");
        if (! events.empty())
        {
            expect (events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: spans the loop point - the retrigger
        events = collect (midi);
        expectEquals ((int) events.size(), 2,
                       "the loop point must produce exactly a note-off and a fresh note-on - not dropped, "
                       "not collapsed away");
        if (events.size() == 2)
        {
            expect (! events[0].isNoteOn && events[0].pitch == 60,
                    "the note-off must come first - a receiver must see the old instance end before the new one starts");
            expectEquals (events[0].samplePosition, 120);
            expect (events[1].isNoteOn && events[1].pitch == 60,
                    "the retriggering note-on must follow, not be silently dropped or fused into the note-off");
            expectEquals (events[1].samplePosition, 120);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 2: [0.1, 0.35) - mid-pattern, still sustaining
        expect (collect (midi).empty(), "the note is sustaining through the middle of the pattern - no events");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 3: spans the loop point again - the retrigger recurs
        events = collect (midi);
        expectEquals ((int) events.size(), 2,
                       "the retrigger must recur on every loop pass, not just the first one");
        if (events.size() == 2)
        {
            expect (! events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 40);
            expect (events[1].isNoteOn && events[1].pitch == 60);
            expectEquals (events[1].samplePosition, 40);
        }
    }

    // Runs `blocks` blocks and returns every event with its absolute sample.
    std::vector<RecordedEvent> runBlocks (PianoRollProcessor& proc, TransportState& transport, int blocks)
    {
        std::vector<RecordedEvent> all;
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int block = 0; block < blocks; ++block)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            for (auto e : collect (midi))
            {
                e.samplePosition += block * blockSize;
                all.push_back (e);
            }
            transport.advance (blockSize);
        }
        return all;
    }

    void runArrangementModePlaysOnceTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setArrangementMode (true);
        expect (proc.isArrangementMode());

        // A 1-beat pattern with a note at beat 0.5 and one at beat 2.5,
        // past the pattern's own end. Looping, beat 0.5 would come round
        // every beat; in arrangement mode it plays once and so does 2.5.
        proc.setPattern ({ { 60, 0.5, 0.25, 1.0f }, { 64, 2.5, 0.5, 1.0f } }, 1.0);

        const auto events = runBlocks (proc, transport, 16);   // 4 beats
        expectEquals ((int) events.size(), 4, "one on and one off per note, nothing repeated");
        if (events.size() == 4)
        {
            expect (events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 400);
            expect (! events[1].isNoteOn && events[1].pitch == 60);
            expectEquals (events[1].samplePosition, 600);
            expect (events[2].isNoteOn && events[2].pitch == 64);
            expectEquals (events[2].samplePosition, 2000);
            expect (! events[3].isNoteOn && events[3].pitch == 64);
            expectEquals (events[3].samplePosition, 2400);
        }
    }

};

static PianoRollProcessorTests pianoRollProcessorTests;

} // namespace loom
