#include "MidiSwitchProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <memory>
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

    // Feeds a note-on/note-off pair (or either alone) directly into one
    // input slot's exchange, standing in for that input's own
    // MidiSwitchInputProcessor::processBlock - offline/deterministic, same
    // "drive the state/processor directly, no live AudioProcessorGraph"
    // style SequencerProcessorTests.cpp/PianoRollProcessorTests.cpp already
    // use (live-graph wiring is covered separately in
    // GraphModelTests.cpp::runMidiSwitchWiringTest).
    void publishInput (MidiSwitchState& state, PortId inputPort, int numSamples,
                       std::vector<MidiSwitchInputSlot::Event> events)
    {
        MidiSwitchInputSlot slot;
        slot.numSamples = numSamples;
        slot.count = juce::jmin (static_cast<int> (events.size()), MidiSwitchInputSlot::maxEvents);
        for (int i = 0; i < slot.count; ++i)
            slot.events[(size_t) i] = events[(size_t) i];

        state.inputSlots[(size_t) (inputPort - 1)].publish (slot);
    }

    // Trigger mode's own counterpart to publishInput above - feeds events
    // directly into the shared state's dedicated triggerSlot, standing in
    // for the Trigger In port's own hidden MidiSwitchInputProcessor
    // (constructed with triggerCapture=true). MidiSwitchInputExchange::
    // read() keeps returning the last-published slot until a new one
    // arrives, so a block meant to see NO event still needs an explicit
    // empty publish - the real live processor does this automatically
    // every block (even an empty one), but this offline harness only
    // publishes when told to.
    void publishTrigger (MidiSwitchState& state, int numSamples, std::vector<MidiSwitchInputSlot::Event> events)
    {
        MidiSwitchInputSlot slot;
        slot.numSamples = numSamples;
        slot.count = juce::jmin (static_cast<int> (events.size()), MidiSwitchInputSlot::maxEvents);
        for (int i = 0; i < slot.count; ++i)
            slot.events[(size_t) i] = events[(size_t) i];

        state.triggerSlot.publish (slot);
    }
}

/**
    Offline, deterministic tests for MidiSwitchOutputProcessor, mirroring
    SequencerProcessorTests.cpp's own style: drive a TransportState +
    MidiSwitchState directly rather than a live AudioProcessorGraph (that's
    GraphModelTests.cpp::runMidiSwitchWiringTest's job - the one test that
    proves the multi-real-node MIDI disambiguation actually works end to
    end). Covers grid-crossing timing, manual queue landing on the next grid
    point, Rotation step advancing/wrapping/respecting bar length, Random
    weighting, forced note-off on switch, no double note-off, and stopped-
    transport silence.
*/
class MidiSwitchProcessorTests final : public juce::UnitTest
{
public:
    MidiSwitchProcessorTests() : juce::UnitTest ("MidiSwitchProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Manual mode holds the first declared input until a queue lands, then switches exactly on the next grid point");
        runManualQueueLandsOnGridTest();

        beginTest ("Sequence mode advances to the next step at each step boundary and wraps at the end of the list");
        runRotationAdvanceWrapTest();

        beginTest ("Random mode with one input at zero weight and one at full weight always picks the nonzero one");
        runRandomWeightingTest();

        beginTest ("switching inputs forces a note-off for the outgoing input's still-sounding note, at the crossing sample");
        runForcedNoteOffOnSwitchTest();

        beginTest ("a note naturally ending has no double note-off sent when its input later loses activity");
        runNoDoubleNoteOffTest();

        beginTest ("notifyInputDisconnected force-releases the active input's still-sounding note on the next block, but is a no-op for an inactive input");
        runNotifyInputDisconnectedTest();

        beginTest ("a stopped transport releases a sounding note once and stays silent, not scheduling any switch");
        runStopReleasesAndStaysSilentTest();

        beginTest ("Stop rewinds to bar 1, so the song-anchored Sequence is back on its first step when Play resumes");
        runRotationResetsToFirstStepOnStopTest();

