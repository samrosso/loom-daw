#include "AudioLoopProcessor.h"
#include "BarQuantizedStart.h"
#include "CurveLfoProcessor.h"
#include "LfoProcessor.h"
#include "MidiRecorderProcessor.h"
#include "NoiseModulatorProcessor.h"
#include "PianoRollProcessor.h"
#include "PlayheadJumpDetector.h"
#include "ResamplerProcessor.h"
#include "SequencerProcessor.h"
#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <memory>

namespace loom
{

namespace
{
    constexpr double sampleRate = 800.0;   // 800 samples a beat at 60 BPM, see PianoRollProcessorTests.cpp
    constexpr int blockSize = 200;         // a quarter beat
    constexpr double bpm = 60.0;

    void setUpTransport (TransportState& t)
    {
        t.setSampleRate (sampleRate);
        t.setTempo (bpm);
        t.play();
    }

    // A seek exactly as LoomAudioEngine applies it, between two blocks.
    void jumpTo (TransportState& t, double beats)
    {
        t.requestSeekBeats (beats);
        t.applyPendingSeek();
    }

    bool hasNoteOffAt (const juce::MidiBuffer& midi, int pitch, int sample)
    {
        for (const auto m : midi)
            if (m.getMessage().isNoteOff() && m.getMessage().getNoteNumber() == pitch && m.samplePosition == sample)
                return true;
        return false;
    }
}

/**
    Arrangement panel, phase 1: the held-state audit. Every ppq-driven
    processor whose state could hang or drift after a backward or forward
    jump of the transport clock gets one regression test here, next to
    the PlayheadJumpDetector that drives each fix. Each test fails on the
    pre-fix code.
*/
class TransportJumpTests final : public juce::UnitTest
{
public:
    TransportJumpTests() : juce::UnitTest ("TransportJump", "Loom") {}

    void runTest() override
    {
        beginTest ("PlayheadJumpDetector fires on a seek, never on continuous play, a tempo change, or Play after Stop");
        runDetectorTest();

        beginTest ("PianoRoll: a jump releases a note whose note-off was skipped");
        runPianoRollTest();

        beginTest ("Sequencer: a jump releases the sounding step");
        runSequencerReleaseTest();

        beginTest ("Lfo, CurveLfo, NoiseModulator: a jump re-locks the synced phase to the new position");
        runModulatorPhaseTest<LfoProcessor>();
        runModulatorPhaseTest<CurveLfoProcessor>();
        runModulatorPhaseTest<NoiseModulatorProcessor>();

        beginTest ("Lfo, CurveLfo, NoiseModulator: a user edit of the synced Rate or Sync re-locks, modulation does not");
        runModulatorRelockTest<LfoProcessor>();
        runModulatorRelockTest<CurveLfoProcessor>();
        runModulatorRelockTest<NoiseModulatorProcessor>();

        beginTest ("Resampler: a jump while capturing cuts the running segment at the jump");
        runResamplerTest();
    }

private:
    void runDetectorTest()
    {
        TransportState t;
        setUpTransport (t);
        PlayheadJumpDetector detector;

        expect (! detector.update (t.getPosition(), blockSize), "the first block is never a jump");
        t.advance (blockSize);
        expect (! detector.update (t.getPosition(), blockSize), "continuous play is not a jump");
        t.advance (blockSize);

        t.setTempo (90.0);
        expect (! detector.update (t.getPosition(), blockSize), "a tempo change keeps the sample clock continuous");
        t.advance (blockSize);

        jumpTo (t, 0.0);
        expect (detector.update (t.getPosition(), blockSize), "a seek is a jump");
        t.advance (blockSize);

        t.stop();
        expect (! detector.update (t.getPosition(), blockSize));
        jumpTo (t, 8.0);
        t.play();
        expect (! detector.update (t.getPosition(), blockSize), "Play after a stopped seek is a fresh start, not a jump");
    }

    void runPianoRollTest()
    {
        TransportState t;
        setUpTransport (t);
        PianoRollProcessor proc;
        proc.setPlayHead (&t);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern ({ { 60, 1.0, 2.0, 1.0f } }, 8.0);   // on at beat 1, off at beat 3

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        // Render up to beat 2: the note is on, its off is still ahead.
        for (int i = 0; i < 8; ++i)
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            t.advance (blockSize);
        }

        jumpTo (t, 0.0);
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (hasNoteOffAt (midi, 60, 0), "the jump must release the note whose off it skipped");
    }

    void runSequencerReleaseTest()
    {
        TransportState t;
        setUpTransport (t);
        SequencerProcessor proc;
        proc.setPlayHead (&t);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setPattern ({ { 60, 0.0, 2.0, 1.0f } }, 4.0);

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        int pitch = -1;

        for (int i = 0; i < 4; ++i)   // up to beat 1, mid-gate
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            for (const auto m : midi)
                if (m.getMessage().isNoteOn())
                    pitch = m.getMessage().getNoteNumber();
            t.advance (blockSize);
        }

        expect (pitch >= 0, "the step must have started");

