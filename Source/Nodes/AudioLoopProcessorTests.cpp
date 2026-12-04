#include "AudioLoopProcessor.h"
#include "../Graph/TransportState.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 800.0;   // chosen so beats land on whole samples - see PianoRollProcessorTests.cpp's own file comment
    constexpr int blockSize = 200;
    constexpr double bpm = 60.0;           // samplesPerBeat = 800 at this rate/tempo

    // A long, constant-level mono buffer - deterministic under linear-
    // interpolated resampling at any playback rate, same precedent
    // SamplerProcessorTests.cpp's own makeConstantSample() establishes.
    juce::AudioBuffer<float> makeConstantSample (float level, int lengthSamples = 4000)
    {
        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, level);
        return buffer;
    }

    // A "step" test signal - `lowLevel` for the first `transitionSample`
    // samples, `highLevel` after - deterministic and gives the time-stretch
    // tests below something to actually locate in time (a constant sample
    // can't distinguish "read at the right source position" from "read at
    // any position," since every position holds the same value).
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

    // stretchBpm has no default - every stretched-clip test below must state
    // explicitly what native tempo the cut represents, since (post-fix)
    // that's the ONLY thing that determines the stretch ratio; lengthBeats
    // no longer does (see AudioLoopProcessor.cpp's own "time-stretch pass"
    // comment in renderWindow).
    AudioLoopProcessor::ResolvedTrack oneClipTrackStretched (const juce::AudioBuffer<float>& source, double startBeat,
                                                             double lengthBeats, StretchMode mode, double stretchBpm)
    {
        AudioLoopProcessor::ResolvedTrack track;
        track.clips.push_back ({ &source, sampleRate, startBeat, lengthBeats, 0.0, mode, stretchBpm });
        return track;
    }

    // Drives `blocks` worth of processBlock/transport.advance in Global+Loop
    // mode - the shared setup every time-stretch test below wants (a clip
    // spanning the whole loop, running for many blocks so a WSOLA/
    // PhaseVocoder voice gets well past its own one-hop warm-up transient -
    // see AudioLoopProcessor.h's own "time-stretch state" DESIGN NOTE's
    // "known v1 limitation" paragraph for why that transient exists at all).
    // Returns the last block rendered, so the caller can inspect it.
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

    // AudioLoop editor Tier 1 (gain/fade/mute): a one-clip track with the
    // envelope fields set explicitly, everything else defaulted - mirrors
    // oneClipTrack's own shape one level deeper. stretchMode/stretchBpm stay
    // at Natural/0.0 (bypass); use a manually-built ResolvedTrack instead
    // (see runFadesConsistentAcrossStretchModesTest) for a stretched+faded
    // clip.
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
    §2.3: an offline, deterministic harness for AudioLoopProcessor's own
    novel logic - the six Loop-Mode x Trigger-Mode combinations, clip-overlap
    mixing on one track, and per-track vs. master-bus output routing
    (including the processor's own addBus()/removeBus()/addTrackSlot()/
    removeTrackSlot() bookkeeping, exercised directly here rather than
    through a live AudioProcessorGraph - GraphModelTests.cpp's own
    add/remove-track test covers that integration separately, mirroring
    PianoRollProcessorTests.cpp's own "the timing math only depends on
    AudioProcessor::getPlayHead(), not on being scheduled inside a real
    graph" precedent).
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
        // Trigger mode with no note would stay silent: arrangement mode
        // must not care.
        proc.setParamValue (AudioLoopProcessor::triggerModeParamId, 1.0f);
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);

        // One block is 0.25 beats. The loop is one block long and the clip
        // sits in the third block, past the loop end.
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

        // Out of arrangement mode at the clip's position, Trigger mode with
        // no note is silent again.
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
        // The loop is exactly one block long (0.25 beats = 200 samples at
        // this rate/tempo) and the clip fills the whole loop, so a second
        // pass proves whether it actually repeats rather than just playing
        // through once.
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

        // First pass: the transport "just started" (TransportState begins
        // already playing - see its own class comment), so this should hear
        // the clip from its own start.
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "the first pass should render the clip");
        transport.advance (blockSize);

        // Second pass: One-Shot must NOT restart at the next loop-length
        // boundary the way Loop does.
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f,
                      "One-Shot must stay silent after finishing, not restart on the next pass");

        // Stop, then play again - only this should restart it.
        transport.stop();
        buffer.clear();
        proc.processBlock (buffer, midi);   // updates the processor's own "was playing" edge-tracking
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
        proc.setPlayHead (&transport);   // Trigger/Hold still need a playhead for tempo - see this class's own header comment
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

        // Note-off for the same pitch: Trigger mode must ignore it entirely.
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 10);
        buffer.clear();
        proc.processBlock (buffer, midi);
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.6f, 0.02f,
                                   "Trigger mode should keep looping after note-off, not stop");
        midi.clear();

        // One more block with no MIDI at all - still looping.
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
        proc.setParamValue (AudioLoopProcessor::loopModeParamId, 0.0f);     // Loop - proves note-off wins even here

        auto source = makeConstantSample (0.6f);
        // A loop far longer than one block, so nothing here is explained by
        // the loop simply ending on its own.
        proc.setTracks ({ oneClipTrack (source, 0.0, 4.0) }, 4.0);

        juce::AudioBuffer<float> buffer (proc.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;

        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);
        midi.addEvent (juce::MidiMessage::noteOff (1, 60), 100);   // exactly halfway through this 200-sample block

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

        // A second track, live - exactly the sequence GraphModel::
        // addAudioLoopTrack will perform (addBus, then keep the processor's
        // own snapshot in lockstep via addTrackSlot).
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

        // Three live track buses, matching GraphModel's own addBus+addTrackSlot pairing.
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

        // Remove the MIDDLE logical track (index 1, level 0.2) - GraphModel's
        // own removeAudioLoopTrack always shrinks the live bus count by
        // exactly one trailing bus regardless of which logical index was
        // removed (see AudioLoopProcessor.h's own "dynamic buses" DESIGN
        // NOTE), while removeTrackSlot() shifts the snapshot's surviving
        // tracks to match.
        proc.removeTrackSlot (1);
        expect (proc.removeBus (false), "shrinking the live bus count by one should succeed");

        proc.prepareToPlay (sampleRate, blockSize);   // re-prepare after the bus-count change, matching GraphModel's own dance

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

    // Resample's per-sample formula is simple/exact enough to verify real
    // time-correctness, not just "produces some audible output" - a step
    // source lets this test prove the transition genuinely moved later in
    // the timeline by exactly the stretch ratio, not merely that the
    // clip's own audibility window got longer.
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

        // Natural duration 1 beat (800 samples @ this file's sampleRate),
        // transition at natural beat 0.5. stretchBpm=120 against this
        // file's bpm=60 gives lengthRatio == 120/60 == 2.0 (a 2x stretch),
        // which should move that transition out to beat 1.0. lengthBeats=2.0
        // is just the cut/timeline width here (matching the full source, so
        // the clip stays audible long enough to observe the transition) -
        // it no longer influences the ratio itself.
        auto source = makeStepSample (0.0f, 0.6f, 800, 400);
        proc.setTracks ({ oneClipTrackStretched (source, 0.0, 2.0, StretchMode::Resample, 120.0) }, 3.0);

        auto beforeTransition = runBlocks (proc, transport, 3);   // through beat 0.75
        expectWithinAbsoluteError (beforeTransition.getSample (0, blockSize - 1), 0.0f, 0.05f,
                                   "before the stretched transition point (beat 1.0), output should still be low");

        auto afterTransition = runBlocks (proc, transport, 2);   // 2 more blocks - through beat 1.25
        expectWithinAbsoluteError (afterTransition.getSample (0, blockSize - 1), 0.6f, 0.05f,
                                   "past the stretched transition point, output should have caught up to high");
    }

    // Wsola on a constant source: with a 2x stretch, the clip should still
    // be clearly audible at a point well past where the source's own
    // natural (unstretched) duration would already have run out and gone
    // silent - direct evidence the stretch is actually extending playback,
    // not just leaving the clip's timeline window open with nothing behind
    // it.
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

        // 4000 samples @ this file's sampleRate = 5 beats natural.
        // stretchBpm=120 against bpm=60 gives lengthRatio == 2.0 - the same
        // 2x this test's own name promises, now driven by stretchBpm rather
        // than by lengthBeats vs. the source's natural length.
        auto source = makeConstantSample (0.6f, 4000);
        proc.setTracks ({ oneClipTrackStretched (source, 0.0, 10.0, StretchMode::Wsola, 120.0) }, 12.0);

        // 28 blocks = beat 7.0 - well past the 5-beat natural exhaustion
        // point, comfortably past one grain's own warm-up, still well
        // inside the stretched 10-beat window.
        auto buffer = runBlocks (proc, transport, 28);

        expect (std::abs (buffer.getSample (0, blockSize - 1)) > 0.3f,
               "a 2x-stretched Wsola clip should still be clearly audible at beat 7, "
               "past where the unstretched 5-beat source would already be silent");
    }

    // Wsola's read cursor must advance at exactly hop / lengthRatio per
    // grain on average. Its similarity search may nudge one grain by up to
    // searchRadius, but never carry that nudge into the next grain's
    // position, or the offsets add up and the source runs out early (noise,
    // where the search chases the natural continuation) or late (a constant
    // signal, where every offset ties). Both sources step to silence at
    // natural sample 2000; a 2x stretch must move that to timeline sample
    // 4000 (beat 5). Per WsolaEngine's grain geometry, output sample q mixes
    // source [q/2, q/2 + grainLength/2), so beat 3.25 must still carry the
    // signal and everything from just past beat 5 on must be silent.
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

                if (b == 13)   // beat 3.25 - 3.5
                    beforeEndRms = buffer.getRMSLevel (0, 0, blockSize);
                if (b >= 21)   // beat 5.25 onwards, one block of margin for the search's own +-searchRadius nudge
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

    // AudioLoop editor Tier 1 (§2.1/§2.3): gainLinear is a plain multiplier
    // on top of the source level, with no fade active.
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

    // AudioLoop editor Tier 1 (§2.2/§2.3): fadeInBeats spans the whole
    // 1-beat clip (800 samples = 4 blocks at this file's sampleRate/tempo),
    // so the start, the midpoint (beat 0.5), and the fade's own end all land
    // exactly on block boundaries.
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
        proc.processBlock (buffer, midi);   // this block's last sample sits right at the fade's own end
        expectWithinAbsoluteError (buffer.getSample (0, blockSize - 1), 0.8f, 0.02f,
                                   "by the end of fadeInBeats, the fade-in should have ramped up to the clip's full level");
    }

    // Zero crossings of channel 0 across `blocks` blocks, starting after
    // `warmupBlocks` so the engine's first-grain onset is out of the way.
    // Counting crossings is a crude frequency meter, but a pure sine makes
    // it exact enough to tell an octave apart with plenty of margin.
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

    // The stretch engines synthesize into a fixed 4096-sample frame. A
    // render() asked for more than about 1500 samples at once used to cut
    // the last grain off (and past 4096, leave stale scratch in the output),
    // so a large device buffer dipped every block. renderWindow() now feeds
    // the engines in bounded chunks, and since grain placement never depends
    // on how output is requested, the same clip must render the same audio
    // at any block size.
    void runStretchBlockSizeIndependenceTest()
    {
        constexpr int sourceLength = 32000;   // 40 beats natural
        constexpr int totalSamples = 16384;   // 20.48 beats, inside the clip and the loop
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
        // 25 Hz at this file's 800 Hz rate: 32 samples per period. 20
        // beats of source so nothing runs out inside the measured span.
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

            // 12 blocks (3 s) measured after 16 blocks of warm-up: 75
            // periods unshifted, so 150 crossings.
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
