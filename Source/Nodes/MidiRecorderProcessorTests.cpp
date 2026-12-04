#include "MidiRecorderProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

namespace
{
    // Same tuning PianoRollProcessorTests.cpp uses and for the same reason:
    // samplesPerBeat = (60/bpm)*sampleRate = 800 exactly, so every beat
    // position this file asserts against lands on a whole sample - no
    // floating-point slack to account for in the expected values below.
    constexpr double sampleRate = 800.0;
    constexpr int blockSize = 200;   // a quarter beat per block
    constexpr double bpm = 60.0;

    struct RawEvent
    {
        int samplePosition;
        std::vector<juce::uint8> bytes;

        bool operator== (const RawEvent& other) const
        {
            return samplePosition == other.samplePosition && bytes == other.bytes;
        }
    };

    // Same collection idiom PianoRollProcessorTests.cpp's own collect()
    // uses, generalized to raw message bytes rather than just note-on/off,
    // since this file needs to catch ANY mutation (a stray CC/pitch-bend
    // drop, a reordered event), not just note events.
    std::vector<RawEvent> collectRaw (const juce::MidiBuffer& buffer)
    {
        std::vector<RawEvent> events;
        for (const auto metadata : buffer)
        {
            const auto msg = metadata.getMessage();
            events.push_back ({ metadata.samplePosition,
                                 std::vector<juce::uint8> (msg.getRawData(), msg.getRawData() + msg.getRawDataSize()) });
        }
        return events;
    }

    bool eventsEqual (const juce::MidiBuffer& a, const juce::MidiBuffer& b)
    {
        return collectRaw (a) == collectRaw (b);
    }
}

