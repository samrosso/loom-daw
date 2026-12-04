#include "LevelTapProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

/**
    Focused, isolated tests for LevelTapProcessor's per-channel RMS and
    MIDI note-number tracking (added for the canvas Signal Field
    background - see GraphModel::getEdgeRmsLeft/getEdgeRmsRight/
    getEdgeMidiNote). Drives the processor directly rather than through a
    full GraphModel graph - GraphModelTests.cpp's runMeterNodePassthroughTest/
    runOscillatorFmInSumsStereoSourceTest already cover the live-graph
    wiring half (both channels reaching the tap); this file only needs to
    prove the tap's own atomics behave correctly given a buffer/MidiBuffer,
    which needs no graph at all.
*/
class LevelTapProcessorTests final : public juce::UnitTest
{
public:
    LevelTapProcessorTests() : juce::UnitTest ("LevelTapProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Audio mode tracks per-channel RMS independently, not one worst-channel figure");
        runStereoRmsTest();

        beginTest ("Midi mode records the triggered note's pitch, and it survives the level's own decay");
        runMidiNoteNumberSurvivesDecayTest();

        beginTest ("Audio mode: a high tone reads a higher dominant-tone estimate than a low tone");
        runDominantToneLowVsHighTest();

        beginTest ("Audio mode tracks per-channel peak independently, not one worst-channel figure, with the "
                   "same instant-attack/~300ms-release ballistics as getLevel()");
        runPerChannelPeakTest();

        beginTest ("Audio mode skips a block holding NaN/Inf instead of keeping NaN readings forever");
        runNonFiniteBlockTest();
    }

