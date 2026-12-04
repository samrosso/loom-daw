#include "AudioSwitchProcessor.h"
#include "NodeTraitsSupport.h"
#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace loom
{

namespace
{
    // Fills a full block's worth of constant samples into `port`'s own
    // channel pair — the offline harness's stand-in for a real upstream
    // node's output, same role publishInput() plays in
    // MidiSwitchProcessorTests.cpp. Must be called fresh before every
    // processBlock() for a port whose channel pair the output may have
    // just overwritten (port 1's pair aliases channels 0/1 — see
    // AudioSwitchProcessor::processBlock's own aliasing-hazard comment).
    void fillConstantInput (juce::AudioBuffer<float>& buffer, PortId port, float valueL, float valueR)
    {
        const int chL = static_cast<int> (port - 1) * 2;
        const int chR = chL + 1;
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (chL, i, valueL);
            buffer.setSample (chR, i, valueR);
        }
    }
}

/**
    Offline, deterministic tests for AudioSwitchProcessor, mirroring
    MidiSwitchProcessorTests.cpp's own style: drive a TransportState + the
    processor directly rather than a live AudioProcessorGraph (that's
    GraphModelTests.cpp::runAudioSwitchWiringTest's job). Structurally
    simpler than MidiSwitch's own harness needs to be — AudioSwitchProcessor
    is one ordinary processor, so there's no separate per-input
    publish/exchange step to stand in for: known constant sample values are
    written directly into each input port's own channel pair
    (fillConstantInput), and the result read straight off output channels
    0/1.

    Covers the same grid-crossing/manual-queue/Rotation/Random/Trigger mode-
    resolution behaviour MidiSwitchProcessorTests.cpp already covers for
    MidiSwitch (a straight port of the same logic — see
    AudioSwitchProcessor::resolveNextInput's own comment), plus the
    genuinely new piece MidiSwitch never needed: the two-rail equal-power
    crossfade (AudioSwitchProcessor::switchActiveInput).
*/
class AudioSwitchProcessorTests final : public juce::UnitTest
{
public:
    AudioSwitchProcessorTests() : juce::UnitTest ("AudioSwitchProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Manual mode holds the first declared input until a queue lands, switches exactly on the next grid point, and crossfades through it");
        runManualQueueLandsOnGridAndCrossfadesTest();

        beginTest ("Sequence mode advances to the next step at each step boundary and wraps at the end of the list");
        runRotationAdvanceWrapTest();

        beginTest ("Sequence mode respects a step's own length before advancing");
        runRotationRespectsStepLengthTest();

        beginTest ("editing the step list mid-play takes effect at the song position");
        runRotationRestartsOnStepListEditTest();

        beginTest ("Random mode with one input at zero weight and one at full weight always picks the nonzero one");
        runRandomWeightingTest();

        beginTest ("a stopped transport clears the output and stays silent, not scheduling any switch");
        runStopClearsOutputTest();

        beginTest ("Trigger mode arms one step per Trigger In Note On and commits on the next grid boundary, ignores Note Off, and wraps at the end of the list");
        runTriggerAdvancesOnNoteOnTest();

        beginTest ("Trigger mode still honors a one-off manual queue, landing immediately rather than on any grid boundary");
        runTriggerManualOverrideTest();

        beginTest ("both inputs contribute with equal power during the crossfade window");
        runCrossfadeEqualPowerTest();

        beginTest ("a rapid re-queue mid-fade produces no discontinuity and settles on the newest target");
        runRapidRequeueMidFadeTest();

        beginTest ("a Stop pick fades to silence on the next grid boundary, pauses Sequence through transport Stop/Play, and an input pick restarts it");
        runStopPickPausesUntilInputPickTest();

        beginTest ("Sequence: a manual pick goes live over the steps, Resume hands back to the step at the song position");
        runSequenceLiveModeTest();
    }

