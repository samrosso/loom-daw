#include "AudioLoopProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 800.0;   // beats land on whole samples
    constexpr int blockSize = 200;
    constexpr double bpm = 60.0;           // samplesPerBeat = 800 at this rate/tempo

    // Constant level, deterministic under any resampling.
    juce::AudioBuffer<float> makeConstantSample (float level, int lengthSamples = 4000)
    {
        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, level);
        return buffer;
    }

    // Step signal, so tests can locate the read position.
    juce::AudioBuffer<float> makeStepSample (float lowLevel, float highLevel, int lengthSamples, int transitionSample)
    {
        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, i < transitionSample ? lowLevel : highLevel);
        return buffer;
    }

    AudioLoopProcessor::ResolvedTrack oneClipTrack (const juce::AudioBuffer<float>& source, double startBeat,
                                                    double lengthBeats, double sourceOffsetSeconds = 0.0)
    {
        AudioLoopProcessor::ResolvedTrack track;
        track.clips.push_back ({ &source, sampleRate, startBeat, lengthBeats, sourceOffsetSeconds });
        return track;
    }

    // stretchBpm alone determines the stretch ratio.
    AudioLoopProcessor::ResolvedTrack oneClipTrackStretched (const juce::AudioBuffer<float>& source, double startBeat,
                                                             double lengthBeats, StretchMode mode, double stretchBpm)
    {
        AudioLoopProcessor::ResolvedTrack track;
        track.clips.push_back ({ &source, sampleRate, startBeat, lengthBeats, 0.0, mode, stretchBpm });
        return track;
    }

    // Runs `blocks` in Global Loop mode, returning the last.
    // Many blocks get past the stretch warm-up.
    juce::AudioBuffer<float> runBlocks (AudioLoopProcessor& proc, TransportState& transport, int blocks)
    {
        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        for (int b = 0; b < blocks; ++b)
        {
            buffer.clear();
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);
        }

        return buffer;
    }

    // One-clip track with explicit envelope fields.
    AudioLoopProcessor::ResolvedTrack oneClipTrackWithEnvelope (const juce::AudioBuffer<float>& source, double startBeat,
                                                                double lengthBeats, double gainLinear, bool muted,
                                                                double fadeInBeats, double fadeInCurve,
                                                                double fadeOutBeats, double fadeOutCurve)
    {
        AudioLoopProcessor::ResolvedTrack track;
        AudioLoopProcessor::ResolvedClip clip;
        clip.sampleBuffer = &source;
        clip.sourceSampleRate = sampleRate;
        clip.startBeat = startBeat;
        clip.lengthBeats = lengthBeats;
        clip.gainLinear = gainLinear;
        clip.muted = muted;
        clip.fadeInBeats = fadeInBeats;
        clip.fadeInCurve = fadeInCurve;
        clip.fadeOutBeats = fadeOutBeats;
        clip.fadeOutCurve = fadeOutCurve;
        track.clips.push_back (clip);
        return track;
    }
}

/**
    Offline AudioLoopProcessor harness: mode combinations,
    clip mixing, and bus routing without a graph.
*/
class AudioLoopProcessorTests final : public juce::UnitTest
{
public:
    AudioLoopProcessorTests() : juce::UnitTest ("AudioLoopProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Global+Loop stays phase-locked to the absolute song grid and repeats every pass");
        runGlobalLoopTest();

        beginTest ("Global+One-Shot plays once from when the transport starts, then stays silent, restarting only on stop+play");
        runGlobalOneShotTest();

        beginTest ("Trigger+Loop: a note-on resets to the start and loops forever, ignoring note-off");
        runTriggerLoopTest();

        beginTest ("Trigger+One-Shot: plays through once, then stays silent until the next note-on");
        runTriggerOneShotTest();

        beginTest ("Hold: note-off hard-stops immediately, sample-accurately, regardless of loop mode");
        runHoldStopTest();

        beginTest ("each track renders into its own bus, and the master bus sums every track");
        runPerTrackAndMasterBusTest();

        beginTest ("removeTrackSlot removes the right track and shifts survivors down");
        runRemoveTrackSlotTest();

        beginTest ("time-stretch: Resample stretches a clip's audio to fill a longer lengthBeats");
        runResampleStretchTest();

        beginTest ("time-stretch: Wsola stretches a clip's audio to fill a longer lengthBeats, staying audible past where natural playback would have ended");
        runWsolaStretchTest();

        beginTest ("time-stretch: Wsola consumes the source at exactly the stretched rate, so the audio ends where the clip's cut does");
        runWsolaTimingTest();

