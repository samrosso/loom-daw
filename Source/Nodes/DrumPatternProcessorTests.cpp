#include "DrumPatternProcessor.h"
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

    MidiNoteDescriptor hit (int lane, int step, float velocity = 1.0f, double stepBeats = 0.25)
    {
        return { DrumPatternProcessor::firstNote + lane, step * stepBeats, stepBeats, velocity };
    }
}

/**
    Offline harness for DrumPatternProcessor, SequencerProcessorTests'
    setup: 800 Hz at 60 BPM puts one beat on 800 samples, so every step
    boundary lands on a whole sample.
*/
class DrumPatternProcessorTests final : public juce::UnitTest
{
public:
    DrumPatternProcessorTests() : juce::UnitTest ("DrumPatternProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("hits on several lanes in one step fire in one block with their pitches and velocities");
        runSameStepTest();

        beginTest ("a trigger cuts what sounds and restarts step 0 at its own sample, in Loop mode");
        runTriggerLoopTest();

        beginTest ("One-Shot plays one pass from transport start, then stays silent");
        runOneShotSinglePassTest();

    }

private:
    static constexpr double sampleRate = 800.0;
    static constexpr int blockSize = 200;   // a sixteenth step is exactly one block
    static constexpr double bpm = 60.0;

    struct Rig
    {
        TransportState transport;
        DrumPatternProcessor proc;
        juce::AudioBuffer<float> buffer { 0, blockSize };

        Rig()
        {
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
        }

        std::vector<RecordedEvent> block (juce::MidiBuffer midi = {})
        {
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
            return collect (midi);
        }
    };

    void runSameStepTest()
    {
        Rig rig;
        rig.proc.setPattern ({ hit (0, 0, 1.0f), hit (2, 0, 0.5f), hit (6, 0, 100.0f / 127.0f) }, 4.0);

        const auto events = rig.block();
        expectEquals ((int) events.size(), 3, "three note-ons in the first block");

        std::vector<int> pitches;
        for (const auto& e : events)
        {
            expect (e.isNoteOn);
            expectEquals (e.samplePosition, 0);
            pitches.push_back (e.pitch);
            if (e.pitch == 36) expectWithinAbsoluteError (e.velocity, 1.0f, 0.01f);
            if (e.pitch == 38) expectWithinAbsoluteError (e.velocity, 0.5f, 0.01f);
            if (e.pitch == 42) expectWithinAbsoluteError (e.velocity, 100.0f / 127.0f, 0.01f);
        }
        std::sort (pitches.begin(), pitches.end());
        expect (pitches == std::vector<int> { 36, 38, 42 });

        const auto next = rig.block();
        expectEquals ((int) next.size(), 3, "all three end together one step later");
        for (const auto& e : next)
            expect (! e.isNoteOn && e.samplePosition == 0);
    }

    void runTriggerLoopTest()
    {
        Rig rig;
        // One long hit on lane 1, still sounding when the trigger lands.
        rig.proc.setPattern ({ { 37, 0.0, 2.0, 1.0f } }, 4.0);

        rig.block();
        rig.block();

        juce::MidiBuffer trigger;
        trigger.addEvent (juce::MidiMessage::noteOn (1, 1, 1.0f), 50);
        const auto events = rig.block (trigger);

        expectEquals ((int) events.size(), 2);
        if (events.size() == 2)
        {
            expect (! events[0].isNoteOn && events[0].samplePosition == 50 && events[0].pitch == 37);
            expect (events[1].isNoteOn && events[1].samplePosition == 50 && events[1].pitch == 37);
        }
        expectWithinAbsoluteError (rig.proc.getLiveAnchorPpq(), 0.5 + 50.0 / 800.0, 1.0e-9);
    }

    void runOneShotSinglePassTest()
    {
        Rig rig;
        rig.proc.setParamValue (DrumPatternProcessor::oneShotParamId, 1.0f);
        rig.proc.setPattern ({ hit (3, 0) }, 1.0);   // one beat, four blocks

        auto events = rig.block();
        expect (events.size() == 1 && events[0].isNoteOn);
        events = rig.block();
        expect (events.size() == 1 && ! events[0].isNoteOn);

        for (int b = 2; b < 12; ++b)
            expect (rig.block().empty(), "never wraps back to step 0 on its own");

        rig.transport.stop();
        rig.block();
        rig.transport.play();
        events = rig.block();
        expect (events.size() == 1 && events[0].isNoteOn, "the next Play re-arms one pass");
    }

};

static DrumPatternProcessorTests drumPatternProcessorTests;

} // namespace loom
