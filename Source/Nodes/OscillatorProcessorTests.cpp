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

    // FM source ignoring MIDI. So carrier notes
    // can't retrigger the modulator.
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

    void runCustomWaveformTest()
    {
        // A constant curve renders without zero crossings.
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

        // An octave up doubles zero crossings.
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
        // The default curve must be audible.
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

    void runUnisonDetunePitchTest()
    {
        // Guards the per-block pitch hoist with unison.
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
            processor.setParamValue (OscillatorProcessor::waveformParamId, 3.0f);   // saw, rich harmonics
            processor.setParamValue (OscillatorProcessor::attackParamId, 0.0f);
            processor.setParamValue (OscillatorProcessor::unisonVoicesParamId, unisonVoices);
            processor.setParamValue (OscillatorProcessor::unisonDetuneParamId, unisonDetune);

            juce::AudioBuffer<float> buffer (2, blockSize);
            triggerAndSettle (processor, buffer, 69, 0);
            return buffer;
        };

        // One unison voice ignores Detune.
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
        // Several blocks outrun the 5ms decay.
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
        processor.setParamValue (OscillatorProcessor::decayParamId, 1000.0f);   // still decaying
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

        // Several blocks outrun the 10ms release.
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

    void runFmInPortTest()
    {
        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, blockSize);

        // FM In is the one mono audio input.
        expectEquals (processor.getBusCount (true), 1,
                      "OscillatorProcessor should have exactly one audio input bus (FM In)");
        auto* fmInBus = processor.getBus (true, 0);
        expect (fmInBus != nullptr, "FM In bus should exist");
        expectEquals (fmInBus->getNumberOfChannels(), 1, "FM In should be mono");

        // FM Amount stores and clamps.
        processor.setParamValue (OscillatorProcessor::fmAmountParamId, 3.0f);
        processor.setParamValue (OscillatorProcessor::fmAmountParamId, 999.0f);
        // Only proves the new id doesn't crash.
    }

    // Renders `carrier` with optional FM, past Attack.
    //
    // DESIGN NOTE: processors must be heap-allocated.
    // The graph deletes them; stack objects crash.
    static juce::AudioBuffer<float> renderCarrierWithOptionalFm (OscillatorProcessor& carrier,
                                                                   OscillatorProcessor* fmIn,
                                                                   float fmAmountValue)
    {
        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        // DESIGN NOTE: let all node IDs auto-assign.
        // Explicit ones collided, returning null.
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
            // FM In is the carrier's bus 0.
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

        // Two settle blocks: the first only warms FM.
        buffer.clear();
        graph.processBlock (buffer, midi);
        buffer.clear();
        graph.processBlock (buffer, midi);

        return buffer;
    }

    void runFmBypassIsIdenticalTest()
    {
        // Only FM Amount 0 guarantees bit-identity.
        // Heap-allocated: the graph owns these.
        auto* plainCarrier = new OscillatorProcessor();
        plainCarrier->prepareToPlay (sampleRate, blockSize);
        auto plain = renderCarrierWithOptionalFm (*plainCarrier, nullptr, 0.0f);

        auto* zeroAmountCarrier = new OscillatorProcessor();
        zeroAmountCarrier->prepareToPlay (sampleRate, blockSize);
        auto* modulator = new OscillatorProcessor();
        modulator->prepareToPlay (sampleRate, blockSize);
        // Wired but FM Amount 0: still a no-op.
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
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f); // slow modulator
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

        // Max FM, non-sine: worst case.
        auto out = renderCarrierWithOptionalFm (*carrier, modulator, 8.0f);
        expect (allFiniteAndBounded (out, 4.0f),
                "even extreme FM must never produce NaN/Inf or blow far past a sane amplitude range");

        // Unwired at max FM must stay sane.
        auto* unwiredCarrier = new OscillatorProcessor();
        unwiredCarrier->prepareToPlay (sampleRate, blockSize);
        auto unwiredOut = renderCarrierWithOptionalFm (*unwiredCarrier, nullptr, 8.0f);
        expect (allFiniteAndBounded (unwiredOut, 4.0f),
                "FM Amount > 0 with nothing wired in must still render sane, finite audio");
    }

    void runFmNoBlockBoundaryClickTest()
    {
        // Heap-allocated: the graph owns these.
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
        // 0.15, not 3.0: deep FM legitimately swings
        // sample to sample. That trips the click check.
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

        // Don't settle first: the engagement block is
        // under test. Three blocks cover it.
        midi.clear();
        for (int block = 0; block < 3; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            // 0.5 is generous; seam bugs jump further.
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity across a block boundary while FM is engaged");
            lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);
        }

        // 128-sample blocks cross more seams.
        // Compare each jump with local motion. Because
        // deep FM moves fast anyway.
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

                // Largest nearby delta, excluding the boundary.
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

    // Engaging FM on a held note: cold decimator.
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
        // FM engaged mid-stream below.
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // Not 1:1, which swings past the threshold.
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Settle without FM.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Engage FM while sustaining.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);

        // Short, as in runFmNoBlockBoundaryClickTest.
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

    // A new voice while FM is warm. It has
    // a cold decimator next block.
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

        // Gain 0.4: two summed voices would overshoot.
        carrier->setParamValue (OscillatorProcessor::gainParamId, juce::Decibels::gainToDecibels (0.4f));
        carrier->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        // 0.15, as above.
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

        // Let the first voice warm up.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // A second note in a fresh voice.
        midi.addEvent (juce::MidiMessage::noteOn (1, 76, (juce::uint8) 127), 0);

        // Short, as above.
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

    // Decimating the unison sum must stay bounded.
    // and still apply FM.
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

        // Worst case: Square, full unison, max FM.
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

    // Disengaging has the same group delay jump.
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
        // Engaged from the start.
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

        // Let warm-up, crossfade and ramp finish.
        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, blockSize - 1);

        // Turn FM off while sustaining.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.0f);

        // Covers the ramp, fade-out and settling.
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

    // Blocks under 64 samples make crossfades span blocks.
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

        // The crossfade needs at least two blocks.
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

    // Guards Triangle under FM warming.
    // An old integrator double-advanced there.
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

        // Compare with local motion, not a fixed 0.5.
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

    // Disengaging during a fade-in must reverse in place.
    // 500Hz and 4-sample blocks make that reachable.
    // A low note avoids aliasing.
    void runFmEngageThenImmediateDisengageNoDropoutTest()
    {
        constexpr double testSampleRate = 500.0;
        constexpr int testBlockSize = 4;
        constexpr int testNote = 15;   // ~19.4Hz: slope stays under 0.5.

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
        // FM engaged and disengaged below.
        modulator->setParamValue (OscillatorProcessor::gainParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::attackParamId, 0.0f);
        modulator->setParamValue (OscillatorProcessor::coarseTuneParamId, -12.0f);

        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, testNote, (juce::uint8) 127), 0);
        juce::AudioBuffer<float> buffer (2, testBlockSize);
        buffer.clear();
        graph.processBlock (buffer, midi);
        midi.clear();

        // Settle without FM.
        for (int i = 0; i < 4; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }
        float lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Next block ramps; the one after warms.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.15f);

        buffer.clear();
        graph.processBlock (buffer, midi);
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the block where fmAmount's ramp starts moving");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        buffer.clear();
        graph.processBlock (buffer, midi);   // warming block, queues the fade-in
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the warming block itself");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Disengage before the fade-in consumes anything.
        carrier->setParamValue (OscillatorProcessor::fmAmountParamId, 0.0f);

        // Covers fade-in, reversal and settling.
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

    // Same, with the fade-in about half consumed.
    void runFmDisengageDuringFadeInNoDropoutTest()
    {
        constexpr double testSampleRate = 500.0;
        constexpr int testBlockSize = 4;
        constexpr int testNote = 15;   // ~19.4Hz, as above.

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
        graph.processBlock (buffer, midi);   // warming block, queues the fade-in
        expect (std::abs (buffer.getSample (0, 0) - lastSampleOfPrevBlock) < 0.5f,
                "no large discontinuity on the warming block itself");
        lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);

        // Eight blocks in, the fade-in is half done.
        for (int block = 0; block < 8; ++block)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
            const float firstSampleOfThisBlock = buffer.getSample (0, 0);
            expect (std::abs (firstSampleOfThisBlock - lastSampleOfPrevBlock) < 0.5f,
                    "no large discontinuity while the fade-in crossfade is still in progress");
            lastSampleOfPrevBlock = buffer.getSample (0, testBlockSize - 1);
        }

        // Disengage mid-flight.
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

    // --- FM crossfade reversal tests ---
    // FM Amount can sweep back through zero mid-fade.
    // since it is an automation target.
    //
    // DESIGN NOTE: 200Hz and 4-sample blocks make
    // reversal depth exactly predictable.
    // DESIGN NOTE: note 0 and FM 0.03 keep slopes
    // under 0.5. So failures are real glitches.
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

        // False across transitions not under test.
        bool checkDiscontinuities = true;

        float lastSample = 0.0f;
        float maxDiscontinuity = 0.0f;
        float maxAbsSample = 0.0f;
        bool allFinite = true;

        FmReversalRig()
        {
            // Heap-allocated: the graph owns it.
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

            // Settle smoothers without FM.
            renderBlocks (4);
            maxDiscontinuity = 0.0f;
            maxAbsSample = 0.0f;
            allFinite = true;
        }

        void setFmAmount (float value) const
        {
            carrier->setParamValue (OscillatorProcessor::fmAmountParamId, value);
        }

        // Checks every delta: ringing can peak mid-block.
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

    // One engage, consume, disengage cycle.
    // Reversal lands at `64 - 4 * (fadeInBlocks + 1)` remaining.
    // 14 is the deepest; 15 and up don't reverse.
    static void runOneReversalCycle (FmReversalRig& rig, int fadeInBlocks, int settleBlocks)
    {
        rig.setFmAmount (FmReversalRig::rigFmAmount);
        rig.renderBlocks (2);                 // ramp block, warming block
        rig.renderBlocks (fadeInBlocks);      // consume the fade-in
        rig.setFmAmount (0.0f);
        rig.renderBlocks (2);                 // stale read, then disengage
        rig.renderBlocks (settleBlocks);
    }

    // Sweeps reversal depths, catching decimator input steps.
    void runFmDeepReversalNoDecimatorStepTest()
    {
        float worstSeen = 0.0f;

        for (int fadeInBlocks = 6; fadeInBlocks <= 16; ++fadeInBlocks)
        {
            FmReversalRig rig;

            // Past the longest fade-out and group delay.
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

    // Reversal before any blend means no fade-out.
    // Reversed state must not stick afterwards.
    void runFmReversalAtFullRemainingBoundaryTest()
    {
        FmReversalRig rig;

        rig.setFmAmount (FmReversalRig::rigFmAmount);
        rig.renderBlocks (1);                 // ramp completes.
        rig.setFmAmount (0.0f);               // before FM is warm.
        rig.renderBlocks (1);                 // queues the fade-in.
        rig.renderBlocks (20);                // disengage fires.

        expect (rig.allFinite, "output stays finite across a zero-length reversed fade-out");
        expect (rig.maxDiscontinuity < 0.5f,
                "a reversal with nothing yet blended needs no fade-out at all and must not glitch "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");

        // A fresh engage must still behave cleanly.
        rig.maxDiscontinuity = 0.0f;
        runOneReversalCycle (rig, 20, 30);

        expect (rig.allFinite, "output stays finite through the subsequent fresh FM cycle");
        expect (rig.maxAbsSample < 2.0f, "output stays bounded through the subsequent fresh FM cycle");
        expect (rig.maxDiscontinuity < 0.5f,
                "a fresh FM engage/disengage after the zero-length-reversal boundary still behaves "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");
    }

    // Three reversals back to back.
    // Checks skip re-engage: that cancel click is
    // pre-existing and out of scope.
    void runFmRepeatedReversalsStayConsistentTest()
    {
        FmReversalRig rig;

        for (int reversal = 0; reversal < 3; ++reversal)
        {
            rig.checkDiscontinuities = false;
            rig.setFmAmount (FmReversalRig::rigFmAmount);
            rig.renderBlocks (2);             // ramp and warm.
            rig.renderBlocks (6);             // consume 24 of 64 samples
            rig.setFmAmount (0.0f);
            rig.renderBlocks (2);             // disengage: 7-block reversed fade-out.

            rig.checkDiscontinuities = true;
            // Only the last runs to completion.
            rig.renderBlocks (reversal < 2 ? 5 : 30);
        }

        expect (rig.allFinite, "output stays finite across three consecutive FM crossfade reversals");
        expect (rig.maxAbsSample < 2.0f, "output stays bounded across three consecutive reversals");
        expect (rig.maxDiscontinuity < 0.5f,
                "every reversed fade-out across three consecutive reversals stays click-free "
                "(worst sample-to-sample delta was " + juce::String (rig.maxDiscontinuity, 4) + ")");

        // The voice must still be sounding.
        expect (rig.buffer.getMagnitude (0, 0, FmReversalRig::rigBlockSize) > 0.05f,
                "the note is still audibly sounding once the last reversal has fully settled");
    }

    // --- voice stealing during an FM crossfade ---
    // Note-ons land after the pre-pass computed
    // crossfade data. So stale data must be dropped.
    // Needs full voices and quiet fillers.
    // The modulator ignores MIDI.
    struct FmStealRig
    {
        static constexpr double rigSampleRate = 200.0;
        static constexpr int rigBlockSize = 4;
        static constexpr int victimNote = 0;      // ~8.2Hz: slope stays under 0.5.
        static constexpr float rigFmAmount = 0.03f;
        static constexpr double modulatorHz = 4.0;

        juce::AudioProcessorGraph graph;
        juce::AudioBuffer<float> buffer;
        juce::MidiBuffer emptyMidi;
        OscillatorProcessor* carrier = nullptr;

        FmStealRig()
        {
            // Heap-allocated: the graph owns it.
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

            // Victim first, so it gets stolen.
            juce::MidiBuffer victim;
            victim.addEvent (juce::MidiMessage::noteOn (1, victimNote, (juce::uint8) 127), 0);
            renderBlock (victim);

            // Fillers occupy every other slot.
            juce::MidiBuffer fillers;
            for (int i = 1; i < OscillatorProcessor::defaultPolyphony; ++i)
                fillers.addEvent (juce::MidiMessage::noteOn (1, victimNote + 1 + i, (juce::uint8) 1), 0);
            renderBlock (fillers);

            // Settle before asking for FM.
            renderBlocks (4);
        }

        void setFmAmount (float value) const
        {
            carrier->setParamValue (OscillatorProcessor::fmAmountParamId, value);
        }

        void renderBlock (const juce::MidiBuffer& midi)
        {
            juce::MidiBuffer thisBlock (midi);   // processBlock needs non-const
            buffer.clear();
            graph.processBlock (buffer, thisBlock);
        }

        void renderBlocks (int n)
        {
            for (int i = 0; i < n; ++i)
                renderBlock (emptyMidi);
        }
    };

    // Engage, partly fade in, reverse, then steal.
    // The steal lands with 24 fade-out samples left.
    // near peak phase divergence.
    static constexpr int stealAfterBlockCount = 8;

    static void runStealScenario (FmStealRig& rig, int stealNote,
                                   juce::AudioBuffer<float>& stealBlock,
                                   juce::AudioBuffer<float>& afterBlocks)
    {
        rig.setFmAmount (FmStealRig::rigFmAmount);
        rig.renderBlocks (2);       // ramp block, warming block
        rig.renderBlocks (6);       // consume 24 of 64
        rig.setFmAmount (0.0f);
        rig.renderBlocks (2);       // stale read, then disengage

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
        // Runs differ only in the stolen note.
        // so output after it must differ.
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

        // Sample 0 keeps the old phase, so must match.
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

        // No fade-out may survive the steal.
        // A plain 8.7Hz sine steps at most 0.272.
        // Measured 0.271 fixed, 0.418 broken.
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
        processor.setParamValue (OscillatorProcessor::phaseParamId, 0.25f);   // sin is 1.0

        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        processor.processBlock (buffer, midi);

        // Expect 0.8, so Phase set the start.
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
            p->setParamValue (OscillatorProcessor::sustainParamId, 1.0f);   // pinned, so re-attack cannot mask
            p->setParamValue (OscillatorProcessor::phaseParamId, 0.25f);
            p->setParamValue (OscillatorProcessor::resetPhaseParamId, 0.0f);   // off, the default
            return p;
        };

        // P1: note, then same-pitch retrigger.
        auto p1 = makeProcessor();
        juce::AudioBuffer<float> p1Block1 (2, firstBlockSamples);
        p1Block1.clear();
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);
        p1->processBlock (p1Block1, midi);

        juce::AudioBuffer<float> p1Block2 (2, secondBlockSamples);
        p1Block2.clear();
        midi.clear();
        midi.addEvent (juce::MidiMessage::noteOn (1, 69, (juce::uint8) 127), 0);   // retrigger
        p1->processBlock (p1Block2, midi);

        // P2: held, never retriggered. Must match P1.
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
            p->setParamValue (OscillatorProcessor::phaseParamId, 0.25f);   // sin is 1.0
            p->setParamValue (OscillatorProcessor::resetPhaseParamId, 1.0f);   // on
            return p;
        };

        // P1: note-off then same-pitch note-on.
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

        // P2: only the release tail.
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

        // P3: a fresh voice at the same sample.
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

        // Linear graph: retrigger equals P2 plus P3.
        float superpositionMaxErr = 0.0f;
        for (int i = 0; i < secondBlockSamples; ++i)
            superpositionMaxErr = juce::jmax (superpositionMaxErr,
                                              std::abs (p1b2.getSample (0, i)
                                                        - (p2b2.getSample (0, i) + p3b2.getSample (0, i))));
        logMessage ("Reset Phase retrigger superposition max error: " + juce::String (superpositionMaxErr, 6));
        expect (superpositionMaxErr < 1.0e-4f,
                "with Reset Phase on, a retrigger into a release tail must equal old-tail + fresh-voice "
                "(max error " + juce::String (superpositionMaxErr, 6) + ")");

        // No click across the retrigger.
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
        // Long block, so a peak is caught.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // starts out playing
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer (2, longBlock);
        buffer.clear();
        juce::MidiBuffer midi;   // no note-on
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
        processor.processBlock (buffer1, midi);   // ramps to full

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
        // Long block, see runAlwaysOnPlaysWithoutMidiTest.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // defaults to playing
        processor.setPlayHead (&transport);

        juce::AudioBuffer<float> buffer1 (2, longBlock);
        buffer1.clear();
        juce::MidiBuffer midi;   // Always On self-triggers
        processor.processBlock (buffer1, midi);

        const float beforeStop = buffer1.getMagnitude (600, longBlock - 600);
        expect (beforeStop > 0.5f, "sanity check: the free-triggered voice should be at full level before stop");

        transport.stop();

        juce::AudioBuffer<float> buffer2 (2, longBlock);
        buffer2.clear();
        processor.processBlock (buffer2, midi);

        // Past the 10ms release, all must be silent.
        const float afterStopTail = buffer2.getMagnitude (600, longBlock - 600);
        expect (afterStopTail == 0.0f,
                "Always On must fade out and go silent once the transport stops, even with a note still "
                "logically held (tail magnitude was " + juce::String (afterStopTail, 4) + ")");
    }

    void runAlwaysOnBypassesAdsrTest()
    {
        // Long block, see runAlwaysOnPlaysWithoutMidiTest.
        constexpr int longBlock = 2048;

        OscillatorProcessor processor;
        processor.prepareToPlay (sampleRate, longBlock);
        processor.setParamValue (OscillatorProcessor::waveformParamId, 0.0f);   // sine
        // Always On must bypass this long Attack.
        processor.setParamValue (OscillatorProcessor::attackParamId, 2000.0f);
        processor.setParamValue (OscillatorProcessor::decayParamId, 2000.0f);
        processor.setParamValue (OscillatorProcessor::sustainParamId, 0.0f);
        processor.setParamValue (OscillatorProcessor::alwaysOnParamId, 1.0f);

        TransportState transport;   // starts out playing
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

    // Switching Always On off must release voices.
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

        // The drone plus a note with swallowed note-off.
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

    // Last note wins; a stack would peak double.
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

            // One more block without MIDI, past declick fades.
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

    // The polynomial sine must stay near std::sin.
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

    // Settled raw voice: output is the bare waveform.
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
        // The triangle matches ideal except near corners.
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Triangle);

        juce::AudioBuffer<float> buffer (2, blockSize);
        triggerAndSettle (processor, buffer, 45, 5);

        // Same phase recurrence as the processor.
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
        renderBlocks (onset, first, 4);   // settle gain first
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

            // Onset must not stack in phase.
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

        // One 64-sample block covers under a third.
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

        // The newest note goes into a long release. Every voice still busy.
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

    // Renders A4 with FM from `fmIn`.
    // Returns zero crossings after settling.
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
        // Constant FM In is a phase offset: pitch unchanged.
        const int plain = fmCrossingsAt (sampleRate, 0.0f, [] (int64_t) { return 0.0f; });
        const int dc = fmCrossingsAt (sampleRate, 1.0f, [] (int64_t) { return 0.25f; });
        expectWithinAbsoluteError ((float) dc, (float) plain, 3.0f,
                                   "a DC FM In should shift the phase, not the pitch");
    }

    void runFmDepthIsSampleRateIndependentTest()
    {
        // Depth is in cycles, so sample rate independent.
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
        // A constant curve exposes gain steps as jumps.
        OscillatorProcessor processor;
        prepareRawVoice (processor, (int) OscillatorProcessor::Waveform::Custom);
        processor.setWaveformCurve ({ { 0.0f, 1.0f, 0.0f } });

        juce::AudioBuffer<float> buffer (2, blockSize);
        sendMidi (processor, buffer, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127));
        renderBlocks (processor, buffer, 2);
        const float before = buffer.getSample (0, blockSize - 1);

        // Softer retrigger in place, Reset Phase off.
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

    void runCustomMipmapNoAliasTest()
    {
        // Note 114's 5th harmonic would fold audibly.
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

        // Low notes keep their harmonics.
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

        // Ring 1 with B at A's phase is sin^2: mean 0.5.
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

        // Sub at 0 dB adds an equal octave-down partial.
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