private:
    static constexpr double sampleRate = 800.0;
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;   // samplesPerBeat = 800 at this rate/tempo

    // Matches MidiSwitchProcessorTests.cpp's own 1-beat-grid convenience —
    // a crossing lands every 800 samples / 4 blocks.
    static void setOneBeatGrid (AudioSwitchProcessor& proc, AudioSwitchMode mode,
                                std::vector<AudioSwitchRotationStep> rotation = {},
                                std::vector<AudioSwitchInputWeight> weights = {},
                                std::vector<PortId> inputPorts = { 1, 2 })
    {
        proc.setSwitchState (mode, 1, 1, rotation, weights, inputPorts);
    }

    // Every test uses a fixed-width buffer sized to the processor's real
    // maxInputs*2 input bus width, matching how the live graph always
    // allocates it (MixerProcessor's own "always-there but unconnected"
    // precedent) — never a per-test-shrunk size.
    static juce::AudioBuffer<float> makeBuffer()
    {
        return juce::AudioBuffer<float> (AudioSwitchProcessor::maxInputs * 2, blockSize);
    }

    void runManualQueueLandsOnGridAndCrossfadesTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Manual);

        constexpr float a = 0.6f;
        constexpr float b = -0.4f;

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        // Block 0: [0, 0.25) beats - well before the 1-beat grid point.
        // The very first sound is a hard snap (nothing to fade from), so
        // output should equal input 1 exactly at every sample.
        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);
        expectEquals (proc.getActiveInput(), (PortId) 1, "input 1 should be active by default (first declared input)");
        for (int i = 0; i < blockSize; ++i)
            expectWithinAbsoluteError (buffer.getSample (0, i), a, 1.0e-5f, "input 1 passes through untouched before any switch");
        transport.advance (blockSize);

        proc.queueInput (2);   // queue a manual switch to input 2

        for (int b2 = 0; b2 < 2; ++b2)
        {
            fillConstantInput (buffer, 1, a, a);
            fillConstantInput (buffer, 2, b, b);
            proc.processBlock (buffer, midi);   // blocks 1-2: still before the grid point at beat 1.0
            expectEquals (proc.getActiveInput(), (PortId) 1, "queuing mid-cycle must not switch before the next grid point");
            transport.advance (blockSize);
        }

        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);   // block 3: [0.75, 1.0) - the grid boundary at beat 1.0 lands at this block's very end (sample 199)
        expectEquals (proc.getActiveInput(), (PortId) 2, "the queued switch should land exactly on the grid boundary, and report active immediately");
        // Every sample strictly before the crossing must still be input 1 exactly.
        for (int i = 0; i < blockSize - 1; ++i)
            expectWithinAbsoluteError (buffer.getSample (0, i), a, 1.0e-5f, "before the crossing sample, output must still be input 1 exactly");
        transport.advance (blockSize);

        // Block 4: the crossfade plays out over its first ~6 samples
        // (crossfadeSeconds * sampleRate = 0.008 * 800 = 6.4, floored to 6
        // steps) - well past that, output must have fully settled on
        // input 2.
        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);
        for (int i = 20; i < blockSize; ++i)
            expectWithinAbsoluteError (buffer.getSample (0, i), b, 1.0e-4f, "well past the crossfade window, output must equal input 2 exactly");
    }

    void runStopPickPausesUntilInputPickTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });

        constexpr float a = 0.6f;
        constexpr float b = -0.4f;
        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        auto runBlock = [&]
        {
            fillConstantInput (buffer, 1, a, a);
            fillConstantInput (buffer, 2, b, b);
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        };

        runBlock();   // block 0
        expectEquals (proc.getActiveInput(), (PortId) 1, "step 0 (input 1) active from the first block");

        proc.queueInput (switchStopPortId);
        runBlock();   // block 1
        expectEquals (proc.getPendingInput(), switchStopPortId, "a queued Stop should read as pending");
        expectEquals (proc.getActiveInput(), (PortId) 1, "Stop must not land before the grid boundary");
        runBlock();   // block 2
        runBlock();   // block 3: the boundary at beat 1.0
        expectEquals (proc.getActiveInput(), (PortId) 0, "Stop should land on the grid boundary");

        // Several more grid crossings: Rotation stays paused, output silent.
        for (int blk = 0; blk < 12; ++blk)
        {
            runBlock();
            for (int i = 20; i < blockSize; ++i)
                expectWithinAbsoluteError (buffer.getSample (0, i), 0.0f, 1.0e-5f, "a stopped node outputs silence");
        }
        expectEquals (proc.getActiveInput(), (PortId) 0, "Rotation must not resume while stopped");

        transport.stop();
        runBlock();
        runBlock();
        transport.play();
        runBlock();
        expectEquals (proc.getActiveInput(), (PortId) 0, "transport Stop/Play must keep the node stopped");
        for (int i = 0; i < blockSize; ++i)
            expectWithinAbsoluteError (buffer.getSample (0, i), 0.0f, 1.0e-5f, "still silent after resuming Play");

        proc.queueInput (2);
        for (int blk = 0; blk < 4; ++blk)
            runBlock();
        expectEquals (proc.getActiveInput(), (PortId) 2, "an input pick should start the node again on the boundary");
        runBlock();
        for (int i = 20; i < blockSize; ++i)
            expectWithinAbsoluteError (buffer.getSample (0, i), b, 1.0e-4f, "input 2 should be audible again");
    }

    void runRotationAdvanceWrapTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Sequence, { { 1, 1 }, { 2, 1 } });

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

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

    void runRotationRespectsStepLengthTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Sequence, { { 1, 2 }, { 2, 1 } });

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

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
        expectEquals (activeAfterEachCrossing[0], (PortId) 1, "crossing 1: step 0 (input 1) is still mid-run, must not advance early");
        expectEquals (activeAfterEachCrossing[1], (PortId) 2, "crossing 2: step 0's 2 units elapsed, advances to step 1 (input 2)");
        expectEquals (activeAfterEachCrossing[2], (PortId) 1, "crossing 3: step 1's 1 unit elapsed, wraps back to step 0 (input 1)");
        expectEquals (activeAfterEachCrossing[3], (PortId) 1, "crossing 4: step 0 (input 1) is mid-run again, must not advance early");
    }

    // Steps 0.5 + 1.5 beats (a 2-beat loop), Quantize 1 beat, quarter-beat blocks.
    void runSequenceLiveModeTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Sequence, { { 1, 0.5 }, { 2, 1.5 } });
        transport.play();

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;
        auto runBlocks = [&] (int count)
        {
            for (int b = 0; b < count; ++b)
            {
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);
            }
        };

        runBlocks (2);   // up to beat 0.5
        expectEquals (proc.getActiveInput(), (PortId) 2, "the half-beat step 0 ends at beat 0.5");

        proc.queueInput (1);
        runBlocks (2);   // up to beat 1: lands on Quantize
        expect (proc.isSequenceLive(), "a manual pick puts the node live");
        runBlocks (6);   // up to beat 2.5, where the sequence would be back on step 1
        expectEquals (proc.getActiveInput(), (PortId) 1, "live holds input 1");

        proc.queueInput (switchResumeSequencePortId);
        runBlocks (2);   // up to beat 3: Resume lands
        expect (! proc.isSequenceLive(), "Resume ends live mode");
        expectEquals (proc.getActiveInput(), (PortId) 2, "beat 3 is inside step 1 (input 2)");
        runBlocks (4);   // up to beat 4: the loop restarts
        expectEquals (proc.getActiveInput(), (PortId) 1, "and the sequence follows again");
    }

    void runRandomWeightingTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Random, {}, { { 1, 0.0f }, { 2, 1.0f } });

        auto buffer = makeBuffer();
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

    void runStopClearsOutputTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Manual);

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        fillConstantInput (buffer, 1, 0.8f, 0.8f);
        fillConstantInput (buffer, 2, -0.2f, -0.2f);
        proc.processBlock (buffer, midi);   // still playing
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.8f, 1.0e-5f, "sound passes through while playing");
        transport.advance (blockSize);

        transport.stop();

        fillConstantInput (buffer, 1, 0.8f, 0.8f);
        fillConstantInput (buffer, 2, -0.2f, -0.2f);
        proc.processBlock (buffer, midi);   // stopped: output must be cleared, no ramp
        for (int i = 0; i < blockSize; ++i)
            expectEquals (buffer.getSample (0, i), 0.0f, "a stopped transport must clear the output immediately, no fade-out");

        transport.play();

        fillConstantInput (buffer, 1, 0.8f, 0.8f);
        fillConstantInput (buffer, 2, -0.2f, -0.2f);
        proc.processBlock (buffer, midi);   // resumed: full presence immediately, no fade-in
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.8f, 1.0e-5f, "resuming Play snaps straight back to full presence, no fade-in");
    }

    // Reported bug (stale step pointer): editing the rotation step list (or
    // changing Mode) while playing left rotationStepIndex pointing into the
    // OLD list, so the next crossing landed on the wrong input. A schedule
    // change must restart the sequence at step 0.
    void runRotationRestartsOnStepListEditTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Sequence, { { 1, 1 }, { 2, 1 }, { 3, 1 } }, {}, { 1, 2, 3 });

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        for (int crossing = 0; crossing < 2; ++crossing)
            for (int b = 0; b < 4; ++b)
            {
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);
            }
        expectEquals (proc.getActiveInput(), (PortId) 3, "on step 2 (input 3) before editing the list");

        proc.setSwitchState (AudioSwitchMode::Sequence, 1, 1, { { 2, 1 }, { 1, 1 } }, {}, { 1, 2, 3 });
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2,
                      "an edit takes effect at once: beat 2 is the new list's step 0 (input 2)");
    }

    // A Trigger In Note On only ARMS the next rotation step - the actual
    // switch commits at the next grid boundary, exactly like a manual
    // click-to-queue (GraphTypes.h's AudioSwitchMode comment; this is the
    // fix for the reported bug where triggering ignored the grid entirely).
    // Grid is 1 beat = 4 blocks (see setOneBeatGrid's own comment), so each
    // trigger fires early in a bar and its commit is checked on the bar's
    // own last block. Mirrors MidiSwitchProcessorTests.cpp's own
    // runTriggerAdvancesOnNoteOnTest exactly.
    void runTriggerAdvancesOnNoteOnTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setSwitchState (AudioSwitchMode::Trigger, 1, 1, { { 1, 1 }, { 2, 1 } }, {}, { 1, 2 });

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        // Block 0: [0, 0.25) - before any trigger, step 0 (input 1) is active.
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "before any trigger, the first declared input is active by default");

        // Block 1: [0.25, 0.5) - a Note Off on the Trigger port must NOT arm
        // anything.
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 1), 20);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "a Trigger In Note Off must not advance the step");
        expectEquals (proc.getPendingInput(), (PortId) 0, "a Trigger In Note Off must not arm a step either");

        // Block 2: [0.5, 0.75) - the first real Note On arms step 1 (input 2)
        // but must NOT switch immediately - well before the 1-beat grid
        // boundary at beat 1.0.
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 20);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "a Trigger In Note On must arm the next step, not switch immediately");
        expectEquals (proc.getPendingInput(), (PortId) 2, "the armed step should read as pending, like a manual queue");

        // Block 3: [0.75, 1.0) - the grid boundary at beat 1.0 lands at this
        // block's very end, committing the armed step.
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "the armed step should commit exactly on the next grid boundary");
        expectEquals (proc.getPendingInput(), (PortId) 0, "nothing should still be pending once the armed step has committed");

        // Second Note On (start of the next bar): arms a wrap back to step 0
        // (input 1), committed on the boundary at beat 2.0 (the bar's own
        // last block).
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 20);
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
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 20);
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
    // mode, landing immediately at sample 0 rather than waiting for a grid
    // boundary - unlike the Trigger In note handling above (fixed to wait
    // for the grid), this path is unchanged.
    void runTriggerManualOverrideTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setSwitchState (AudioSwitchMode::Trigger, 1, 1, { { 1, 1 }, { 2, 1 } }, {}, { 1, 2 });

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        proc.processBlock (buffer, midi);   // establishes input 1 as active
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 1, "input 1 active by default");

        proc.queueInput (2);
        midi.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "a manual queue must land immediately, the very next block");
    }

    void runCrossfadeEqualPowerTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        setOneBeatGrid (proc, AudioSwitchMode::Manual);

        constexpr float a = 1.0f;
        constexpr float b = 1.0f;   // same magnitude, so any point during the fade directly reveals the two gains

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        // Establish input 1, then queue input 2 and cross the grid boundary
        // in the same shape as runManualQueueLandsOnGridAndCrossfadesTest.
        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);

        proc.queueInput (2);
        for (int i = 0; i < 2; ++i)
        {
            fillConstantInput (buffer, 1, a, a);
            fillConstantInput (buffer, 2, b, b);
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }

        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);   // block 3: crosses at sample 199
        transport.advance (blockSize);

        // Block 4 carries the bulk of the ~6-sample crossfade. Since both
        // inputs share the same magnitude `a`==`b`==1, output[i] at any
        // point during the fade is exactly (gainIn + gainOut) - both gains
        // are individually recoverable from the fact that gainIn ==
        // sin(phase*halfPi) and gainOut == cos(phase*halfPi) for the SAME
        // shared phase, so the sum of their squares is what a true
        // equal-power crossfade guarantees: gainIn^2 + gainOut^2 == 1
        // throughout. Verify this indirectly: output must never drop below
        // 1.0 (a linear/non-equal-power crossfade would dip in the middle,
        // since gainIn+gainOut < sqrt(gainIn^2+gainOut^2)=1 unless one of
        // them is 0) and must never exceed sqrt(2) (both gains can't
        // simultaneously exceed what unit power allows).
        fillConstantInput (buffer, 1, a, a);
        fillConstantInput (buffer, 2, b, b);
        proc.processBlock (buffer, midi);

        bool sawMidFadeSample = false;
        for (int i = 0; i < 10; ++i)
        {
            const auto out = buffer.getSample (0, i);
            expect (out >= 0.999f, "equal-power sum must never dip below unit power mid-fade");
            expect (out <= 1.4143f, "equal-power sum must never exceed sqrt(2) (both gains can't peak together)");
            if (out > 1.01f)
                sawMidFadeSample = true;
        }
        expect (sawMidFadeSample, "somewhere in the fade window, both inputs' contributions should sum to visibly above 1.0 "
                                  "(pure equal-power's signature, distinct from a hard cut which would never exceed 1.0)");
    }

    // AudioSwitch's own crossfade needed a THIRD rail because a third switch
    // landing inside one still-in-flight ~8ms crossfade window used to snap
    // the oldest rail silent (an audible click) - see status.md's
    // "Trigger-mode double-advance guard + AudioSwitch crossfade fix" row.
    // That regression was originally reproduced via Trigger mode's old
    // immediate-per-Note-On switching (three Note Ons a few samples apart,
    // each an instant switch). Trigger mode no longer switches immediately
    // (this file's own Trigger tests above cover the grid-gated fix, which
    // caps Trigger at one committed switch per block), so the regression is
    // reproduced here instead via Rotation mode with a grid short enough
    // that 3 boundaries land within one tiny block, spaced exactly 3 samples
    // apart (matching the old Trigger-based spacing) - well inside the
    // ~6.4-sample crossfade window (crossfadeSeconds * sampleRate =
    // 0.008 * 800 = 6.4) - exercising the exact same switchActiveInput()/
    // rail-retargeting code the old Trigger-based version did.
    void runRapidRequeueMidFadeTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioSwitchProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        // Rotation order starts with input 2, so establishing it is a plain
        // instant snap (AudioSwitchProcessor::processBlock's schedule-change
        // branch), matching the old Trigger-based test's own starting point.
        proc.setSwitchState (AudioSwitchMode::Sequence, 1, 1, { { 2, 1 }, { 3, 1 }, { 1, 1 } }, {}, { 1, 2, 3 });

        constexpr float v1 = 0.5f;
        constexpr float v2 = 0.1f;
        constexpr float v3 = -0.9f;

        auto buffer = makeBuffer();
        juce::MidiBuffer midi;

        fillConstantInput (buffer, 1, v1, v1);
        fillConstantInput (buffer, 2, v2, v2);
        fillConstantInput (buffer, 3, v3, v3);
        proc.processBlock (buffer, midi);   // establishes input 2 (step 0) as active
        transport.advance (blockSize);
        expectEquals (proc.getActiveInput(), (PortId) 2, "input 2 active by default before any switching");

        // Grid = 3/800 beat = exactly 3 samples. At the current transport
        // position (sample 200, ppq 0.25), MidiSwitchOutputProcessor::
        // processBlock's own boundary-index formula gives startGrid =
        // floor(0.25 * 800 / 3) = 66, so boundary b lands at sample offset
        // ((66 + 1 + b) * 3 / 800 - 0.25) * 800 - exactly 1, 4, 7 for
        // b = 0, 1, 2 (hand-verified, not guessed) - each advancing one
        // rotation step: 2->3, then 3->1 (while the 2->3 fade is still in
        // flight), then 1->2 (while the 3->1 fade is still in flight too).
        proc.setSwitchState (AudioSwitchMode::Sequence, 3, 800, { { 2, 1 }, { 3, 1 }, { 1, 1 } }, {}, { 1, 2, 3 });

        juce::AudioBuffer<float> rapidBuffer (AudioSwitchProcessor::maxInputs * 2, 9);
        fillConstantInput (rapidBuffer, 1, v1, v1);
        fillConstantInput (rapidBuffer, 2, v2, v2);
        fillConstantInput (rapidBuffer, 3, v3, v3);
        proc.processBlock (rapidBuffer, midi);
        transport.advance (rapidBuffer.getNumSamples());

        expectEquals (proc.getActiveInput(), (PortId) 2, "the third, most recent switch (wrapping back to input 2) must be what's active");

        // A hard, uncrossfaded cut anywhere in this sequence could jump by
        // up to |v1 - v3| == 1.4 in a single sample - verify every
        // single-sample step throughout the block stays far smaller than
        // that, proving the rapid switching never produced a click.
        float previous = v2;   // the true previous block's steady output
        float maxJump = 0.0f;
        for (int i = 0; i < rapidBuffer.getNumSamples(); ++i)
        {
            const auto sample = rapidBuffer.getSample (0, i);
            maxJump = juce::jmax (maxJump, std::abs (sample - previous));
            previous = sample;
        }
        expect (maxJump < 0.3f, "three rapid switches inside one crossfade window must never produce a single-sample jump anywhere near a hard cut's size");

        // Settle back onto a huge grid (no further boundaries in this next
        // block) so the still-in-flight crossfade from the third switch has
        // room to fully complete before checking the final target.
        proc.setSwitchState (AudioSwitchMode::Sequence, 1, 1, { { 2, 1 }, { 3, 1 }, { 1, 1 } }, {}, { 1, 2, 3 });
        fillConstantInput (buffer, 1, v1, v1);
        fillConstantInput (buffer, 2, v2, v2);
        fillConstantInput (buffer, 3, v3, v3);
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);

        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), v2, 1.0e-3f,
                                  "well after the last switch, output must have fully settled on the final target (input 2)");
    }
};