        beginTest ("AudioLoop editor Tier 1: a clip's gainLinear scales output by exactly that factor");
        runGainScalesOutputTest();

        beginTest ("AudioLoop editor Tier 1: a fade-in ramps from silence to full across fadeInBeats, and at curve == 0 its midpoint is within tolerance of half level - exactly linear");
        runFadeInRampTest();

        beginTest ("Arrangement mode: clips play once at their song position, past the loop length, ignoring Trigger mode");
        runArrangementModeTest();

        beginTest ("time-stretch: Wsola and PhaseVocoder output does not depend on the block size, even past the engines' frame");
        runStretchBlockSizeIndependenceTest();

        beginTest ("pitch: +12 st doubles and -12 st halves a sine's frequency, in Natural, Wsola and PhaseVocoder");
        runPitchShiftFrequencyTest();
    }

private:
    void runArrangementModeTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        // Trigger with no note: arrangement mode must ignore it.
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 1.0f);
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);

        // The clip sits past the one-block loop end.
        auto source = makeConstantSample (0.6f);
        proc.setTracks ({ oneClipTrack (source, 0.5, 0.25) }, 0.25);
        proc.setArrangementMode (true);
        expect (proc.isArrangementMode());

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        float levels[4] {};
        for (auto& level : levels)
        {
            buffer.clear();
            proc.processBlock (buffer, midi);
            level = buffer.getMagnitude (0, 0, blockSize);
            transport.advance (blockSize);
        }

        expectEquals (levels[0], 0.0f, "beats 0 to 0.25: before the clip");
        expectEquals (levels[1], 0.0f, "beats 0.25 to 0.5: before the clip");
        expectWithinAbsoluteError (levels[2], 0.6f, 0.02f, "beats 0.5 to 0.75: the clip plays at its song position");
        expectEquals (levels[3], 0.0f, "beats 0.75 to 1: no loop wrap, the clip played once");
        expectEquals (proc.getCurrentPlaybackFraction(), -1.0f, "no loop fraction in arrangement mode");

        // Stopped: silent.
        transport.stop();
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, 0, blockSize), 0.0f, "a stopped transport is silent");

        // Outside arrangement mode it's silent again.
        transport.play();
        transport.advance (2 * blockSize);
        proc.setArrangementMode (false);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, 0, blockSize), 0.0f, "leaving arrangement mode restores Trigger mode");
    }

    void runGlobalLoopTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto source = makeConstantSample (0.6f);
        // Loop is one block, so pass two proves repeating.
        proc.setTracks ({ oneClipTrack (source, 0.0, 0.25) }, 0.25);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "the first pass should render the clip's constant level");
        transport.advance (blockSize);

        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.6f, 0.02f,
                                   "Loop mode should still be audible on the second pass, phase-locked to the grid");
    }

    void runGlobalOneShotTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 1.0f);     // One-Shot

        auto source = makeConstantSample (0.6f);
        proc.setTracks ({ oneClipTrack (source, 0.0, 0.25) }, 0.25);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        // The transport starts playing: clip from its start.
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "the first pass should render the clip");
        transport.advance (blockSize);

        // One-Shot must NOT restart at the boundary.
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "One-Shot must stay silent after finishing, not restart on the next pass");

        // Only Stop then Play restarts it.
        transport.stop();
        buffer.clear();
        proc.processBlock (buffer, midi);   // updates "was playing" tracking
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f, "nothing should play while the transport is stopped");

        transport.play();
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "a fresh play press should restart the one-shot pass from the top");
    }

    void runTriggerLoopTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);   // Trigger and Hold need it for tempo
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 1.0f);   // Trigger
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto source = makeConstantSample (0.6f);
        proc.setTracks ({ oneClipTrack (source, 0.0, 0.25) }, 0.25);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "a note-on should immediately start playback from the top");
        midi.clear();

        // Trigger ignores note-off.
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 10);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "Trigger mode should keep looping after note-off, not stop");
        midi.clear();

        // One more block without MIDI: still looping.
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "Trigger+Loop should keep repeating indefinitely once triggered");
    }

    void runTriggerOneShotTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 1.0f);   // Trigger
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 1.0f);     // One-Shot

        auto source = makeConstantSample (0.6f);
        proc.setTracks ({ oneClipTrack (source, 0.0, 0.25) }, 0.25);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "a note-on should play the clip through once");
        midi.clear();

        buffer.clear();
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "One-Shot should stay silent after finishing, with no further MIDI");

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "a fresh note-on should retrigger a new one-shot pass");
    }

    void runHoldStopTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 2.0f);   // Hold
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop: note-off wins even here

        auto source = makeConstantSample (0.6f);
        // A long loop, so it can't end itself.
        proc.setTracks ({ oneClipTrack (source, 0.0, 4.0) }, 4.0);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 100);   // halfway through the block

        buffer.clear();
        proc.processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 50), 0.6f, 0.02f,
                                   "should be audible before the note-off");
        expectWithinAbsoluteError (buffer.getSample (0, 150), 0.0f, 0.001f,
                                   "should be silent immediately after the note-off, sample-accurately, even under Loop mode");
    }

    void runPerTrackAndMasterBusTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);

        // Same sequence as GraphModel::addAudioLoopTrack.
        expect (proc.addBus (false), "adding a second track bus should succeed");
        proc.addTrackSlot();

        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto sourceA = makeConstantSample (0.25f);
        auto sourceB = makeConstantSample (0.15f);
        proc.setTracks ({ oneClipTrack (sourceA, 0.0, 0.25), oneClipTrack (sourceB, 0.0, 0.25) }, 0.25);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        proc.processBlock (buffer, midi);

        auto master = proc.getBusBuffer (buffer, false, 0);
        auto track1 = proc.getBusBuffer (buffer, false, 1);
        auto track2 = proc.getBusBuffer (buffer, false, 2);

        expectWithinAbsoluteError (track1.getSample (0, blockSize - 1), 0.25f, 0.02f, "track 1's own bus should carry only track 1's clip");
        expectWithinAbsoluteError (track2.getSample (0, blockSize - 1), 0.15f, 0.02f, "track 2's own bus should carry only track 2's clip");
        expectWithinAbsoluteError (master.getSample (0, blockSize - 1), 0.40f, 0.02f, "the master bus should sum every track");
    }

    void runRemoveTrackSlotTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);

        // Mirrors GraphModel's addBus and addTrackSlot pairing.
        expect (proc.addBus (false));
        proc.addTrackSlot();
        expect (proc.addBus (false));
        proc.addTrackSlot();

        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto sourceA = makeConstantSample (0.1f);
        auto sourceB = makeConstantSample (0.2f);
        auto sourceC = makeConstantSample (0.3f);
        proc.setTracks ({ oneClipTrack (sourceA, 0.0, 0.25), oneClipTrack (sourceB, 0.0, 0.25), oneClipTrack (sourceC, 0.0, 0.25) },
                       0.25);

        // Remove the MIDDLE track. Only a trailing bus shrinks.
        proc.removeTrackSlot (1);
        expect (proc.removeBus (false), "shrinking the live bus count by one should succeed");

        proc.prepareToPlay (sampleRate, blockSize);   // re-prepare after the bus change

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        proc.processBlock (buffer, midi);

        auto track1 = proc.getBusBuffer (buffer, false, 1);
        auto track2 = proc.getBusBuffer (buffer, false, 2);

        expectWithinAbsoluteError (track1.getSample (0, blockSize - 1), 0.1f, 0.02f,
                                   "the first surviving track should be untouched");
        expectWithinAbsoluteError (track2.getSample (0, blockSize - 1), 0.3f, 0.02f,
                                   "the third track's content should have shifted down into the second slot");
    }

    // A step source proves the transition moved by ratio.
    void runResampleStretchTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        // Transition at beat 0.5. A 2x stretch moves it to 1.0.
        auto source = makeStepSample (0.0f, 0.6f, 800, 400);
        proc.setTracks ({ oneClipTrackStretched (source, 0.0, 2.0, StretchMode::Resample, 120.0) }, 3.0);

        auto beforeTransition = runBlocks (proc, transport, 3);   // through beat 0.75
        expectWithinAbsoluteError (beforeTransition.getSample (0, blockSize - 1), 0.0f, 0.05f,
                                   "before the stretched transition point (beat 1.0), output should still be low");

        auto afterTransition = runBlocks (proc, transport, 2);   // through beat 1.25
        expectWithinAbsoluteError (afterTransition.getSample (0, blockSize - 1), 0.6f, 0.05f,
                                   "past the stretched transition point, output should have caught up to high");
    }

    // 2x Wsola stays audible past the natural end.
    void runWsolaStretchTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        // 5 beats natural, stretched 2x by stretchBpm.
        auto source = makeConstantSample (0.6f, 4000);
        proc.setTracks ({ oneClipTrackStretched (source, 0.0, 10.0, StretchMode::Wsola, 120.0) }, 12.0);

        // Beat 7: past natural end, inside the stretch.
        auto buffer = runBlocks (proc, transport, 28);

        expect (std::abs (buffer.getSample (0, blockSize - 1)) > 0.3f,
               "a 2x-stretched Wsola clip should still be clearly audible at beat 7, "
               "past where the unstretched 5-beat source would already be silent");
    }

    // Search nudges must never accumulate into position.
    // Sources step to silence at natural sample 2000.
    // At 2x, beat 3.25 sounds, past beat 5 silent.
    void runWsolaTimingTest()
    {
        auto runWith = [this] (const juce::AudioBuffer<float>& source, const juce::String& label)
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);

            AudioLoopProcessor proc;
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
            proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
            proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

            proc.setTracks ({ oneClipTrackStretched (source, 0.0, 8.0, StretchMode::Wsola, 120.0) }, 8.0);

            juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
            juce::MidiBuffer midi;
            float beforeEndRms = 0.0f;
            float afterEndPeak = 0.0f;

            for (int b = 0; b < 32; ++b)   // through beat 8
            {
                buffer.clear();
                proc.processBlock (buffer, midi);
                transport.advance (blockSize);

                if (b == 13)   // beat 3.25 to 3.5
                    beforeEndRms = buffer.getRMSLevel (0, 0, blockSize);
                if (b >= 21)   // beat 5.25 on, one block margin for searchRadius
                    afterEndPeak = juce::jmax (afterEndPeak, buffer.getMagnitude (0, 0, blockSize));
            }

            expect (beforeEndRms > 0.2f, label + ": still playing the source at beat 3.25, got RMS " + juce::String (beforeEndRms));
            expect (afterEndPeak < 0.001f, label + ": silent once the stretched source ends at beat 5, got peak " + juce::String (afterEndPeak));        };

        juce::Random random (1234);
        juce::AudioBuffer<float> noise (1, 4000);
        for (int i = 0; i < 4000; ++i)
            noise.setSample (0, i, i < 2000 ? (random.nextFloat() * 2.0f - 1.0f) * 0.6f : 0.0f);

        runWith (noise, "noise");
        runWith (makeStepSample (0.6f, 0.0f, 4000, 2000), "constant");
    }

    // gainLinear is a plain multiplier.
    void runGainScalesOutputTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto source = makeConstantSample (0.6f);
        proc.setTracks ({ oneClipTrackWithEnvelope (source, 0.0, 0.25, 0.5, false, 0.0, 0.0, 0.0, 0.0) }, 0.25);

        auto buffer = runBlocks (proc, transport, 1);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.3f, 0.01f,
                                   "a clip with gainLinear 0.5 should render at exactly half the source level");
    }

    // A whole-clip fade, so key points hit block boundaries.
    void runFadeInRampTest()
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (bpm);

        AudioLoopProcessor proc;
        proc.setPlayHead (&transport);
        proc.prepareToPlay (sampleRate, blockSize);
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

        auto source = makeConstantSample (0.8f);
        proc.setTracks ({ oneClipTrackWithEnvelope (source, 0.0, 1.0, 1.0, false, 1.0, 0.0, 0.0, 0.0) }, 1.0);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.0f, 0.02f,
                                   "right at the clip's own start, a fade-in should render silence");
        transport.advance (blockSize);

        buffer.clear();
        proc.processBlock (buffer, midi);
        transport.advance (blockSize);

        buffer.clear();
        proc.processBlock (buffer, midi);   // this block's first sample sits exactly at beat 0.5
        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.4f, 0.02f,
                                   "at curve == 0, the fade-in's own midpoint should be within tolerance of half "
                                   "the source level - exactly linear");
        transport.advance (blockSize);

        buffer.clear();
        proc.processBlock (buffer, midi);   // last sample at the fade's end
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.8f, 0.02f,
                                   "by the end of fadeInBeats, the fade-in should have ramped up to the clip's full level");
    }

    // Channel 0 zero crossings after warm-up.
    // Exact enough on a sine to tell octaves apart.
    int countZeroCrossings (AudioLoopProcessor& proc, TransportState& transport, int warmupBlocks, int blocks)
    {
        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        int crossings = 0;
        float prev = 0.0f;

        for (int b = 0; b < warmupBlocks + blocks; ++b)
        {
            buffer.clear();
            proc.processBlock (buffer, midi);
            transport.advance (blockSize);

            if (b < warmupBlocks)
            {
                prev = buffer.getSample (0, blockSize - 1);
                continue;
            }

            for (int i = 0; i < blockSize; ++i)
            {
                const float v = buffer.getSample (0, i);
                if ((prev < 0.0f && v >= 0.0f) || (prev >= 0.0f && v < 0.0f))
                    ++crossings;
                prev = v;
            }
        }

        return crossings;
    }

    // Stretch output must not depend on block size.
    void runStretchBlockSizeIndependenceTest()
    {
        constexpr int sourceLength = 32000;   // 40 beats natural.
        constexpr int totalSamples = 16384;   // inside clip and loop
        juce::Random random (99);
        juce::AudioBuffer<float> source (1, sourceLength);
        for (int i = 0; i < sourceLength; ++i)
            source.setSample (0, i, 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * 25.0 * (double) i / sampleRate)
                                        + 0.1f * (random.nextFloat() * 2.0f - 1.0f));

        auto renderWith = [&] (StretchMode mode, double pitchSemitones, int block)
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);

            AudioLoopProcessor proc;
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, block);
            proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
            proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

            AudioLoopProcessor::ResolvedTrack track;
            AudioLoopProcessor::ResolvedClip clip { &source, sampleRate, 0.0, 40.0, 0.0, mode, 90.0 };   // 1.5x stretch
            clip.pitchRatio = std::pow (2.0, pitchSemitones / 12.0);
            track.clips.push_back (clip);
            proc.setTracks ({ track }, 40.0);
            transport.play();

            juce::AudioBuffer<float> out (1, totalSamples);
            juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), block);
            juce::MidiBuffer midi;

            for (int done = 0; done < totalSamples; done += block)
            {
                buffer.clear();
                proc.processBlock (buffer, midi);
                transport.advance (block);
                out.copyFrom (0, done, buffer, 0, 0, juce::jmin (block, totalSamples - done));
            }
            return out;
        };

        for (auto mode : { StretchMode::Wsola, StretchMode::PhaseVocoder })
        {
            for (double pitchSemitones : { 0.0, 7.0 })
            {
                const auto label = juce::String ("mode ") + juce::String ((int) mode) + ", pitch " + juce::String (pitchSemitones);
                const auto small = renderWith (mode, pitchSemitones, 128);
                const auto large = renderWith (mode, pitchSemitones, 4096);

                float maxDiff = 0.0f;
                for (int i = 0; i < totalSamples; ++i)
                    maxDiff = juce::jmax (maxDiff, std::abs (small.getSample (0, i) - large.getSample (0, i)));

                expect (small.getRMSLevel (0, 4096, totalSamples - 4096) > 0.1f, label + ": the stretched clip should be audible");
                expect (maxDiff < 1.0e-4f, label + ": 4096-sample blocks should render what 128-sample blocks do, max diff "
                                               + juce::String (maxDiff));
            }
        }
    }

    void runPitchShiftFrequencyTest()
    {
        // 25 Hz at 800 Hz: 32 samples per period.
        constexpr int sourceLength = 16000;
        juce::AudioBuffer<float> sine (1, sourceLength);
        for (int i = 0; i < sourceLength; ++i)
            sine.setSample (0, i, 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 25.0 * (double) i / sampleRate));

        auto crossingsFor = [&] (StretchMode mode, double semitones)
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (bpm);

            AudioLoopProcessor proc;
            proc.setPlayHead (&transport);
            proc.prepareToPlay (sampleRate, blockSize);
            proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
            proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop

            AudioLoopProcessor::ResolvedTrack track;
            AudioLoopProcessor::ResolvedClip clip { &sine, sampleRate, 0.0, 20.0, 0.0, mode, 0.0 };
            clip.pitchRatio = std::pow (2.0, semitones / 12.0);
            track.clips.push_back (clip);
            proc.setTracks ({ track }, 20.0);

            // 3 s measured: 75 periods, so 150 crossings.
            return countZeroCrossings (proc, transport, 16, 12);
        };

        for (auto mode : { StretchMode::Natural, StretchMode::Wsola, StretchMode::PhaseVocoder })
        {
            const auto label = juce::String ("mode ") + juce::String ((int) mode);
            const int base = crossingsFor (mode, 0.0);
            const int up = crossingsFor (mode, 12.0);
            const int down = crossingsFor (mode, -12.0);

            expect (std::abs (base - 150) <= 4, label + ": untransposed sine should cross 150 times, got " + juce::String (base));
            expect (std::abs (up - 300) <= 15, label + ": +12 st should double the crossings to ~300, got " + juce::String (up));
            expect (std::abs (down - 75) <= 8, label + ": -12 st should halve the crossings to ~75, got " + juce::String (down));
        }
    }
};

static AudioLoopProcessorTests audioLoopProcessorTests;

} // namespace loom
