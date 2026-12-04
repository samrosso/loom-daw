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

/** PianoRollProcessor timing, wraps and stuck notes. */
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
        // Block 0: ramp 0 .. 1/16.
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

    // Counts pitch bends; `last` gets the final value.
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

        // Removing a bent lane while playing recentres.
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

        // A lane that ends on centre needs no Stop undo.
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
        proc.setPattern ({ never, always }, 0.25);   // one pass per block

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

        // Armed: passes through and captures.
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

        // The next block rewinds the capture.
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

        // Older files have no noteId.
        for (auto child : vt)
            child.removeProperty (VT::noteId, nullptr);
        NodeDescriptor old;
        old.kind = NodeKind::PianoRoll;
        traits.loadState (old, vt);
        expectEquals (old.midiNotes[0].id, 1);
        expectEquals (old.midiNotes[1].id, 2);
    }

    static constexpr double sampleRate = 800.0;   // beats land on samples
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;           // 800 samples per beat

    void runSingleNoteTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        PianoRollProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // On in block 0, off at block 2's start.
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

        // Block 1 splits at the loop point 0.4.
        // A sits in the tail, B in the head.
        proc.setPattern ({ { 61, 0.35, 0.03, 1.0f },    // note A: ends in tail
                           { 62, 0.05, 0.03, 1.0f} },   // note B: ends in head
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
            // Tail window first, head base 120.
            expect (events[0].isNoteOn && events[0].pitch == 61);
            expectEquals (events[0].samplePosition, 80);    // `(0.35 - 0.25) * 800`
            expect (! events[1].isNoteOn && events[1].pitch == 61);
            expectEquals (events[1].samplePosition, 104);   // `(0.38 - 0.25) * 800`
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

        // Still sounding when the pattern is replaced.
        proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on for 60
        expect (collect (midi).size() == 1);
        transport.advance (blockSize);

        // The new pattern lacks note 60.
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

        // Regression: the last note overlaps
        // the first at the wrap.
        proc.setPattern ({ { 60, 0.0, 0.05, 1.0f },    // first note: end 0.05, non-wrapping
                           { 60, 0.3, 0.1, 1.0f } },    // last note: end 0.4 -> wraps to phase 0.0
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: first note only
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
            expectEquals (events[0].samplePosition, 40);        // `(0.3 - 0.25) * 800`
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

        // Regression: the wrapping note ends past
        // the loop point. It overlaps the retrigger.
        proc.setPattern ({ { 60, 0.3, 0.15, 1.0f },    // wraps: end 0.45 -> phase 0.05, index 0
                           { 60, 0.0, 0.05, 1.0f } },   // first note: end 0.05, index 1
                          0.4);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: first note only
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
            expectEquals (events[0].samplePosition, 40);         // `(0.3 - 0.25) * 800`
            expect (! events[1].isNoteOn && events[1].pitch == 60, "the wrapping note's own off must fire next");
            expectEquals (events[1].samplePosition, 120);        // wrapped end at 0.05 phase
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

        // Still sounding when playback stops.
        proc.setPattern ({ { 60, 0.0, 3.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: note-on, still playing
        auto startEvents = collect (midi);
        expect (! startEvents.empty() && startEvents[0].isNoteOn, "block 0 should start the note");
        transport.advance (blockSize);

        transport.stop();

        // A frozen ppq must not re-fire notes.
        midi.clear();
        proc.processBlock (buffer, midi);   // first stopped block: release, once
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "the sounding note must be released exactly once when playback stops");
        if (! events.empty())
            expect (! events[0].isNoteOn && events[0].pitch == 60);

        midi.clear();
        proc.processBlock (buffer, midi);   // second stopped block: must stay silent
        expect (collect (midi).empty(), "a stopped transport must not re-fire the note-off, let alone a note-on");

        transport.advance (blockSize);   // no-op while stopped
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (collect (midi).empty(), "still silent after an advance() call that stop() made a no-op");
    }

    // Regression: a pattern-length note must retrigger.
    // as off then on, at every wrap.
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

        proc.processBlock (buffer, midi);   // block 0: first note-on.
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "block 0 should contain only the note's first note-on, no spurious note-off");
        if (! events.empty())
        {
            expect (events[0].isNoteOn && events[0].pitch == 60);
            expectEquals (events[0].samplePosition, 0);
        }
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 1: wrap retrigger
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
        proc.processBlock (buffer, midi);   // block 2: sustaining.
        expect (collect (midi).empty(), "the note is sustaining through the middle of the pattern - no events");
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // block 3: retrigger recurs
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

    // Returns events with absolute samples.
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

        // Arrangement mode plays 0.5 and 2.5 once each.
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