        beginTest ("Trigger mode arms one step per Trigger In Note On and commits on the next grid boundary, ignores Note Off, and wraps at the end of the list");
        runTriggerAdvancesOnNoteOnTest();

        beginTest ("Trigger mode still honors a one-off manual queue, landing immediately rather than on any grid boundary");
        runTriggerManualOverrideTest();

        beginTest ("a Stop pick lands on the next grid boundary, releases sounding notes, pauses Sequence through transport Stop/Play, and an input pick restarts it");
        runStopPickPausesUntilInputPickTest();

        beginTest ("Sequence steps have free lengths and switch on their exact sample, not on a Quantize boundary");
        runSequenceFreeLengthsTest();

        beginTest ("Sequence is anchored at bar 1: after a seek it plays the step at the song position");
        runSequenceAnchoredAtBarOneTest();

        beginTest ("a manual pick in Sequence mode goes live and ignores the sequence until Resume lands on Quantize");
        runSequenceLiveModeTest();

        beginTest ("every message kind keeps its channel, and a mid-block switch routes each event by its own sample");
        runFullMessagePassAndMidBlockRoutingTest();

        beginTest ("the live input processor captures CCs, bend and channel, and a Note Off still fits past a CC burst");
        runInputCaptureTest();
    }

private:
    static constexpr double sampleRate = 800.0;
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;   // samplesPerBeat = 800 at this rate/tempo

    // 1 beat grid (gridNumerator/Denominator express the grid directly as a
    // fraction of a beat - see MidiSwitchOutputProcessor::setSwitchState's
    // own comment - so 1/1 here means exactly 1 beat) so a crossing lands
    // every 800 samples / 4 blocks - convenient, easily-reasoned
    // block-boundary math for every test below.
    static void setOneBeatGrid (MidiSwitchOutputProcessor& proc, MidiSwitchMode mode,
                                std::vector<MidiSwitchRotationStep> rotation = {},
                                std::vector<MidiSwitchInputWeight> weights = {},
                                std::vector<PortId> inputPorts = { 1, 2 })
    {
        proc.setSwitchState (mode, 1, 1, rotation, weights, inputPorts);
    }

    void runManualQueueLandsOnGridTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        // Input 1 has a note sounding from before block 0; input 2 is quiet.
        publishInput (*state, 1, blockSize, { { 0, true, 60, 1.0f } });
        publishInput (*state, 2, blockSize, {});

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // block 0: [0, 0.25) beats - well before the 1-beat grid point
        expectEquals (proc.getActiveInput(), (PortId) 1, "input 1 should be active by default (first declared input)");
        auto events = collect (midi);
        expect (! events.empty() && events[0].isNoteOn && events[0].pitch == 60,
               "input 1's already-sounding note should pass through");
        transport.advance (blockSize);

        proc.queueInput (2);   // queue a manual switch to input 2

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // block 1: [0.25, 0.5) - still before the grid point at beat 1.0
        expectEquals (proc.getActiveInput(), (PortId) 1, "queuing mid-cycle must not switch before the next grid point");
        transport.advance (blockSize);

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // block 2: [0.5, 0.75)
        expectEquals (proc.getActiveInput(), (PortId) 1, "still before the grid point");
        transport.advance (blockSize);

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // block 3: [0.75, 1.0) - the grid boundary at beat 1.0 lands at this block's very end
        expectEquals (proc.getActiveInput(), (PortId) 2, "the queued switch should land exactly on the grid boundary");
        events = collect (midi);
        const bool sawForcedNoteOff = std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e)
        {
            return ! e.isNoteOn && e.pitch == 60;
        });
        expect (sawForcedNoteOff, "switching away from input 1 must force a note-off for its still-sounding note");
    }

    static MidiSwitchInputSlot::Event rawEvent (int offset, const juce::MidiMessage& m)
    {
        MidiSwitchInputSlot::Event e;
        e.assign (offset, m.getRawData(), m.getRawDataSize());
        return e;
    }

    static bool has (const juce::MidiBuffer& midi, int at, const juce::MidiMessage& wanted)
    {
        for (const auto meta : midi)
        {
            if (meta.samplePosition != at || meta.numBytes != wanted.getRawDataSize())
                continue;
            if (std::equal (meta.data, meta.data + meta.numBytes, wanted.getRawData()))
                return true;
        }
        return false;
    }

    void runFullMessagePassAndMidBlockRoutingTest()
    {
        // 300-sample blocks against an 800-sample grid: the crossing lands
        // at sample 200 of block 2, inside the block.
        constexpr int block = 300;

        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState>();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, block);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        juce::AudioBuffer<float> buffer (0, block);
        juce::MidiBuffer midi;

        const auto cc = juce::MidiMessage::controllerEvent (3, 1, 50);
        const auto bend = juce::MidiMessage::pitchWheel (3, 12000);
        const auto pedal = juce::MidiMessage::controllerEvent (3, 64, 127);
        const auto on60 = juce::MidiMessage::noteOn (3, 60, (juce::uint8) 100);
        const auto touch = juce::MidiMessage::aftertouchChange (3, 60, 70);
        const auto program = juce::MidiMessage::programChange (3, 9);

        publishInput (*state, 1, block, { rawEvent (5, cc), rawEvent (6, bend), rawEvent (7, pedal),
                                          rawEvent (8, on60), rawEvent (9, touch), rawEvent (10, program) });
        publishInput (*state, 2, block, {});
        proc.processBlock (buffer, midi);
        transport.advance (block);

        expect (has (midi, 5, cc), "a CC passes, on its own channel");
        expect (has (midi, 6, bend), "pitch bend passes");
        expect (has (midi, 7, pedal), "the sustain pedal passes");
        expect (has (midi, 8, on60), "a channel 3 Note On stays on channel 3, velocity intact");
        expect (has (midi, 9, touch), "poly aftertouch passes");
        expect (has (midi, 10, program), "a program change passes");

        proc.queueInput (2);
        midi.clear();
        publishInput (*state, 1, block, {});
        publishInput (*state, 2, block, {});
        proc.processBlock (buffer, midi);
        transport.advance (block);
        expect (midi.isEmpty(), "nothing in between");

        const auto on62 = juce::MidiMessage::noteOn (3, 62, (juce::uint8) 90);
        const auto on63 = juce::MidiMessage::noteOn (3, 63, (juce::uint8) 90);
        const auto early = juce::MidiMessage::noteOn (1, 40, (juce::uint8) 90);
        const auto late = juce::MidiMessage::noteOn (1, 41, (juce::uint8) 90);

        midi.clear();
        publishInput (*state, 1, block, { rawEvent (100, on62), rawEvent (250, on63) });
        publishInput (*state, 2, block, { rawEvent (50, early), rawEvent (250, late) });
        proc.processBlock (buffer, midi);
        transport.advance (block);

        expectEquals (proc.getActiveInput(), (PortId) 2);
        expect (has (midi, 100, on62), "the outgoing input still plays up to the switch sample");
        expect (! has (midi, 250, on63), "and nothing after it");
        expect (! has (midi, 50, early), "the incoming input plays nothing before the switch sample");
        expect (has (midi, 250, late), "and everything after it");
        expect (has (midi, 200, juce::MidiMessage::noteOff (3, 60)), "the switch releases the old held note on its channel");
        expect (has (midi, 200, juce::MidiMessage::noteOff (3, 62)), "including one started in the switch block");
        expect (has (midi, 200, juce::MidiMessage::controllerEvent (3, 64, 0)), "the old input's held pedal is lifted");
        expect (has (midi, 200, juce::MidiMessage::pitchWheel (3, 8192)), "and its bend centred");
    }

    void runInputCaptureTest()
    {
        auto state = std::make_shared<MidiSwitchState>();
        MidiSwitchInputProcessor input (state, 0);
        input.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::controllerEvent (5, 7, 99), 1);
        midi.addEvent (juce::MidiMessage::pitchWheel (5, 100), 2);
        for (int i = 0; i < MidiSwitchInputSlot::maxEvents + 20; ++i)
            midi.addEvent (juce::MidiMessage::controllerEvent (5, 1, i % 128), 3);
        midi.addEvent (juce::MidiMessage::noteOff (5, 60), 4);
        input.processBlock (buffer, midi);

        expect (midi.isEmpty(), "nothing goes out on the ordering connection");

        const auto& slot = state->inputSlots[0].read();
        expect (slot.count > 2 && slot.events[0].isController() && slot.events[0].channelIndex() == 4,
                "a CC is captured with its channel");
        expect (slot.events[1].isPitchWheel(), "pitch bend is captured");
        expect (slot.events[(size_t) (slot.count - 1)].isNoteOff() && slot.events[(size_t) (slot.count - 1)].pitch() == 60,
                "a Note Off after an overflowing CC burst still gets in");
    }

    void runRotationAdvanceWrapTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Two-step rotation, one grid-unit (1 bar's worth of "lengthBars",
        // but the grid itself is set to 1 beat below so "1 bar" here means
        // 1 grid crossing) each - input 1 then input 2, looping.
        setOneBeatGrid (proc, MidiSwitchMode::Sequence,
                        { { 1, 1 }, { 2, 1 } });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Two-step rotation, one grid unit each (grid = 1 beat, so 4 blocks per
        // crossing). Step 0 (input 1) is active from the very first block; each
        // grid crossing then advances to the next step and wraps at the end.
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "on step 0 (input 1) from the very first block");

        std::vector<PortId> activeAfterEachCrossing;
        for (int crossing = 0; crossing < 4; ++crossing)
        {
            for (int b = 0; b < 4; ++b)
            {
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);
            }
            activeAfterEachCrossing.push_back (proc.getActiveInput());
        }

        expect (activeAfterEachCrossing.size() == 4);
        expectEquals (activeAfterEachCrossing[0], (PortId) 2, "crossing 1: step 0's unit elapsed, advances to step 1 (input 2)");
        expectEquals (activeAfterEachCrossing[1], (PortId) 1, "crossing 2: step 1's unit elapsed, wraps back to step 0 (input 1)");
        expectEquals (activeAfterEachCrossing[2], (PortId) 2, "crossing 3: advances to step 1 (input 2) again");
        expectEquals (activeAfterEachCrossing[3], (PortId) 1, "crossing 4: wraps back to step 0 (input 1) again");
    }

    void runRandomWeightingTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);

        // Input 1 at weight 0, input 2 at full weight - deterministic even
        // though the pick itself is randomized, since there's only one
        // nonzero-weight input to ever land on.
        setOneBeatGrid (proc, MidiSwitchMode::Random, {}, { { 1, 0.0f }, { 2, 1.0f } });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        bool sawInput2 = false;
        for (int crossing = 0; crossing < 5; ++crossing)
        {
            for (int b = 0; b < 4; ++b)
            {
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);
            }

            if (proc.getActiveInput() == 2)
                sawInput2 = true;
            expect (proc.getActiveInput() != 1 || crossing == 0,
                   "input 1 (zero weight) should never be picked by a real crossing");
        }

        expect (sawInput2, "with input 2 the only nonzero-weight input, every real crossing should land on it");
    }

    void runForcedNoteOffOnSwitchTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Input 1 sounds a note in block 0 that never gets its own note-off
        // from the source - it's still "sounding" as far as this processor
        // can tell when the switch happens.
        publishInput (*state, 1, blockSize, { { 10, true, 64, 1.0f } });
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);

        proc.queueInput (2);

        for (int b = 0; b < 3; ++b)
        {
            midi.clear();
            publishInput (*state, 1, blockSize, {});
            publishInput (*state, 2, blockSize, {});
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }

        expectEquals (proc.getActiveInput(), (PortId) 2, "the switch should have landed by now");
    }

    void runNoDoubleNoteOffTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Input 1's note both starts AND naturally ends within block 0 -
        // soundingPitchOwner should already read "not sounding" by the time
        // any later switch happens, so no forced note-off should fire for
        // it on top of its own real one.
        publishInput (*state, 1, blockSize, { { 5, true, 67, 1.0f }, { 50, false, 67, 0.0f } });
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        auto events = collect (midi);
        const int noteOffCount = static_cast<int> (std::count_if (events.begin(), events.end(),
            [] (const RecordedEvent& e) { return ! e.isNoteOn && e.pitch == 67; }));
        expectEquals (noteOffCount, 1, "the note's own natural note-off should pass through exactly once");
        transport.advance (blockSize);

        proc.queueInput (2);
        int totalLateNoteOffsForPitch67 = 0;
        for (int b = 0; b < 3; ++b)
        {
            midi.clear();
            publishInput (*state, 1, blockSize, {});
            publishInput (*state, 2, blockSize, {});
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);

            for (const auto& e : collect (midi))
                if (! e.isNoteOn && e.pitch == 67)
                    ++totalLateNoteOffsForPitch67;
        }

        expectEquals (totalLateNoteOffsForPitch67, 0,
                      "a note that already ended naturally must not get a second, forced note-off when its input later loses activity");
    }

    // Reported bug: changing which input is active could leave a note stuck
    // sounding if the user tried to fix it by removing the wire feeding the
    // still-active input - nothing watched for the link itself going away,
    // only for the active PORT changing (which a bare disconnect never
    // does). GraphModel::unwireLiveConnection now calls
    // notifyInputDisconnected() for exactly this case; this test drives that
    // hand-off directly, without a live AudioProcessorGraph.
    void runNotifyInputDisconnectedTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Input 1's note sounds and never gets its own note-off - same
        // "still sounding as far as this processor can tell" setup as
        // runForcedNoteOffOnSwitchTest.
        publishInput (*state, 1, blockSize, { { 10, true, 64, 1.0f } });
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "input 1 active by default");

        // Disconnecting the INACTIVE input (2) must be a no-op.
        proc.notifyInputDisconnected (2);
        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expect (collect (midi).empty(), "disconnecting an inactive input must not force-release anything");

        // Disconnecting the ACTIVE input (1) must force a note-off for its
        // still-sounding pitch on the very next block.
        proc.notifyInputDisconnected (1);
        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        auto events = collect (midi);
        const bool sawForcedNoteOff = std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e)
        {
            return ! e.isNoteOn && e.pitch == 64;
        });
        expect (sawForcedNoteOff, "disconnecting the active input must force-release its still-sounding note");

        // Must not keep re-firing on every subsequent block.
        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expect (collect (midi).empty(), "the forced release must fire exactly once, not every block");
    }

    void runStopReleasesAndStaysSilentTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Manual);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        publishInput (*state, 1, blockSize, { { 0, true, 60, 1.0f } });
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // note-on passes through, still playing
        expect (! collect (midi).empty());
        transport.advance (blockSize);

        transport.stop();

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // first stopped block: release, once
        auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "the sounding note must be released exactly once when playback stops");
        if (! events.empty())
            expect (! events[0].isNoteOn);

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // second stopped block: must stay silent
        expect (collect (midi).empty(), "a stopped transport must not re-fire the note-off");
    }

    // Reported bug: Rotation never reset when the transport stopped - it
    // just froze wherever it happened to be, so resuming Play continued
    // mid-sequence instead of restarting from the top.
    void runStopPickPausesUntilInputPickTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        auto runBlock = [&] (std::vector<MidiSwitchInputSlot::Event> input1Events = {})
        {
            midi.clear();
            publishInput (*state, 1, blockSize, input1Events);
            publishInput (*state, 2, blockSize, {});
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        };

        runBlock ({ { 0, true, 60, 1.0f } });   // block 0: input 1 active, note 60 starts sounding
        expectEquals (proc.getActiveInput(), (PortId) 1, "step 0 (input 1) active from the first block");

        proc.queueInput (switchStopPortId);
        runBlock();   // block 1
        expectEquals (proc.getPendingInput(), switchStopPortId, "a queued Stop should read as pending");
        expectEquals (proc.getActiveInput(), (PortId) 1, "Stop must not land before the grid boundary");
        runBlock();   // block 2

        midi.clear();
        publishInput (*state, 1, blockSize, {});
        publishInput (*state, 2, blockSize, {});
        proc.processBlock (buffer, midi);   // block 3: the boundary at beat 1.0
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 0, "Stop should land on the grid boundary");
        expectEquals (proc.getPendingInput(), (PortId) 0, "nothing pending once Stop has landed");
        const auto events = collect (midi);
        expect (std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e) { return ! e.isNoteOn && e.pitch == 60; }),
                "Stop must release the still-sounding note");

        // Several more grid crossings: Rotation stays paused, nothing passes.
        for (int b = 0; b < 12; ++b)
        {
            runBlock ({ { 0, true, 64, 1.0f } });
            expect (collect (midi).empty(), "a stopped node passes nothing");
        }
        expectEquals (proc.getActiveInput(), (PortId) 0, "Rotation must not resume while stopped");

        transport.stop();
        runBlock();
        runBlock();
        transport.play();
        runBlock();
        expectEquals (proc.getActiveInput(), (PortId) 0, "transport Stop/Play must keep the node stopped");

        proc.queueInput (2);
        for (int b = 0; b < 4; ++b)
            runBlock();
        expectEquals (proc.getActiveInput(), (PortId) 2, "an input pick should start the node again on the boundary");
    }

    // Blocks of 300 samples (0.375 beats), so step boundaries fall inside
    // blocks. Steps 0.5 + 1.25 beats loop every 1.75: boundaries at 0.5,
    // 1.75, 2.25. The Quantize grid (1 beat) never lines up with them.
    void runSequenceFreeLengthsTest()
    {
        constexpr int block = 300;
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, block);
        setOneBeatGrid (proc, MidiSwitchMode::Sequence, { { 1, 0.5 }, { 2, 1.25 } });
        transport.play();

        juce::AudioBuffer<float> buffer (0, block);
        juce::MidiBuffer midi;
        auto runBlock = [&] (std::vector<MidiSwitchInputSlot::Event> input1 = {})
        {
            midi.clear();
            publishInput (*state, 1, block, input1);
            publishInput (*state, 2, block, {});
            proc.processBlock (buffer, midi);
            transport.advance (block);
        };

        runBlock ({ { 0, true, 60, 1.0f } });   // [0, 0.375): step 0, a note starts on input 1
        expectEquals (proc.getActiveInput(), (PortId) 1);

        runBlock();   // [0.375, 0.75): the 0.5 boundary is 100 samples in
        expectEquals (proc.getActiveInput(), (PortId) 2, "step 1 starts at beat 0.5");
        const auto events = collect (midi);
        expect (std::any_of (events.begin(), events.end(), [] (const RecordedEvent& e)
                { return ! e.isNoteOn && e.pitch == 60 && e.samplePosition == 100; }),
                "input 1's note is released on the step boundary's own sample");

        runBlock();   // [0.75, 1.125): a Quantize boundary, nothing happens
        expectEquals (proc.getActiveInput(), (PortId) 2, "Quantize boundaries do not move a Sequence");
        runBlock();   // [1.125, 1.5)
        runBlock();   // [1.5, 1.875): the loop ends at 1.75
        expectEquals (proc.getActiveInput(), (PortId) 1, "the sequence loops back to step 0 at beat 1.75");
        runBlock();   // [1.875, 2.25]: 2.25 lands on this block's last sample
        expectEquals (proc.getActiveInput(), (PortId) 2, "and step 1 again at 2.25");
    }

    void runSequenceAnchoredAtBarOneTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Sequence, { { 1, 1.0 }, { 2, 1.0 }, { 3, 1.0 } }, {}, { 1, 2, 3 });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        transport.requestSeekBeats (4.0);   // index 4 of a 3-step list: step 1
        transport.applyPendingSeek();
        proc.processBlock (buffer, midi);
        expectEquals (proc.getActiveInput(), (PortId) 2, "while stopped, the node shows the step at the playhead");

        transport.play();
        proc.processBlock (buffer, midi);
        expectEquals (proc.getActiveInput(), (PortId) 2, "Play starts on the step at the song position, not step 0");
        transport.advance (blockSize);

        transport.requestSeekBeats (8.5);   // index 8: step 2
        transport.applyPendingSeek();
        proc.processBlock (buffer, midi);
        expectEquals (proc.getActiveInput(), (PortId) 3, "a seek while playing jumps to the step there");
    }

    // Steps of 1 beat, Quantize 1 beat, quarter-beat blocks.
    void runSequenceLiveModeTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Sequence, { { 1, 1.0 }, { 2, 1.0 } });
        transport.play();

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        auto runBlocks = [&] (int count)
        {
            for (int b = 0; b < count; ++b)
            {
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);
            }
        };

        runBlocks (1);
        proc.queueInput (1);   // pick the step that is already playing
        runBlocks (3);         // up to beat 1: the pick lands on Quantize
        expect (proc.isSequenceLive(), "a manual pick puts the node live");
        expectEquals (proc.getActiveInput(), (PortId) 1, "live holds the picked input over step 1");
        runBlocks (8);         // up to beat 3
        expectEquals (proc.getActiveInput(), (PortId) 1, "live ignores every step boundary");

        proc.queueInput (switchStopPortId);
        runBlocks (4);         // up to beat 4
        expectEquals (proc.getActiveInput(), (PortId) 0, "Stop in live mode silences the node");
        expect (proc.isSequenceLive(), "and stays live");

        proc.queueInput (switchResumeSequencePortId);
        runBlocks (1);
        expectEquals (proc.getPendingInput(), switchResumeSequencePortId, "Resume shows as pending until Quantize");
        expectEquals (proc.getActiveInput(), (PortId) 0, "nothing changes before the boundary");
        runBlocks (5);         // up to beat 5.5, Resume landed at beat 5
        expect (! proc.isSequenceLive(), "Resume ends live mode");
        expectEquals (proc.getActiveInput(), (PortId) 2, "and plays the step at the song position: beat 5 is step 1, input 2");
        runBlocks (2);         // up to beat 6
        expectEquals (proc.getActiveInput(), (PortId) 1, "the sequence follows again");

        proc.queueInput (2);
        runBlocks (4);         // the pick lands at beat 7... and goes live
        expect (proc.isSequenceLive());
        setOneBeatGrid (proc, MidiSwitchMode::Manual, { { 1, 1.0 }, { 2, 1.0 } });
        runBlocks (1);
        expect (! proc.isSequenceLive(), "leaving Sequence mode ends live mode");
    }

    void runRotationResetsToFirstStepOnStopTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, MidiSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Four blocks (one 1-beat grid crossing): block 0 starts on step 0
        // (input 1), the crossing at block 3 advances to step 1 (input 2).
        for (int b = 0; b < 4; ++b)
        {
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }
        expectEquals (proc.getActiveInput(), (PortId) 2, "should be mid-sequence, on step 1 (input 2), before stopping");

        transport.stop();
        proc.processBlock (buffer, midi);   // the stop transition itself
        expectEquals (proc.getActiveInput(), (PortId) 1,
                      "Stop rewinds to bar 1, where the sequence plays its first step (input 1)");

        proc.processBlock (buffer, midi);   // a further stopped block
        expectEquals (proc.getActiveInput(), (PortId) 1, "staying stopped must not change the just-reset state again");

        transport.play();
        proc.processBlock (buffer, midi);   // first block after resuming, well before the next crossing
        expectEquals (proc.getActiveInput(), (PortId) 1, "resuming Play must restart the sequence from its own first step");
    }

    // Trigger mode reuses Rotation's own authored step list
    // (MidiSwitchScheduleSnapshot::rotation), but a Trigger In Note On only
    // ARMS the next step - the actual switch commits at the next grid
    // boundary, exactly like a manual click-to-queue (GraphTypes.h's
    // MidiSwitchMode comment; this is the fix for the reported bug where
    // triggering ignored the grid entirely). Step 0 is active before any
    // trigger; grid is 1 beat = 4 blocks (see this file's own setOneBeatGrid
    // comment), so each trigger fires early in a bar and its commit is
    // checked on the bar's own last block.
    void runTriggerAdvancesOnNoteOnTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setSwitchState (MidiSwitchMode::Trigger, 1, 1, { { 1, 1 }, { 2, 1 } }, {}, { 1, 2 });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Block 0: [0, 0.25) - before any trigger, step 0 (input 1) is active.
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "before any trigger, the first declared input is active by default");

        // Block 1: [0.25, 0.5) - a Note Off on the Trigger port must NOT arm
        // anything.
        publishTrigger (*state, blockSize, { { 20, false, 1, 0.0f } });
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "a Trigger In Note Off must not advance the step");
        expectEquals (proc.getPendingInput(), (PortId) 0, "a Trigger In Note Off must not arm a step either");

        // Block 2: [0.5, 0.75) - the first real Note On arms step 1 (input 2)
        // but must NOT switch immediately - well before the 1-beat grid
        // boundary at beat 1.0. getPendingInput() surfaces the armed target
        // the same way a manual queue click already does.
        publishTrigger (*state, blockSize, { { 20, true, 1, 1.0f } });
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "a Trigger In Note On must arm the next step, not switch immediately");
        expectEquals (proc.getPendingInput(), (PortId) 2, "the armed step should read as pending, like a manual queue");

        // Block 3: [0.75, 1.0) - the grid boundary at beat 1.0 lands at this
        // block's very end, committing the armed step - a real, visible switch.
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "the armed step should commit exactly on the next grid boundary");
        expectEquals (proc.getPendingInput(), (PortId) 0, "nothing should still be pending once the armed step has committed");

        // Second Note On (block 4, start of the next bar): arms a wrap back
        // to step 0 (input 1), committed on the boundary at beat 2.0 (block 7,
        // the bar's own last block).
        publishTrigger (*state, blockSize, { { 20, true, 1, 1.0f } });
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "the second Note On must only arm, not switch immediately");

        for (int b = 0; b < 3; ++b)
        {
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }
        expectEquals (proc.getActiveInput(), (PortId) 1, "the second Note On should wrap the list back to step 0 (input 1) on the next boundary");

        // Third Note On (start of the next bar): arms step 1 (input 2) again,
        // committed on the boundary at beat 3.0.
        publishTrigger (*state, blockSize, { { 20, true, 1, 1.0f } });
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);

        for (int b = 0; b < 3; ++b)
        {
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }
        expectEquals (proc.getActiveInput(), (PortId) 2, "the third Note On should advance to step 1 (input 2) again on the next boundary");
    }

    // Manual click-to-queue still works as a one-off override in Trigger
    // mode (MidiSwitchMode's own comment), but lands immediately at sample 0
    // instead of waiting for a grid boundary - unlike the Trigger In note
    // handling above (fixed to wait for the grid), this path is unchanged.
    void runTriggerManualOverrideTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        auto state = std::make_shared<MidiSwitchState> ();
        MidiSwitchOutputProcessor proc (state, MidiSwitchState::maxInputs);
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setSwitchState (MidiSwitchMode::Trigger, 1, 1, { { 1, 1 }, { 2, 1 } }, {}, { 1, 2 });

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // establishes input 1 as active
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "input 1 active by default");

        proc.queueInput (2);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "a manual queue must land immediately, the very next block");
    }
};

static MidiSwitchProcessorTests midiSwitchProcessorTests;

} // namespace loom