static AudioSwitchProcessorTests audioSwitchProcessorTests;

/**
    Mod Clips (NodeKind::ModSwitch): AudioSwitchProcessor in Signal::Control.
    The scheduling is AudioSwitch's own, covered above; these pin what the
    Control mode changes: the linear glide, Off/Stop gliding to 0, output
    held through transport Stop, and the node's ports, params and routes.
*/
class ModSwitchTests final : public juce::UnitTest
{
public:
    ModSwitchTests() : juce::UnitTest ("ModSwitch", "Loom") {}

    void runTest() override
    {
        beginTest ("a queued input lands on the grid and glides linearly over Glide");
        runLinearGlideTest();

        beginTest ("a Stop pick glides to 0, and the output holds through transport Stop");
        runStopGlidesToZeroAndHoldsTest();

        beginTest ("Glide 0 is a hard switch");
        runZeroGlideTest();

        beginTest ("node shape: Mod In ports with hidden params, grow and shrink, full-depth cables, fixed ports");
        runNodeShapeTest();

        beginTest ("a Macro wired into Mod In 1 reaches Mod Out through the router");
        runRouterChainTest();
    }

private:
    static constexpr double sampleRate = 800.0;
    static constexpr int blockSize = 200;
    static constexpr double bpm = 60.0;   // one beat = 800 samples = 4 blocks
    static constexpr float glideMs = 100.0f;   // 80 samples
    static constexpr int glideSamples = 80;

