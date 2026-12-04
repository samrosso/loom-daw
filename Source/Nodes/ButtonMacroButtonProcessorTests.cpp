#include "ButtonMacroButtonProcessor.h"
#include "../Graph/ModulationRouter.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    struct RecordedEvent
    {
        int samplePosition;
        bool isNoteOn;
        int pitch;
        float velocity;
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
    Offline, deterministic tests for ButtonMacroButtonProcessor, mirroring
    NodeProcessorTests.cpp::runMacroTest's own style but adjusted for one
    processor per button rather than one processor per whole node - see
    ButtonMacroButtonProcessor.h's own class comment for why. Live-graph
    wiring (two buttons resolving to two distinct real
    AudioProcessorGraph nodes) is GraphModelTests.cpp's job, the same split
    MidiSwitchProcessorTests.cpp/GraphModelTests.cpp::runMidiSwitchWiringTest
    already establish.
*/
class ButtonMacroButtonProcessorTests final : public juce::UnitTest
{
public:
    ButtonMacroButtonProcessorTests() : juce::UnitTest ("ButtonMacroButtonProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("press sets the Control Out cell to 1 for the whole block and emits a Note On at sample 0");
        runPressTest();

        beginTest ("release sets the Control Out cell back to 0 and emits a Note Off at sample 0");
        runReleaseTest();

    }

private:
    static constexpr double sampleRate = 44100.0;
    static constexpr int blockSize = 64;

    void runPressTest()
    {
        ButtonMacroButtonProcessor button;
        SourceValueBlock cell;
        button.setOutputCell (&cell);
        button.prepareToPlay (sampleRate, blockSize);

        button.setDown (true);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        button.processBlock (buffer, midi);

        expectWithinAbsoluteError (cell.last(), 1.0f, 1e-6f, "a held button should publish 1.0 into its Control Out cell");
        expectEquals (cell.numSamples, blockSize, "the cell should report a full block of samples");
        bool allSamplesOne = true;
        for (int i = 0; i < cell.numSamples; ++i)
            if (std::abs (cell.samples[(size_t) i] - 1.0f) > 1e-6f)
                allSamplesOne = false;
        expect (allSamplesOne, "every sample in the block must carry 1.0, not just the last - see the class's own "
                                "flat-block comment for why ModulationRouter needs this");

        const auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "pressing should emit exactly one MIDI event this block");
        if (events.size() == 1)
        {
            expect (events[0].isNoteOn, "the emitted event should be a Note On");
            expectEquals (events[0].samplePosition, 0, "the Note On should land at sample offset 0");
            expectEquals (events[0].pitch, 60, "the fixed pitch should be C3 (60), matching SequencerProcessor's own convention");
            expectWithinAbsoluteError (events[0].velocity, 1.0f, 1e-6f, "the fixed velocity should be 1.0");
        }

        // Holding across a second block must not re-fire the Note On - only
        // the actual press EDGE emits an event.
        midi.clear();
        button.processBlock (buffer, midi);
        expect (collect (midi).empty(), "holding (no state change) must not re-emit a Note On on the next block");
        expectWithinAbsoluteError (cell.last(), 1.0f, 1e-6f, "the cell should keep publishing 1.0 while still held");
    }

    void runReleaseTest()
    {
        ButtonMacroButtonProcessor button;
        SourceValueBlock cell;
        button.setOutputCell (&cell);
        button.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        button.setDown (true);
        button.processBlock (buffer, midi);   // the press block - covered by runPressTest above

        button.setDown (false);
        midi.clear();
        button.processBlock (buffer, midi);

        expectWithinAbsoluteError (cell.last(), 0.0f, 1e-6f, "releasing should publish 0.0 back into the Control Out cell");

        const auto events = collect (midi);
        expectEquals ((int) events.size(), 1, "releasing should emit exactly one MIDI event this block");
        if (events.size() == 1)
        {
            expect (! events[0].isNoteOn, "the emitted event should be a Note Off");
            expectEquals (events[0].samplePosition, 0, "the Note Off should land at sample offset 0");
            expectEquals (events[0].pitch, 60, "the Note Off should target the same fixed pitch (60) as the Note On");
        }

        // Staying released across a second block must not re-fire the Note
        // Off either.
        midi.clear();
        button.processBlock (buffer, midi);
        expect (collect (midi).empty(), "staying released (no state change) must not re-emit a Note Off");
    }

};

static ButtonMacroButtonProcessorTests buttonMacroButtonProcessorTests;

} // namespace loom