private:
    void runNonFiniteBlockTest()
    {
        LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2, true);
        tap.prepareToPlay (44100.0, 512);
        juce::MidiBuffer midi;

        juce::AudioBuffer<float> bad (2, 512);
        bad.clear();
        bad.setSample (0, 10, std::numeric_limits<float>::quiet_NaN());
        bad.setSample (1, 20, std::numeric_limits<float>::infinity());
        tap.processBlock (bad, midi);

        juce::AudioBuffer<float> good (2, 512);
        for (int i = 0; i < good.getNumSamples(); ++i)
        {
            good.setSample (0, i, 0.5f);
            good.setSample (1, i, 0.25f);
        }
        for (int block = 0; block < 4; ++block)
            tap.processBlock (good, midi);

        for (const auto v : { tap.getLevel(), tap.getRmsLevel(), tap.getRmsLeft(), tap.getRmsRight(),
                              tap.getPeakLeft(), tap.getPeakRight(), tap.getTruePeakLeft(), tap.getTruePeakRight() })
            expect (std::isfinite (v), "every reading stays finite after a NaN/Inf block");
        expect (tap.getRmsLeft() > 0.0f, "readings resume with the next good block");
    }

    void runStereoRmsTest()
    {
        LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2);
        tap.prepareToPlay (44100.0, 512);

        constexpr float leftValue = 0.2f;
        constexpr float rightValue = 0.8f;
        juce::AudioBuffer<float> buffer (2, 512);
        buffer.clear();
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, leftValue);
            buffer.setSample (1, i, rightValue);
        }
        juce::MidiBuffer midi;

        // Enough blocks for the ~300ms RMS EMA to settle near the true
        // constant value, not just its first-block partial rise - same
        // margin GraphModelTests.cpp's own level-tap tests use.
        for (int i = 0; i < 40; ++i)
            tap.processBlock (buffer, midi);

        expectWithinAbsoluteError (tap.getRmsLeft(), leftValue, 0.02f,
                                   "left channel's own RMS should settle near its true constant value");
        expectWithinAbsoluteError (tap.getRmsRight(), rightValue, 0.02f,
                                   "right channel's own RMS should settle near its true constant value, "
                                   "independent of the left channel's");
        expectWithinAbsoluteError (tap.getRmsLevel(), rightValue, 0.02f,
                                   "the existing worst-channel-wins getRmsLevel() must stay unaffected by "
                                   "adding the per-channel readouts");
    }

    void runMidiNoteNumberSurvivesDecayTest()
    {
        LevelTapProcessor tap (LevelTapProcessor::Mode::Midi, 0);
        tap.prepareToPlay (44100.0, 512);

        expectEquals (tap.getLastNoteNumber(), -1, "no note seen yet should read as -1, not note 0");

        juce::AudioBuffer<float> emptyBuffer (0, 512);
        juce::MidiBuffer noteOn;
        noteOn.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 102), 0);   // velocity ~0.8
        tap.processBlock (emptyBuffer, noteOn);

        expectWithinAbsoluteError (tap.getLevel(), 0.8f, 0.02f, "level should jump to the note-on's velocity");
        expectEquals (tap.getLastNoteNumber(), 60, "lastNoteNumber should record the triggering note");

        // Several silent blocks so the level decays well below its peak -
        // the note number must NOT decay or reset alongside it (see
        // LevelTapProcessor.h's own doc comment on staleness handling: a
        // consumer is expected to treat the note as stale once level itself
        // has decayed, not to have this class blank it out).
        juce::MidiBuffer silence;
        for (int i = 0; i < 40; ++i)
            tap.processBlock (emptyBuffer, silence);

        expect (tap.getLevel() < 0.1f, "level should have decayed well below its peak after 40 silent blocks");
        expectEquals (tap.getLastNoteNumber(), 60,
                      "lastNoteNumber should still report the last real note, unaffected by level's own decay");
    }

    void runDominantToneLowVsHighTest()
    {
        auto readSteadyTone = [] (float freqHz)
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 1);
            constexpr double sampleRate = 48000.0;
            constexpr int blockSize = 512;
            tap.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (1, blockSize);
            juce::MidiBuffer midi;
            double phase = 0.0;
            const double delta = 2.0 * juce::MathConstants<double>::pi * freqHz / sampleRate;

            for (int block = 0; block < 30; ++block)
            {
                for (int n = 0; n < blockSize; ++n)
                {
                    buffer.setSample (0, n, 0.5f * static_cast<float> (std::sin (phase)));
                    phase += delta;
                }
                tap.processBlock (buffer, midi);
            }
            return tap.getDominantTone();
        };

        const float lo = readSteadyTone (100.0f);
        const float hi = readSteadyTone (4000.0f);

        expect (lo >= 0.0f && lo <= 1.0f, "a 100 Hz tone's estimate must stay in [0, 1]");
        expect (hi >= 0.0f && hi <= 1.0f, "a 4 kHz tone's estimate must stay in [0, 1]");
        expect (hi > lo + 0.2f, "a 4 kHz tone must read clearly brighter than a 100 Hz tone");
    }

    void runPerChannelPeakTest()
    {
        LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2);
        tap.prepareToPlay (44100.0, 512);

        constexpr float leftValue = 0.3f;
        constexpr float rightValue = 0.9f;
        juce::AudioBuffer<float> buffer (2, 512);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, leftValue);
            buffer.setSample (1, i, rightValue);
        }
        juce::MidiBuffer midi;
        tap.processBlock (buffer, midi);

        expectWithinAbsoluteError (tap.getPeakLeft(), leftValue, 0.001f,
                                   "left channel's own peak should read its true instantaneous value on the "
                                   "very first block (instant attack)");
        expectWithinAbsoluteError (tap.getPeakRight(), rightValue, 0.001f,
                                   "right channel's own peak should read independently of the left channel's");
        expectWithinAbsoluteError (tap.getLevel(), rightValue, 0.001f,
                                   "the existing worst-channel getLevel() must stay unaffected by adding "
                                   "per-channel peaks");
    }

};

static LevelTapProcessorTests levelTapProcessorTests;

} // namespace loom
