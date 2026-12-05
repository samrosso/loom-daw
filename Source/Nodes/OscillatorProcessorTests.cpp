#include "OscillatorProcessor.h"

#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cmath>
#include <cstring>

namespace loom
{
namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    int countZeroCrossings (const juce::AudioBuffer<float>& buffer, int channel = 0)
    {
        int crossings = 0;
        float prev = buffer.getSample (channel, 0);

        for (int i = 1; i < buffer.getNumSamples(); ++i)
        {
            const float cur = buffer.getSample (channel, i);
            if ((prev < 0.0f && cur >= 0.0f) || (prev >= 0.0f && cur < 0.0f))
                ++crossings;
            prev = cur;
        }

        return crossings;
    }

    bool allFiniteAndBounded (const juce::AudioBuffer<float>& buffer, float limit = 1.5f)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            const auto* data = buffer.getReadPointer (ch);
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                if (! std::isfinite (data[i]) || std::abs (data[i]) > limit)
                    return false;
        }
        return true;
    }
}

/** OscillatorProcessor driven directly, without a graph. */
class OscillatorProcessorTests final : public juce::UnitTest
{
public:
    OscillatorProcessorTests() : juce::UnitTest ("OscillatorProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("with no note triggered, output is silent, not a crash");
        runNoNoteTest();

        beginTest ("every waveform stays finite and bounded");
        runAllWaveformsBoundedTest();

        beginTest ("a note an octave up produces roughly double the zero-crossings, for every waveform");
        runPitchAccuracyTest();

        beginTest ("two simultaneous notes mix (polyphony)");
        runPolyphonyTest();

        beginTest ("a note-off and a later same-pitch note-on within one block apply at their own sample offsets");
        runSampleAccurateMidiTimingTest();

        beginTest ("wired into a real AudioProcessorGraph, processBlock still renders audio");
        runGraphIntegrationTest();

        beginTest ("a pitch far above Nyquist stays finite and bounded, for every waveform");
        runPitchAboveNyquistStaysBoundedTest();

        beginTest ("the block render path is bit-identical to the per-sample loop");
        runRenderPathParityTest();

        beginTest ("overhaul: the block render path stays bit-identical with Spread, Blend, layers and Drift");
        runOverhaulParityTest();
    }

private:
    static void triggerAndSettle (OscillatorProcessor& processor, juce::AudioBuffer<float>& buffer, int note,
                                   int settleBlocks = 5)
    {
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        for (int i = 0; i < settleBlocks; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }
    }