/**
    §2.3: an offline, deterministic harness for MidiRecorderProcessor's own
    novel logic - sample-accurate capture timing derived from a playhead's
    ppq position (mirroring PianoRollProcessorTests.cpp's own precedent), the
    structurally-guaranteed passthrough, and the note-on/note-off pairing
    finalizeActiveTake() does entirely on the message thread. Drives
    TransportState directly (setPlayHead()/advance()) rather than going
    through GraphModel/AudioProcessorGraph, same precedent
    PianoRollProcessorTests.cpp/RecorderProcessorTests.cpp already set - the
    behaviour under test only depends on AudioProcessor::getPlayHead().
*/
class MidiRecorderProcessorTests final : public juce::UnitTest
{
public:
    MidiRecorderProcessorTests() : juce::UnitTest ("MidiRecorderProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("a note-on/note-off captured while armed and playing produces a matching MidiNoteDescriptor");
        runCapturesKnownNoteTest();

        beginTest ("MIDI Out is always the unmodified passthrough, armed or not, playing or not");
        runPassthroughNeverMutatesTest();

        beginTest ("a note-on with no matching note-off is force-closed at the end of the take");
        runUnclosedNoteForceClosedTest();

        beginTest ("a same-pitch retrigger with no note-off in between closes the earlier instance at the new note-on");
        runSamePitchRetriggerTest();

        beginTest ("take history accumulates across multiple record cycles with no state leaking between them");
        runMultipleTakesTest();
    }

private:
    void runCapturesKnownNoteTest()
    {
        MidiRecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
        expect (proc.isArmed(), "arming should be reflected immediately");
        expect (proc.armAndPrepare(), "armAndPrepare should succeed - see ProjectController::prepareArmedMidiRecorderTakes' own call site");

        // Note-on at sample 40 (0.05 beat), note-off at sample 150 (0.1875
        // beat) - both well inside this first (and only) block, so both
        // land at absolute beat 0.05/0.1875 (captureStartBeatPosition is 0,
        // the transport's own starting ppq).
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 40);
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 150);
        proc.processBlock (buffer, midi);
        expect (proc.isRecording(), "should be actively capturing on the block where armed+playing first becomes true");
        expectEquals (proc.getCapturedEventCount(), 2);

        transport.advance (blockSize);
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);   // lets the falling edge fire
        expect (! proc.isRecording(), "should stop capturing the block transport stops");

        const auto result = proc.finalizeActiveTake();
        expect (result.committed, "a take with one real note should commit");
        expectEquals ((int) result.notes.size(), 1);
        if (result.notes.size() == 1)
        {
            const auto& note = result.notes[0];
            expectEquals (note.pitch, 60);
            expectWithinAbsoluteError (note.startBeat, 40.0 / 800.0, 1.0e-9);
            expectWithinAbsoluteError (note.lengthBeats, (150.0 - 40.0) / 800.0, 1.0e-9);
            expectWithinAbsoluteError ((double) note.velocity, 100.0 / 127.0, 1.0e-6);
        }

        expectEquals ((int) proc.getTakeHistory().size(), 1);
    }

    void runPassthroughNeverMutatesTest()
    {
        auto buildReferenceMidi = []
        {
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 5);
            midi.addEvent (juce::MidiMessage::controllerEvent (1, 7, 90), 20);
            midi.addEvent (juce::MidiMessage::pitchWheel (1, 8192), 35);
            midi.addEvent (juce::MidiMessage::noteOff (1, 60), 90);
            return midi;
        };

        MidiRecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Disarmed - the trivial passthrough case (armed=false alone
        // prevents capture regardless of transport state).
        {
            const auto reference = buildReferenceMidi();
            auto midi = buildReferenceMidi();
            juce::AudioBuffer<float> buffer (0, blockSize);
            proc.processBlock (buffer, midi);
            expect (eventsEqual (midi, reference), "disarmed: the forwarded buffer must be byte-for-byte unchanged");
        }

        // Armed and playing - the case that actually captures, which is
        // exactly the case most likely to accidentally mutate the buffer
        // (e.g. an errant midi.clear()/swapWith()/addEvent()).
        {
            proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
            transport.play();
            const auto reference = buildReferenceMidi();
            auto midi = buildReferenceMidi();
            juce::AudioBuffer<float> buffer (0, blockSize);
            proc.processBlock (buffer, midi);
            expect (eventsEqual (midi, reference), "armed+playing: the forwarded buffer must be byte-for-byte unchanged");
            expect (proc.getCapturedEventCount() > 0, "sanity check: this block should actually have captured something");
        }
    }

    void runUnclosedNoteForceClosedTest()
    {
        MidiRecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
        proc.armAndPrepare();

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        proc.processBlock (buffer, midi);   // note-on at absolute beat 0
        transport.advance (blockSize);

        midi.clear();
        proc.processBlock (buffer, midi);   // a block with nothing else happening
        transport.advance (blockSize);       // now at absolute beat 0.5

        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);   // falling edge - captureEndBeatPosition = 0.5

        const auto result = proc.finalizeActiveTake();
        expect (result.committed);
        expectEquals ((int) result.notes.size(), 1, "the never-closed note should still be returned, force-closed");
        if (result.notes.size() == 1)
        {
            expectEquals (result.notes[0].pitch, 60);
            expectWithinAbsoluteError (result.notes[0].startBeat, 0.0, 1.0e-9);
            expectWithinAbsoluteError (result.notes[0].lengthBeats, 0.5, 1.0e-9);
        }
    }

    void runSamePitchRetriggerTest()
    {
        MidiRecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
        proc.armAndPrepare();

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        // First note-on at absolute beat 0.
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);   // now at beat 0.25

        // Retrigger the SAME pitch with no note-off in between, at absolute beat 0.25.
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 64), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);   // now at beat 0.5

        // A real note-off for the second instance.
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);   // now at beat 0.75

        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);

        const auto result = proc.finalizeActiveTake();
        expectEquals ((int) result.notes.size(), 2, "the retriggered pitch should produce two distinct notes");
        if (result.notes.size() == 2)
        {
            // Order isn't guaranteed API-wise, so match by startBeat.
            const auto& first = result.notes[0].startBeat < result.notes[1].startBeat ? result.notes[0] : result.notes[1];
            const auto& second = result.notes[0].startBeat < result.notes[1].startBeat ? result.notes[1] : result.notes[0];

            expectWithinAbsoluteError (first.startBeat, 0.0, 1.0e-9);
            expectWithinAbsoluteError (first.lengthBeats, 0.25, 1.0e-9,
                                       "the first instance should be closed exactly at the second note-on's start");

            expectWithinAbsoluteError (second.startBeat, 0.25, 1.0e-9);
            expectWithinAbsoluteError (second.lengthBeats, 0.25, 1.0e-9);
        }
    }

    void runMultipleTakesTest()
    {
        MidiRecorderProcessor proc;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Take 1: pitch 60, left ON at the end (force-closed) - deliberately
        // never gets an explicit note-off, so a bug that leaked pairing
        // state into take 2 would show up as a spurious/incorrectly-shaped
        // note there.
        proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
        proc.armAndPrepare();
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);
        const auto take1 = proc.finalizeActiveTake();
        proc.setParamValue (MidiRecorderProcessor::armParamId, 0.0f);

        expectEquals ((int) take1.notes.size(), 1);
        if (take1.notes.size() == 1)
            expectEquals (take1.notes[0].pitch, 60);

        // Take 2: a different pitch, cleanly closed with a real note-off -
        // should NOT see any leftover "still open" state from take 1's
        // pitch 60 (it wouldn't even matter if it did, since it's a
        // different pitch, but the note-count/shape below still catches a
        // pairing-state leak of any kind).
        proc.setParamValue (MidiRecorderProcessor::armParamId, 1.0f);
        proc.armAndPrepare();
        transport.play();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 90), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 64), 0);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        transport.stop();
        midi.clear();
        proc.processBlock (buffer, midi);
        const auto take2 = proc.finalizeActiveTake();
        proc.setParamValue (MidiRecorderProcessor::armParamId, 0.0f);

        expectEquals ((int) take2.notes.size(), 1, "take 2 should see exactly its own one note, nothing leaked from take 1");
        if (take2.notes.size() == 1)
        {
            expectEquals (take2.notes[0].pitch, 64);
            expectWithinAbsoluteError (take2.notes[0].lengthBeats, 0.25, 1.0e-9);
        }

        expectEquals ((int) proc.getTakeHistory().size(), 2, "both takes should accumulate in history");
    }
};

static MidiRecorderProcessorTests midiRecorderProcessorTests;

} // namespace loom
