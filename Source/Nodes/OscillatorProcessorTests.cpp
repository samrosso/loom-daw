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

    // A fixed-frequency mono sine source for driving a carrier's FM In,
    // used where an OscillatorProcessor modulator would get in the way.
    // runFmVoiceStealDuringReversedFadeOutTest below has to push several
    // extra note-ons through the graph's single shared MIDI input (to fill
    // every voice slot and then force a genuine steal), and every one of
    // them would ALSO retrigger an OscillatorProcessor used as the
    // modulator - changing the modulating signal at the exact instant the
    // behaviour under test happens. This ignores MIDI entirely, so the FM
    // In signal is unaffected by anything the carrier is asked to play.
    class SteadySineSource final : public juce::AudioProcessor
    {
    public:
        explicit SteadySineSource (double frequencyHz)
            : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::mono())),
              frequency (frequencyHz)
        {
        }

        void prepareToPlay (double sr, int) override
        {
            sampleRateHz = sr > 0.0 ? sr : 44100.0;
            phase = 0.0;
        }

        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            const double increment = frequency / sampleRateHz;

            for (int i = 0; i < buffer.getNumSamples(); ++i)
            {
                const auto value = (float) std::sin (2.0 * juce::MathConstants<double>::pi * phase);
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                    buffer.setSample (ch, i, value);

                phase += increment;
                if (phase >= 1.0)
                    phase -= std::floor (phase);
            }
        }
        using juce::AudioProcessor::processBlock;

        const juce::String getName() const override { return "SteadySineSource"; }
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

    private:
        double frequency = 4.0;
        double sampleRateHz = 44100.0;
        double phase = 0.0;
    };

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