        jumpTo (t, 3.0);   // past the gate's own off at beat 2, before the next step
        midi.clear();
        proc.processBlock (buffer, midi);
        expect (hasNoteOffAt (midi, pitch, 0), "the jump must close the step whose off it skipped");
    }

    template <typename Modulator>
    void runModulatorPhaseTest()
    {
        TransportState t;
        setUpTransport (t);
        Modulator proc;
        proc.setPlayHead (&t);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (Modulator::syncEnabledParamId, 1.0f);
        proc.setParamValue (Modulator::syncDivisionParamId, 4.0f);   // one cycle every 4 beats

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < 8; ++i)   // two beats: phase 0.5
        {
            midi.clear();   // Noise's Gate Out would come back as a retrigger
            proc.processBlock (buffer, midi);
            t.advance (blockSize);
        }

        jumpTo (t, 1.0);
        midi.clear();
        proc.processBlock (buffer, midi);

        // Beat 1 plus one quarter-beat block: 1.25 / 4.
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), 1.25 / 4.0, 0.02,
                                   "after a jump the phase must match the new position");
    }

    // SyncRelock.h: a user edit of the synced Rate re-locks the phase to
    // ppq / length, crossfaded from the last output; a modulated Rate moving
    // with its base value untouched keeps integrating; flipping Sync re-locks.
    template <typename Modulator>
    void runModulatorRelockTest()
    {
        TransportState t;
        setUpTransport (t);
        Modulator proc;
        auto cell = std::make_unique<SourceValueBlock>();
        std::atomic<float> baseCell { 1.0f };
        proc.setOutputCell (cell.get());
        proc.setRateBaseCell (&baseCell);
        proc.setPlayHead (&t);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (Modulator::syncEnabledParamId, 1.0f);
        proc.setParamValue (Modulator::syncDivisionParamId, 1.0f);   // one cycle a beat

        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        const auto runBlock = [&]
        {
            midi.clear();
            proc.processBlock (buffer, midi);
            t.advance (blockSize);
        };
        const auto beatNow = [&] { return t.getPosition()->getPpqPosition().orFallback (0.0); };
        const auto wrap = [] (double p) { return p - std::floor (p); };

        for (int i = 0; i < 10; ++i)   // 2.5 beats
            runBlock();

        // An unmodulated edit: re-lock to (2.5 + 0.25) / 4, not 0.5 + 0.25 / 4.
        const float before = cell->samples[(size_t) blockSize - 1];
        proc.setParamValue (Modulator::syncDivisionParamId, 4.0f);
        runBlock();
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), 2.75 / 4.0, 0.01, "a Rate edit re-locks to the grid");
        expectWithinAbsoluteError (cell->samples[0], before, 1.0e-5f, "the re-lock starts from the last output");

        // Modulated: the delivered length moves, the base value does not.
        baseCell.store (4.0f);
        proc.setParamModulated (Modulator::syncDivisionParamId, 1);
        runBlock();
        const double integrated = (double) proc.getCurrentPhase();
        proc.setParamValue (Modulator::syncDivisionParamId, 2.0f);
        runBlock();
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), wrap (integrated + 0.25 / 2.0), 0.01,
                                   "modulation moving the Rate keeps integrating");

        // A knob edit while modulated writes the base value: re-lock.
        baseCell.store (8.0f);
        proc.setParamValue (Modulator::syncDivisionParamId, 8.0f);
        const double editBeat = beatNow();
        runBlock();
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), wrap ((editBeat + 0.25) / 8.0), 0.01,
                                   "a base-value edit under modulation re-locks");

        // Detaching the route resyncs without re-locking.
        proc.setParamModulated (Modulator::syncDivisionParamId, 0);
        runBlock();
        const double detached = (double) proc.getCurrentPhase();
        runBlock();
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), wrap (detached + 0.25 / 8.0), 0.01,
                                   "removing modulation alone never re-locks");

        // Sync off, a block, Sync on: the toggle re-locks to the grid.
        proc.setParamValue (Modulator::syncEnabledParamId, 0.0f);
        runBlock();
        proc.setParamValue (Modulator::syncEnabledParamId, 1.0f);
        const double toggleBeat = beatNow();
        runBlock();
        expectWithinAbsoluteError ((double) proc.getCurrentPhase(), wrap ((toggleBeat + 0.25) / 8.0), 0.01,
                                   "turning Sync on re-locks to the grid");
    }

    void runResamplerTest()
    {
        constexpr double rate = 44100.0;
        constexpr int block = 512;

        TransportState t;
        t.setSampleRate (rate);
        t.setTempo (60.0);
        t.play();

        ResamplerCaptureProcessor proc (std::make_shared<ResamplerState>());
        proc.setPlayHead (&t);
        proc.prepareToPlay (rate, block);
        proc.setParamValue (ResamplerCaptureProcessor::lengthParamId, 1.0f);   // 1 bar
        proc.setParamValue (ResamplerCaptureProcessor::armParamId, 1.0f);

        juce::AudioBuffer<float> buffer (2, block);
        juce::MidiBuffer midi;

        using Event = ResamplerCaptureProcessor::CaptureEvent;
        auto countSegments = [] (const std::vector<Event>& events)
        {
            int n = 0;
            for (const auto& e : events)
                if (e.type == Event::Type::Segment)
                    ++n;
            return n;
        };

        int segments = 0;
        for (int i = 0; i < 100; ++i)   // about a quarter of a bar
        {
            buffer.clear();
            proc.processBlock (buffer, midi);
            t.advance (block);
            segments += countSegments (proc.drainEvents());
        }
        expectEquals (segments, 0, "no bar line crossed yet");

        jumpTo (t, 0.0);
        buffer.clear();
        proc.processBlock (buffer, midi);
        const auto events = proc.drainEvents();
        expectEquals (countSegments (events), 1, "the jump must close the running segment");
        for (const auto& e : events)
            if (e.type == Event::Type::Segment)
                expectEquals ((int) e.endAbs, 100 * block, "cut exactly at the jump");
    }
};

static TransportJumpTests transportJumpTests;

} // namespace loom