    void runNoNoteTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        buffer.clear();
        processor.processBlock (buffer, midi);

        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "no note triggered should render silence, not garbage or NaN");
    }

    void runAllWaveformsBoundedTest()
    {
        // All waveforms; Custom uses the default curve.
        for (int wave = 0; wave <= 5; ++wave)
        {
            OscillatorProcessor processor;
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::waveformParamId, (float) wave);
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 69, 0);

            expect (allFiniteAndBounded (buffer),
                    "waveform " + juce::String (wave) + " must stay finite and reasonably bounded");
        }
    }

    void runPitchAccuracyTest()
    {
        // Noise has no meaningful pitch.
        for (int wave = 0; wave <= 3; ++wave)
        {
            auto renderNote = [&] (int note)
            {
                OscillatorProcessor processor;
                processor.prepareToPlay (sampleRate, blockSize);
                processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
                processor.setParamValue (OscillatorProcessor::waveformParamId, (float) wave);
                processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);

                juce::AudioBuffer<float> buffer (2, blockSize);
                triggerAndSettle (processor, buffer, note, 2);
                return buffer;
            };

            const auto atA4 = renderNote (69);          // A4, 440Hz
            const auto anOctaveUp = renderNote (69 + 12); // A5, 880Hz

            const auto crossingsAtA4 = countZeroCrossings (atA4);
            const auto crossingsAnOctaveUp = countZeroCrossings (anOctaveUp);

            expect (crossingsAtA4 > 0, "waveform " + juce::String (wave) + " at A4 should be oscillating, not silent");
            expectWithinAbsoluteError ((float) crossingsAnOctaveUp, (float) crossingsAtA4 * 2.0f,
                                       (float) crossingsAtA4 * 0.15f + 2.0f,
                                       "waveform " + juce::String (wave)
                                           + ": a note an octave up should have ~2x the zero-crossings");
        }
    }

    void runPolyphonyTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Let the gain ramp settle before triggering anything.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        midi.addEvent (juce::MidiMessage::noteOn (1, 67, (juce::uint8) 127), 0);

        buffer.clear();
        processor.processBlock (buffer, midi);

        expect (buffer.getMagnitude (0, blockSize) > 0.05f,
                "two simultaneous notes should render audible, non-silent output");
    }

    void runSampleAccurateMidiTimingTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 0.5f);   // ~22 samples to fully decay at 44.1kHz

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Note already sustaining before this block's events.
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        midi.addEvent (juce::MidiMessage::noteOff (1, 69), 10);
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 300);

        buffer.clear();
        processor.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 100), 0.0f, 0.02f,
                                   "the old voice should have fully released well before the new note-on, not "
                                   "kept sounding straight through the gap between the two events");

        // Check shortly after the offset, not at it.
        bool audibleShortlyAfter = false;
        for (int i = 305; i < 340; ++i)
            if (std::abs (buffer.getSample (0, i)) > 0.05f)
                audibleShortlyAfter = true;

        expect (audibleShortlyAfter, "the new note-on must speak starting at its own sample offset, not stay silent");
    }

    void runGraphIntegrationTest()
    {
        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        auto* oscNode = graph.addNode (std::make_unique<OscillatorProcessor>()).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        // MIDI only reaches nodes wired to MIDI input.
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();

        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { oscNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { oscNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });

        auto* oscProcessor = dynamic_cast<OscillatorProcessor*> (oscNode->getProcessor());
        expect (oscProcessor != nullptr, "graph node should hold a real OscillatorProcessor");
        oscProcessor->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        oscProcessor->setParamValue (OscillatorProcessor::attackParamId, 0.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);

        buffer.clear();
        graph.processBlock (buffer, midi);

        expect (buffer.getMagnitude (0, blockSize) > 0.05f,
                "processBlock() should still render audible audio when driven through a real AudioProcessorGraph");
    }

    // Pitch above Nyquist must stay finite.
    void runPitchAboveNyquistStaysBoundedTest()
    {
        for (int wave = 0; wave <= 5; ++wave)
        {
            OscillatorProcessor processor;
            processor.setParamValue (OscillatorProcessor::coarseTuneParamId, 24.0f);
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (OscillatorProcessor::waveformParamId, (float) wave);
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 127, 20);

            expect (allFiniteAndBounded (buffer, 4.0f),
                    "waveform " + juce::String (wave) + " must stay finite and bounded above Nyquist (magnitude "
                    + juce::String (buffer.getMagnitude (0, blockSize), 3) + ")");
        }
    }

    // Block path and per-sample loop must match bit for bit.
    void runRenderPathParityTest()
    {
        constexpr int parityBlock = 256;
        int mismatchedBlocks = 0;
        int blocksCompared = 0;
        bool sawSound = false;
        juce::String firstMismatch;
        int lastWaveLogged = -1;

        // Noise is left out: randomly seeded.
        for (int wave : { 0, 1, 2, 3, 5 })
            for (int unison : { 1, 3, 7 })
            {
                OscillatorProcessor fast, reference;
                reference.setForceGeneralRenderPathForTests (true);

                auto both = [&] (uint32_t paramId, float value)
                {
                    fast.setParamValue (paramId, value);
                    reference.setParamValue (paramId, value);
                };

                fast.prepareToPlay (sampleRate, parityBlock);
                reference.prepareToPlay (sampleRate, parityBlock);

                both (OscillatorProcessor::waveformParamId, (float) wave);
                both (OscillatorProcessor::unisonVoicesParamId, (float) unison);
                both (OscillatorProcessor::unisonDetuneParamId, 30.0f);
                both (OscillatorProcessor::attackParamId, 3.0f);
                both (OscillatorProcessor::decayParamId, 20.0f);
                both (OscillatorProcessor::sustainParamId, 0.6f);
                both (OscillatorProcessor::releaseParamId, 15.0f);

                juce::Random rng (1000 + wave * 10 + unison);
                juce::AudioBuffer<float> a (2, parityBlock), b (2, parityBlock);
                juce::MidiBuffer midi;

                for (int block = 0; block < 120; ++block)
                {
                    midi.clear();

                    // More notes than voices, forcing steals.
                    int offset = 0;
                    for (int e = rng.nextInt (4); e > 0 && offset < parityBlock; --e)
                    {
                        offset += rng.nextInt (parityBlock / 2);
                        if (offset >= parityBlock)
                            break;
                        const int note = 40 + 5 * rng.nextInt (12);
                        if (rng.nextFloat() < 0.6f)
                            midi.addEvent (juce::MidiMessage::noteOn (1, note, 0.3f + 0.7f * rng.nextFloat()), offset);
                        else
                            midi.addEvent (juce::MidiMessage::noteOff (1, note), offset);
                    }
                    if (block % 37 == 36)
                        midi.addEvent (juce::MidiMessage::allNotesOff (1), 17);

                    // Knob moves, so smoothers are mid-ramp.
                    if (block % 5 == 0)  both (OscillatorProcessor::gainParamId, -20.0f + 20.0f * rng.nextFloat());
                    if (block % 7 == 0)  both (OscillatorProcessor::panParamId, rng.nextFloat() * 2.0f - 1.0f);
                    if (block % 9 == 0)  both (OscillatorProcessor::pulseWidthParamId, 0.1f + 0.8f * rng.nextFloat());
                    if (block % 11 == 0) both (OscillatorProcessor::coarseTuneParamId, (float) (rng.nextInt (25) - 12));
                    if (block % 13 == 0) both (OscillatorProcessor::fineTuneParamId, rng.nextFloat() * 100.0f - 50.0f);
                    if (block % 17 == 0) both (OscillatorProcessor::unisonDetuneParamId, rng.nextFloat() * 60.0f);
                    if (block % 23 == 0) both (OscillatorProcessor::resetPhaseParamId, (float) rng.nextInt (2));

                    a.clear();
                    b.clear();
                    fast.processBlock (a, midi);
                    reference.processBlock (b, midi);

                    ++blocksCompared;
                    sawSound = sawSound || a.getMagnitude (0, parityBlock) > 0.01f;
                    for (int ch = 0; ch < 2; ++ch)
                        if (std::memcmp (a.getReadPointer (ch), b.getReadPointer (ch), sizeof (float) * (size_t) parityBlock) != 0)
                        {
                            if (firstMismatch.isEmpty() || lastWaveLogged != wave)
                            {
                                int idx = 0;
                                while (a.getSample (ch, idx) == b.getSample (ch, idx)) ++idx;
                                juce::String ev;
                                for (const auto m : midi) ev << (m.getMessage().isNoteOn() ? "on" : "off") << m.getMessage().getNoteNumber() << "@" << m.samplePosition << " ";
                                firstMismatch << " [wave " << wave << " unison " << unison << " block " << block << " ch " << ch
                                              << " sample " << idx << " fast " << juce::String (a.getSample (ch, idx), 9)
                                              << " ref " << juce::String (b.getSample (ch, idx), 9) << " midi: " << ev << "]";
                                lastWaveLogged = wave;
                            }
                            ++mismatchedBlocks;
                            break;
                        }
                }
            }

        expect (sawSound, "sanity check: the parity run should actually make sound");
        expectEquals (mismatchedBlocks, 0, "the block render path must be bit-identical to the per-sample loop ("
                                           + juce::String (blocksCompared) + " blocks compared)" + firstMismatch);
    }

    // --- Overhaul -----------------------------------------------------------

    using O = OscillatorProcessor;

    void runOverhaulParityTest()
    {
        constexpr int parityBlock = 256;
        int mismatchedBlocks = 0;
        int blocksCompared = 0;
        bool sawStereo = false;
        juce::String firstMismatch;

        // 0: Spread/Blend only, 1: mono layers only, 2: both, plus Drift.
        for (int config = 0; config < 3; ++config)
            for (int wave : { 0, 2, 3, 5 })
            {
                OscillatorProcessor fast, reference;
                reference.setForceGeneralRenderPathForTests (true);

                auto both = [&] (uint32_t paramId, float value)
                {
                    fast.setParamValue (paramId, value);
                    reference.setParamValue (paramId, value);
                };

                fast.prepareToPlay (sampleRate, parityBlock);
                reference.prepareToPlay (sampleRate, parityBlock);

                both (O::waveformParamId, (float) wave);
                both (O::unisonVoicesParamId, 5.0f);
                both (O::unisonDetuneParamId, 30.0f);
                both (O::attackParamId, 3.0f);
                both (O::decayParamId, 20.0f);
                both (O::sustainParamId, 0.6f);
                both (O::releaseParamId, 15.0f);
                both (O::detuneCurveParamId, 1.0f);

                const bool weighted = config != 1;
                const bool layered = config != 0;
                if (weighted)
                {
                    both (O::unisonSpreadParamId, 0.7f);
                    both (O::unisonBlendParamId, 0.3f);
                }
                if (layered)
                {
                    both (O::bWaveformParamId, wave == 3 ? 2.0f : 3.0f);
                    both (O::bCoarseParamId, 7.0f);
                    both (O::abMixParamId, 0.4f);
                    both (O::ringParamId, 0.25f);
                    both (O::subLevelParamId, -6.0f);
                    both (O::subShapeParamId, 1.0f);
                }
                if (config == 2)
                    both (O::driftParamId, 0.6f);

                juce::Random rng (77 + wave * 10 + config);
                juce::AudioBuffer<float> a (2, parityBlock), b (2, parityBlock);
                juce::MidiBuffer midi;

                for (int block = 0; block < 100; ++block)
                {
                    midi.clear();
                    int offset = 0;
                    for (int e = rng.nextInt (4); e > 0 && offset < parityBlock; --e)
                    {
                        offset += rng.nextInt (parityBlock / 2);
                        if (offset >= parityBlock)
                            break;
                        const int note = 40 + 5 * rng.nextInt (12);
                        if (rng.nextFloat() < 0.6f)
                            midi.addEvent (juce::MidiMessage::noteOn (1, note, 0.3f + 0.7f * rng.nextFloat()), offset);
                        else
                            midi.addEvent (juce::MidiMessage::noteOff (1, note), offset);
                    }

                    // Move non-pitch stages, keeping the block path.
                    if (weighted && block % 6 == 0) both (O::unisonSpreadParamId, rng.nextFloat());
                    if (weighted && block % 7 == 0) both (O::unisonBlendParamId, rng.nextFloat());
                    if (layered && block % 5 == 0)  both (O::abMixParamId, rng.nextFloat());
                    if (layered && block % 9 == 0)  both (O::ringParamId, rng.nextFloat());
                    if (layered && block % 11 == 0) both (O::subLevelParamId, -30.0f + 30.0f * rng.nextFloat());
                    if (block % 13 == 0)            both (O::panParamId, rng.nextFloat() * 2.0f - 1.0f);

                    a.clear();
                    b.clear();
                    fast.processBlock (a, midi);
                    reference.processBlock (b, midi);

                    ++blocksCompared;
                    for (int i = 0; i < parityBlock && ! sawStereo; ++i)
                        sawStereo = std::abs (a.getSample (0, i) - a.getSample (1, i)) > 0.01f && weighted;

                    for (int ch = 0; ch < 2; ++ch)
                        if (std::memcmp (a.getReadPointer (ch), b.getReadPointer (ch), sizeof (float) * (size_t) parityBlock) != 0)
                        {
                            if (firstMismatch.isEmpty())
                            {
                                int idx = 0;
                                while (a.getSample (ch, idx) == b.getSample (ch, idx)) ++idx;
                                firstMismatch << " [config " << config << " wave " << wave << " block " << block << " ch " << ch
                                              << " sample " << idx << " fast " << juce::String (a.getSample (ch, idx), 9)
                                              << " ref " << juce::String (b.getSample (ch, idx), 9) << "]";
                            }
                            ++mismatchedBlocks;
                            break;
                        }
                }
            }

        expect (sawStereo, "sanity check: Spread should make the parity run stereo");
        expectEquals (mismatchedBlocks, 0, "the block render path must stay bit-identical ("
                                           + juce::String (blocksCompared) + " blocks compared)" + firstMismatch);
    }
};

static OscillatorProcessorTests oscillatorProcessorTests;

} // namespace loom