    using A = AudioSwitchProcessor;

    struct Rig
    {
        TransportState transport;
        A proc { A::Signal::Control };
        std::unique_ptr<SourceValueBlock> cell = std::make_unique<SourceValueBlock>();
        juce::AudioBuffer<float> buffer { 0, blockSize };
        juce::MidiBuffer midi;
        std::vector<float> out;

        Rig (float in1, float in2, float fadeMs)
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            // Before prepareToPlay, so the input smoothers start settled.
            proc.setParamValue (A::inputParamId (1), in1);
            proc.setParamValue (A::inputParamId (2), in2);
            proc.setParamValue (A::fadeMsParamId, fadeMs);
            proc.setPlayHead (&transport);
            proc.setOutputCell (cell.get());
            proc.prepareToPlay (sampleRate, blockSize);
            proc.setSwitchState (AudioSwitchMode::Manual, 1, 1, {}, {}, { 1, 2 });
        }

        void run (int blocks)
        {
            for (int b = 0; b < blocks; ++b)
            {
                proc.processBlock (buffer, midi);
                for (int i = 0; i < cell->numSamples; ++i)
                    out.push_back (cell->samples[(size_t) i]);
                if (transport.isPlaying())
                    transport.advance (blockSize);
            }
        }

        int firstIndexBelow (float threshold, int from = 0) const
        {
            for (int i = from; i < (int) out.size(); ++i)
                if (out[(size_t) i] < threshold)
                    return i;
            return -1;
        }
    };

    void runLinearGlideTest()
    {
        Rig rig (0.5f, -0.5f, glideMs);
        rig.run (1);
        for (const auto v : rig.out)
            expectWithinAbsoluteError (v, 0.5f, 1.0e-5f, "the first input passes from the first sample");

        rig.proc.queueInput (2);
        rig.run (8);

        const int start = rig.firstIndexBelow (0.5f - 1.0e-4f);
        expect (start >= 790 && start <= 810, "the switch lands on the one-beat grid point, got " + juce::String (start));
        if (start < 1)
            return;

        // out = 0.5 * (1 - p) - 0.5 * p = 0.5 - p, p stepping 1/80 per sample.
        for (int k = 0; k <= glideSamples; k += 10)
            expectWithinAbsoluteError (rig.out[(size_t) (start - 1 + k)], 0.5f - (float) k / glideSamples, 0.02f,
                                       "linear, not equal-power, at step " + juce::String (k));
        expectWithinAbsoluteError (rig.out[(size_t) (start + glideSamples / 2)], 0.0f, 0.02f, "midway is the plain average");
        expectWithinAbsoluteError (rig.out.back(), -0.5f, 1.0e-5f, "settles on the new input");

        for (size_t i = 1; i < rig.out.size(); ++i)
            expect (rig.out[i] <= rig.out[i - 1] + 1.0e-6f, "a glide between two constants is monotonic");
    }

    void runStopGlidesToZeroAndHoldsTest()
    {
        Rig rig (0.8f, -0.2f, glideMs);
        rig.run (1);

        rig.transport.stop();
        rig.run (2);
        expectWithinAbsoluteError (rig.out.back(), 0.8f, 1.0e-5f, "transport Stop holds the value, audio would go silent");
        rig.transport.play();

        rig.proc.queueInput (switchStopPortId);
        rig.run (8);

        const int start = rig.firstIndexBelow (0.8f - 1.0e-4f);
        expect (start > 0, "the Stop pick lands");
        if (start < 1)
            return;
        expectWithinAbsoluteError (rig.out[(size_t) (start + glideSamples / 2)], 0.4f, 0.02f, "glides linearly toward 0");
        expectWithinAbsoluteError (rig.out.back(), 0.0f, 1.0e-5f, "Stop settles at 0");
        expectEquals ((int) rig.proc.getActiveInput(), 0, "nothing active after Stop");
    }

    void runZeroGlideTest()
    {
        Rig rig (0.5f, -0.5f, 0.0f);
        rig.run (1);
        rig.proc.queueInput (2);
        rig.run (8);

        const int start = rig.firstIndexBelow (0.5f - 1.0e-4f);
        expect (start > 0, "the switch lands");
        if (start < 1)
            return;
        expectWithinAbsoluteError (rig.out[(size_t) start], -0.5f, 1.0e-5f, "one sample from the old value to the new");
    }

    static const Edge* findEdge (const GraphModel& model, NodeId to, PortId toPort)
    {
        for (const auto& [id, e] : model.getAllEdges())
            if (e.toNode == to && e.toPort == toPort)
                return &e;
        return nullptr;
    }

    static int countInputParams (const NodeDescriptor& d)
    {
        int n = 0;
        for (const auto& p : d.params)
            if (A::isInputParamId (p.id))
                ++n;
        return n;
    }

    void runNodeShapeTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        const auto mod = controller.addNode (NodeKind::ModSwitch, {});
        const auto& model = controller.getGraphModel();

        const auto* d = model.getNodeDescriptor (mod);
        expect (d != nullptr);
        if (d == nullptr)
            return;

        int inputs = 0;
        for (const auto& p : d->ports)
            if (isSwitchableAudioSwitchInputPort (p))
            {
                ++inputs;
                expect (p.kind == PortKind::Control, "inputs are Control ports");
            }
        expectEquals (inputs, 2);
        expectEquals (countInputParams (*d), 2);
        for (const auto& p : d->params)
            if (A::isInputParamId (p.id))
                expect (! p.exposed && p.mappedControlPort.has_value(), "an input param is hidden and mapped");

        const auto* out = findNodePort (*d, A::audioOutPortId, PortDirection::Out);
        expect (out != nullptr && out->kind == PortKind::Control, "Mod Out is a Control Out");

        expect (dynamic_cast<A*> (model.getLiveProcessor (mod)) != nullptr, "runs on AudioSwitchProcessor");

        const auto wire = controller.connectEdge (macro, 1, mod, 1);
        expect (wire != invalidEdgeId);
        if (const auto* e = findEdge (model, mod, 1))
            expectEquals (e->amount, 1.0f, "a cable into an input starts at full depth");

        expect (! controller.setControlTarget (mod, A::inputParamId (1), false).has_value(),
                "an input's port cannot be toggled off");

        expect (controller.addAudioSwitchInput (mod));
        d = model.getNodeDescriptor (mod);
        expectEquals (countInputParams (*d), 3, "growing adds the param");
        const auto* grown = findNodePort (*d, 3, PortDirection::In);
        expect (grown != nullptr && grown->name == "Mod In 3" && grown->kind == PortKind::Control);

        expect (controller.removeAudioSwitchInput (mod, 1));
        d = model.getNodeDescriptor (mod);
        expectEquals (countInputParams (*d), 2, "removing drops the param");
        expect (! model.containsEdge (wire), "and the wire into it");
        expect (findNodePort (*d, 2, PortDirection::In)->name == "Mod In 1", "default names renumber");

        controller.undo (sampleRate, blockSize);
        d = model.getNodeDescriptor (mod);
        expectEquals (countInputParams (*d), 3, "undo restores the param");
        expect (findEdge (model, mod, 1) != nullptr, "and the wire");
    }

    void runRouterChainTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        const auto mod = controller.addNode (NodeKind::ModSwitch, {});
        const auto& model = controller.getGraphModel();

        controller.setParam (macro, 1, 0.5f);
        expect (controller.connectEdge (macro, 1, mod, 1) != invalidEdgeId);

        auto* macroLive = model.getLiveProcessor (macro);
        auto* modLive = model.getLiveProcessor (mod);
        expect (macroLive != nullptr && modLive != nullptr);
        if (macroLive == nullptr || modLive == nullptr)
            return;

        TransportState transport;
        transport.setSampleRate (48000.0);
        transport.setTempo (120.0);
        modLive->setPlayHead (&transport);

        macroLive->prepareToPlay (48000.0, 512);
        modLive->prepareToPlay (48000.0, 512);

        juce::AudioBuffer<float> buffer (0, 512);
        juce::MidiBuffer midi;
        for (int i = 0; i < 16; ++i)
        {
            macroLive->processBlock (buffer, midi);
            modLive->processBlock (buffer, midi);
            controller.getModulationRouter().deliverBlock();
            transport.advance (512);
        }

        const auto* outCell = controller.getModulationRouter().getOrCreateSourceValueCell (mod, A::audioOutPortId);
        expectWithinAbsoluteError (outCell->last(), 0.5f, 1.0e-3f, "Macro 0.5 at depth 1 passes Mod In 1 to Mod Out");
    }
};

static ModSwitchTests modSwitchTests;

} // namespace loom