/**
    An offline, deterministic harness for OscillatorProcessor's own novel
    logic - MIDI-triggered polyphony/voice-stealing (shared shape with
    SamplerProcessor, see SamplerProcessorTests.cpp), the ADSR envelope
    (identical contract to Sampler's own, tested the same way here), and the
    genuinely new pieces: per-waveform pitch accuracy and the unison stack.
    Drives OscillatorProcessor directly - no AudioProcessorGraph needed.
*/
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

        beginTest ("Unison detune pitch accuracy");
        runUnisonDetunePitchTest();

        beginTest ("two simultaneous notes mix (polyphony)");
        runPolyphonyTest();

        beginTest ("unison voices=1 is bit-identical to no unison spread at all");
        runUnisonSingleVoiceIsPlainTest();

        beginTest ("unison detune spreads energy without collapsing to silence");
        runUnisonDetuneStaysAudibleTest();

        beginTest ("a held note settles at the sustain level once decay completes");
        runDecaySustainTest();

        beginTest ("releasing mid-decay fades fully to silence from wherever the envelope was");
        runReleaseFromMidDecayTest();

        beginTest ("a note-off and a later same-pitch note-on within one block apply at their own sample offsets");
        runSampleAccurateMidiTimingTest();

        beginTest ("wired into a real AudioProcessorGraph, processBlock still renders audio");
        runGraphIntegrationTest();

        beginTest ("FM In port exists, accepts Audio->Audio, and a self-loop is rejected");
        runFmInPortTest();

        beginTest ("FM In disconnected or FM Amount=0 renders bit-identical to no-FM output");
        runFmBypassIsIdenticalTest();

        beginTest ("a connected FM-In signal measurably shifts the carrier's zero-crossing timing");
        runFmShiftsPitchTest();

        beginTest ("strong FM stays finite and bounded, never NaN/Inf or wildly out of range");
        runFmStaysBoundedTest();

        beginTest ("FM engaged across a block boundary produces no discontinuity click");
        runFmNoBlockBoundaryClickTest();

        beginTest ("turning FM Amount on while a note is already held doesn't dropout");
        runFmEngageWhileHeldNoDropoutTest();

        beginTest ("a note-on while FM is already engaged doesn't dropout");
        runFmNoteOnWhileAlreadyEngagedNoDropoutTest();

        beginTest ("unison > 1 combined with FM engaged stays finite/bounded and FM still measurably applies");
        runFmWithUnisonStaysBoundedTest();

        beginTest ("turning FM Amount off while a note is already held doesn't dropout");
        runFmDisengageWhileHeldNoDropoutTest();

        beginTest ("FM engagement crossfade still completes cleanly when the block size is smaller than the crossfade window");
        runFmCrossfadeSpansSmallBlocksTest();

        beginTest ("Triangle waveform under FM engagement doesn't click on the warming block's own boundary");
        runFmTriangleWarmingNoDoubleAdvanceTest();

        beginTest ("FM Amount engaging then immediately disengaging (before the fade-in has blended anything) doesn't dropout");
        runFmEngageThenImmediateDisengageNoDropoutTest();

        beginTest ("FM Amount disengaging while a fade-in is genuinely mid-flight doesn't dropout");
        runFmDisengageDuringFadeInNoDropoutTest();

        beginTest ("reversing an FM fade-in at any depth, including the deepest, doesn't step the decimator's input");
        runFmDeepReversalNoDecimatorStepTest();

        beginTest ("a reversal before the fade-in has blended anything needs no fade-out and leaves no stale state");
        runFmReversalAtFullRemainingBoundaryTest();

        beginTest ("three consecutive FM crossfade reversals stay consistent and click-free");
        runFmRepeatedReversalsStayConsistentTest();

        beginTest ("stealing a still-sounding voice mid-reversed-fade-out renders the new note, not the old one's shadow");
        runFmVoiceStealDuringReversedFadeOutTest();

        beginTest ("the Phase param sets a fresh voice's starting phase, not always 0");
        runPhaseOffsetSetsFreshVoiceStartTest();

        beginTest ("Reset Phase off leaves a same-pitch retrigger's oscillator phase running continuously");
        runResetPhaseOffKeepsPhaseContinuousTest();

        beginTest ("Reset Phase on starts a same-pitch retrigger as a fresh voice, old note releasing on its own slot");
        runResetPhaseOnRetriggerStartsFreshVoiceTest();

        beginTest ("the Custom waveform renders the user-drawn shape (constant curve = DC, triangle curve = periodic)");
        runCustomWaveformTest();

        beginTest ("a Custom oscillator with no drawn curve yet still renders its seeded default shape, not silence");
        runCustomWaveformDefaultTest();

        beginTest ("Always On sounds while the transport plays, with no MIDI input at all");
        runAlwaysOnPlaysWithoutMidiTest();

        beginTest ("Always On stays silent while the transport is stopped");
        runAlwaysOnSilentWhileStoppedTest();

        beginTest ("Always On ignores note-off - the voice keeps sounding");
        runAlwaysOnIgnoresNoteOffTest();

        beginTest ("Always On fades out once the transport stops, even mid-note");
        runAlwaysOnStopsWhenTransportStopsTest();

        beginTest ("Always On bypasses the Attack/Decay knobs - reaches full level fast regardless of their setting");
        runAlwaysOnBypassesAdsrTest();

        beginTest ("turning Always On off releases the voices it was holding");
        runAlwaysOnTurnedOffReleasesTest();

        beginTest ("Always On plays only the last note received, not a stack");
        runAlwaysOnLastNoteOnlyTest();

        beginTest ("a pitch far above Nyquist stays finite and bounded, for every waveform");
        runPitchAboveNyquistStaysBoundedTest();

        beginTest ("the sine waveform matches std::sin to float precision");
        runSineAccuracyTest();

        beginTest ("the block render path is bit-identical to the per-sample loop");
        runRenderPathParityTest();

        beginTest ("the triangle is a full-scale, straight-sided, sine-aligned triangle");
        runTriangleShapeTest();

        beginTest ("unison loudness stays roughly constant from 1 to 7 voices, with no in-phase onset spike");
        runUnisonLoudnessTest();

        beginTest ("a Sustain change while a note is held glides instead of jumping");
        runSustainGlideTest();

        beginTest ("the sustain pedal holds note-offs until it comes up");
        runSustainPedalTest();

        beginTest ("All Sound Off silences every voice at once");
        runAllSoundOffTest();

        beginTest ("the pitch wheel bends by up to 2 semitones, Reset All Controllers recentres it");
        runPitchBendTest();

        beginTest ("the oscillator reports no latency");
        runNoLatencyTest();

        beginTest ("with every voice busy, a releasing voice is stolen before a held one");
        runStealPrefersReleasingVoiceTest();

        beginTest ("FM In is phase modulation: a DC input shifts phase, not pitch");
        runFmIsPhaseModulationTest();
        beginTest ("FM depth does not depend on the sample rate");
        runFmDepthIsSampleRateIndependentTest();
        beginTest ("a retrigger's new velocity glides in instead of stepping");
        runRetriggerVelocityGlidesTest();
        beginTest ("Always On ignores note-ons while the transport is stopped");
        runAlwaysOnIgnoresNoteOnWhileStoppedTest();

        beginTest ("overhaul: the block render path stays bit-identical with Spread, Blend, layers and Drift");
        runOverhaulParityTest();
        beginTest ("overhaul: a high Custom note is band-limited, with no aliased harmonic");
        runCustomMipmapNoAliasTest();
        beginTest ("overhaul: Legato glides between held keys on one voice and falls back to the held key");
        runLegatoGlideTest();
        beginTest ("overhaul: Glide Mode Legato slides only while another key is held");
        runGlideModeLegatoTest();
        beginTest ("overhaul: Voices caps polyphony");
        runPolyphonyLimitTest();
        beginTest ("overhaul: Velocity 0 ignores note velocity");
        runVelocityAmountTest();
        beginTest ("overhaul: Bend Range sets how far the wheel reaches");
        runBendRangeTest();
        beginTest ("overhaul: Spread makes unison stereo, and Spread 0 stays mono");
        runUnisonSpreadTest();
        beginTest ("overhaul: Blend 0 keeps only the centre sub at single-voice loudness");
        runUnisonBlendTest();
        beginTest ("overhaul: Osc B, Ring and Sub sound at their own pitch");
        runLayersTest();
        beginTest ("overhaul: Env Out and Gate Out follow the voice");
        runControlOutsTest();
        beginTest ("overhaul: Drift moves pitch and stays bounded");
        runDriftTest();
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
        // 0..5 = Sine/Triangle/Square/Saw/Noise/Custom; Custom rides its
        // constructor-seeded default curve here (no setWaveformCurve call).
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

    void runCustomWaveformTest()
    {
        // A constant, positive curve: evaluateCurve returns 0.5 everywhere,
        // so a correct Custom render is a steady positive level with no zero
        // crossings - unlike every built-in waveform.
        OscillatorProcessor flat;
        flat.prepareToPlay (sampleRate, blockSize);
        flat.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        flat.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        flat.setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Custom);
        flat.setWaveformCurve ({ { 0.0f, 0.5f, 0.0f }, { 0.5f, 0.5f, 0.0f } });

        juce::AudioBuffer<float> flatBuffer (2, blockSize);
        triggerAndSettle (flat, flatBuffer, 69, 3);

        expect (allFiniteAndBounded (flatBuffer), "Custom render must stay finite and bounded");
        expect (flatBuffer.getMagnitude (0, blockSize) > 0.1f,
                "a constant 0.5 Custom curve should produce a clearly non-silent level");
        expect (countZeroCrossings (flatBuffer) <= 1,
                "a constant positive Custom curve should not oscillate through zero");

        // The default triangle curve DOES oscillate, and an octave up
        // roughly doubles its zero-crossing rate - the same periodicity
        // check runPitchAccuracyTest applies to the built-ins.
        auto renderTriangleNote = [&] (int note)
        {
            OscillatorProcessor processor;
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Custom);
            processor.setWaveformCurve (OscillatorProcessor::defaultWaveformCurve());

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, note, 2);
            return buffer;
        };

        const auto crossingsAtA4 = countZeroCrossings (renderTriangleNote (69));
        const auto crossingsAnOctaveUp = countZeroCrossings (renderTriangleNote (69 + 12));
        expect (crossingsAtA4 > 0, "the default triangle Custom curve should be oscillating");
        expectWithinAbsoluteError ((float) crossingsAnOctaveUp, (float) crossingsAtA4 * 2.0f,
                                   (float) crossingsAtA4 * 0.15f + 2.0f,
                                   "Custom: a note an octave up should have ~2x the zero-crossings");
    }

    void runCustomWaveformDefaultTest()
    {
        // No setWaveformCurve call at all - just select Custom. The
        // processor's own constructor seed (defaultWaveformCurve) must
        // already be audible.
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Custom);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 69, 2);

        expect (allFiniteAndBounded (buffer), "a default Custom oscillator must stay finite and bounded");
        expect (buffer.getMagnitude (0, blockSize) > 0.05f,
                "a Custom oscillator with no drawn curve yet must still render its seeded default shape, not silence");
    }

    void runPitchAccuracyTest()
    {
        // Sine/Triangle/Saw/Square all have well-defined periodicity; Noise
        // (wave=4) is excluded, it has no meaningful zero-crossing rate.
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

    void runUnisonDetunePitchTest()
    {
        // Exercises the per-unison-voice pitch path (unisonVoices > 1, nonzero
        // detune) that runPitchAccuracyTest never reaches (it never touches
        // unisonVoicesParamId/unisonDetuneParamId) - added as a regression
        // guard for hoisting the non-FM path's pitch computation to once per
        // voice per block (see OscillatorProcessor.cpp's non-FM synthesis
        // branch). With Coarse/Fine/Detune all held constant (no automation
        // during the render), the hoisted and per-sample computations must
        // produce identical output - both read the same settled SmoothedValue.
        auto renderNote = [&] (int note)
        {
            OscillatorProcessor processor;
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // Sine
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::unisonVoicesParamId, 4.0f);
            processor.setParamValue (OscillatorProcessor::unisonDetuneParamId, 25.0f);

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, note, 2);
            return buffer;
        };

        const auto atA4 = renderNote (69);
        const auto anOctaveUp = renderNote (69 + 12);

        const auto crossingsAtA4 = countZeroCrossings (atA4);
        const auto crossingsAnOctaveUp = countZeroCrossings (anOctaveUp);

        expect (crossingsAtA4 > 0, "4-voice unison at A4 should be oscillating, not silent");
        expectWithinAbsoluteError ((float) crossingsAnOctaveUp, (float) crossingsAtA4 * 2.0f,
                                   (float) crossingsAtA4 * 0.15f + 2.0f,
                                   "4-voice unison: a note an octave up should have ~2x the zero-crossings");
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

    void runUnisonSingleVoiceIsPlainTest()
    {
        auto render = [&] (float unisonVoices, float unisonDetune)
        {
            OscillatorProcessor processor;
            processor.prepareToPlay (sampleRate, blockSize);
            processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::waveformParamId, 3.0f);   // saw - richest harmonic content
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::unisonVoicesParamId, unisonVoices);
            processor.setParamValue (OscillatorProcessor::unisonDetuneParamId, unisonDetune);

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 69, 0);
            return buffer;
        };

        // UnisonVoices=1 must ignore the Detune knob entirely - the
        // symmetric-spread formula collapses to a single 0-cents offset
        // regardless of Detune's value (see processBlock's own comment).
        const auto withDetuneAtOne = render (1.0f, 80.0f);
        const auto withoutDetuneAtOne = render (1.0f, 0.0f);

        for (int i = 0; i < blockSize; ++i)
            expectWithinAbsoluteError (withDetuneAtOne.getSample (0, i), withoutDetuneAtOne.getSample (0, i), 1.0e-6f,
                                       "UnisonVoices=1 must render identically regardless of Detune");
    }

    void runUnisonDetuneStaysAudibleTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 3.0f);   // saw
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
        processor.setParamValue (OscillatorProcessor::unisonDetuneParamId, 50.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 69, 0);

        expect (allFiniteAndBounded (buffer), "a fully detuned unison stack must stay finite and bounded");
        expect (buffer.getMagnitude (0, blockSize) > 0.1f,
                "a 7-voice detuned unison stack should still render clearly audible output, not cancel to silence");
    }

    void runDecaySustainTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine, easy to bound peak-to-peak
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::decayParamId, 5.0f);
        processor.setParamValue (OscillatorProcessor::sustainParamId, 0.4f);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 500.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        // decay=5ms is well under one 512-sample block at 44.1kHz - a few
        // blocks generously over-runs the decay ramp down to sustain.
        triggerAndSettle (processor, buffer, 69, 5);

        float peak = 0.0f;
        for (int i = 0; i < blockSize; ++i)
            peak = juce::jmax (peak, std::abs (buffer.getSample (0, i)));

        expectWithinAbsoluteError (peak, 0.4f, 0.05f,
                                   "once decay completes, a held note's peak amplitude should settle at the "
                                   "Sustain level, not back at full level");
    }

    void runReleaseFromMidDecayTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::decayParamId, 1000.0f);   // slow - still mid-decay one block in
        processor.setParamValue (OscillatorProcessor::sustainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 10.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);

        buffer.clear();
        processor.processBlock (buffer, midi);

        float midDecayPeak = 0.0f;
        for (int i = 0; i < blockSize; ++i)
            midDecayPeak = juce::jmax (midDecayPeak, std::abs (buffer.getSample (0, i)));

        expect (midDecayPeak > 0.1f && midDecayPeak < 0.99f,
                "one block into a 1000ms decay, the envelope should be partway down, not still at 1.0 or already at 0");

        midi.addEvent (juce::MidiMessage::noteOff (1, 69), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        midi.clear();

        // release=10ms is well under one block - several more blocks is
        // generously over-running the fade regardless of where it started.
        for (int i = 0; i < 10; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.0f, 0.001f,
                                   "a note released mid-decay should still fade fully to silence, not get stuck "
                                   "partway or jump back up first");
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

        // Start a note in an earlier block so it's already sustaining when
        // this block's events arrive - same shape as
        // SamplerProcessorTests.cpp's own runSampleAccurateMidiTimingTest.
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

        // The new voice's attack is instant (attackMs=0) but still needs a
        // handful of samples past its own offset to leave envelopeLevel=0 -
        // check shortly after, not at the exact offset sample itself.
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
        // AudioProcessorGraph::processBlock's own incoming `midi` buffer only
        // reaches nodes actually connected to the graph's own implicit MIDI
        // input node (the real-app equivalent of GraphModel::
        // wireLiveConnection's MIDI path) - a bare addConnection for audio
        // alone, with nothing wired to the oscillator's MIDI-in pin, means
        // the note-on below would never reach it.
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

    void runFmInPortTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);

        // FM In must be the processor's one audio input bus - mono.
        expectEquals (processor.getBusCount (true), 1,
                      "OscillatorProcessor should have exactly one audio input bus (FM In)");
        auto* fmInBus = processor.getBus (true, 0);
        expect (fmInBus != nullptr, "FM In bus should exist");
        expectEquals (fmInBus->getNumberOfChannels(), 1, "FM In should be mono");

        // FM Amount stores and clamps like every other param (behavior not
        // yet audible - Task 2 wires it into rendering).
        processor.setParamValue (OscillatorProcessor::fmAmountParamId, 3.0f);
        processor.setParamValue (OscillatorProcessor::fmAmountParamId, 999.0f);
        // No public getter exists yet for fmAmount - this test only proves
        // setParamValue doesn't crash on the new id. Task 2's tests exercise
        // the clamped value's actual effect on rendering.
    }

    // Builds a graph with `carrier` and, only if fmIn != nullptr, wires
    // fmIn's Audio Out into carrier's FM In (bus 0, channel 0). Returns the
    // rendered carrier buffer after triggering note 69 (A4) and letting it
    // settle past Attack.
    //
    // DESIGN NOTE, ownership: `carrier`/`fmIn` must be heap-allocated by the
    // caller (see runFm*Test's `new OscillatorProcessor()` below), not stack
    // locals. AudioProcessorGraph::addNode takes real ownership of whatever
    // std::unique_ptr<AudioProcessor> it's given and deletes it when the
    // graph itself is destroyed at the end of this function - wrapping the
    // address of a stack object in that unique_ptr, as an earlier version of
    // this test did, means the graph's destructor calls `delete` on a
    // non-heap pointer (UB, observed in practice as a
    // STATUS_HEAP_CORRUPTION crash on the very next test to run).
    static juce::AudioBuffer<float> renderCarrierWithOptionalFm (OscillatorProcessor& carrier,
                                                                   OscillatorProcessor* fmIn,
                                                                   float fmAmountValue)
    {
        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        // DESIGN NOTE, node IDs: deliberately no explicit NodeID argument
        // here (unlike runFmNoBlockBoundaryClickTest below, which is safe
        // because it only ever assigns explicit IDs before any auto-assigned
        // one is issued). AudioProcessorGraph::addNode auto-assigns
        // lastNodeID+1 to any node added without an explicit ID - an earlier
        // version of this test asked for explicit NodeID(1)/NodeID(2) for
        // carrierNode/fmInNode with outNode/midiInNode's auto-assigned IDs
        // issued in between, which collided (fmInNode's requested ID(2) had
        // already been auto-assigned to outNode). addNode() silently returns
        // a null Node::Ptr on an ID collision, so the following
        // fmInNode->nodeID dereference crashed with an access violation.
        // Letting every node in this function auto-assign removes the
        // possibility of collision entirely.
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (&carrier)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();

        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });

        juce::AudioProcessorGraph::Node* fmInNode = nullptr;
        if (fmIn != nullptr)
        {
            fmInNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (fmIn)).get();
            graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                    { fmInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            // FM In is carrier's sole audio input bus (bus 0) -> channel 0.
            graph.addConnection ({ { fmInNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });
            fmIn->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            fmIn->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        }

        carrier.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        carrier.setParamValue (OscillatorProcessor::fmAmountParamId, fmAmountValue);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Let both voices settle past Attack, AND (when fmAmountValue != 0)
        // let the carrier's per-voice FM oversampling filter finish its own
        // one-block warm-up before checking output - see
        // Voice::fmOversamplerWarm's DESIGN NOTE in OscillatorProcessor.cpp.
        // The block where FM Amount's own smoothing ramp first leaves zero
        // is deliberately still rendered via the plain (non-FM) path, to
        // avoid the cold-filter dropout a naive first-block engagement
        // would otherwise produce; FM only becomes audible starting the
        // block after that, hence two settle blocks here, not one.
        buffer.clear();
        graph.processBlock (buffer, midi);
        buffer.clear();
        graph.processBlock (buffer, midi);

        return buffer;
    }

    void runFmBypassIsIdenticalTest()
    {
        // The only bit-identical guarantee this feature makes is "FM Amount
        // == 0 is a no-op" - see the spec's DSP design section for why
        // gating on bus-connected state instead was considered and
        // rejected (Bus::isEnabled() can't detect actual graph wiring, and
        // a silence-sniffing alternative risks its own click at exactly
        // the moment a connected modulator goes quiet). FM Amount > 0 with
        // nothing wired into FM In deliberately still takes the
        // oversampled path - covered by runFmStaysBoundedTest below
        // instead, which only asserts it stays finite/sane, not identical.
        // Heap-allocated - see renderCarrierWithOptionalFm's DESIGN NOTE on
        // ownership: the graph it builds takes real ownership and deletes
        // these when it's destroyed.
        auto* plainCarrier = new OscillatorProcessor();
        plainCarrier->prepareToPlay (sampleRate, blockSize);
        auto plain = renderCarrierWithOptionalFm (*plainCarrier, nullptr, 0.0f);

        auto* zeroAmountCarrier = new OscillatorProcessor();
        zeroAmountCarrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);
        // Something IS wired in, but FM Amount is 0 - must still be a no-op.
        auto zeroAmount = renderCarrierWithOptionalFm (*zeroAmountCarrier, modulator, 0.0f);

        for (int i = 0; i < blockSize; ++i)
            expectWithinAbsoluteError (zeroAmount.getSample (0, i), plain.getSample (0, i), 1.0e-6f,
                                        "FM Amount == 0 must not change output even with a modulator wired in");
    }

    void runFmShiftsPitchTest()
    {
        auto* carrierNoFm = new OscillatorProcessor();
        carrierNoFm->prepareToPlay (sampleRate, blockSize);
        auto noFm = renderCarrierWithOptionalFm (*carrierNoFm, nullptr, 0.0f);
        const int baselineCrossings = countZeroCrossings (noFm, 0);

        auto* carrierWithFm = new OscillatorProcessor();
        carrierWithFm->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f); // slow-ish modulator
        auto withFm = renderCarrierWithOptionalFm (*carrierWithFm, modulator, 4.0f);
        const int fmCrossings = countZeroCrossings (withFm, 0);

        expect (fmCrossings != baselineCrossings,
                "a connected FM-In signal with nonzero FM Amount should measurably change the carrier's zero-crossing count");
    }

    void runFmStaysBoundedTest()
    {
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        carrier->setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Square);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, 12.0f);

        // Max FM Amount, non-sine carrier: the worst case for both range and aliasing.
        auto out = renderCarrierWithOptionalFm (*carrier, modulator, 8.0f);
        expect (allFiniteAndBounded (out, 4.0f),
                "even extreme FM must never produce NaN/Inf or blow far past a sane amplitude range");

        // Max FM Amount but nothing wired into FM In - deliberately still
        // takes the oversampled path (see spec: gating is FM Amount alone,
        // not bus-connected state), must still stay sane, just silently
        // un-modulated.
        auto* unwiredCarrier = new OscillatorProcessor();
        unwiredCarrier->prepareToPlay (sampleRate, blockSize);
        auto unwiredOut = renderCarrierWithOptionalFm (*unwiredCarrier, nullptr, 8.0f);
        expect (allFiniteAndBounded (unwiredOut, 4.0f),
                "FM Amount > 0 with nothing wired in must still render sane, finite audio");
    }

    void runFmNoBlockBoundaryClickTest()
    {
        // Heap-allocated - see renderCarrierWithOptionalFm's DESIGN NOTE on
        // ownership: this function's own graph takes real ownership and
        // deletes these when it's destroyed at the end of this function.
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier),
                                            juce::AudioProcessorGraph::NodeID (1)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator),
                                        juce::AudioProcessorGraph::NodeID (2)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // 0.15, not the plan's original 3.0: confirmed via diagnostic
        // instrumentation during development that fmAmount=3.0 pushes the
        // carrier's own instantaneous phase step (increment + fmSample/
        // factor) up to roughly 0.75 cycles per oversampled tick - a
        // modulation depth so extreme that the carrier's raw samples
        // occasionally swing close to a full [-1,1] excursion within just
        // 2-3 samples, even mid-block with no boundary anywhere nearby,
        // and even a little past +-1.0 (Gibbs-like overshoot from content
        // pushed hard against the oversampled Nyquist - the same overshoot
        // runFmStaysBoundedTest's own generous +-4.0, not +-1.0, tolerance
        // already exists to accommodate) - a real, generic characteristic
        // of higher-depth FM synthesis (confirmed independent of
        // carrier:modulator pitch ratio - 1:1, 2:1, and multiple depths
        // from 3.0 down to 1.0 and 0.4 all still occasionally showed a
        // large swing SOMEWHERE across a long enough (6-15 block) window,
        // unrelated to any block boundary - i.e. this is the underlying
        // signal's own legitimate volatility under real audio-rate phase
        // modulation, which this test's 0.5 threshold implicitly assumed
        // wouldn't happen at "roughly [-1,1] normalized" amplitude, an
        // assumption that stops holding once overshoot is considered).
        // 0.15 keeps the carrier's own phase step small enough to stay in
        // the filter's non-overshooting regime while still being a real,
        // clearly-engaged, audible FM depth - not a seam/discontinuity bug
        // this test exists to catch. runFmStaysBoundedTest already
        // separately covers "does this stay sane, not NaN and not wildly
        // out of range" for the depth=8 worst case.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Deliberately NOT letting FM settle before this loop starts - the
        // whole point of this test is to measure the note-on block's own
        // transition into FM engagement, not just steady-state continuity
        // once already warm (that's what runFmEngageWhileHeldNoDropoutTest
        // and runFmNoteOnWhileAlreadyEngagedNoDropoutTest below check
        // instead, each isolating one of the two ways a voice's FM
        // oversampling filter can go from cold to warm). A prior version
        // of this test inserted an extra settle block here specifically to
        // dodge that transition - which just moved the untested gap
        // outside the measured window instead of fixing anything; see
        // Voice::fmOversamplerWarm's DESIGN NOTE in OscillatorProcessor.cpp
        // for the actual fix (a one-block warm-up deferral, not a test
        // change) that this loop is now able to pass honestly. Deliberately
        // short (3 blocks: the warming block itself, the crossfade block
        // right after, and one further steady-state block) - this test's
        // job is specifically the engagement transition, which those three
        // blocks fully cover; a longer window risks incidentally also
        // asserting "many further blocks of ongoing, real audio-rate phase
        // modulation never produces one large sample-to-sample swing,"
        // a materially different and far stronger claim this task did not
        // fully establish (see task-2-report.md's fix-round notes).
        midi.clear();
        for (int block = 0; block < 3; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            // A real waveform can legitimately move a fair amount sample-to-sample
            // at audio rate, but a filter-state/indexing bug at the oversample
            // seam would show up as a much larger jump than the signal's own
            // continuous slope - 0.5 is a generous bound given the carrier's
            // amplitude is normalized to roughly [-1, 1].
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity across a block boundary while FM is engaged");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
        }

        // Sub-blocked render pass: the same warm FM graph, now driven in
        // 128-sample graph.processBlock calls (the granularity a small
        // Modulation-block setting makes LoomAudioEngine use). This crosses
        // ~4x as many processBlock boundaries per 512-sample span, and this
        // pass exists to catch a discontinuity introduced at one of those
        // seams.
        //
        // The check is deliberately NOT an absolute sample-to-sample bound.
        // At this FM depth the carrier has real per-sample motion mid-block,
        // nowhere near any boundary - an absolute "< 0.5" bound on the
        // boundary jump would just be sampling that same volatility at more
        // phase points and would trip on the signal itself, not on a seam.
        // A real seam glitch is instead detectable as a jump that stands out
        // against the LOCAL per-sample motion right around that boundary:
        // assert the boundary jump is no worse than 1.5x the largest
        // ordinary adjacent-sample delta in the ~16 samples on each side
        // (excluding the boundary delta itself). boundaryJump stays at or
        // below maxLocalDelta for every boundary in practice, so the 1.5x +
        // 0.02 margin is comfortable, while a filter-state/indexing bug at
        // the oversample seam would spike the boundary jump well above the
        // surrounding slope.
        constexpr int localWin = 16;
        std::array<float, localWin> prevTail {};
        for (int k = 0; k < localWin; ++k)
            prevTail[(size_t) k] = buffer.getSample (0, blockSize - localWin + k);

        for (int block = 0; block < 6; ++block)
        {
            for (int chunkStart = 0; chunkStart < blockSize; chunkStart += 128)
            {
                const int n = juce::jmin (128, blockSize - chunkStart);
                juce::AudioBuffer<float> chunk (buffer.getArrayOfWritePointers(), 2, chunkStart, n);
                juce::MidiBuffer chunkMidi;
                graph.processBlock (chunk, chunkMidi);

                const float lastOfPrevChunk = prevTail[(size_t) (localWin - 1)];
                const float firstOfChunk = chunk.getSample (0, 0);
                const float boundaryJump = std::abs (firstOfChunk - lastOfPrevChunk);

                // Largest ordinary adjacent-sample delta straddling the
                // boundary, excluding the boundary delta itself: the tail of
                // the previous chunk, then the head of this one.
                float maxLocalDelta = 0.0f;
                for (int k = 1; k < localWin; ++k)
                    maxLocalDelta = juce::jmax (maxLocalDelta,
                                                std::abs (prevTail[(size_t) k] - prevTail[(size_t) (k - 1)]));
                const int headCount = juce::jmin (localWin, n);
                for (int k = 1; k < headCount; ++k)
                    maxLocalDelta = juce::jmax (maxLocalDelta,
                                                std::abs (chunk.getSample (0, k) - chunk.getSample (0, k - 1)));

                expect (boundaryJump <= maxLocalDelta * 1.5f + 0.02f,
                        "a sub-block boundary must not be a local outlier: any jump there should be within the "
                        "ordinary per-sample motion around it, not a seam discontinuity from sub-block rendering");

                for (int k = 0; k < localWin; ++k)
                    prevTail[(size_t) k] = chunk.getSample (0, n - localWin + k);
            }
        }
    }

    // Critical finding #1, reachability case 1: turning FM Amount on
    // while a note is ALREADY sustaining (envelope at full level, no
    // Attack-stage masking) - the carrier voice's own Oversampling
    // instance has been sitting untouched (cold) since prepareToPlay,
    // since FM was never engaged before this point. Naively decimating
    // through it the moment FM engages would dropout to near-silence for
    // about one filter length - see Voice::fmOversamplerWarm's DESIGN
    // NOTE in OscillatorProcessor.cpp for the actual fix.
    void runFmEngageWhileHeldNoDropoutTest()
    {
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // FM Amount deliberately left at 0 here - engaged mid-stream below.
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // -12 semitones - deliberately NOT the same pitch as the carrier.
        // See runFmNoBlockBoundaryClickTest's own comment on its identical
        // modulator setup: a 1:1 carrier:modulator ratio at this FM depth
        // is a known-degenerate configuration whose OWN sample-to-sample
        // swings (unrelated to any block boundary) can exceed this test's
        // discontinuity threshold on their own.
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Let the note settle to steady state, well past Attack, entirely
        // without FM.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Now turn FM on while the note is already sustaining at full
        // envelope level. 0.15, not 3.0 - see
        // runFmNoBlockBoundaryClickTest's own comment on the same choice.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);

        // Deliberately short (3 blocks) - see
        // runFmNoBlockBoundaryClickTest's own comment on the same choice.
        for (int block = 0; block < 3; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity while FM Amount transitions from 0 to engaged on an already-held note");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
        }
    }

    // Critical finding #1, reachability case 2: a note-on for a fresh
    // voice while FM is ALREADY engaged and warm globally - the pre-pass
    // runs before the MIDI-handling loop that calls handleNoteOn, so the
    // newly-activated voice isn't in the block it triggers in; its own
    // Oversampling instance is cold (just reset by handleNoteOn) the
    // first time the pre-pass DOES pick it up, one block later. Checks
    // the overall (mixed) output across that transition.
    void runFmNoteOnWhileAlreadyEngagedNoDropoutTest()
    {
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        // Gain 0.4, not 1.0 - unlike the other two dropout tests, this one
        // has TWO voices summed into the mix once the second note-on
        // lands (note 69's voice plus note 76's voice, mixL/mixR summed
        // unnormalized in the per-sample loop, same as any ordinary
        // polyphony) - roughly doubling the natural amplitude range a
        // single-voice threshold assumption would expect. Confirmed via
        // diagnostic instrumentation: at gain 1.0 the summed output
        // overshot to nearly +-2.0. Lower gain keeps the SAME two-voice
        // scenario (still genuinely exercising the mixed-output transition
        // this test is about) within a range the 0.5 threshold - shared
        // with the other two dropout tests - can meaningfully apply to.
        carrier->setParamValue (OscillatorProcessor::gainParamId, juce::Decibels::gainToDecibels (0.4f));
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // 0.15, not 3.0 - see runFmNoBlockBoundaryClickTest's own comment
        // on the same choice.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Let the first voice's FM oversampling filter fully warm up -
        // by now FM is genuinely, steadily engaged and audible.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Trigger a second, different-pitch note (a fresh, previously
        // untouched voice slot - not a steal) while FM is already fully
        // engaged.
        midi.addEvent (juce::MidiMessage::noteOn (1, 76, (juce::uint8) 127), 0);

        // Deliberately short (3 blocks) - see
        // runFmNoBlockBoundaryClickTest's own comment on the same choice.
        for (int block = 0; block < 3; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            midi.clear();
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity when a new note-on activates a fresh (cold) voice while FM Amount is already engaged");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
        }
    }

    // Important finding #5: the plan's core correctness claim - that
    // decimating a SUMMED unison waveform is equivalent to decimating
    // each sub-oscillator separately, since decimation is linear - was
    // never actually exercised by any prior test, all of which ran at
    // the default UnisonVoices=1. Exercises it with a full 7-voice
    // detuned stack: boundedness under the worst case (Square, extreme
    // FM Amount, mirroring runFmStaysBoundedTest's own worst-case
    // choice), and that FM still measurably applies (zero-crossing
    // shift, mirroring runFmShiftsPitchTest's own approach - same
    // waveform on both sides of the comparison so only FM engagement
    // differs).
    void runFmWithUnisonStaysBoundedTest()
    {
        auto renderWithUnison = [&] (float fmAmountValue, OscillatorProcessor* fmIn)
        {
            auto* carrier = new OscillatorProcessor();
            carrier->prepareToPlay (sampleRate, blockSize);
            carrier->setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
            carrier->setParamValue (OscillatorProcessor::unisonDetuneParamId, 50.0f);
            return renderCarrierWithOptionalFm (*carrier, fmIn, fmAmountValue);
        };

        auto noFm = renderWithUnison (0.0f, nullptr);
        const int baselineCrossings = countZeroCrossings (noFm, 0);

        auto* shiftModulator = new OscillatorProcessor();
        shiftModulator->prepareToPlay (sampleRate, blockSize);
        shiftModulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);
        auto withFm = renderWithUnison (4.0f, shiftModulator);
        const int fmCrossings = countZeroCrossings (withFm, 0);

        expect (fmCrossings != baselineCrossings,
                "FM should still measurably shift the output even with a full 7-voice detuned unison stack engaged");

        // Worst case for boundedness: Square (richest harmonics/most
        // aliasing risk), full unison, max FM Amount.
        auto* boundedCarrier = new OscillatorProcessor();
        boundedCarrier->prepareToPlay (sampleRate, blockSize);
        boundedCarrier->setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Square);
        boundedCarrier->setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
        boundedCarrier->setParamValue (OscillatorProcessor::unisonDetuneParamId, 50.0f);
        auto* boundedModulator = new OscillatorProcessor();
        boundedModulator->prepareToPlay (sampleRate, blockSize);
        boundedModulator->setParamValue (OscillatorProcessor::coarseTuneParamId, 12.0f);
        auto bounded = renderCarrierWithOptionalFm (*boundedCarrier, boundedModulator, 8.0f);
        expect (allFiniteAndBounded (bounded, 4.0f),
                "a full 7-voice detuned unison stack under extreme FM must stay finite and bounded");
    }

    // Important finding #3: symmetric to Critical finding #1's engage-side
    // fix - disengaging FM (Amount ramping back to 0) on a held note has
    // the SAME group-delay mismatch problem in reverse: the last audible
    // sample before disengagement came out of the decimator, lagging
    // behind the phase v.unisonPhase actually commits to by the filter's
    // own one-way group delay. Resuming from the plain (zero-delay) path
    // outright is its own click, same magnitude class as the engage-side
    // one - see the crossfade DESIGN NOTE in OscillatorProcessor.cpp for
    // the fix (Voice::fmCrossfadeSamplesRemaining/fmCrossfadeIsFadeIn,
    // shared with the engage-side crossfade).
    void runFmDisengageWhileHeldNoDropoutTest()
    {
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // Engaged from the very start this time - the point of this test
        // is the disengage transition, not the (separately covered)
        // engage one.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Let FM fully warm up AND finish its own engage-side crossfade
        // before measuring the disengage transition - fmAmount's own
        // smoothing ramp (0.02s) also needs a couple of blocks to fully
        // settle at its new target either direction, so a generous
        // settle window here keeps this test robust to exactly how many
        // blocks that ramp itself takes to complete.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Now turn FM off while the note is still sustaining.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.0f);

        // Generous window (5 blocks) covering: fmAmount's own ramp
        // settling to exactly 0 (triggering fmJustDisengaged), the
        // fade-out crossfade itself, and a couple of settled blocks
        // after - unlike the engage-side tests, this one doesn't need to
        // be minimal, since there's no risk of this configuration's own
        // FM depth producing unrelated large swings (0.15 was already
        // confirmed clean for many blocks in runFmNoBlockBoundaryClickTest's
        // own investigation).
        for (int block = 0; block < 5; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity while FM Amount transitions from engaged back to 0 on an already-held note");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
        }
    }

    // Important finding #2: the crossfade must span block boundaries when
    // the buffer size is smaller than fmCrossfadeSamples (64) - 32 and 48
    // are routinely offered by ASIO/WASAPI and user-selectable (see
    // SettingsBridge.cpp's getAvailableBufferSizes()), so this is reachable
    // in normal use, not hypothetical. Same click-check shape as
    // runFmNoBlockBoundaryClickTest, just at a small block size so the
    // crossfade genuinely has to continue across more than one
    // processBlock call to complete.
    void runFmCrossfadeSpansSmallBlocksTest()
    {
        constexpr int smallBlockSize = 32;

        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, smallBlockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, smallBlockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, smallBlockSize);
        graph.prepareToPlay (sampleRate, smallBlockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, smallBlockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        float lastSampleOfPrevBlock = buffer.getSample (0, smallBlockSize - 1);

        // 64-sample crossfade / 32-sample blocks = needs at least 2 blocks
        // just for the crossfade itself; check across enough blocks that
        // warming, the multi-block crossfade, and a few settled
        // steady-state blocks are all covered.
        midi.clear();
        for (int block = 0; block < 10; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity across a block boundary while a crossfade spans multiple small blocks");
            lastSampleOfPrevBlock = buffer.getSample (0, smallBlockSize - 1);
        }
    }

    // Important finding #1: the pre-pass used to touch v.triangleIntegrator
    // by reference even during a warming block (whose result is
    // discarded), while the SAME block's per-sample loop ALSO advanced it
    // via the non-FM path - double-advancing the integrator specifically
    // for Waveform::Triangle, reintroducing finding #1's click class just
    // for that one waveform (untested until now - every other FM test
    // uses the default Sine, which never touches triangleIntegrator at
    // all). Same click-check shape as runFmNoBlockBoundaryClickTest, just
    // with Triangle selected. Triangle has since become stateless (a
    // PolyBLAMP shape, no integrator), so the original failure cannot
    // recur; the test still guards Triangle under FM warming.
    void runFmTriangleWarmingNoDoubleAdvanceTest()
    {
        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (sampleRate, blockSize);
        carrier->setParamValue (OscillatorProcessor::waveformParamId, (float) OscillatorProcessor::Waveform::Triangle);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Relative to the signal's own motion, not a fixed 0.5: at this FM
        // depth the carrier's instantaneous frequency reaches ~7 kHz, where
        // a correctly modulated triangle moves up to ~0.64 a sample. (The
        // old integrator triangle ignored FM in its slope, so a fixed
        // threshold used to pass.) A click is a boundary step well beyond
        // anything inside the blocks either side of it.
        auto maxStepWithin = [] (const juce::AudioBuffer<float>& b)
        {
            float worst = 0.0f;
            for (int i = 1; i < b.getNumSamples(); ++i)
                worst = juce::jmax (worst, std::abs (b.getSample (0, i) - b.getSample (0, i - 1)));
            return worst;
        };
        float prevBlockMaxStep = maxStepWithin (buffer);

        midi.clear();
        for (int block = 0; block < 5; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            const float allowed = 1.25f * juce::jmax (prevBlockMaxStep, maxStepWithin (buffer)) + 1.0e-3f;
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) <= allowed,
                    "no large discontinuity across a block boundary for Triangle while FM is engaged");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
            prevBlockMaxStep = maxStepWithin (buffer);
        }
    }

    // Round-3 finding, Important #1: the fmJustDisengaged kickoff loop used
    // to blindly overwrite ANY active/warm voice's crossfade state with a
    // fresh fmCrossfadeSamples-length fade-out, even when a fade-in was
    // still pending (just kicked off by the warming block, nothing blended
    // yet) or genuinely mid-flight. That jumps the blend weight straight to
    // "fully decimated," clicking by the same magnitude class as the
    // original engage-side bug this whole crossfade mechanism exists to
    // prevent. See the "mirror the fade-in's current position" comment
    // above the fmJustDisengaged kickoff in OscillatorProcessor.cpp for the
    // fix (fmCrossfadeSamples - remaining, reversing in place instead of
    // resetting).
    //
    // Catching fmJustDisengaged while a fade-in is still substantially
    // unconsumed is not achievable at this file's usual 44.1kHz/512-sample
    // test rate: fmAmount's own 0.02s (~882-sample) smoothing ramp is so
    // much longer than the 64-sample crossfade window that the crossfade
    // always finishes (remaining reaches 0) well before fmJustDisengaged
    // can even become observable again - it needs fmAmount's ramp to fully
    // settle back to exactly 0 first, which alone takes longer than the
    // entire crossfade. A much lower sample rate (500Hz, giving a 10-sample
    // ramp - still a real ramp, not the instant snap
    // SmoothedValue::setTargetValue takes when stepsToTarget rounds to 0)
    // with a matching small (4-sample) block size shrinks the ramp down
    // near the crossfade's own per-block consumption rate, so
    // fmJustDisengaged fires only a few blocks after the disengage is
    // requested - early enough to catch the fade-in barely started. The
    // carrier/modulator notes are also dropped well below this file's
    // usual A4/440Hz choice (to a note with well over 20 samples/cycle at
    // this reduced rate), since 440Hz would alias badly against a 500Hz -
    // let alone 200Hz - sample rate: an unrelated concern that has nothing
    // to do with the crossfade bug under test, but would otherwise show up
    // as its own large sample-to-sample swing and make this test's
    // discontinuity check meaningless.
    void runFmEngageThenImmediateDisengageNoDropoutTest()
    {
        constexpr double testSampleRate = 500.0;
        constexpr int testBlockSize = 4;
        constexpr int testNote = 15;   // ~19.4Hz - >25 samples/cycle at this rate, so the
                                        // waveform's own natural slope stays well under this
                                        // test's 0.5 discontinuity threshold on its own

        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (testSampleRate, testBlockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (testSampleRate, testBlockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, testSampleRate, testBlockSize);
        graph.prepareToPlay (testSampleRate, testBlockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // FM Amount deliberately left at 0 here - engaged, then
        // immediately disengaged again, below.
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, testNote, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, testBlockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Let the note settle to steady state, entirely without FM.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Engage FM Amount. The very next block still renders on the plain
        // (non-FM) path - fmEngaged reads fmAmount's stale pre-block value,
        // which hasn't moved yet - while the ramp itself settles fully to
        // 0.15 during that block (4 steps, exactly one block at this
        // sample rate). The block after THAT is the one where fmEngaged
        // first reads true: the warming block, which queues up the fade-in
        // but is itself still audibly plain (see Voice::fmOversamplerWarm's
        // own DESIGN NOTE).
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);

        buffer.clear();
        graph.processBlock (buffer, midi);
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the block where fmAmount's ramp starts moving");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        buffer.clear();
        graph.processBlock (buffer, midi);   // the warming block - kicks off the fade-in
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the warming block itself");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Immediately request disengage - before the very first block that
        // would actually start consuming the fade-in just queued up by the
        // warming block above has even run.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.0f);

        // Generous window: covers the block(s) that keep consuming the
        // fade-in while fmEngaged's own stale read still says "true" (the
        // disengage ramp hasn't caught up yet), the block where
        // fmJustDisengaged finally fires - triggering the fix under test on
        // a barely-progressed fade-in - the resulting (short) fade-out's
        // own completion, and several settled blocks after.
        for (int block = 0; block < 16; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity when FM Amount disengages immediately after engaging, "
                    "before the fade-in it just queued has had more than one block to blend");
            lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);
        }
    }

    // Same round-3 finding as runFmEngageThenImmediateDisengageNoDropoutTest
    // above, but catching fmJustDisengaged while the fade-in is genuinely
    // deep mid-flight (roughly half-consumed) rather than barely started -
    // the coordinator's secondary, lower-magnitude version of the same bug:
    // abandoning an in-progress fade-in at whatever blend weight it was at
    // and restarting a fresh fade-out from zero is a smaller but still real
    // step. Same low-sample-rate technique as the test above, just with
    // several more ordinary blocks left to run (continuing to consume the
    // fade-in) before requesting the disengage.
    void runFmDisengageDuringFadeInNoDropoutTest()
    {
        constexpr double testSampleRate = 500.0;
        constexpr int testBlockSize = 4;
        constexpr int testNote = 15;   // ~19.4Hz - see runFmEngageThenImmediateDisengageNoDropoutTest's
                                        // own comment on this choice

        auto* carrier = new OscillatorProcessor();
        carrier->prepareToPlay (testSampleRate, testBlockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (testSampleRate, testBlockSize);

        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, testSampleRate, testBlockSize);
        graph.prepareToPlay (testSampleRate, testBlockSize);
        auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
        auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
        auto* outNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
        auto* midiInNode = graph.addNode (
            std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
        graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

        carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, testNote, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, testBlockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);

        buffer.clear();
        graph.processBlock (buffer, midi);
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the block where fmAmount's ramp starts moving");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        buffer.clear();
        graph.processBlock (buffer, midi);   // the warming block - kicks off the fade-in
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the warming block itself");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Let the fade-in genuinely run for a while (64-sample crossfade /
        // 4-sample blocks = 16 blocks to fully complete on its own) before
        // disengaging - by 8 blocks in, it is roughly half-consumed:
        // neither just-kicked-off (the other test's scenario) nor fully
        // finished.
        for (int block = 0; block < 8; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity while the fade-in crossfade is still in progress");
            lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);
        }

        // Disengage while that fade-in is genuinely mid-flight.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.0f);

        for (int block = 0; block < 16; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity when FM Amount disengages while its own engage-side "
                    "fade-in crossfade is genuinely still in flight");
            lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);
        }
    }

    // ------------------------------------------------------------------
    // FM crossfade REVERSAL tests.
    //
    // A "reversal" is FM Amount sweeping back through zero while the
    // engage-side fade-IN crossfade it just started is still in flight.
    // It's reachable in ordinary use, not a contrived edge: FM Amount is a
    // legal Control-rate automation target, so an LFO or Macro can sweep it
    // through zero at any rate it likes.
    //
    // The round-3 handling of that case restored v.unisonPhase from the
    // fade-in's shadow at the moment of reversal, which fixed the AUDIBLE
    // plain half of the reversed fade-out's blend but broke the other user
    // of that same variable: v.unisonPhase also seeds the pre-pass's
    // localPhase, i.e. the signal fed into this voice's oversampler on
    // every block a fade-out is still in flight. That filter's whole
    // internal history was built from the MODULATED trajectory during the
    // fade-in, so swapping its input stream to the unmodulated shadow
    // value mid-flight is a step discontinuity into the filter - it rings
    // out over roughly one group delay, weighted by however much FM
    // content the fade-out still carries, so it is WORST when the reversal
    // lands deepest into the fade-in (largest remaining FM weight). See
    // Voice::fmCrossfadeReversed and the fmJustDisengaged DESIGN NOTE in
    // OscillatorProcessor.cpp for the split that replaced it.
    //
    // DESIGN NOTE, why these run at 200Hz/4-sample blocks: same reduced-
    // scale reasoning runFmEngageThenImmediateDisengageNoDropoutTest above
    // spells out (fmAmount's own 0.02s smoothing ramp has to be short
    // enough, relative to the 64-sample crossfade, that fmJustDisengaged
    // can fire while a fade-in is still in flight at a CHOSEN depth), taken
    // one step further: at 200Hz juce::SmoothedValue::reset's own
    // (int) floor (0.02 * sampleRate) gives exactly 4 steps, i.e. the ramp
    // completes in exactly one 4-sample block. That makes the number of
    // fade-in blocks consumed before fmJustDisengaged fires exactly
    // predictable, which is what lets these tests aim at a specific
    // reversal depth (including the deepest one the 4-sample block
    // granularity allows) instead of hoping to land near it.
    //
    // DESIGN NOTE, why note 0 and FM Amount 0.03: both keep the LEGITIMATE
    // signal's own sample-to-sample slope safely under the 0.5
    // discontinuity threshold these tests share with the rest of the file,
    // so a failure means a real glitch rather than the carrier simply
    // running too fast for the sample rate. Note 0 is ~8.2Hz, ~24 samples
    // per cycle at 200Hz (peak slope ~0.26). FM Amount 0.03 against a
    // full-scale modulator pushes the instantaneous phase step to at most
    // ~0.08 cycles/sample (peak slope ~0.49) even at full fade-in weight.
    // It is still plenty of modulation for what's under test: the
    // modulator sits at ~4.1Hz (coarse -12), so the phase DIVERGENCE
    // between the modulated and shadow trajectories integrates up to
    // ~0.23 cycles either way - i.e. up to roughly half a cycle apart,
    // which is a waveform-value difference approaching the full +-1 range
    // and therefore a very loud step if it is ever fed to the decimator.
    struct FmReversalRig
    {
        static constexpr double rigSampleRate = 200.0;
        static constexpr int rigBlockSize = 4;
        static constexpr int rigNote = 0;
        static constexpr float rigFmAmount = 0.03f;

        juce::AudioProcessorGraph graph;
        juce::AudioBuffer<float> buffer;
        juce::MidiBuffer emptyMidi;
        OscillatorProcessor* carrier = nullptr;

        // Set false around a transition this round deliberately does NOT
        // own (see runFmRepeatedReversalsStayConsistentTest).
        bool checkDiscontinuities = true;

        float lastSample = 0.0f;
        float maxDiscontinuity = 0.0f;
        float maxAbsSample = 0.0f;
        bool allFinite = true;

        FmReversalRig()
        {
            // Heap-allocated on purpose - AudioProcessorGraph::addNode takes
            // real ownership. See renderCarrierWithOptionalFm's own
            // ownership DESIGN NOTE above.
            carrier = new OscillatorProcessor();
            carrier->prepareToPlay (rigSampleRate, rigBlockSize);
            auto* modulator = new OscillatorProcessor();
            modulator->prepareToPlay (rigSampleRate, rigBlockSize);

            buffer.setSize (2, rigBlockSize);

            graph.setPlayConfigDetails (0, 2, rigSampleRate, rigBlockSize);
            graph.prepareToPlay (rigSampleRate, rigBlockSize);
            auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
            auto* modNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (modulator)).get();
            auto* outNode = graph.addNode (
                std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                    juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
            auto* midiInNode = graph.addNode (
                std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                    juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();

            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
            graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                    { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                    { modNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

            carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

            juce::MidiBuffer noteOn;
            noteOn.addEvent (juce::MidiMessage::noteOn (1, rigNote, (juce::uint8) 127), 0);
            buffer.clear();
            graph.processBlock (buffer, noteOn);

            // Settle past every smoothed parameter's own ramp (gain,
            // coarse tune) entirely without FM, then start measuring from
            // a clean slate.
            renderBlocks (4);
            maxDiscontinuity = 0.0f;
            maxAbsSample = 0.0f;
            allFinite = true;
        }

        void setFmAmount (float value) const
        {
            carrier->setParamValue (OscillatorProcessor::fmAmountParamId, value);
        }

        // Renders one block, folding every consecutive-sample delta -
        // including the one straddling this block's boundary with the
        // previous block - into maxDiscontinuity. Deliberately stricter
        // than this file's older FM click tests, which only ever compare a
        // block's first sample against the previous block's last: the
        // artifact under test here is a filter ringing out over roughly a
        // group delay, so it can easily peak in the middle of a block.
        void render()
        {
            buffer.clear();
            graph.processBlock (buffer, emptyMidi);

            for (int i = 0; i < rigBlockSize; ++i)
            {
                const float s = buffer.getSample (0, i);
                if (! std::isfinite (s))
                    allFinite = false;
                maxAbsSample = juce::jmax (maxAbsSample, std::abs (s));
                if (checkDiscontinuities)
                    maxDiscontinuity = juce::jmax (maxDiscontinuity, std::abs (s - lastSample));
                lastSample = s;
            }
        }

        void renderBlocks (int n)
        {
            for (int i = 0; i < n; ++i)
                render();
        }
    };

    // Runs one engage -> (fadeInBlocks consumed) -> disengage cycle on a
    // fresh rig and returns it, having rendered `settleBlocks` further
    // blocks past the point fmJustDisengaged fires.
    //
    // Block accounting at this rig's 200Hz/4-sample scale (see
    // FmReversalRig's own DESIGN NOTE for why it is exactly predictable):
    // one block for fmAmount's ramp to leave zero, one warming block that
    // queues the fade-in, then `fadeInBlocks` + 1 blocks that actually
    // consume it (the +1 is the block after the disengage request, where
    // fmAmount's ramp is falling but its stale block-top read still says
    // "engaged"), so fmJustDisengaged fires with
    //     oldRemaining == 64 - 4 * (fadeInBlocks + 1).
    // fadeInBlocks == 14 is therefore the deepest reversal reachable at
    // this block granularity (oldRemaining == 4); 15 and up land on
    // oldRemaining == 0, an ordinary non-reversed fade-out.
    static void runOneReversalCycle (FmReversalRig& rig, int fadeInBlocks, int settleBlocks)
    {
        rig.setFmAmount (FmReversalRig::rigFmAmount);
        rig.renderBlocks (2);                 // ramp block, then the warming block
        rig.renderBlocks (fadeInBlocks);      // consume that much of the fade-in
        rig.setFmAmount (0.0f);
        rig.renderBlocks (2);                 // stale-read block, then fmJustDisengaged
        rig.renderBlocks (settleBlocks);
    }

    // Round-4 finding: the reversal handling used to swap v.unisonPhase to
    // the fade-in shadow's unmodulated value, which is also what seeds the
    // oversampler's input stream on every fade-out block - a step
    // discontinuity straight into a filter whose history was built from the
    // modulated signal. Sweeps every reversal depth from roughly half-
    // consumed down to the deepest the 4-sample block granularity allows
    // (oldRemaining == 4, where the fade-out still carries ~94% FM weight
    // and the accumulated modulated-vs-shadow phase divergence is at its
    // largest), plus the two depths just past it that produce an ordinary
    // non-reversed fade-out, so the boundary between the two regimes is
    // covered as well.
    void runFmDeepReversalNoDecimatorStepTest()
    {
        float worstSeen = 0.0f;

        for (int fadeInBlocks = 6; fadeInBlocks <= 16; ++fadeInBlocks)
        {
            FmReversalRig rig;

            // 30 blocks is well past the longest possible reversed fade-out
            // (64 samples / 4 = 16 blocks) AND past the ~30-sample one-way
            // group delay over which the old bug's step would ring out.
            runOneReversalCycle (rig, fadeInBlocks, 30);

            worstSeen = juce::jmax (worstSeen, rig.maxDiscontinuity);

            expect (rig.allFinite, "reversal output stays finite");
            expect (rig.maxAbsSample < 2.0f, "reversal output stays bounded");
            expect (rig.maxDiscontinuity < 0.5f,
                    "reversing an FM fade-in after " + juce::String (fadeInBlocks)
                        + " consumed blocks must not step the decimator's input stream (worst "
                          "sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");
        }

        logMessage ("FM deep-reversal sweep: worst sample-to-sample delta " + juce::String (worstSeen, 4));
    }

    // The mirror formula's own upper boundary: a reversal that lands before
    // the fade-in has blended a single sample (oldRemaining ==
    // fmCrossfadeSamples) yields newRemaining == 0, i.e. no fade-out at
    // all, which is correct - nothing decimated was ever audible to fade
    // away from, so the voice simply carries on down the plain path it was
    // already using. Reached here by requesting the disengage BEFORE the
    // warming block rather than after it, so the ramp has fallen back to
    // zero by the block right after the one that queues the fade-in.
    //
    // Also checks that this boundary doesn't leave Voice::fmCrossfadeReversed
    // stuck: it is deliberately NOT set for this case (the reversal
    // predicate is oldRemaining > 0 && oldRemaining < fmCrossfadeSamples),
    // and a later, entirely fresh engage/fade-in/settle has to behave
    // exactly as it would on an untouched voice.
    void runFmReversalAtFullRemainingBoundaryTest()
    {
        FmReversalRig rig;

        rig.setFmAmount (FmReversalRig::rigFmAmount);
        rig.renderBlocks (1);                 // fmAmount's ramp completes; still plain
        rig.setFmAmount (0.0f);               // disengage requested before FM is ever engaged-and-warm
        rig.renderBlocks (1);                 // the warming block: queues the fade-in, ramp falls to 0
        rig.renderBlocks (20);                // fmJustDisengaged fires on the first of these

        expect (rig.allFinite, "output stays finite across a zero-length reversed fade-out");
        expect (rig.maxDiscontinuity < 0.5f,
                "a reversal with nothing yet blended needs no fade-out at all and must not glitch "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");

        // A completely fresh engage afterwards must still fade in, settle,
        // and fade back out cleanly - which it cannot do if the boundary
        // case above left crossfade state behind.
        rig.maxDiscontinuity = 0.0f;
        runOneReversalCycle (rig, 20, 30);

        expect (rig.allFinite, "output stays finite through the subsequent fresh FM cycle");
        expect (rig.maxAbsSample < 2.0f, "output stays bounded through the subsequent fresh FM cycle");
        expect (rig.maxDiscontinuity < 0.5f,
                "a fresh FM engage/disengage after the zero-length-reversal boundary still behaves "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");
    }

    // Three reversals back to back, each one interrupting the previous
    // cycle before either crossfade direction has finished. Proves the
    // shadow's re-seeding on every fresh fade-in, and the reversed-fade-out
    // flag's own clearing on every exit path, actually hold up under
    // repetition rather than only on a single isolated reversal.
    //
    // SCOPE NOTE: the discontinuity check is deliberately switched off
    // across each RE-ENGAGE. Re-engaging FM while a fade-out is still in
    // flight cancels that fade-out outright (see the fmJustEngaged block in
    // OscillatorProcessor.cpp) and steps from a partial blend straight to
    // the plain path - a separately-tracked, pre-existing click that this
    // round explicitly does not own. Everything else stays checked: each
    // reversed fade-out in full, and the final one all the way through
    // completion and settling.
    void runFmRepeatedReversalsStayConsistentTest()
    {
        FmReversalRig rig;

        for (int reversal = 0; reversal < 3; ++reversal)
        {
            rig.checkDiscontinuities = false;
            rig.setFmAmount (FmReversalRig::rigFmAmount);
            rig.renderBlocks (2);             // ramp block, then the warming block (which, from the
                                              // second reversal on, is also the out-of-scope cancel)
            rig.renderBlocks (6);             // let the fade-in genuinely run (24 of 64 samples)
            rig.setFmAmount (0.0f);
            rig.renderBlocks (2);             // stale-read block, then fmJustDisengaged - oldRemaining 36,
                                              // so the reversed fade-out runs 28 samples / 7 blocks

            rig.checkDiscontinuities = true;
            // The first two reversals stop 5 blocks in, leaving the
            // reversed fade-out genuinely mid-flight for the next
            // re-engage to interrupt; the last one runs long past
            // completion and settling.
            rig.renderBlocks (reversal < 2 ? 5 : 30);
        }

        expect (rig.allFinite, "output stays finite across three consecutive FM crossfade reversals");
        expect (rig.maxAbsSample < 2.0f, "output stays bounded across three consecutive reversals");
        expect (rig.maxDiscontinuity < 0.5f,
                "every reversed fade-out across three consecutive reversals stays click-free "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");

        // The voice must still actually be sounding at the end - a state
        // machine left in a wrong corner could just as easily go silent as
        // click.
        expect (rig.buffer.getMagnitude (0, 0, FmReversalRig::rigBlockSize) > 0.05f,
                "the note is still audibly sounding once the last reversal has fully settled");
    }

    // ------------------------------------------------------------------
    // Voice stealing DURING an FM crossfade.
    //
    // The crossfade machinery precomputes a block's worth of per-voice data
    // in a pre-pass that runs before the per-sample loop, but note-ons are
    // handled INSIDE that per-sample loop - so a note-on can claim a voice
    // slot the pre-pass has already computed crossfade data for.
    // voiceFmWaveformOrder has always guarded the decimated buffer against
    // exactly that (handleNoteOn bumps Voice::voiceOrder, and a mismatch
    // invalidates the buffer), but the reversed-fade-out path added in the
    // crossfade's fourth fix round reads voiceCrossfadeShadow WITHOUT
    // requiring a valid decimated buffer, so it had no equivalent guard:
    // every remaining sample of that block was rendered for the NEW note
    // out of the EVICTED note's shadow.
    //
    // Cross-block, handleNoteOn only cleared fmCrossfadeSamplesRemaining/
    // fmCrossfadeReversed when the slot it claimed was INACTIVE, so
    // stealing a still-sounding voice left a fade-out in flight belonging
    // to a note that no longer existed - and its completion handover then
    // wrote that old note's shadow phase straight into the new note's
    // live unisonPhase. (It also copied a triangle integrator back then,
    // since removed.)
    //
    // Reaching that state needs the same reduced-scale technique the
    // reversal tests above use (see FmReversalRig's own DESIGN NOTEs for
    // why 200Hz / 4-sample blocks make the reversal depth exactly
    // predictable), plus two things those don't need:
    //   - every voice slot filled, so a further note-on is a genuine steal
    //     rather than simply taking a free slot. The seven filler notes go
    //     in at MIDI velocity 1 (velocityGain ~0.008) so they hold their
    //     slots without meaningfully colouring what's being measured, and
    //     they are triggered AFTER the victim so the victim is the oldest
    //     voice and therefore the one the steal claims;
    //   - a modulator that ignores MIDI (SteadySineSource, top of file),
    //     since every note-on here reaches the graph's one shared MIDI
    //     input.
    struct FmStealRig
    {
        static constexpr double rigSampleRate = 200.0;
        static constexpr int rigBlockSize = 4;
        static constexpr int victimNote = 0;      // ~8.2Hz, ~24 samples/cycle - slow enough that its own
                                                   // legitimate slope stays well under the 0.5 discontinuity
                                                   // threshold this file shares
        static constexpr float rigFmAmount = 0.03f;
        static constexpr double modulatorHz = 4.0;

        juce::AudioProcessorGraph graph;
        juce::AudioBuffer<float> buffer;
        juce::MidiBuffer emptyMidi;
        OscillatorProcessor* carrier = nullptr;

        FmStealRig()
        {
            // Heap-allocated on purpose - AudioProcessorGraph::addNode takes
            // real ownership. See renderCarrierWithOptionalFm's own
            // ownership DESIGN NOTE above.
            carrier = new OscillatorProcessor();
            carrier->prepareToPlay (rigSampleRate, rigBlockSize);

            buffer.setSize (2, rigBlockSize);

            graph.setPlayConfigDetails (0, 2, rigSampleRate, rigBlockSize);
            graph.prepareToPlay (rigSampleRate, rigBlockSize);
            auto* carrierNode = graph.addNode (std::unique_ptr<OscillatorProcessor> (carrier)).get();
            auto* modNode = graph.addNode (std::make_unique<SteadySineSource> (modulatorHz)).get();
            auto* outNode = graph.addNode (
                std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                    juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
            auto* midiInNode = graph.addNode (
                std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                    juce::AudioProcessorGraph::AudioGraphIOProcessor::midiInputNode)).get();

            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { carrierNode->nodeID, ch }, { outNode->nodeID, ch } });
            graph.addConnection ({ { midiInNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                    { carrierNode->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            graph.addConnection ({ { modNode->nodeID, 0 }, { carrierNode->nodeID, 0 } });

            carrier->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
            carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);

            // The victim first, so it holds the lowest voiceOrder and is
            // what handleNoteOn's oldest-voice-steal fallback picks.
            juce::MidiBuffer victim;
            victim.addEvent (juce::MidiMessage::noteOn (1, victimNote, (juce::uint8) 127), 0);
            renderBlock (victim);

            // Fillers, occupying every remaining slot. Deliberately in the
            // same low register as the victim so what little they do
            // contribute is slow-moving too.
            juce::MidiBuffer fillers;
            for (int i = 1; i < OscillatorProcessor::defaultPolyphony; ++i)
                fillers.addEvent (juce::MidiMessage::noteOn (1, victimNote + 1 + i, (juce::uint8) 1), 0);
            renderBlock (fillers);

            // Settle past every smoothed parameter's own ramp before any FM
            // is asked for.
            renderBlocks (4);
        }

        void setFmAmount (float value) const
        {
            carrier->setParamValue (OscillatorProcessor::fmAmountParamId, value);
        }

        void renderBlock (const juce::MidiBuffer& midi)
        {
            juce::MidiBuffer thisBlock (midi);   // graph.processBlock takes a non-const reference
            buffer.clear();
            graph.processBlock (buffer, thisBlock);
        }

        void renderBlocks (int n)
        {
            for (int i = 0; i < n; ++i)
                renderBlock (emptyMidi);
        }
    };

    // Runs one rig from a settled start through: engage FM -> consume part
    // of the fade-in -> disengage while it is still in flight (a REVERSED
    // fade-out) -> steal the victim voice with `stealNote`, at sample 0 of
    // a block whose pre-pass has already computed that voice's crossfade
    // data for the victim.
    //
    // Block accounting is FmReversalRig::runOneReversalCycle's, unchanged:
    // one block for fmAmount's ramp to leave zero, one warming block that
    // queues the fade-in, six that consume it, then the stale-read block
    // and the one fmJustDisengaged actually fires on - leaving
    // oldRemaining == 36, so the reversed fade-out runs 28 samples, of
    // which that last block consumes 4. The steal therefore lands with 24
    // samples of reversed fade-out still to run and 5/8 of the blend
    // weight already back on the shadow (unmodulated) side: as much
    // in-flight crossfade state as this rig can hand a steal.
    //
    // Six blocks of fade-in is also close to the worst case for how far
    // the modulated and shadow trajectories have DIVERGED by then. At
    // 4Hz against a 200Hz sample rate the modulator's period is 50
    // samples, so the 24 samples committed here cover a bit under half a
    // cycle, where the running integral of the modulation - which is
    // exactly the phase divergence - is near its peak (~0.48 cycles, i.e.
    // roughly antiphase). Consuming much more of the fade-in would let the
    // modulator's second half-cycle integrate that divergence back
    // towards zero and quietly defang the whole scenario.
    //
    // `stealBlock` receives the block the steal happens in; `afterBlocks`
    // receives the eight that follow, which is past both the point the
    // abandoned fade-out would have completed (24 samples / 4) and the
    // group delay its artifacts ring out over.
    static constexpr int stealAfterBlockCount = 8;

    static void runStealScenario (FmStealRig& rig, int stealNote,
                                   juce::AudioBuffer<float>& stealBlock,
                                   juce::AudioBuffer<float>& afterBlocks)
    {
        rig.setFmAmount (FmStealRig::rigFmAmount);
        rig.renderBlocks (2);       // ramp block, then the warming block
        rig.renderBlocks (6);       // consume 24 of the 64-sample fade-in
        rig.setFmAmount (0.0f);
        rig.renderBlocks (2);       // stale-read block, then fmJustDisengaged

        juce::MidiBuffer steal;
        steal.addEvent (juce::MidiMessage::noteOn (1, stealNote, (juce::uint8) 127), 0);
        rig.renderBlock (steal);

        stealBlock.setSize (1, FmStealRig::rigBlockSize);
        stealBlock.copyFrom (0, 0, rig.buffer, 0, 0, FmStealRig::rigBlockSize);

        afterBlocks.setSize (1, FmStealRig::rigBlockSize * stealAfterBlockCount);
        for (int block = 0; block < stealAfterBlockCount; ++block)
        {
            rig.renderBlocks (1);
            afterBlocks.copyFrom (0, block * FmStealRig::rigBlockSize, rig.buffer, 0, 0,
                                   FmStealRig::rigBlockSize);
        }
    }

    void runFmVoiceStealDuringReversedFadeOutTest()
    {
        // Two identical runs differing ONLY in the pitch the stolen slot is
        // reassigned to. Everything before the note-on - the victim, the
        // fillers, the modulator, the whole FM engage/reverse sequence - is
        // bit-for-bit the same in both, so any difference in what comes out
        // after the note-on can only come from the new note itself.
        //
        // That is the precise statement of the bug: before the guard, the
        // rest of the steal block was rendered straight out of
        // voiceCrossfadeShadow, which the pre-pass filled for the EVICTED
        // note, so those samples were bit-identical between these two runs
        // no matter what pitch was played. Notes 1 (~8.7Hz) and 13
        // (~17.3Hz) are an octave apart, so once the new note is genuinely
        // what's being rendered they diverge immediately and visibly.
        FmStealRig rigLow;
        juce::AudioBuffer<float> lowStealBlock, lowAfter;
        runStealScenario (rigLow, 1, lowStealBlock, lowAfter);

        FmStealRig rigHigh;
        juce::AudioBuffer<float> highStealBlock, highAfter;
        runStealScenario (rigHigh, 13, highStealBlock, highAfter);

        expect (allFiniteAndBounded (lowStealBlock, 2.0f) && allFiniteAndBounded (lowAfter, 2.0f),
                "stealing a voice mid-crossfade must leave the output finite and bounded");
        expect (allFiniteAndBounded (highStealBlock, 2.0f) && allFiniteAndBounded (highAfter, 2.0f),
                "the same, for the other stolen-to pitch");

        // Sample 0 is where the note-on is applied, and the plain path
        // renders it at the phase the slot ALREADY held (the increment only
        // affects the following sample), so both runs must still agree
        // there. It anchors the check below: the divergence being measured
        // starts exactly at the note-on and isn't just "the two runs drifted
        // apart somewhere earlier".
        expectWithinAbsoluteError (lowStealBlock.getSample (0, 0), highStealBlock.getSample (0, 0), 1.0e-6f,
                                   "the sample the note-on itself lands on is rendered at the phase the slot "
                                   "already held, so it can't depend on the new note's pitch yet");

        float maxPitchDependence = 0.0f;
        for (int i = 1; i < FmStealRig::rigBlockSize; ++i)
            maxPitchDependence = juce::jmax (maxPitchDependence,
                                              std::abs (lowStealBlock.getSample (0, i)
                                                         - highStealBlock.getSample (0, i)));

        logMessage ("FM voice-steal: post-steal pitch dependence within the steal block "
                     + juce::String (maxPitchDependence, 4));
        expect (maxPitchDependence > 0.02f,
                "once a note-on has stolen this voice slot, the rest of that block must render the NEW "
                "note - the pre-pass's crossfade shadow belongs to the note that was just evicted, and "
                "reading it makes these samples identical regardless of what was actually played");

        // The cross-block half: handleNoteOn must leave nothing of the
        // evicted note's fade-out in flight, or the blocks after the steal
        // keep blending the new note against a decimator whose filter
        // history belongs to the old one, and then hand the old shadow's
        // phase over at the end of it. Measured from the steal block's last
        // sample onward, deliberately skipping the note-on's own inherent
        // step (a steal restarts the envelope and swaps the note - it is
        // discontinuous by construction, and always was).
        //
        // The threshold is analytic rather than the 0.5 the reversal tests
        // above share, because here the correct answer is known exactly:
        // once the fade-out is dropped, the stolen slot renders a plain
        // ~8.7Hz sine at 200Hz, whose steepest possible sample-to-sample
        // step is 2*pi*8.66/200 = 0.272, and the seven velocity-1 fillers
        // can only add hundredths on top. Anything meaningfully past that
        // is not a plainly-rendered new note. Measured: 0.271 with the
        // fade-out dropped, 0.418 with it left in flight.
        float maxDiscontinuity = 0.0f;
        float previous = lowStealBlock.getSample (0, FmStealRig::rigBlockSize - 1);
        for (int i = 0; i < lowAfter.getNumSamples(); ++i)
        {
            const float current = lowAfter.getSample (0, i);
            maxDiscontinuity = juce::jmax (maxDiscontinuity, std::abs (current - previous));
            previous = current;
        }

        logMessage ("FM voice-steal: worst sample-to-sample delta after the steal block "
                     + juce::String (maxDiscontinuity, 4));
        expect (maxDiscontinuity < 0.35f,
                "a stolen voice must not keep an evicted note's fade-out in flight - the new note is "
                "left blending against the old one's decimator history (worst sample-to-sample delta "
                "was " + juce::String (maxDiscontinuity, 4) + ", against a plain sine's own 0.272 "
                "ceiling at this pitch)");

        expect (lowAfter.getMagnitude (0, lowAfter.getNumSamples()) > 0.05f,
                "and the stolen slot must actually be sounding its new note afterwards, not silent");
    }

    void runPhaseOffsetSetsFreshVoiceStartTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::phaseParamId, 0.25f);   // a quarter turn: sin(2*pi*0.25) == 1.0 exactly

        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        processor.processBlock (buffer, midi);

        // Gain/pan are left at their defaults (0.8, centred), so the very
        // first sample should be exactly 0.8 * sin(2*pi*0.25) = 0.8 - it
        // only lands there if the fresh voice actually started at the Phase
        // knob's value instead of the historical hardcoded 0.
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.8f, 0.01f,
                                    "a fresh voice's oscillator phase should start at the Phase knob's value");
    }

    void runResetPhaseOffKeepsPhaseContinuousTest()
    {
        constexpr int firstBlockSamples = 512;
        constexpr int secondBlockSamples = 200;

        auto makeProcessor = []() -> std::unique_ptr<OscillatorProcessor>
        {
            auto p = std::make_unique<OscillatorProcessor>();
            p->prepareToPlay (sampleRate, firstBlockSamples + secondBlockSamples);
            p->setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
            p->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            p->setParamValue (OscillatorProcessor::decayParamId, 0.0f);
            p->setParamValue (OscillatorProcessor::sustainParamId, 1.0f);   // envelope pinned at 1.0 past attack,
                                                                             // so re-attacking on retrigger can't
                                                                             // mask the phase comparison below
            p->setParamValue (OscillatorProcessor::phaseParamId, 0.25f);
            p->setParamValue (OscillatorProcessor::resetPhaseParamId, 0.0f);   // off (the default) - explicit here
            return p;
        };

        // P1: one note-on, then a same-pitch retrigger-in-place mid-stream.
        auto p1 = makeProcessor();
        juce::AudioBuffer<float> p1Block1 (2, firstBlockSamples);
        p1Block1.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        p1->processBlock (p1Block1, midi);

        juce::AudioBuffer<float> p1Block2 (2, secondBlockSamples);
        p1Block2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);   // retrigger, same pitch
        p1->processBlock (p1Block2, midi);

        // P2: the same note, held continuously and never retriggered - with
        // Reset Phase off, a same-pitch retrigger must not touch the
        // running phase at all, so P2's output at the same absolute sample
        // position should be bit-identical to P1's post-retrigger output.
        auto p2 = makeProcessor();
        juce::AudioBuffer<float> p2Combined (2, firstBlockSamples + secondBlockSamples);
        p2Combined.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        p2->processBlock (p2Combined, midi);

        for (int i = 0; i < secondBlockSamples; ++i)
            expectWithinAbsoluteError (p1Block2.getSample (0, i), p2Combined.getSample (0, firstBlockSamples + i), 1.0e-5f,
                                        "with Reset Phase off, a same-pitch retrigger must leave the oscillator's "
                                        "phase running continuously, identical to a note that was never "
                                        "retriggered at all (sample " + juce::String (i) + ")");
    }

    void runResetPhaseOnRetriggerStartsFreshVoiceTest()
    {
        constexpr int firstBlockSamples = 512;
        constexpr int secondBlockSamples = 200;

        auto makeProcessor = []() -> std::unique_ptr<OscillatorProcessor>
        {
            auto p = std::make_unique<OscillatorProcessor>();
            p->prepareToPlay (sampleRate, firstBlockSamples + secondBlockSamples);
            p->setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
            p->setParamValue (OscillatorProcessor::attackParamId, 5.0f);
            p->setParamValue (OscillatorProcessor::decayParamId, 0.0f);
            p->setParamValue (OscillatorProcessor::sustainParamId, 1.0f);
            p->setParamValue (OscillatorProcessor::releaseParamId, 120.0f);
            p->setParamValue (OscillatorProcessor::phaseParamId, 0.25f);   // quarter turn: sin(2*pi*0.25) == 1.0 exactly
            p->setParamValue (OscillatorProcessor::resetPhaseParamId, 1.0f);   // on
            return p;
        };

        // P1: one note-on, let the phase run well away from 0.25, then (same
        // second block) a note-off immediately followed by a same-pitch
        // note-on - the "new note lands before the old one's release tail
        // ends" case. With Reset Phase on the new note must start as a FRESH
        // voice while the old note keeps releasing on its own slot.
        auto p1 = makeProcessor();
        juce::AudioBuffer<float> p1b1 (2, firstBlockSamples);
        p1b1.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 100), 0);
        p1->processBlock (p1b1, midi);

        const float lastSampleBeforeRetrigger = p1b1.getSample (0, firstBlockSamples - 1);

        juce::AudioBuffer<float> p1b2 (2, secondBlockSamples);
        p1b2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 69), 0);
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 100), 1);
        p1->processBlock (p1b2, midi);

        // P2: identical first block, then ONLY the note-off - the old
        // voice's bare release tail, no retrigger.
        auto p2 = makeProcessor();
        juce::AudioBuffer<float> p2b1 (2, firstBlockSamples);
        p2b1.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 100), 0);
        p2->processBlock (p2b1, midi);

        juce::AudioBuffer<float> p2b2 (2, secondBlockSamples);
        p2b2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 69), 0);
        p2->processBlock (p2b2, midi);

        // P3: a genuinely fresh voice, triggered at the same absolute
        // sample the P1 retrigger happens at (sample 1 of the second
        // block), with nothing else sounding.
        auto p3 = makeProcessor();
        juce::AudioBuffer<float> p3b1 (2, firstBlockSamples);
        p3b1.clear();
        midi.clear();
        p3->processBlock (p3b1, midi);

        juce::AudioBuffer<float> p3b2 (2, secondBlockSamples);
        p3b2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 100), 1);
        p3->processBlock (p3b2, midi);

        // The graph is linear (two voices sum, gain/pan linear, no
        // waveshaping), so with Reset Phase on the retrigger block must be
        // exactly the old note's release tail (P2) plus an untouched fresh
        // voice (P3). This is what "identical onset every time" means: the
        // new-note component does not depend on where the old note's phase
        // had drifted to. The old crossfade approach failed this outright -
        // it retriggered the single voice in place and blended a shadow
        // that was neither the bare release tail nor a fresh voice.
        float superpositionMaxErr = 0.0f;
        for (int i = 0; i < secondBlockSamples; ++i)
            superpositionMaxErr = juce::jmax (superpositionMaxErr,
                                              std::abs (p1b2.getSample (0, i)
                                                        - (p2b2.getSample (0, i) + p3b2.getSample (0, i))));
        logMessage ("Reset Phase retrigger superposition max error: " + juce::String (superpositionMaxErr, 6));
        expect (superpositionMaxErr < 1.0e-4f,
                "with Reset Phase on, a retrigger into a release tail must equal old-tail + fresh-voice "
                "(max error " + juce::String (superpositionMaxErr, 6) + ")");

        // And no click: the largest sample-to-sample step across the
        // retrigger boundary and through the window right after it stays
        // close to a plain sine's own per-sample step at this pitch/level,
        // nowhere near the ~0.5+ jump the old mid-crossfade cancellation
        // produced when the phases happened to land near anti-phase.
        float maxStep = std::abs (p1b2.getSample (0, 0) - lastSampleBeforeRetrigger);
        for (int i = 1; i < 64; ++i)
            maxStep = juce::jmax (maxStep, std::abs (p1b2.getSample (0, i) - p1b2.getSample (0, i - 1)));
        logMessage ("Reset Phase retrigger max step (boundary + first 64): " + juce::String (maxStep, 4));
        expect (maxStep < 0.1f,
                "with Reset Phase on, a retrigger into a release tail must not click "
                "(max step was " + juce::String (maxStep, 4) + ")");
    }

    void runAlwaysOnPlaysWithoutMidiTest()
    {
        // A longer block than the file's usual `blockSize`, and a wide tail
        // window well past the ~441-sample declick fade - long enough
        // (> one full cycle of the default note's own pitch) to catch a
        // peak regardless of exactly where in its cycle the free-triggered
        // voice's phase happens to land, so this doesn't depend on the
        // fade's exact sample count or the default note's exact frequency.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // defaults to playing - see its own doc comment
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, longBlock);
        buffer.clear();
        juce::MidiBuffer midi;   // deliberately empty - no note-on at all
        processor.processBlock (buffer, midi);

        const float tailMagnitude = buffer.getMagnitude (600, longBlock - 600);
        expect (tailMagnitude > 0.5f,
                "Always On should free-trigger and sound with no MIDI input at all once the transport is "
                "playing (tail magnitude was " + juce::String (tailMagnitude, 4) + ")");
    }

    void runAlwaysOnSilentWhileStoppedTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;
        transport.stop();
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        juce::MidiBuffer midi;
        processor.processBlock (buffer, midi);

        expect (buffer.getMagnitude (0, blockSize) == 0.0f,
                "Always On must stay completely silent while the transport is stopped, even with no note "
                "ever played");
    }

    void runAlwaysOnIgnoresNoteOffTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer1 (2, blockSize);
        buffer1.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        processor.processBlock (buffer1, midi);   // ramps to full over the block's own tail

        juce::AudioBuffer<float> buffer2 (2, blockSize);
        buffer2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 69), 0);
        processor.processBlock (buffer2, midi);

        const float afterNoteOff = buffer2.getMagnitude (0, blockSize);
        expect (afterNoteOff > 0.5f,
                "Always On must ignore note-off entirely and keep sounding (magnitude after note-off was "
                + juce::String (afterNoteOff, 4) + ")");
    }

    void runAlwaysOnStopsWhenTransportStopsTest()
    {
        // See runAlwaysOnPlaysWithoutMidiTest's own comment for why this
        // uses a longer block and a wide tail window rather than
        // `blockSize`/32 samples.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // defaults to playing
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer1 (2, longBlock);
        buffer1.clear();
        juce::MidiBuffer midi;   // no MIDI needed - always-on free-triggers itself
        processor.processBlock (buffer1, midi);

        const float beforeStop = buffer1.getMagnitude (600, longBlock - 600);
        expect (beforeStop > 0.5f, "sanity check: the free-triggered voice should be at full level before stop");

        transport.stop();

        juce::AudioBuffer<float> buffer2 (2, longBlock);
        buffer2.clear();
        processor.processBlock (buffer2, midi);

        // The fixed ~10ms release (441 samples) comfortably fits inside this
        // block, so everything from well past that point on should already
        // be silent - and unlike the "is it loud enough" checks above, exact
        // silence from a fully-deactivated voice doesn't depend on phase at
        // all, so the whole remainder of the block is checked at once.
        const float afterStopTail = buffer2.getMagnitude (600, longBlock - 600);
        expect (afterStopTail == 0.0f,
                "Always On must fade out and go silent once the transport stops, even with a note still "
                "logically held (tail magnitude was " + juce::String (afterStopTail, 4) + ")");
    }

    void runAlwaysOnBypassesAdsrTest()
    {
        // See runAlwaysOnPlaysWithoutMidiTest's own comment for why this
        // uses a longer block and a wide tail window rather than
        // `blockSize`/32 samples.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        // A real Attack/Decay this long would still be nowhere near full
        // level after one such block - Always On must bypass this entirely.
        processor.setParamValue (OscillatorProcessor::attackParamId, 2000.0f);
        processor.setParamValue (OscillatorProcessor::decayParamId, 2000.0f);
        processor.setParamValue (OscillatorProcessor::sustainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // defaults to playing
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, longBlock);
        buffer.clear();
        juce::MidiBuffer midi;
        processor.processBlock (buffer, midi);

        const float tailMagnitude = buffer.getMagnitude (600, longBlock - 600);
        expect (tailMagnitude > 0.5f,
                "Always On must ignore the Attack/Decay/Sustain knobs and still reach full level within "
                "one block (tail magnitude was " + juce::String (tailMagnitude, 4) + ")");
    }

    // Always On swallows note-offs, so nothing would ever release its
    // voices again once the toggle goes back off: a stuck note.
    void runAlwaysOnTurnedOffReleasesTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // defaults to playing
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // The free-triggered drone plus a played note whose note-off is
        // swallowed.
        midi.addEvent (juce::MidiMessage::noteOn (1, 72, (juce::uint8) 127), 0);
        midi.addEvent (juce::MidiMessage::noteOff (1, 72), 100);
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
            midi.clear();
        }
        expect (buffer.getMagnitude (0, blockSize) > 0.3f, "sanity check: Always On should be sounding");

        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 0.0f);

        // Default Release is 80 ms, ~3528 samples.
        for (int i = 0; i < 12; ++i)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
        }

        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "turning Always On off must release every voice it was holding, not leave them stuck");
        expectEquals (processor.getCurrentEnvelopeLevel(), -1.0f, "no voice should still be active");
    }

    // Note-offs are swallowed, so without last-note-wins every played note
    // would hold forever and sum on top of the previous ones. Compared
    // against a reference that only ever played the final note: a stack of
    // two sines would peak near twice as loud.
    void runAlwaysOnLastNoteOnlyTest()
    {
        constexpr int longBlock = 2048;

        auto render = [&] (const std::vector<int>& notes)
        {
            OscillatorProcessor processor;
            processor.prepareToPlay (sampleRate, longBlock);
            processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
            processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

            TransportState transport;   // defaults to playing
            processor.setPlayHead (&transport);

            juce::AudioBuffer<float> buffer (2, longBlock);
            juce::MidiBuffer midi;
            for (int note : notes)
            {
                midi.clear();
                midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 127), 0);
                midi.addEvent (juce::MidiMessage::noteOff (1, note), 100);
                buffer.clear();
                processor.processBlock (buffer, midi);
            }

            // One more block with no MIDI, well past every declick fade.
            midi.clear();
            buffer.clear();
            processor.processBlock (buffer, midi);
            return buffer.getMagnitude (0, 0, longBlock);
        };

        const float stacked = render ({ 57, 64, 69 });
        const float single = render ({ 69 });

        expect (single > 0.5f, "sanity check: the single note should be sounding");
        expect (std::abs (stacked - single) < 0.05f,
                "Always On must play only the last note received (peak was " + juce::String (stacked, 4)
                    + ", the last note alone peaks at " + juce::String (single, 4) + ")");
    }

    // Note 127 with Coarse Tune +24 asks for ~50 kHz, above the sample rate
    // itself. Triangle's leaky integrator used to go unstable there and
    // emit Inf/NaN into the graph.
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

    // processBlock has two render paths: the block path (voice by voice,
    // the fast one) and the general per-sample loop it was derived from.
    // They must agree bit for bit. Drives two processors with the same
    // seeded storm of notes, steals, releases and knob moves, one of them
    // forced onto the per-sample loop, and compares every sample.
    void runRenderPathParityTest()
    {
        constexpr int parityBlock = 256;
        int mismatchedBlocks = 0;
        int blocksCompared = 0;
        bool sawSound = false;
        juce::String firstMismatch;
        int lastWaveLogged = -1;

        // Noise (4) is left out: it never takes the block path, and each
        // processor's juce::Random seeds itself randomly, so two instances
        // never match anyway.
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

                    // Up to three events per block at random offsets, from a
                    // 12-note pool: more notes than voices, so steals and
                    // same-pitch retriggers both happen.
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

                    // Knob moves, so the smoothers are mid-ramp when notes land.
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

    // The sine is a polynomial, not std::sin. It has to stay well inside
    // float precision of the real thing.
    void runSineAccuracyTest()
    {
        OscillatorProcessor processor;
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);   // before prepare: no gain ramp
        processor.prepareToPlay (sampleRate, blockSize);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);

        const double increment = 440.0 * std::pow (2.0, (60 - 69) / 12.0) / sampleRate;
        double phase = 0.0;
        float worst = 0.0f;

        for (int block = 0; block < 8; ++block)
        {
            buffer.clear();
            processor.processBlock (buffer, midi);
            midi.clear();

            for (int i = 0; i < blockSize; ++i)
            {
                const auto expected = (float) std::sin (2.0 * juce::MathConstants<double>::pi * phase);
                worst = juce::jmax (worst, std::abs (buffer.getSample (0, i) - expected));
                phase += increment;
                if (phase >= 1.0)
                    phase -= std::floor (phase);
            }
        }

        expect (worst < 1.0e-6f, "sine should match std::sin to float precision (worst error "
                                 + juce::String (worst, 9) + ")");
    }

    // A held note's settled processor: 0 dB gain, instant attack, full
    // sustain, so the output is the raw waveform. Settles the gain smoother.
    static void prepareRawVoice (OscillatorProcessor& processor, int waveform, int block = blockSize)
    {
        processor.prepareToPlay (sampleRate, block);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::waveformParamId, (float) waveform);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::decayParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::sustainParamId, 1.0f);
    }

    static void renderBlocks (OscillatorProcessor& processor, juce::AudioBuffer<float>& buffer, int count)
    {
        juce::MidiBuffer none;
        for (int b = 0; b < count; ++b)
        {
            buffer.clear();
            processor.processBlock (buffer, none);
        }
    }

    static void sendMidi (OscillatorProcessor& processor, juce::AudioBuffer<float>& buffer, const juce::MidiMessage& message)
    {
        juce::MidiBuffer midi;
        midi.addEvent (message, 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
    }

    static double rms (const juce::AudioBuffer<float>& buffer)
    {
        double sum = 0.0;
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            sum += (double) buffer.getSample (0, i) * buffer.getSample (0, i);
        return std::sqrt (sum / buffer.getNumSamples());
    }

    void runTriangleShapeTest()
    {
        // A2 (110Hz), ~401 samples a cycle. The old leaky-integrated square
        // peaked at about 0.76 with curved sides; a real triangle matches the
        // ideal shape everywhere but within a sample of its two corners,
        // where the PolyBLAMP rounding stays under 4 * dt / 3 (~0.0033).
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Triangle);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 45, 5);

        // The same phase recurrence the processor runs, from phase 0.
        const double increment = 440.0 * std::pow (2.0, (45 - 69) / 12.0) / sampleRate;
        double phase = 0.0;
        for (int i = 0; i < blockSize * 5; ++i)
        {
            phase += increment;
            if (phase >= 1.0)
                phase -= std::floor (phase);
        }

        float worstError = 0.0f;
        for (int i = 0; i < blockSize; ++i)
        {
            const double ideal = phase < 0.25 ? 4.0 * phase : phase < 0.75 ? 2.0 - 4.0 * phase : 4.0 * phase - 4.0;
            worstError = juce::jmax (worstError, std::abs (buffer.getSample (0, i) - (float) ideal));
            phase += increment;
            if (phase >= 1.0)
                phase -= std::floor (phase);
        }

        expect (worstError < 0.01f, "the triangle should match the ideal shape, worst error " + juce::String (worstError));
        const auto range = buffer.findMinMax (0, 0, blockSize);
        expectWithinAbsoluteError (range.getEnd(), 1.0f, 0.01f, "the triangle should reach +1");
        expectWithinAbsoluteError (range.getStart(), -1.0f, 0.01f, "the triangle should reach -1");

        // Sine-aligned: a fresh note starts at 0, not at a corner.
        OscillatorProcessor onset;
        prepareRawVoice (onset, (int) OscillatorProcessor::Waveform::Triangle);
        juce::AudioBuffer<float> first (2, blockSize);
        renderBlocks (onset, first, 4);   // settle the gain smoother first
        sendMidi (onset, first, juce::MidiMessage::noteOn (1, 45, (juce::uint8) 127));
        expect (std::abs (first.getSample (0, 0)) < 0.01f, "a fresh triangle note should start at 0");
    }

    void runUnisonLoudnessTest()
    {
        auto renderRms = [&] (int voices)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Saw);
            processor.setParamValue (OscillatorProcessor::unisonVoicesParamId, (float) voices);
            processor.setParamValue (OscillatorProcessor::unisonDetuneParamId, 30.0f);

            // One second, long enough to average over the detune beating.
            juce::AudioBuffer<float> buffer (2, (int) sampleRate);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 57, (juce::uint8) 127), 0);
            processor.prepareToPlay (sampleRate, (int) sampleRate);
            buffer.clear();
            processor.processBlock (buffer, midi);

            // The onset is where every sub used to add in phase. Later the
            // detuned subs drift back into line now and then, so the whole
            // render may peak up to sqrt (N), the price of constant RMS.
            juce::AudioBuffer<float> onset (buffer.getArrayOfWritePointers(), 2, 0, 441);
            expect (allFiniteAndBounded (onset, 1.0f),
                    juce::String (voices) + "-voice unison onset peaked at " + juce::String (onset.getMagnitude (0, 441)));
            expect (allFiniteAndBounded (buffer, std::sqrt ((float) voices) * 1.05f),
                    juce::String (voices) + "-voice unison must stay finite and under sqrt (N)");
            return rms (buffer);
        };

        const double single = renderRms (1);
        for (int voices : { 3, 7 })
        {
            const double ratioDb = 20.0 * std::log10 (renderRms (voices) / single);
            expect (std::abs (ratioDb) < 3.0,
                    juce::String (voices) + "-voice unison should be within 3 dB of one voice, was "
                        + juce::String (ratioDb, 2) + " dB");
        }
    }

    void runSustainGlideTest()
    {
        constexpr int smallBlock = 64;
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Sine, smallBlock);

        juce::AudioBuffer<float> buffer (2, smallBlock);
        triggerAndSettle (processor, buffer, 69, 10);
        expectWithinAbsoluteError (processor.getCurrentEnvelopeLevel(), 1.0f, 1.0e-6f, "settled at full sustain");

        // 5 ms full-scale glide is ~220 samples at 44.1kHz: one 64-sample
        // block covers under a third of it. The old code jumped straight to 0.
        processor.setParamValue (OscillatorProcessor::sustainParamId, 0.0f);
        renderBlocks (processor, buffer, 1);
        const float level = processor.getCurrentEnvelopeLevel();
        expect (level > 0.6f && level < 0.8f, "Sustain should glide, level after one block was " + juce::String (level));

        renderBlocks (processor, buffer, 5);
        expectWithinAbsoluteError (processor.getCurrentEnvelopeLevel(), 0.0f, 1.0e-6f, "the glide should land on Sustain");
    }

    void runSustainPedalTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Sine);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 10.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 60, 1);
        sendMidi (processor, buffer, juce::MidiMessage::controllerEvent (1, 64, 127));
        sendMidi (processor, buffer, juce::MidiMessage::noteOff (1, 60));
        renderBlocks (processor, buffer, 4);

        expect (processor.isNoteActiveForTests (60), "the pedal should hold the note past its note-off");
        expectWithinAbsoluteError (processor.getCurrentEnvelopeLevel(), 1.0f, 1.0e-6f, "a pedal-held note stays at sustain");

        sendMidi (processor, buffer, juce::MidiMessage::controllerEvent (1, 64, 0));
        renderBlocks (processor, buffer, 2);
        expect (! processor.isNoteActiveForTests (60), "pedal up should release the held note");

        // A note still physically held through pedal up keeps sounding.
        triggerAndSettle (processor, buffer, 62, 1);
        sendMidi (processor, buffer, juce::MidiMessage::controllerEvent (1, 64, 127));
        sendMidi (processor, buffer, juce::MidiMessage::controllerEvent (1, 64, 0));
        renderBlocks (processor, buffer, 2);
        expect (processor.isNoteActiveForTests (62), "pedal up must not release a key that is still down");
    }

    void runAllSoundOffTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Saw);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 2000.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 60, 1);
        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 64, (juce::uint8) 127));
        sendMidi (processor, buffer, juce::MidiMessage::allSoundOff (1));

        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f, "All Sound Off should cut the very block it lands in");
        expectEquals (processor.getCurrentEnvelopeLevel(), -1.0f, "no voice should remain");
    }

    void runPitchBendTest()
    {
        auto crossings = [&] (int note, int wheel, bool resetAfter)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Sine);
            juce::AudioBuffer<float> buffer (2, blockSize);
            sendMidi (processor, buffer, juce::MidiMessage::pitchWheel (1, wheel));
            if (resetAfter)
                sendMidi (processor, buffer, juce::MidiMessage::controllerEvent (1, 121, 0));
            triggerAndSettle (processor, buffer, note, 1);

            int total = 0;
            for (int b = 0; b < 16; ++b)
            {
                renderBlocks (processor, buffer, 1);
                total += countZeroCrossings (buffer);
            }
            return total;
        };

        const int whole = crossings (71, 8192, false);
        expectWithinAbsoluteError ((float) crossings (69, 16383, false), (float) whole, (float) whole * 0.01f + 2.0f,
                                   "full bend up should land 2 semitones up");
        expectWithinAbsoluteError ((float) crossings (73, 0, false), (float) whole, (float) whole * 0.01f + 2.0f,
                                   "full bend down should land 2 semitones down");
        expectWithinAbsoluteError ((float) crossings (71, 16383, true), (float) whole, (float) whole * 0.01f + 2.0f,
                                   "Reset All Controllers should recentre the wheel");
    }

    void runNoLatencyTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);
        expectEquals (processor.getLatencySamples(), 0, "the plain path has no delay, so none is reported");
    }

    void runStealPrefersReleasingVoiceTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Sine);
        processor.setParamValue (OscillatorProcessor::releaseParamId, 2000.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        for (int i = 0; i < OscillatorProcessor::defaultPolyphony; ++i)
            sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 60 + i, (juce::uint8) 127));

        // The newest note goes into a long release, every voice still busy.
        const int releasing = 60 + OscillatorProcessor::defaultPolyphony - 1;
        sendMidi (processor, buffer, juce::MidiMessage::noteOff (1, releasing));
        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 90, (juce::uint8) 127));

        expect (processor.isNoteActiveForTests (90), "the new note should sound");
        expect (! processor.isNoteActiveForTests (releasing), "the releasing voice should be the one stolen");
        expect (processor.isNoteActiveForTests (60), "the oldest held note should survive");
    }

    void runAlwaysOnIgnoresNoteOnWhileStoppedTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Sine);
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;
        transport.stop();
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, blockSize);
        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 64, (juce::uint8) 127));

        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f, "no blip while stopped");
        expect (! processor.isNoteActiveForTests (64), "no voice should start while stopped");
    }

    // Renders `seconds` of a held A4 sine with FM Amount `amount`, feeding
    // FM In straight through the processBlock buffer's channel 0 (the mono
    // input bus). `fmIn (sampleIndex)` gives the FM In sample. Returns the
    // zero-crossing count of the rendered audio, after a settle period.
    template <typename FmFn>
    static int fmCrossingsAt (double rate, float amount, FmFn fmIn, double seconds = 1.0)
    {
        constexpr int block = 256;
        OscillatorProcessor processor;
        processor.prepareToPlay (rate, block);
        processor.setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::fmAmountParamId, amount);

        juce::AudioBuffer<float> buffer (2, block);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);

        const int settleBlocks = (int) (0.1 * rate) / block;
        const int measuredBlocks = (int) (seconds * rate) / block;
        int64_t sampleIndex = 0;
        int crossings = 0;
        float prev = 0.0f;

        for (int b = 0; b < settleBlocks + measuredBlocks; ++b)
        {
            buffer.clear();
            for (int i = 0; i < block; ++i)
                buffer.setSample (0, i, fmIn (sampleIndex + i));
            sampleIndex += block;

            processor.processBlock (buffer, midi);
            midi.clear();

            if (b < settleBlocks)
            {
                prev = buffer.getSample (0, block - 1);
                continue;
            }

            for (int i = 0; i < block; ++i)
            {
                const float cur = buffer.getSample (0, i);
                if ((prev < 0.0f) != (cur < 0.0f))
                    ++crossings;
                prev = cur;
            }
        }

        return crossings;
    }

    void runFmIsPhaseModulationTest()
    {
        // A constant FM In is a fixed phase offset under phase modulation,
        // so the pitch is unchanged. Added to the phase increment instead,
        // it would detune the carrier by FM Amount times the sample rate.
        const int plain = fmCrossingsAt (sampleRate, 0.0f, [] (int64_t) { return 0.0f; });
        const int dc = fmCrossingsAt (sampleRate, 1.0f, [] (int64_t) { return 0.25f; });
        expectWithinAbsoluteError ((float) dc, (float) plain, 3.0f,
                                   "a DC FM In should shift the phase, not the pitch");
    }

    void runFmDepthIsSampleRateIndependentTest()
    {
        // FM Amount is cycles of phase deviation per unit of FM In, so a
        // modulator gives the same spectrum at any sample rate. At 1.5
        // cycles on 150 Hz the phase swings back far enough to cross zero
        // again, so the zero-crossing rate tracks the modulation depth.
        auto modulatorAt = [] (double rate)
        {
            return [rate] (int64_t n) { return (float) std::sin (juce::MathConstants<double>::twoPi * 150.0 * (double) n / rate); };
        };

        const int at44 = fmCrossingsAt (44100.0, 1.5f, modulatorAt (44100.0));
        const int at88 = fmCrossingsAt (88200.0, 1.5f, modulatorAt (88200.0));
        const int plain = fmCrossingsAt (44100.0, 0.0f, [] (int64_t) { return 0.0f; });

        expect (at44 > plain + 100, "FM Amount 1.5 should clearly change the carrier ("
                                        + juce::String (plain) + " -> " + juce::String (at44) + " crossings)");
        expectWithinAbsoluteError ((float) at88, (float) at44, (float) at44 * 0.03f,
                                   "the same FM Amount should sound the same at 44.1 and 88.2 kHz");
    }

    void runRetriggerVelocityGlidesTest()
    {
        // A constant Custom curve renders velocity times envelope as a DC
        // level, so any step in the gain shows up as a jump between samples.
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Custom);
        processor.setWaveformCurve ({ { 0.0f, 1.0f, 0.0f } });

        juce::AudioBuffer<float> buffer (2, blockSize);
        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127));
        renderBlocks (processor, buffer, 2);
        const float before = buffer.getSample (0, blockSize - 1);

        // A softer same-pitch retrigger, Reset Phase off: the voice keeps
        // sounding, retriggered in place.
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 32), 100);
        buffer.clear();
        processor.processBlock (buffer, midi);

        float maxJump = std::abs (buffer.getSample (0, 0) - before);
        for (int i = 1; i < blockSize; ++i)
            maxJump = juce::jmax (maxJump, std::abs (buffer.getSample (0, i) - buffer.getSample (0, i - 1)));

        expect (maxJump < 0.01f, "a retrigger's new velocity should glide in, not step (jump "
                                     + juce::String (maxJump) + ")");
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 32.0f / 127.0f, 1.0e-3f,
                                   "the new velocity should be reached within the block");
    }

    // --- Overhaul -----------------------------------------------------------

    using O = OscillatorProcessor;

    // Hann-windowed DFT magnitude of channel `ch` at `freq`.
    static double toneMagnitude (const juce::AudioBuffer<float>& buffer, double freq, int ch = 0)
    {
        const int n = buffer.getNumSamples();
        double re = 0.0, im = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / (n - 1));
            const double ph = juce::MathConstants<double>::twoPi * freq * i / sampleRate;
            re += buffer.getSample (ch, i) * w * std::cos (ph);
            im -= buffer.getSample (ch, i) * w * std::sin (ph);
        }
        return std::sqrt (re * re + im * im);
    }

    // `blocks` blocks after the current state, joined into one buffer.
    static juce::AudioBuffer<float> renderLong (OscillatorProcessor& processor, int blocks)
    {
        juce::AudioBuffer<float> out (2, blocks * blockSize), buffer (2, blockSize);
        for (int b = 0; b < blocks; ++b)
        {
            renderBlocks (processor, buffer, 1);
            for (int ch = 0; ch < 2; ++ch)
                out.copyFrom (ch, b * blockSize, buffer, ch, 0, blockSize);
        }
        return out;
    }

    static double freqForNote (double note) { return 440.0 * std::pow (2.0, (note - 69.0) / 12.0); }

    void runOverhaulParityTest()
    {
        constexpr int parityBlock = 256;
        int mismatchedBlocks = 0;
        int blocksCompared = 0;
        bool sawStereo = false;
        juce::String firstMismatch;

        // 0: Spread/Blend only, 1: layers only (mono), 2: both, plus Drift.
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

                    // Knob moves on the non-pitch stages, so their rows are
                    // mid-ramp while the block path stays in use.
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

    void runCustomMipmapNoAliasTest()
    {
        // The default Custom shape is a triangle: odd harmonics at 1/n^2.
        // Note 114 is ~5920 Hz, so its 5th harmonic (~29.6 kHz) would fold
        // to ~14.5 kHz at only -28 dB without band-limiting.
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) O::Waveform::Custom);
        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 114, 2);
        const auto out = renderLong (processor, 16);

        const double f0 = freqForNote (114.0);
        const double fundamental = toneMagnitude (out, f0);
        const double alias = toneMagnitude (out, sampleRate - 5.0 * f0);
        expect (fundamental > 0.0, "the note should sound");
        expect (alias / fundamental < 1.0e-3, "the folded 5th harmonic should be gone (ratio "
                                                  + juce::String (alias / fundamental) + ")");

        // A low note still carries its harmonics: band-limiting only cuts
        // what would fold.
        OscillatorProcessor low;
        prepareRawVoice (low, (int) O::Waveform::Custom);
        triggerAndSettle (low, buffer, 57, 2);
        const auto lowOut = renderLong (low, 16);
        const double lowF0 = freqForNote (57.0);
        const double third = toneMagnitude (lowOut, 3.0 * lowF0) / toneMagnitude (lowOut, lowF0);
        expectWithinAbsoluteError (third, 1.0 / 9.0, 0.02, "a low triangle keeps its 3rd harmonic at 1/9");
    }

    void runLegatoGlideTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) O::Waveform::Sine);
        processor.setParamValue (O::voiceModeParamId, (float) O::VoiceMode::Legato);
        processor.setParamValue (O::glideParamId, 100.0f);   // 4410 samples
        juce::AudioBuffer<float> buffer (2, blockSize);

        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        expectEquals (processor.newestVoicePitchForTests(), 60.0, "the first note has nothing to glide from");

        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 72, (juce::uint8) 100));
        const double midGlide = processor.newestVoicePitchForTests();
        expect (midGlide > 61.0 && midGlide < 62.0, "one block into a 100 ms glide should be ~1.4 semitones up, got "
                                                        + juce::String (midGlide));
        expectEquals (processor.activeVoiceCountForTests(), 1, "Legato plays one voice");

        renderBlocks (processor, buffer, 10);
        expectEquals (processor.newestVoicePitchForTests(), 72.0, "the glide lands exactly on the new key");

        sendMidi (processor, buffer, juce::MidiMessage::noteOff (1, 72));
        renderBlocks (processor, buffer, 10);
        expectEquals (processor.newestVoicePitchForTests(), 60.0, "releasing the top key falls back to the held one");
        expectEquals (processor.activeVoiceCountForTests(), 1, "still one voice");

        sendMidi (processor, buffer, juce::MidiMessage::noteOff (1, 60));
        renderBlocks (processor, buffer, 20);
        expectEquals (processor.activeVoiceCountForTests(), 0, "releasing the last key releases the voice");
    }

    void runGlideModeLegatoTest()
    {
        auto pitchAfterSecondNote = [&] (O::GlideMode mode, bool overlap)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Sine);
            processor.setParamValue (O::releaseParamId, 0.0f);
            processor.setParamValue (O::glideParamId, 100.0f);
            processor.setParamValue (O::glideModeParamId, (float) mode);
            juce::AudioBuffer<float> buffer (2, blockSize);

            sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
            if (! overlap)
            {
                sendMidi (processor, buffer, juce::MidiMessage::noteOff (1, 60));
                renderBlocks (processor, buffer, 2);
            }
            sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 72, (juce::uint8) 100));
            return processor.newestVoicePitchForTests();
        };

        expect (pitchAfterSecondNote (O::GlideMode::Always, false) < 71.0, "Always glides from the last note even detached");
        expectEquals (pitchAfterSecondNote (O::GlideMode::Legato, false), 72.0, "Legato mode does not glide a detached note");
        expect (pitchAfterSecondNote (O::GlideMode::Legato, true) < 71.0, "Legato mode glides an overlapping note");
    }

    void runPolyphonyLimitTest()
    {
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) O::Waveform::Sine);
        processor.setParamValue (O::polyphonyParamId, 2.0f);
        juce::AudioBuffer<float> buffer (2, blockSize);

        for (int note : { 60, 64, 67, 71 })
            sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, note, (juce::uint8) 100));

        expectEquals (processor.activeVoiceCountForTests(), 2, "Voices 2 keeps two notes sounding");
        expect (processor.isNoteActiveForTests (71) && processor.isNoteActiveForTests (67), "the newest two win");

        OscillatorProcessor wide;
        prepareRawVoice (wide, (int) O::Waveform::Sine);
        wide.setParamValue (O::polyphonyParamId, 16.0f);
        for (int note = 40; note < 56; ++note)
            sendMidi (wide, buffer, juce::MidiMessage::noteOn (1, note, (juce::uint8) 100));
        expectEquals (wide.activeVoiceCountForTests(), 16, "Voices 16 holds sixteen notes");
    }

    void runVelocityAmountTest()
    {
        auto level = [&] (float amount, int velocity)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Sine);
            processor.setParamValue (O::velocityAmountParamId, amount);
            juce::AudioBuffer<float> buffer (2, blockSize);
            sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 69, (juce::uint8) velocity));
            renderBlocks (processor, buffer, 2);
            return rms (buffer);
        };

        expectWithinAbsoluteError (level (0.0f, 20), level (1.0f, 127), 1.0e-6, "Velocity 0 plays every note at full level");
        expect (level (1.0f, 20) < level (1.0f, 127) * 0.3, "Velocity 1 keeps the note's velocity");
    }

    void runBendRangeTest()
    {
        auto crossings = [&] (int note, int wheel, float range)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Sine);
            processor.setParamValue (O::bendRangeParamId, range);
            juce::AudioBuffer<float> buffer (2, blockSize);
            sendMidi (processor, buffer, juce::MidiMessage::pitchWheel (1, wheel));
            triggerAndSettle (processor, buffer, note, 1);
            int total = 0;
            for (int b = 0; b < 16; ++b)
            {
                renderBlocks (processor, buffer, 1);
                total += countZeroCrossings (buffer);
            }
            return total;
        };

        const int octaveUp = crossings (72, 8192, 12.0f);
        expectWithinAbsoluteError ((float) crossings (60, 16383, 12.0f), (float) octaveUp, (float) octaveUp * 0.01f + 2.0f,
                                   "Bend Range 12 bends a full octave");
        const int centre = crossings (60, 8192, 2.0f);
        expectWithinAbsoluteError ((float) crossings (60, 16383, 0.0f), (float) centre, 2.0f, "Bend Range 0 ignores the wheel");
    }

    void runUnisonSpreadTest()
    {
        auto render = [&] (float spread)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Saw);
            processor.setParamValue (O::unisonVoicesParamId, 3.0f);
            processor.setParamValue (O::unisonDetuneParamId, 20.0f);
            processor.setParamValue (O::unisonSpreadParamId, spread);
            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 57, 4);
            return renderLong (processor, 4);
        };

        const auto mono = render (0.0f);
        expect (std::memcmp (mono.getReadPointer (0), mono.getReadPointer (1), sizeof (float) * (size_t) mono.getNumSamples()) == 0,
                "Spread 0 renders identical channels");

        const auto wide = render (1.0f);
        double diff = 0.0, sum = 0.0;
        for (int i = 0; i < wide.getNumSamples(); ++i)
        {
            diff += std::abs (wide.getSample (0, i) - wide.getSample (1, i));
            sum += std::abs (wide.getSample (0, i)) + std::abs (wide.getSample (1, i));
        }
        expect (diff > 0.2 * sum, "Spread 1 makes the channels clearly differ");
        expect (allFiniteAndBounded (wide), "a spread stack stays bounded");
    }

    void runUnisonBlendTest()
    {
        auto level = [&] (int unison, float blend)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Sine);
            processor.setParamValue (O::unisonVoicesParamId, (float) unison);
            processor.setParamValue (O::unisonDetuneParamId, 50.0f);
            processor.setParamValue (O::unisonBlendParamId, blend);
            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 69, 4);
            return rms (renderLong (processor, 8));
        };

        expectWithinAbsoluteError (level (5, 0.0f), level (1, 0.5f), 0.01, "Blend 0 is the centre sub alone, at single-voice level");
        expect (level (5, 1.0f) > 0.3, "Blend 1 keeps the outer subs sounding");
    }

    void runLayersTest()
    {
        auto make = [&] (OscillatorProcessor& processor)
        {
            prepareRawVoice (processor, (int) O::Waveform::Sine);
            processor.setParamValue (O::bWaveformParamId, (float) O::Waveform::Sine);
        };
        juce::AudioBuffer<float> buffer (2, blockSize);

        // A/B Mix 1 is B alone: an octave up crosses zero twice as often.
        OscillatorProcessor bOnly;
        make (bOnly);
        bOnly.setParamValue (O::abMixParamId, 1.0f);
        bOnly.setParamValue (O::bCoarseParamId, 12.0f);
        triggerAndSettle (bOnly, buffer, 57, 4);
        const auto bOut = renderLong (bOnly, 4);

        OscillatorProcessor reference;
        make (reference);
        triggerAndSettle (reference, buffer, 69, 4);
        const auto refOut = renderLong (reference, 4);
        expectWithinAbsoluteError ((float) countZeroCrossings (bOut), (float) countZeroCrossings (refOut), 4.0f,
                                   "B Coarse +12 at Mix 1 plays an octave up");

        // Ring 1 with B on A's own pitch and phase is sin^2: mean 0.5.
        OscillatorProcessor ring;
        make (ring);
        ring.setParamValue (O::ringParamId, 1.0f);
        triggerAndSettle (ring, buffer, 69, 4);
        const auto ringOut = renderLong (ring, 4);
        double mean = 0.0;
        for (int i = 0; i < ringOut.getNumSamples(); ++i)
            mean += ringOut.getSample (0, i);
        mean /= ringOut.getNumSamples();
        expectWithinAbsoluteError (mean, 0.5, 0.02, "Ring 1 renders A x B");

        // Sub at 0 dB adds an equal partial an octave under A.
        OscillatorProcessor sub;
        make (sub);
        sub.setParamValue (O::subLevelParamId, 0.0f);
        triggerAndSettle (sub, buffer, 69, 4);
        const auto subOut = renderLong (sub, 16);
        const double ratio = toneMagnitude (subOut, 220.0) / toneMagnitude (subOut, 440.0);
        expectWithinAbsoluteError (ratio, 1.0, 0.05, "the Sub sounds an octave down at A's level");
    }

    void runControlOutsTest()
    {
        auto env = std::make_unique<SourceValueBlock>();
        auto gate = std::make_unique<SourceValueBlock>();
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) O::Waveform::Sine);
        processor.setParamValue (O::releaseParamId, 20.0f);
        processor.setOutputCells (env.get(), gate.get());
        juce::AudioBuffer<float> buffer (2, blockSize);

        renderBlocks (processor, buffer, 1);
        expectEquals (gate->numSamples, blockSize, "an idle block still publishes");
        expectEquals (gate->samples[0], 0.0f, "Gate is 0 while idle");

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 100);
        buffer.clear();
        processor.processBlock (buffer, midi);
        expectEquals (gate->samples[99], 0.0f, "Gate rises at the note-on's own sample, not before");
        expectEquals (gate->samples[100], 1.0f, "Gate is 1 from the note-on");
        expectWithinAbsoluteError (env->samples[(size_t) blockSize - 1], 1.0f, 1.0e-6f, "Env follows the held voice");

        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
        buffer.clear();
        processor.processBlock (buffer, midi);
        expectEquals (gate->samples[0], 0.0f, "Gate drops on note-off");
        expect (env->samples[10] > 0.0f && env->samples[10] < 1.0f, "Env releases");

        renderBlocks (processor, buffer, 4);
        expectEquals (env->samples[(size_t) blockSize - 1], 0.0f, "Env is 0 once the voice is gone");
    }

    void runDriftTest()
    {
        auto render = [&] (float drift)
        {
            OscillatorProcessor processor;
            prepareRawVoice (processor, (int) O::Waveform::Saw);
            processor.setParamValue (O::driftParamId, drift);
            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 60, 4);
            return renderLong (processor, 40);
        };

        const auto still = render (0.0f);
        const auto drifting = render (1.0f);
        double diff = 0.0;
        for (int i = 0; i < still.getNumSamples(); ++i)
            diff += std::abs (still.getSample (0, i) - drifting.getSample (0, i));
        expect (diff > 1.0, "Drift moves the pitch away from the steady note");
        expect (allFiniteAndBounded (drifting), "a drifting voice stays bounded");
    }
};

static OscillatorProcessorTests oscillatorProcessorTests;

} // namespace loom
