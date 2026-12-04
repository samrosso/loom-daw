#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"
#include "BandSplitterProcessor.h"
#include "ChorusProcessor.h"
#include "CompressorProcessor.h"
#include "DelayProcessor.h"
#include "CurveLfoProcessor.h"
#include "EnvelopeProcessor.h"
#include "FeedbackDelayProcessor.h"
#include "FilterProcessor.h"
#include "GainProcessor.h"
#include "LevelTapProcessor.h"
#include "LfoProcessor.h"
#include "MidiTransposeProcessor.h"
#include "MidiVelocityProcessor.h"
#include "MixerProcessor.h"
#include "MacroProcessor.h"
#include "NodeKindTraits.h"
#include "NoiseModulatorProcessor.h"
#include "PanProcessor.h"
#include "ParameterizedNode.h"
#include "PassthroughProcessor.h"
#include "ScaleFitProcessor.h"
#include "SineSourceProcessor.h"
#include "StereoMergerProcessor.h"
#include "StereoSplitterProcessor.h"
#include "StereoUtilityProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace loom
{

namespace
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;

    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // A block's RMS for a pure sine of the given peak amplitude — the
    // expected-value baseline every assertion below compares against.
    float sineRms (float amplitude)
    {
        return amplitude / std::sqrt (2.0f);
    }

    // Runs enough blocks for juce::SmoothedValue's ~20ms ramp to fully
    // settle (per-processor prepareToPlay), then returns the final block's
    // buffer — this is deliberately more than one call to processBlock,
    // since a single block after a parameter change would still be
    // mid-ramp, not at the new target value.
    juce::AudioBuffer<float> runSettled (juce::AudioProcessorGraph& graph, int numBlocks = 10)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < numBlocks; ++i)
        {
            buffer.clear();
            graph.processBlock (buffer, midi);
        }

        return buffer;
    }

    // M11 nodes: same "known input, run enough blocks to settle, inspect the
    // final block" shape as runSettled above, but for the new single-in/
    // single-out effect nodes, which don't need a graph (no port/wiring
    // behaviour of their own to verify - same reasoning LevelTapProcessor's
    // tests already used) - just a real SineSourceProcessor feeding straight
    // into the processor under test. A template rather than one overload per
    // node type since every one of these shares processBlock's exact
    // signature.
    //
    // Sized from processor.getTotalNumInputChannels() rather than a fixed 2 -
    // CompressorProcessor's sidechain bus (see that class's own DESIGN NOTE)
    // means it, unlike every other M11 node here, declares more than 2 input
    // channels in total; inside a real AudioProcessorGraph the graph engine
    // sizes each node's block buffer this same way (getTotalNumInputChannels
    // sums every enabled input bus), so matching that here is what makes a
    // direct processBlock() call (no graph) an accurate stand-in for it -
    // passing a plain 2-channel buffer to a 4-input-channel processor would
    // read out of bounds via its second bus's getBusBuffer() channel offset.
    // The sine source is only ever written into channels 0/1 (the main bus);
    // any channels beyond that (an unwired sidechain) are left at the clear()
    // above's silence, exactly matching what an unwired port in the real
    // graph would deliver.
    template <typename Processor>
    float renderSineThrough (Processor& processor, float frequencyHz, float amplitude, int numBlocks = 12)
    {
        SineSourceProcessor sine (frequencyHz, amplitude);
        sine.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> sineBuffer (2, blockSize);
        juce::AudioBuffer<float> buffer (juce::jmax (2, processor.getTotalNumInputChannels()), blockSize);
        juce::MidiBuffer midi;

        for (int i = 0; i < numBlocks; ++i)
        {
            buffer.clear();
            sineBuffer.clear();
            sine.processBlock (sineBuffer, midi);
            buffer.copyFrom (0, 0, sineBuffer, 0, 0, blockSize);
            buffer.copyFrom (1, 0, sineBuffer, 1, 0, blockSize);
            processor.processBlock (buffer, midi);
        }

        return buffer.getRMSLevel (0, 0, blockSize);
    }

    // DelayProcessor's identity is fundamentally about *timing*, so its own
    // tests (runDelayTest below) mostly drive it with a single-sample
    // impulse rather than renderSineThrough's continuous-sine/RMS style -
    // this renders `totalSamples` of output (processed in `chunkSize`-sized
    // pieces, matching whatever samplesPerBlock the caller already
    // prepareToPlay'd the processor with) from a single impulse at sample 0,
    // silence thereafter, and hands back the full stereo result so a caller
    // can inspect exact sample offsets.
    juce::AudioBuffer<float> renderImpulseResponse (DelayProcessor& delay, int totalSamples, int chunkSize,
                                                     float impulseAmplitudeL, float impulseAmplitudeR)
    {
        juce::AudioBuffer<float> result (2, totalSamples);
        juce::AudioBuffer<float> chunk (2, chunkSize);
        juce::MidiBuffer midi;

        int rendered = 0;
        bool first = true;
        while (rendered < totalSamples)
        {
            const auto thisChunk = juce::jmin (chunkSize, totalSamples - rendered);
            chunk.setSize (2, thisChunk, false, false, true);
            chunk.clear();
            if (first)
            {
                chunk.setSample (0, 0, impulseAmplitudeL);
                chunk.setSample (1, 0, impulseAmplitudeR);
                first = false;
            }
            delay.processBlock (chunk, midi);
            result.copyFrom (0, rendered, chunk, 0, 0, thisChunk);
            result.copyFrom (1, rendered, chunk, 1, 0, thisChunk);
            rendered += thisChunk;
        }
        return result;
    }

    int indexOfPeak (const juce::AudioBuffer<float>& buffer, int channel)
    {
        int peakIndex = 0;
        float peakValue = 0.0f;
        const auto* data = buffer.getReadPointer (channel);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            if (std::abs (data[i]) > peakValue)
            {
                peakValue = std::abs (data[i]);
                peakIndex = i;
            }
        }
        return peakIndex;
    }
}

/**
    §2.3: "The graph engine additionally needs an offline deterministic
    render test — drive AudioProcessorGraph::processBlock directly with known
    input buffers and no real audio device, and assert output against
    expected values within a small float tolerance. Manual listening is not
    a CI-safe correctness test; this harness is what actually gates changes
    to the real-time path."

    This is that harness for M3: SineSourceProcessor stands in for the
    "known input buffer" (§2.3's own words) — a real device and a UI-wired
    graph are exercised separately, live, by --audio-selftest (Main.cpp),
    which this test suite does not attempt to replace.
*/
class NodeProcessorTests final : public juce::UnitTest
{
public:
    NodeProcessorTests() : juce::UnitTest ("NodeProcessors", "Loom") {}

    void runTest() override
    {
        beginTest ("Gain at 1.0 passes the signal through unchanged");
        runGainUnityTest();

        beginTest ("MIDI Transpose sends poly aftertouch to the transposed pitch its Note On produced");
        runTransposeAftertouchTest();

        beginTest ("Mixer sums two inputs at their set levels");
        runMixerTest();

        beginTest ("FeedbackDelay ping-pong: a real cycle circulates, delayed by one loop length, attenuated per pass");
        runFeedbackDelayPingPongTest();

        beginTest ("FeedbackDelay keeps a fixed 128-sample delay across passes of varying length");
        for (const int prepared : { 32, 128, 512, 2048 })
            runFeedbackDelayVaryingPassTest (prepared);

        beginTest ("Filter: lowpass/highpass pass-attenuate as expected; low-shelf/high-shelf/peak boost only their intended band");
        runFilterTest();

        beginTest ("Compressor: gain-reduces a signal above threshold, passes one below threshold near-unity");
        runCompressorTest();

        beginTest ("Filter stays finite with its cutoff past Nyquist; Filter, Delay and Compressor recover from one Inf block");
        runNonFiniteRecoveryTest();

        beginTest ("LFO: a free-running sine swings through both positive and negative values, stays finite; a MIDI Note On retriggers phase; Amount scales/inverts the output and Offset biases it, clamped to [-1, 1]");
        runLfoTest();

        beginTest ("NoiseModulator: free-running mode stays finite and swings bipolar; Sample & Hold holds a value between synced grid crossings; MIDI Note On retriggers");
        runNoiseModulatorTest();

        beginTest ("Envelope: idle (output 0, phase frozen) until a MIDI Note On, regardless of transport/tempo-sync state; a Note On then runs Attack->Decay->Release exactly once (no Sustain hold - Release starts the instant Decay ends) and holds at 0, not looping; a further Note On (mid-cycle or after completion) retriggers from Attack; in Sync mode each stage resolves its own tempo-relative division independently, with no shared cycle period left to override it; a 0ms Attack jumps straight to full level; each stage's own Curve param warps its ramp faster/slower than linear without touching phase advancement");
        runEnvelopeTest();

        beginTest ("CurveLfo One Shot: skips the closing segment, runs once and holds the last point, a Note On restarts it, and the pass waits out the Delay");
        runCurveLfoOneShotTest();

        beginTest ("CurveLfo Delay/Rise: output is 0 through the Delay, ramps linearly over the Rise, reads beats when synced, and a Note On restarts the clock");
        runCurveLfoDelayRiseTest();

        beginTest ("Macro: each knob publishes its own bipolar [-1,1] value into its own cell, independently, filling the whole block; unwired/unknown knobs are safe no-ops");
        runMacroTest();

        beginTest ("ScaleFit: quantizes to the nearest scale tone (root/scale-aware, wraps octaves), Chromatic passes everything through, Note Off always matches its Note On's output pitch even after a mid-note Root/Scale change");
        runScaleFitTest();

        beginTest ("MidiVelocity: Scale then Offset then Min/Max clamp on Note On velocity, never outputs velocity 0, leaves pitch, Note Off and CC untouched");
        runMidiVelocityTest();

        beginTest ("MIDI Transpose and MIDI Velocity record each Note On's in and out note and velocity for their displays, read once, newest 32 on overflow");
        runMidiNoteActivityTest();

        beginTest ("Delay: exact echo timing (free + synced), feedback decay, ping-pong bounce, freeze, feedback filter shaping, dry/wet");
        runDelayTest();

    }

private:
    void runGainUnityTest()
    {
        juce::AudioProcessorGraph graph;
        auto* sine = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.5f)).get();
        auto* gain = graph.addNode (std::make_unique<GainProcessor>()).get();
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { sine->nodeID, ch }, { gain->nodeID, ch } });
            graph.addConnection ({ { gain->nodeID, ch }, { out->nodeID, ch } });
        }

        dynamic_cast<ParameterizedNode*> (gain->getProcessor())->setParamValue (1, juce::Decibels::gainToDecibels (1.0f));

        const auto buffer = runSettled (graph);
        const auto rms = buffer.getRMSLevel (0, 0, blockSize);

        expectWithinAbsoluteError (rms, sineRms (0.5f), 0.01f,
                                   "gain=1.0 should leave the sine's amplitude unchanged");
    }

    void runMixerTest()
    {
        juce::AudioProcessorGraph graph;
        auto* sine1 = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.4f)).get();
        auto* sine2 = graph.addNode (std::make_unique<SineSourceProcessor> (440.0f, 0.4f)).get();
        auto* mixer = graph.addNode (std::make_unique<MixerProcessor>()).get();
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        // sine1 -> mixer channels 0/1 (input port 1), sine2 -> channels 2/3
        // (input port 2) — matches ProjectController::buildDescriptor's
        // Mixer port layout exactly.
        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { sine1->nodeID, ch }, { mixer->nodeID, ch } });
            graph.addConnection ({ { sine2->nodeID, ch }, { mixer->nodeID, ch + 2 } });
            graph.addConnection ({ { mixer->nodeID, ch }, { out->nodeID, ch } });
        }

        auto* param = dynamic_cast<ParameterizedNode*> (mixer->getProcessor());
        // dB fader pass: Level is dB now (0 = unity), not raw linear gain —
        // 0dB = full/unity, MixerProcessor::minLevelDb (-60dB) is
        // effectively silent for this test's purposes (well below the
        // 0.01 absolute-error tolerance below).
        param->setParamValue (1, 0.0f);                       // level 1 = full (0dB/unity)
        param->setParamValue (2, MixerProcessor::minLevelDb);  // level 2 = effectively muted

        const auto buffer = runSettled (graph);
        const auto rms = buffer.getRMSLevel (0, 0, blockSize);

        // In-phase, same-frequency sines: muting input 2 should leave
        // exactly input 1's amplitude, not some other combination — this is
        // what actually proves the mixer is reading the two ports from the
        // correct, distinct channel ranges rather than double-counting one
        // of them.
        expectWithinAbsoluteError (rms, sineRms (0.4f), 0.01f,
                                   "muting input 2 should leave exactly input 1's level");
    }

    /**
        §4.2's acceptance test: "a simple ping-pong test case behaves as
        expected rather than producing noise or silent connections." Builds
        the exact live-wiring shape GraphModel::addLiveFeedbackDelayNode
        produces (tap/capture pair + ordering-only MIDI connection) directly,
        the same way every test above builds its shape directly rather than
        going through GraphModel.

        Mixer sums an external input with the delay's returning tap output;
        the mixer's own output feeds an attenuating Gain before being
        captured. One block after the external source is removed, the only
        thing left circulating is what the loop itself captured - so each
        block's RMS should be exactly the previous block's, halved. Anything
        else (permanent silence from block 1 onward, an immediate same-block
        echo, NaN) would mean the cycle isn't behaving as a genuine
        one-block-delayed feedback loop.
    */
    void runFeedbackDelayPingPongTest()
    {
        juce::AudioProcessorGraph graph;
        auto* mixer = graph.addNode (std::make_unique<MixerProcessor>()).get();
        auto* feedbackGain = graph.addNode (std::make_unique<GainProcessor>()).get();

        auto state = std::make_shared<FeedbackDelayState>();
        auto* tap = graph.addNode (std::make_unique<FeedbackDelayTapProcessor> (state)).get();
        auto* capture = graph.addNode (std::make_unique<FeedbackDelayCaptureProcessor> (state)).get();

        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);

        for (int ch = 0; ch < 2; ++ch)
        {
            graph.addConnection ({ { tap->nodeID, ch }, { mixer->nodeID, ch + 2 } });       // tap -> mixer.in2
            graph.addConnection ({ { mixer->nodeID, ch }, { feedbackGain->nodeID, ch } });  // mixer.out -> attenuator
            graph.addConnection ({ { feedbackGain->nodeID, ch }, { capture->nodeID, ch } }); // attenuator -> capture
            graph.addConnection ({ { mixer->nodeID, ch }, { out->nodeID, ch } });           // mixer.out -> observation
        }

        graph.addConnection ({ { tap->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                { capture->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });

        // Settle the attenuator at exactly 0.5 while the loop is still fully
        // silent, so the injected block below starts from a clean, known
        // state rather than mid-ramp.
        dynamic_cast<ParameterizedNode*> (feedbackGain->getProcessor())->setParamValue (1, juce::Decibels::gainToDecibels (0.5f));
        runSettled (graph);

        // Inject one loop's worth of known signal, then remove the source -
        // from here on, everything observed is purely the loop circulating
        // what it already captured, one loop length at a time. Passes are
        // one loop long, as the engine's pass cap makes them. The sine fits
        // exactly two cycles in a pass, so each pass's RMS is exact.
        constexpr int pass = FeedbackDelayState::loopDelaySamples;
        auto* sine = graph.addNode (std::make_unique<SineSourceProcessor> ((float) (sampleRate / (pass / 2)), 0.5f)).get();
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { sine->nodeID, ch }, { mixer->nodeID, ch } });

        juce::AudioBuffer<float> buffer (2, pass);
        juce::MidiBuffer midi;

        buffer.clear();
        graph.processBlock (buffer, midi); // block 0: sine passes through untouched, feedback hasn't arrived yet
        const auto rms0 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms0, sineRms (0.5f), 0.01f,
                                   "the first block should be an unattenuated passthrough of the injected sine");

        graph.removeNode (sine->nodeID);

        buffer.clear();
        graph.processBlock (buffer, midi); // block 1: block 0's echo, attenuated once
        const auto rms1 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms1, rms0 * 0.5f, 0.01f,
                                   "one block later, block 0's echo should reappear at half amplitude - "
                                   "proof the loop actually delayed and carried the signal, not dropped it");

        buffer.clear();
        graph.processBlock (buffer, midi); // block 2: attenuated twice
        const auto rms2 = buffer.getRMSLevel (0, 0, pass);
        expectWithinAbsoluteError (rms2, rms0 * 0.25f, 0.01f,
                                   "each further block should halve again, not collapse to silence or noise");

        buffer.clear();
        graph.processBlock (buffer, midi); // block 3
        const auto rms3 = buffer.getRMSLevel (0, 0, pass);
        expect (std::isfinite (rms3), "a feedback loop must stay finite - no NaN/Inf runaway");
        expectWithinAbsoluteError (rms3, rms0 * 0.125f, 0.01f,
                                   "decay should keep following the expected geometric pattern, not diverge");
    }

    // LoomAudioEngine renders passes of varying length (modulation
    // sub-blocks, a pass cut short at loop end), never longer than the loop.
    // Every captured sample must come back exactly loopDelaySamples later,
    // none repeated or dropped, whatever block size the graph was prepared
    // with: the comb pitch must not depend on the device buffer.
    void runFeedbackDelayVaryingPassTest (int preparedBlockSize)
    {
        constexpr int delay = FeedbackDelayState::loopDelaySamples;
        auto state = std::make_shared<FeedbackDelayState>();
        FeedbackDelayTapProcessor tap (state);
        FeedbackDelayCaptureProcessor capture (state);
        tap.prepareToPlay (sampleRate, preparedBlockSize);
        capture.prepareToPlay (sampleRate, preparedBlockSize);

        const int passLengths[] = { 64, 57, 64, 100, 128, 1, 31, 128, 64, 127, 128, 3 };
        juce::MidiBuffer midi;
        int64_t time = 0;
        int mismatches = 0;

        for (const int n : passLengths)
        {
            juce::AudioBuffer<float> out (2, n);
            out.clear();
            tap.processBlock (out, midi);

            for (int i = 0; i < n; ++i)
            {
                const auto t = time + i;
                const float expected = t < delay ? 0.0f : (float) (t - delay + 1);
                if (out.getSample (0, i) != expected || out.getSample (1, i) != -expected)
                    ++mismatches;
            }

            // A counting signal, so a repeated or dropped sample shows.
            juce::AudioBuffer<float> in (2, n);
            for (int i = 0; i < n; ++i)
            {
                in.setSample (0, i, (float) (time + i + 1));
                in.setSample (1, i, -(float) (time + i + 1));
            }
            capture.processBlock (in, midi);

            time += n;
        }

        expectEquals (mismatches, 0, "the tap should replay the capture exactly loopDelaySamples late, prepared at "
                                     + juce::String (preparedBlockSize));
    }

    void runFilterTest()
    {
        // Lowpass: a tone well below cutoff passes close to unchanged; a
        // tone well above cutoff is attenuated to near-silence.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass

            const auto lowRms = renderSineThrough (filter, 100.0f, 0.5f);
            expectWithinAbsoluteError (lowRms, sineRms (0.5f), sineRms (0.5f) * 0.25f,
                                       "lowpass should leave a tone well below cutoff close to unchanged");
        }
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass

            const auto highRms = renderSineThrough (filter, 8000.0f, 0.5f);
            expect (highRms < sineRms (0.5f) * 0.2f,
                    "lowpass should strongly attenuate a tone well above cutoff");
        }

        // Highpass: the roles flip - a tone well below cutoff is attenuated.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 1.0f); // highpass

            const auto lowRms = renderSineThrough (filter, 100.0f, 0.5f);
            expect (lowRms < sineRms (0.5f) * 0.2f,
                    "highpass should strongly attenuate a tone well below cutoff");
        }

        // Low-shelf boost: a tone well below the shelf's corner comes out
        // measurably louder with a positive Gain; a tone well above it is
        // left close to unchanged (shelves only touch one side of the
        // spectrum, unlike Peak below).
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 60.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "low-shelf with positive gain should boost a tone well below the corner frequency");

            const auto untouchedRms = renderSineThrough (filter, 8000.0f, 0.1f);
            expectWithinAbsoluteError (untouchedRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "low-shelf should leave a tone well above the corner frequency close to unchanged");
        }

        // High-shelf boost: the roles flip relative to low-shelf.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 4000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 4.0f); // high-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 12000.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "high-shelf with positive gain should boost a tone well above the corner frequency");
        }

        // Peak/Bell: only a tone near the center frequency is boosted; tones
        // well away from it (both below and above) pass close to unchanged.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 1.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 5.0f); // peak
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto centerRms = renderSineThrough (filter, 1000.0f, 0.1f);
            expect (centerRms > sineRms (0.1f) * 1.5f,
                    "peak with positive gain should boost a tone at the center frequency");

            const auto farRms = renderSineThrough (filter, 80.0f, 0.1f);
            expectWithinAbsoluteError (farRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "peak should leave a tone well away from the center frequency close to unchanged");
        }

        // Switching a filter that has already rendered as LowPass over to a
        // shelf mode must reach the shelf path. The stale LowPass path used
        // to keep running, so the shelf never engaged on a live node.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass
            renderSineThrough (filter, 60.0f, 0.1f);

            filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
            filter.setParamValue (FilterProcessor::gainParamId, 12.0f);

            const auto boostedRms = renderSineThrough (filter, 60.0f, 0.1f);
            expect (boostedRms > sineRms (0.1f) * 1.5f,
                    "a live switch from lowpass to low-shelf should boost below the corner");

            const auto untouchedRms = renderSineThrough (filter, 8000.0f, 0.1f);
            expectWithinAbsoluteError (untouchedRms, sineRms (0.1f), sineRms (0.1f) * 0.25f,
                                       "a live switch from lowpass to low-shelf should stop low-passing");
        }

        // Per-sample modulation ramp (setParamValueRamp, the per-sample
        // modulation work's first target-tier adopter - see this class's
        // own "per-sample modulation ramp" DESIGN NOTE): a cutoff ramp
        // that's low for the first half of ONE block and high for the
        // second half should produce a genuinely different filter response
        // within that SAME block, not just react starting at the next
        // block boundary the way setParamValue's own ~20ms SmoothedValue
        // ramp would. Feeds a fixed 12kHz tone across the whole block (well
        // above the low half's cutoff, well below the high half's).
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);   // lowpass
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            // Settle the SmoothedValue fallback at the low end first, so a
            // (hypothetically buggy) implementation that ignored the ramp
            // entirely would show a flat, uniformly-quiet block instead of
            // the expected first-half-quiet/second-half-loud split.
            filter.setParamValue (FilterProcessor::cutoffParamId, 300.0f);
            {
                SineSourceProcessor settle (12000.0f, 0.5f);
                settle.prepareToPlay (sampleRate, blockSize);
                juce::AudioBuffer<float> settleBuffer (2, blockSize);
                juce::MidiBuffer settleMidi;
                for (int i = 0; i < 10; ++i)
                {
                    settleBuffer.clear();
                    settle.processBlock (settleBuffer, settleMidi);
                    filter.processBlock (settleBuffer, settleMidi);
                }
            }

            std::array<float, (size_t) blockSize> ramp {};
            for (int i = 0; i < blockSize; ++i)
                ramp[(size_t) i] = i < blockSize / 2 ? 300.0f : 18000.0f;
            filter.setParamValueRamp (FilterProcessor::cutoffParamId, ramp.data(), blockSize);

            SineSourceProcessor sine (12000.0f, 0.5f);
            sine.prepareToPlay (sampleRate, blockSize);
            juce::AudioBuffer<float> sineBuffer (2, blockSize);
            juce::MidiBuffer midi;
            sineBuffer.clear();
            sine.processBlock (sineBuffer, midi);

            juce::AudioBuffer<float> buffer (2, blockSize);
            buffer.copyFrom (0, 0, sineBuffer, 0, 0, blockSize);
            buffer.copyFrom (1, 0, sineBuffer, 1, 0, blockSize);
            filter.processBlock (buffer, midi);

            const auto firstHalfRms = buffer.getRMSLevel (0, 0, blockSize / 2);
            const auto secondHalfRms = buffer.getRMSLevel (0, blockSize / 2, blockSize / 2);

            expect (secondHalfRms > firstHalfRms * 2.0f,
                    "a per-sample cutoff ramp from low to high within ONE block should make the SECOND half of "
                    "that same block's output measurably louder than the first, proving the filter genuinely "
                    "responded mid-block rather than only reacting at the next block boundary");
        }

        // Slope: a steeper setting should attenuate a fixed off-cutoff tone
        // more than a shallower one - proves each Slope step actually
        // engages a different filter order rather than being a cosmetic
        // no-op stepped param. See FilterProcessor.h's own Slope DESIGN
        // NOTE for what each step means per mode.
        {
            auto measureLowpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 0.0f); // lowpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 4000.0f, 0.5f);   // 2 octaves above cutoff
            };

            const auto slope6Rms = measureLowpassAt (0);
            const auto slope12Rms = measureLowpassAt (1);
            const auto slope24Rms = measureLowpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "lowpass Slope6 (first-order) should attenuate a tone above cutoff less than Slope12 (the default)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "lowpass Slope24 (2 cascaded stages) should attenuate a tone above cutoff more than Slope12 (the default)");
        }

        // Highpass: same steepness comparison, roles flipped (tone below
        // cutoff attenuated instead of above it).
        {
            auto measureHighpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 1.0f); // highpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 250.0f, 0.5f);   // 2 octaves below cutoff
            };

            const auto slope6Rms = measureHighpassAt (0);
            const auto slope12Rms = measureHighpassAt (1);
            const auto slope24Rms = measureHighpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "highpass Slope6 (first-order) should attenuate a tone below cutoff less than Slope12 (the default)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "highpass Slope24 (2 cascaded stages) should attenuate a tone below cutoff more than Slope12 (the default)");
        }

        // Band-pass: no first-order tier exists (a bandpass response is
        // never realizable as a single real pole - see the Slope DESIGN
        // NOTE), so Slope instead cascades 1/2/4 stages - still a
        // progressively steeper cutoff for a tone well away from center.
        {
            auto measureBandpassAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 1000.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 2.0f); // bandpass
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 4000.0f, 0.5f);   // 2 octaves above center
            };

            const auto slope6Rms = measureBandpassAt (0);
            const auto slope12Rms = measureBandpassAt (1);
            const auto slope24Rms = measureBandpassAt (2);

            expect (slope6Rms > slope12Rms * 1.5f,
                    "bandpass Slope6 (1 stage) should attenuate a tone far from center less than Slope12 (2 stages)");
            expect (slope12Rms > slope24Rms * 1.5f,
                    "bandpass Slope24 (4 stages) should attenuate a tone far from center more than Slope12 (2 stages)");
        }

        // Shelf/Peak modes never read Slope at all (FilterProcessor::
        // processBlock's shelf/peak path is a separate branch entirely) -
        // the response must stay identical across every Slope setting.
        {
            auto measureLowShelfAt = [] (int slope) -> float
            {
                FilterProcessor filter;
                filter.prepareToPlay (sampleRate, blockSize);
                filter.setParamValue (FilterProcessor::cutoffParamId, 200.0f);
                filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);
                filter.setParamValue (FilterProcessor::modeParamId, 3.0f); // low-shelf
                filter.setParamValue (FilterProcessor::gainParamId, 12.0f);
                filter.setParamValue (FilterProcessor::slopeParamId, (float) slope);
                return renderSineThrough (filter, 60.0f, 0.1f);
            };

            expectWithinAbsoluteError (measureLowShelfAt (0), measureLowShelfAt (2), 0.0001f,
                                       "Slope should have no effect on a shelf/peak mode's response");
        }

        // Low-res spectrum overlay (FilterNode.tsx): FilterProcessor's
        // BandAnalyzer publishes a pre-filter spectrum from each block's raw
        // input and a post-filter spectrum from its output, read back via
        // copyInput/OutputSpectrumBands(). blockSize (512) == the analyzer's
        // own FFT size, so one transform per point runs per block here.
        //
        // 24 log-spaced bands over 20Hz..min(20kHz, Nyquist), mirroring
        // BandAnalyzer::prepare()'s own edge derivation.
        const double bandRatio = juce::jmin (20000.0, sampleRate * 0.5) / 20.0;
        auto bandOf = [bandRatio] (double freqHz)
        {
            const int b = (int) std::floor ((double) FilterProcessor::spectrumBandCount
                                                * std::log (freqHz / 20.0) / std::log (bandRatio));
            return juce::jlimit (0, FilterProcessor::spectrumBandCount - 1, b);
        };
        auto loudestBand = [] (const std::array<float, (size_t) FilterProcessor::spectrumBandCount>& bands)
        {
            int loudest = 0;
            for (int i = 1; i < FilterProcessor::spectrumBandCount; ++i)
                if (bands[(size_t) i] > bands[(size_t) loudest])
                    loudest = i;
            return loudest;
        };

        // Wide-open lowpass: a 1kHz tone reaches both the input and output
        // analyzers essentially unchanged, so both light the band that
        // contains 1kHz and leave the extremes near the floor.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);       // lowpass
            filter.setParamValue (FilterProcessor::cutoffParamId, 20000.0f); // wide open
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            renderSineThrough (filter, 1000.0f, 0.5f, 80);

            std::array<float, (size_t) FilterProcessor::spectrumBandCount> inBands {}, outBands {};
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            expect (inBands[(size_t) loudestBand (inBands)] > 0.6f && outBands[(size_t) loudestBand (outBands)] > 0.6f,
                    "a sustained 0.5-amplitude tone should drive both analyzers' bands well up the normalised range");
            expect (std::abs (loudestBand (inBands) - bandOf (1000.0)) <= 1
                        && std::abs (loudestBand (outBands) - bandOf (1000.0)) <= 1,
                    "the loudest band of both the pre- and post-filter spectrum should contain the 1kHz tone");
            expect (inBands[0] < 0.35f && inBands[(size_t) FilterProcessor::spectrumBandCount - 1] < 0.35f,
                    "a single 1kHz tone should leave the pre-filter spectrum's lowest and highest bands near the floor");

            juce::AudioBuffer<float> silence (2, blockSize);
            juce::MidiBuffer midi;
            for (int i = 0; i < 120; ++i)
            {
                silence.clear();
                filter.processBlock (silence, midi);
            }
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            float maxAfterSilence = 0.0f;
            for (int i = 0; i < FilterProcessor::spectrumBandCount; ++i)
                maxAfterSilence = juce::jmax (maxAfterSilence, inBands[(size_t) i], outBands[(size_t) i]);
            expect (maxAfterSilence < 0.05f,
                    "every band of both spectra should decay back toward the floor once the input is silent");
        }

        // Steep lowpass well below the tone: the post-filter analyzer must
        // read the tone's band far lower than the pre-filter one does -
        // this is what the "after over before" overlay is for.
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);      // lowpass
            filter.setParamValue (FilterProcessor::cutoffParamId, 300.0f);
            filter.setParamValue (FilterProcessor::resonanceParamId, 0.7071f);

            renderSineThrough (filter, 8000.0f, 0.5f, 80);

            std::array<float, (size_t) FilterProcessor::spectrumBandCount> inBands {}, outBands {};
            filter.copyInputSpectrumBands (inBands.data());
            filter.copyOutputSpectrumBands (outBands.data());

            const auto toneBand = (size_t) bandOf (8000.0);
            expect (inBands[toneBand] > 0.6f,
                    "the pre-filter spectrum should show the 8kHz tone at near-full level");
            expect (outBands[toneBand] < inBands[toneBand] - 0.25f,
                    "a steep lowpass 4+ octaves below the tone should pull the post-filter spectrum's "
                    "tone band well below the pre-filter one's");
        }
    }

    // One block holding an Inf sample, as an unstable upstream node or a
    // misbehaving plugin would deliver it.
    template <typename Processor>
    void feedInfBlock (Processor& processor)
    {
        juce::AudioBuffer<float> buffer (juce::jmax (2, processor.getTotalNumInputChannels()), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        buffer.setSample (0, 10, std::numeric_limits<float>::infinity());
        buffer.setSample (1, 10, -std::numeric_limits<float>::infinity());
        processor.processBlock (buffer, midi);
    }

    void runNonFiniteRecoveryTest()
    {
        // 32 kHz device: the 20 kHz cutoff ceiling is past Nyquist. Every
        // LowPass/HighPass slope must stay finite there.
        for (const float mode : { 0.0f, 1.0f })
        {
            for (const float slope : { 0.0f, 1.0f, 2.0f })
            {
                FilterProcessor filter;
                filter.prepareToPlay (32000.0, blockSize);
                filter.setParamValue (FilterProcessor::modeParamId, mode);
                filter.setParamValue (FilterProcessor::slopeParamId, slope);
                filter.setParamValue (FilterProcessor::cutoffParamId, 20000.0f);

                juce::AudioBuffer<float> buffer (2, blockSize);
                juce::MidiBuffer midi;
                bool finite = true;
                double phase = 0.0;

                for (int b = 0; b < 100; ++b)
                {
                    for (int i = 0; i < blockSize; ++i)
                    {
                        const float s = 0.5f * (float) std::sin (phase);
                        phase += juce::MathConstants<double>::twoPi * 1000.0 / 32000.0;
                        buffer.setSample (0, i, s);
                        buffer.setSample (1, i, s);
                    }
                    filter.processBlock (buffer, midi);
                    for (int i = 0; i < blockSize; ++i)
                        finite = finite && std::isfinite (buffer.getSample (0, i)) && std::isfinite (buffer.getSample (1, i));
                }

                expect (finite, "Filter mode " + juce::String (mode) + " slope " + juce::String (slope)
                                    + " must stay finite at a 20 kHz cutoff on a 32 kHz device");
            }
        }

        const auto expectRecovered = [this] (float rms, const juce::String& what)
        {
            expect (std::isfinite (rms) && rms > sineRms (0.5f) * 0.05f,
                    what + " must pass audio again after one Inf block, got RMS " + juce::String (rms));
        };

        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::cutoffParamId, 2000.0f);
            filter.setParamValue (FilterProcessor::modeParamId, 0.0f);
            feedInfBlock (filter);
            expectRecovered (renderSineThrough (filter, 200.0f, 0.5f), "Filter");
        }
        {
            DelayProcessor delay;
            delay.prepareToPlay (sampleRate, blockSize);
            feedInfBlock (delay);
            expectRecovered (renderSineThrough (delay, 200.0f, 0.5f), "Delay");
        }
        for (const float detection : { 0.0f, 1.0f })
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::detectionModeParamId, detection);
            feedInfBlock (comp);
            expectRecovered (renderSineThrough (comp, 200.0f, 0.5f, 40),
                             detection == 0.0f ? "Compressor (Peak)" : "Compressor (RMS)");
        }
    }

    void runCompressorTest()
    {
        // A sine well above the threshold comes out measurably gain-reduced...
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.9f, 20);
            expect (outputRms < sineRms (0.9f) * 0.9f,
                    "a sine well above threshold should come out measurably gain-reduced");
        }

        // ...but a sine well below the threshold passes through near-unity.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.02f, 20);
            expectWithinAbsoluteError (outputRms, sineRms (0.02f), sineRms (0.02f) * 0.2f,
                                       "a sine well below threshold should pass through close to unity gain");
        }

        // getCurrentGainReductionDb() reports 0 (unity) for a signal below
        // threshold, and a real positive reduction once well above it - the
        // same two scenarios as the RMS assertions above, checked against
        // the GR readout ui/src/nodes/CompressorNode.tsx's meter reads
        // instead of against the output signal itself.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            renderSineThrough (comp, 440.0f, 0.02f, 20);
            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.5f,
                                       "a signal below threshold should read ~0dB gain reduction");

            renderSineThrough (comp, 440.0f, 0.9f, 20);
            expect (comp.getCurrentGainReductionDb() > 3.0f,
                    "a signal well above threshold at ratio 4:1 should read a real gain reduction");
        }

        // Detect=RMS (a slower, ~300ms-integrated envelope - see
        // CompressorProcessor.h's "detection mode" DESIGN NOTE) settles to a
        // real, measurable gain reduction on a sustained tone well above
        // threshold, same as Peak mode does above - the detector shape
        // differs, but a long-enough sustained tone should still be caught
        // by both once its envelope has time to settle.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);
            comp.setParamValue (CompressorProcessor::detectionModeParamId,
                                 (float) CompressorProcessor::DetectionMode::Rms);

            const auto outputRms = renderSineThrough (comp, 440.0f, 0.9f, 60);
            expect (outputRms < sineRms (0.9f) * 0.9f,
                    "Detect=RMS should still measurably gain-reduce a sustained tone well above threshold");
        }

        // Sidechain: a loud signal wired into Sidechain gates the compressor
        // shut even though the main input itself never crosses threshold -
        // the detector reads Sidechain while it is wired (see
        // KeyInputNode's DESIGN NOTE), so a quiet main signal should still
        // come out gain-reduced once a loud sidechain is present.
        {
            CompressorProcessor comp;
            comp.setKeyInputWired (true);
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.02f);    // well below threshold on its own
            SineSourceProcessor sideSine (220.0f, 0.9f);     // well above threshold
            mainSine.prepareToPlay (sampleRate, blockSize);
            sideSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize), sideBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                sideBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                sideSine.processBlock (sideBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                buffer.copyFrom (2, 0, sideBuf, 0, 0, blockSize);
                buffer.copyFrom (3, 0, sideBuf, 1, 0, blockSize);
                comp.processBlock (buffer, midi);
            }

            expect (comp.getCurrentGainReductionDb() > 3.0f,
                    "a loud sidechain should gate the compressor shut even though the quiet main input never "
                    "crosses threshold on its own");
        }

        // ...and with nothing wired into Sidechain (silence on those
        // channels, the same state an unwired port leaves them in), the
        // compressor must fall back to self-detection exactly as it did
        // before the sidechain bus existed - same below-threshold scenario
        // as the very first block in this test, just via the 4-channel
        // buffer shape directly instead of renderSineThrough.
        {
            CompressorProcessor comp;
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.02f);
            mainSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                // channels 2/3 (Sidechain) left silent - nothing wired
                comp.processBlock (buffer, midi);
            }

            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.5f,
                                       "an unwired Sidechain must not affect the compressor - self-detection on "
                                       "a below-threshold main signal should still read ~0dB gain reduction");
        }

        // A wired Sidechain that goes silent (a kick between hits) means
        // nothing to duck: a LOUD main input passes untouched instead of
        // being compressed by its own level.
        {
            CompressorProcessor comp;
            comp.setKeyInputWired (true);
            comp.prepareToPlay (sampleRate, blockSize);
            comp.setParamValue (CompressorProcessor::thresholdParamId, -18.0f);
            comp.setParamValue (CompressorProcessor::ratioParamId, 4.0f);
            comp.setParamValue (CompressorProcessor::attackParamId, 1.0f);
            comp.setParamValue (CompressorProcessor::releaseParamId, 20.0f);
            comp.setParamValue (CompressorProcessor::makeupGainParamId, 0.0f);

            SineSourceProcessor mainSine (440.0f, 0.9f);   // far above threshold
            mainSine.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> mainBuf (2, blockSize);
            juce::AudioBuffer<float> buffer (4, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 20; ++i)
            {
                buffer.clear();
                mainBuf.clear();
                mainSine.processBlock (mainBuf, midi);
                buffer.copyFrom (0, 0, mainBuf, 0, 0, blockSize);
                buffer.copyFrom (1, 0, mainBuf, 1, 0, blockSize);
                comp.processBlock (buffer, midi);
            }

            expectWithinAbsoluteError (comp.getCurrentGainReductionDb(), 0.0f, 0.01f,
                                       "a wired but silent Sidechain must not fall back to self-detection");
        }
    }

    void runLfoTest()
    {
        // Free-running sine, driven directly - no graph/wiring behavior of
        // its own to verify (same "standalone processor" precedent Filter/
        // Compressor/etc. above already use), just its output cell over
        // time. A 0-channel buffer is deliberate: LfoProcessor has no audio
        // buses at all, matching exactly what AudioProcessorGraph hands a
        // fully bus-less node - see this class's own header comment.
        {
            LfoProcessor lfo;
            SourceValueBlock cell;
            lfo.setOutputCell (&cell);
            lfo.prepareToPlay (sampleRate, blockSize);
            lfo.setParamValue (LfoProcessor::rateHzParamId, 2.0f);
            lfo.setParamValue (LfoProcessor::waveformParamId, 0.0f);   // sine

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            bool allInRange = true;
            bool everNegative = false;
            bool everPositive = false;

            // 2Hz at 44.1kHz/512-sample blocks takes several dozen blocks
            // to complete even one full cycle - enough here to see both
            // halves of the waveform, not just confirm it moved once.
            for (int i = 0; i < 60; ++i)
            {
                lfo.processBlock (buffer, midi);
                const float value = cell.last();

                if (! std::isfinite (value) || value < -1.01f || value > 1.01f)
                    allInRange = false;
                if (value < -0.1f) everNegative = true;
                if (value > 0.1f) everPositive = true;
            }

            expect (allInRange, "LFO output must stay finite and within [-1, 1]");
            expect (everNegative && everPositive,
                    "a free-running sine LFO should swing through both positive and negative values");
        }

        // Every waveform shape must stay bounded, not just sine.
        {
            for (int wave = 1; wave <= 3; ++wave)
            {
                LfoProcessor lfo;
                SourceValueBlock cell;
                lfo.setOutputCell (&cell);
                lfo.prepareToPlay (sampleRate, blockSize);
                lfo.setParamValue (LfoProcessor::rateHzParamId, 5.0f);
                lfo.setParamValue (LfoProcessor::waveformParamId, (float) wave);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;

                for (int i = 0; i < 40; ++i)
                {
                    lfo.processBlock (buffer, midi);
                    const float value = cell.last();
                    expect (std::isfinite (value) && value >= -1.01f && value <= 1.01f,
                            "every LFO waveform must stay finite and within [-1, 1]");
                }
            }
        }

        // Output-stage Amount (attenuverter) and Offset (DC bias): the value
        // leaving the Mod Out port is clamp(waveform * Amount + Offset, -1,
        // 1) - see LfoProcessor.h's "output amount/offset" DESIGN NOTE.
        {
            // Amount 0.5 halves the swing without killing it, and never
            // exceeds its own reduced bound.
            {
                LfoProcessor lfo;
                SourceValueBlock cell;
                lfo.setOutputCell (&cell);
                lfo.prepareToPlay (sampleRate, blockSize);
                lfo.setParamValue (LfoProcessor::rateHzParamId, 2.0f);
                lfo.setParamValue (LfoProcessor::waveformParamId, 0.0f);   // sine
                lfo.setParamValue (LfoProcessor::amountParamId, 0.5f);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;

                bool inHalfRange = true;
                bool everBelow = false;
                bool everAbove = false;
                for (int i = 0; i < 60; ++i)
                {
                    lfo.processBlock (buffer, midi);
                    const float value = cell.last();
                    if (! std::isfinite (value) || value < -0.51f || value > 0.51f)
                        inHalfRange = false;
                    if (value < -0.1f) everBelow = true;
                    if (value > 0.1f) everAbove = true;
                }
                expect (inHalfRange, "Amount 0.5 must keep the LFO output within [-0.5, 0.5]");
                expect (everBelow && everAbove, "a half-Amount LFO must still swing through both signs");
            }

            // A negative Amount inverts polarity but stays finite/bounded.
            {
                LfoProcessor lfo;
                SourceValueBlock cell;
                lfo.setOutputCell (&cell);
                lfo.prepareToPlay (sampleRate, blockSize);
                lfo.setParamValue (LfoProcessor::rateHzParamId, 5.0f);
                lfo.setParamValue (LfoProcessor::waveformParamId, 3.0f);   // saw
                lfo.setParamValue (LfoProcessor::amountParamId, -1.0f);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;

                bool everBelow = false;
                bool everAbove = false;
                for (int i = 0; i < 40; ++i)
                {
                    lfo.processBlock (buffer, midi);
                    const float value = cell.last();
                    expect (std::isfinite (value) && value >= -1.01f && value <= 1.01f,
                            "an inverted LFO must still stay finite and within [-1, 1]");
                    if (value < -0.1f) everBelow = true;
                    if (value > 0.1f) everAbove = true;
                }
                expect (everBelow && everAbove, "an inverted LFO must still swing through both signs");
            }

            // Amount 0 + Offset 0.5 pins every sample to the DC bias.
            {
                LfoProcessor lfo;
                SourceValueBlock cell;
                lfo.setOutputCell (&cell);
                lfo.prepareToPlay (sampleRate, blockSize);
                lfo.setParamValue (LfoProcessor::rateHzParamId, 2.0f);
                lfo.setParamValue (LfoProcessor::waveformParamId, 0.0f);
                lfo.setParamValue (LfoProcessor::amountParamId, 0.0f);
                lfo.setParamValue (LfoProcessor::offsetParamId, 0.5f);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;

                bool allAtOffset = true;
                for (int i = 0; i < 10; ++i)
                {
                    lfo.processBlock (buffer, midi);
                    for (int s = 0; s < cell.numSamples; ++s)
                        if (std::abs (cell.samples[(size_t) s] - 0.5f) > 1.0e-4f)
                            allAtOffset = false;
                }
                expect (allAtOffset, "Amount 0 + Offset 0.5 must hold every sample at 0.5");
            }

            // Offset that would push a full-swing sine past +1 clamps at the
            // rail instead of overshooting; the trough then lands near 0.
            {
                LfoProcessor lfo;
                SourceValueBlock cell;
                lfo.setOutputCell (&cell);
                lfo.prepareToPlay (sampleRate, blockSize);
                lfo.setParamValue (LfoProcessor::rateHzParamId, 2.0f);
                lfo.setParamValue (LfoProcessor::waveformParamId, 0.0f);   // sine
                lfo.setParamValue (LfoProcessor::amountParamId, 1.0f);
                lfo.setParamValue (LfoProcessor::offsetParamId, 1.0f);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;

                bool neverOvershoots = true;
                bool reachesTop = false;
                float lowest = 2.0f;
                for (int i = 0; i < 60; ++i)
                {
                    lfo.processBlock (buffer, midi);
                    for (int s = 0; s < cell.numSamples; ++s)
                    {
                        const float value = cell.samples[(size_t) s];
                        if (value > 1.01f) neverOvershoots = false;
                        if (value >= 0.99f) reachesTop = true;
                        lowest = juce::jmin (lowest, value);
                    }
                }
                expect (neverOvershoots, "Amount 1 + Offset 1 must clamp at +1, not overshoot");
                expect (reachesTop, "a sine biased up by 1 must still reach the +1 rail");
                expectWithinAbsoluteError (lowest, 0.0f, 0.05f,
                                           "the trough of a sine biased up by 1 must land near 0");
            }
        }

        // Wired into a real AudioProcessorGraph with zero connections at
        // all - empirically confirms a fully bus-less, non-MIDI-effect
        // node still gets a processBlock() call every block (JUCE's
        // createRenderingOpsForNode gives every node a process op
        // regardless of channel/MIDI count - this proves it against the
        // real graph, not just against the reasoning in this class's
        // header comment).
        {
            juce::AudioProcessorGraph graph;
            auto lfoOwned = std::make_unique<LfoProcessor>();
            auto* rawLfo = lfoOwned.get();

            SourceValueBlock cell;
            rawLfo->setOutputCell (&cell);

            graph.addNode (std::move (lfoOwned));

            graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
            graph.prepareToPlay (sampleRate, blockSize);

            rawLfo->setParamValue (LfoProcessor::rateHzParamId, 3.0f);
            rawLfo->setParamValue (LfoProcessor::waveformParamId, 0.0f);

            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 5; ++i)
            {
                buffer.clear();
                graph.processBlock (buffer, midi);
            }

            expect (cell.numSamples > 0,
                    "AudioProcessorGraph must still call processBlock() on a fully bus-less, "
                    "non-MIDI node every block");
        }

        // MIDI retrigger (Retrigger port, ProjectController::buildDescriptor's
        // NodeKind::Lfo case) — a Note On must reset phase to 0 at its own
        // sample-accurate offset, not just "sometime this block". A slow
        // 1Hz rate keeps one block's worth of phase advance small and
        // predictable (blockSize / sampleRate / 1.0), so the post-retrigger
        // phase has a tight, deterministic upper bound.
        {
            LfoProcessor lfo;
            SourceValueBlock cell;
            lfo.setOutputCell (&cell);
            lfo.prepareToPlay (sampleRate, blockSize);
            lfo.setParamValue (LfoProcessor::rateHzParamId, 1.0f);
            lfo.setParamValue (LfoProcessor::waveformParamId, 3.0f);   // saw

            juce::AudioBuffer<float> buffer (0, blockSize);

            // Run enough silent (no MIDI) blocks to move well away from
            // phase 0, so a later drop back down is unambiguous.
            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                lfo.processBlock (buffer, noMidi);
            }

            const float phaseBeforeRetrigger = lfo.getCurrentPhase();
            expect (phaseBeforeRetrigger > 0.1f,
                    "phase should have advanced well past 0 after 20 silent blocks");

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            lfo.processBlock (buffer, retrigger);

            const float phaseAfterRetrigger = lfo.getCurrentPhase();
            const float oneBlockAdvance = (float) blockSize / (float) sampleRate;   // rate = 1Hz

            expect (phaseAfterRetrigger < phaseBeforeRetrigger,
                    "a Note On on the Retrigger port should reset phase back down, not let it keep advancing");
            expect (phaseAfterRetrigger >= 0.0f && phaseAfterRetrigger <= oneBlockAdvance + 0.001f,
                    "phase right after a Note On at sample 0 should be at most one block's worth of advance "
                    "past 0, proving the reset happened at the event's own offset, not merely 'sometime'");
        }

        // Transport-driven Stop/Play: with a real TransportState wired in as
        // the playhead, Stop must pin phase back to exactly 0 (mirroring
        // TransportState::stop()'s own reset-to-zero, not merely freezing
        // wherever phase happened to be) and hold it there for as long as
        // the transport stays stopped; the next Play must then resume from
        // that same 0, not from wherever playback was cut off.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);

            LfoProcessor lfo;
            lfo.setPlayHead (&transport);
            SourceValueBlock cell;
            lfo.setOutputCell (&cell);
            lfo.prepareToPlay (sampleRate, blockSize);
            lfo.setParamValue (LfoProcessor::rateHzParamId, 5.0f);
            lfo.setParamValue (LfoProcessor::waveformParamId, 3.0f);   // saw

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 5; ++i)
            {
                lfo.processBlock (buffer, midi);
                transport.advance (blockSize);
            }
            expect (lfo.getCurrentPhase() > 0.05f,
                    "phase should have advanced well away from 0 across 5 playing blocks");

            transport.stop();
            lfo.processBlock (buffer, midi);
            expectWithinAbsoluteError (lfo.getCurrentPhase(), 0.0f, 1.0e-6f,
                                       "Stop must pin phase back to exactly 0, not merely freeze it wherever "
                                       "it happened to be");

            for (int i = 0; i < 3; ++i)
            {
                transport.advance (blockSize);   // no-op while stopped - see TransportState::advance
                lfo.processBlock (buffer, midi);
                expectWithinAbsoluteError (lfo.getCurrentPhase(), 0.0f, 1.0e-6f,
                                           "phase must stay pinned at 0 for as long as the transport stays stopped");
            }

            transport.play();
            lfo.processBlock (buffer, midi);
            const float oneBlockAdvance = (float) (5.0 * blockSize / sampleRate);   // rate = 5Hz
            expect (lfo.getCurrentPhase() > 0.0f && lfo.getCurrentPhase() <= oneBlockAdvance + 0.001f,
                    "resuming Play after Stop must restart phase from the top, not resume from wherever "
                    "playback was cut off before Stop");
        }

        // A freshly-placed synced LFO must start already in phase with the
        // transport's own current grid position - not restart its own phase
        // from 0 at its own placement moment, which would leave it out of
        // sync with every other same-rate LFO already running. 120 BPM, a
        // 1-beat sync length is exactly a quarter note per cycle - advancing
        // the transport by a quarter second (11025 samples) before the node
        // even exists lands it at exactly ppq 0.5, i.e. phase 0.5, a value
        // nowhere near the ~0.023 a from-scratch phase-0 start would give.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.advance (11025);   // a quarter second at 120 BPM -> ppq 0.5

            LfoProcessor lfo;
            lfo.setPlayHead (&transport);
            SourceValueBlock cell;
            lfo.setOutputCell (&cell);
            lfo.prepareToPlay (sampleRate, blockSize);   // "placed" now, mid-playback
            lfo.setParamValue (LfoProcessor::syncEnabledParamId, 1.0f);
            lfo.setParamValue (LfoProcessor::syncDivisionParamId, 1.0f);   // 1 beat/cycle (a quarter note)
            lfo.setParamValue (LfoProcessor::waveformParamId, 3.0f);       // saw

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            lfo.processBlock (buffer, midi);

            const float oneBlockAdvance = (float) (2.0 * blockSize / sampleRate);   // hz = 120/60/1.0 = 2Hz
            expect (lfo.getCurrentPhase() >= 0.5f && lfo.getCurrentPhase() <= 0.5f + oneBlockAdvance + 0.001f,
                    "a freshly-placed synced LFO must lock onto the transport's own current grid position "
                    "instead of restarting its own phase from 0");
        }
    }

    void runMacroTest()
    {
        // Three knobs into three independent cells - the property that
        // makes this node different from Lfo/NoiseModulator, which only
        // ever publish one value each.
        {
            MacroProcessor macro;
            SourceValueBlock cellA, cellB, cellC;
            macro.setOutputCell (1, &cellA);
            macro.setOutputCell (2, &cellB);
            macro.setOutputCell (3, &cellC);
            macro.prepareToPlay (sampleRate, blockSize);

            macro.setParamValue (MacroProcessor::paramIdForKnob (1), 0.25f);
            macro.setParamValue (MacroProcessor::paramIdForKnob (2), 0.5f);
            macro.setParamValue (MacroProcessor::paramIdForKnob (3), 1.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            macro.processBlock (buffer, midi);

            expectWithinAbsoluteError (cellA.last(), 0.25f, 1e-6f, "knob 1 should publish its own value");
            expectWithinAbsoluteError (cellB.last(), 0.5f, 1e-6f, "knob 2 should publish its own value");
            expectWithinAbsoluteError (cellC.last(), 1.0f, 1e-6f, "knob 3 should publish its own value");

            // Moving one knob must not disturb any other - the whole point
            // of a per-(node, port) cell rather than one cell per node.
            macro.setParamValue (MacroProcessor::paramIdForKnob (2), 0.9f);
            macro.processBlock (buffer, midi);
            expectWithinAbsoluteError (cellA.last(), 0.25f, 1e-6f, "knob 1 must be unaffected by a knob 2 edit");
            expectWithinAbsoluteError (cellB.last(), 0.9f, 1e-6f, "knob 2 should reflect its new value");
            expectWithinAbsoluteError (cellC.last(), 1.0f, 1e-6f, "knob 3 must be unaffected by a knob 2 edit");

            // The WHOLE block must be filled, not just the final sample -
            // ModulationRouter::deliverBlock's flatness gate reads the
            // per-sample array, so a stale array would make a static knob
            // look like it's varying wildly. See MacroProcessor.h's own
            // DESIGN NOTE.
            expectEquals (cellA.numSamples, blockSize, "the cell should report a full block of samples");
            bool allSamplesEqual = true;
            for (int i = 0; i < cellA.numSamples; ++i)
                if (std::abs (cellA.samples[(size_t) i] - 0.25f) > 1e-6f)
                    allSamplesEqual = false;
            expect (allSamplesEqual, "every sample in the block should carry the knob's value, not just the last");
        }

        // Bipolar clamping: a knob never publishes outside [-1, 1], the same
        // range Lfo/NoiseModulator's own output uses (Macro range
        // unification pass - see MacroProcessor.h's own DESIGN NOTE for why
        // this is no longer unipolar [0, 1]).
        {
            MacroProcessor macro;
            SourceValueBlock cell;
            macro.setOutputCell (1, &cell);
            macro.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            macro.setParamValue (MacroProcessor::paramIdForKnob (1), 5.0f);
            macro.processBlock (buffer, midi);
            expectWithinAbsoluteError (cell.last(), 1.0f, 1e-6f, "an over-range value should clamp to 1, not pass through");

            macro.setParamValue (MacroProcessor::paramIdForKnob (1), -5.0f);
            macro.processBlock (buffer, midi);
            expectWithinAbsoluteError (cell.last(), -1.0f, 1e-6f, "an under-range value should clamp to -1, not pass through");
        }

        // Safety: a node whose knobs aren't all wired up (the normal case -
        // a Macro with 2 knobs leaves 14 slots null) must process happily,
        // and an out-of-range param id must be a silent no-op rather than
        // writing out of bounds.
        {
            MacroProcessor macro;
            SourceValueBlock cell;
            macro.setOutputCell (2, &cell);   // only knob 2 wired; 1 and 3..16 left null
            macro.prepareToPlay (sampleRate, blockSize);

            macro.setParamValue (MacroProcessor::paramIdForKnob (2), 0.4f);
            macro.setParamValue (0, 0.9f);                                  // below the valid range
            macro.setParamValue (MacroProcessor::maxKnobs + 1, 0.9f);       // above it
            macro.setOutputCell (0, &cell);                                 // out-of-range wire-up, must be ignored
            macro.setOutputCell (MacroProcessor::maxKnobs + 1, &cell);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            macro.processBlock (buffer, midi);

            expectWithinAbsoluteError (cell.last(), 0.4f, 1e-6f,
                                       "the one wired knob should publish normally despite the unwired/out-of-range siblings");
        }
    }

    void runNoiseModulatorTest()
    {
        // Free-running mode: bounded, finite, and actually varies (not
        // stuck at 0) - same shape as LfoProcessor's own free-running sine
        // assertion above.
        {
            NoiseModulatorProcessor noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (NoiseModulatorProcessor::rateHzParamId, 5.0f);
            noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 0.0f);   // free-running

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            bool allInRange = true;
            float minValue = 1.0f, maxValue = -1.0f;

            // 300 blocks at 5 Hz / 44.1 kHz / 512-sample blocks is ~17 wander
            // cycles - enough independent random draws that a correctly
            // full-range wander reaches beyond +-0.5 with overwhelming
            // probability (a stuck-near-zero regression, by contrast, never
            // gets there no matter how long it runs - see this test's
            // git history for the one-pole-low-pass bug this replaced).
            for (int i = 0; i < 300; ++i)
            {
                noise.processBlock (buffer, midi); midi.clear();
                const float value = cell.last();

                if (! std::isfinite (value) || value < -1.01f || value > 1.01f)
                    allInRange = false;
                minValue = juce::jmin (minValue, value);
                maxValue = juce::jmax (maxValue, value);
            }

            expect (allInRange, "free-running noise output must stay finite and within [-1, 1]");
            expect (minValue < -0.5f && maxValue > 0.5f,
                    "free-running noise must actually swing through most of its bipolar range over "
                    "many wander cycles, not stay clamped near zero");
        }

        // Sample & Hold mode: the held value must stay CONSTANT between
        // grid crossings (unlike free-running mode, which varies every
        // block) - proven by running a handful of blocks at a slow synced
        // rate and confirming the cell doesn't change until a wrap.
        {
            NoiseModulatorProcessor noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 1.0f);
            noise.setParamValue (NoiseModulatorProcessor::syncDivisionParamId, 64.0f);   // slowest (16 bars)
            noise.setParamValue (NoiseModulatorProcessor::smoothParamId, 0.0f);         // stepped

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            noise.processBlock (buffer, midi); midi.clear();
            const float firstValue = cell.last();

            bool everChanged = false;
            for (int i = 0; i < 5; ++i)
            {
                noise.processBlock (buffer, midi); midi.clear();
                if (cell.last() != firstValue)
                    everChanged = true;
            }

            expect (! everChanged,
                    "Sample & Hold must hold its value steady between grid crossings at a very slow "
                    "synced rate, not re-roll every block the way free-running mode does");
        }

        // MIDI retrigger: a Note On must re-roll Sample & Hold's value at
        // its own sample-accurate offset - mirrors LfoProcessor's own
        // retrigger test, checking phase resets rather than the (random,
        // unpredictable) held value itself.
        {
            NoiseModulatorProcessor noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 1.0f);
            noise.setParamValue (NoiseModulatorProcessor::syncDivisionParamId, 1.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);

            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                noise.processBlock (buffer, noMidi);
            }

            const float phaseBeforeRetrigger = noise.getCurrentPhase();
            expect (phaseBeforeRetrigger > 0.0f, "phase should have advanced after 20 blocks");

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            noise.processBlock (buffer, retrigger);

            expect (noise.getCurrentPhase() < phaseBeforeRetrigger,
                    "a Note On on the Retrigger port should reset phase back down, matching Lfo's own retrigger contract");
        }

        // Transport-driven Stop/Play and placed-node grid alignment - see
        // LfoProcessor's own identical tests above for the full rationale;
        // NoiseModulatorProcessor shares the exact same phase-lock mechanism
        // (LfoProcessor.h's "tempo sync" DESIGN NOTE, reused verbatim per
        // this class's own header comment).
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (NoiseModulatorProcessor::rateHzParamId, 5.0f);
            noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 0.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 5; ++i)
            {
                noise.processBlock (buffer, midi); midi.clear();
                transport.advance (blockSize);
            }
            expect (noise.getCurrentPhase() > 0.05f,
                    "phase should have advanced well away from 0 across 5 playing blocks");

            transport.stop();
            noise.processBlock (buffer, midi); midi.clear();
            expectWithinAbsoluteError (noise.getCurrentPhase(), 0.0f, 1.0e-6f,
                                       "Stop must pin phase back to exactly 0, matching Lfo's own contract");

            const float valueRightAfterStop = cell.last();
            for (int i = 0; i < 3; ++i)
            {
                transport.advance (blockSize);   // no-op while stopped
                noise.processBlock (buffer, midi); midi.clear();
                expectWithinAbsoluteError (noise.getCurrentPhase(), 0.0f, 1.0e-6f,
                                           "phase must stay pinned at 0 for as long as the transport stays stopped");
                expectEquals (cell.last(), valueRightAfterStop,
                              "free-running mode's own output must genuinely freeze while stopped, not keep "
                              "wandering underneath a transport that isn't advancing either");
            }

            transport.play();
            noise.processBlock (buffer, midi); midi.clear();
            const float oneBlockAdvance = (float) (5.0 * blockSize / sampleRate);   // rate = 5Hz
            expect (noise.getCurrentPhase() > 0.0f && noise.getCurrentPhase() <= oneBlockAdvance + 0.001f,
                    "resuming Play after Stop must restart phase from the top, matching Lfo's own contract");
        }

        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.advance (11025);   // a quarter second at 120 BPM -> ppq 0.5

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);   // "placed" now, mid-playback
            noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 1.0f);
            noise.setParamValue (NoiseModulatorProcessor::syncDivisionParamId, 1.0f);   // 1 beat/cycle (a quarter note)

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            noise.processBlock (buffer, midi); midi.clear();

            const float oneBlockAdvance = (float) (2.0 * blockSize / sampleRate);   // hz = 120/60/1.0 = 2Hz
            expect (noise.getCurrentPhase() >= 0.5f && noise.getCurrentPhase() <= 0.5f + oneBlockAdvance + 0.001f,
                    "a freshly-placed synced NoiseModulator must lock its re-roll grid onto the transport's "
                    "own current position instead of restarting its own phase from 0");
        }

        runNoiseDeterminismTests();
        runNoiseShapeTests();
        runNoiseChainTests();
        runNoiseOutputTests();
    }

    // Runs `blocks` blocks of a playing transport through `noise`, appending
    // every published sample to `out`.
    static void renderNoise (NoiseModulatorProcessor& noise, TransportState& transport, SourceValueBlock& cell,
                             int blocks, std::vector<float>& out)
    {
        juce::AudioBuffer<float> buffer (0, blockSize);
        juce::MidiBuffer midi;
        for (int b = 0; b < blocks; ++b)
        {
            noise.processBlock (buffer, midi); midi.clear();
            for (int i = 0; i < cell.numSamples; ++i)
                out.push_back (cell.samples[(size_t) i]);
            transport.advance (blockSize);
        }
    }

    static void configureNoise (NoiseModulatorProcessor& noise, float seed, float smooth)
    {
        noise.setParamValue (NoiseModulatorProcessor::syncEnabledParamId, 1.0f);
        noise.setParamValue (NoiseModulatorProcessor::syncDivisionParamId, 0.25f);   // a 16th: many cycles per test
        noise.setParamValue (NoiseModulatorProcessor::seedParamId, seed);
        noise.setParamValue (NoiseModulatorProcessor::smoothParamId, smooth);
    }

    // See NoiseModulatorProcessor.h's "deterministic noise" DESIGN NOTE.
    void runNoiseDeterminismTests()
    {
        // Two passes from the start with the same Seed are identical; a
        // different Seed is not.
        std::vector<float> first, second, otherSeed;
        for (auto* out : { &first, &second, &otherSeed })
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, out == &otherSeed ? 4321.0f : 1234.0f, 0.5f);
            renderNoise (noise, transport, cell, 60, *out);
        }
        expect (first == second, "the same Seed must replay the exact same output on every pass");
        expect (first != otherSeed, "a different Seed must give a different sequence");

        // A node that starts mid-song produces what a pass from the top
        // produces at the same position.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            constexpr int skippedBlocks = 25;
            transport.advance (skippedBlocks * blockSize);

            NoiseModulatorProcessor noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 1234.0f, 0.5f);

            std::vector<float> lateStart;
            renderNoise (noise, transport, cell, 60 - skippedBlocks, lateStart);

            float worst = 0.0f;
            for (size_t i = 0; i < lateStart.size(); ++i)
                worst = juce::jmax (worst, std::abs (lateStart[i] - first[(size_t) skippedBlocks * blockSize + i]));
            expectLessThan (worst, 1.0e-3f, "a node placed mid-song must land on the values that position always has");
        }

        // Free-running, no transport: still seeded, so it no longer flakes.
        {
            NoiseModulatorProcessor a, b;
            SourceValueBlock cellA, cellB;
            a.setOutputCell (&cellA);
            b.setOutputCell (&cellB);
            a.prepareToPlay (sampleRate, blockSize);
            b.prepareToPlay (sampleRate, blockSize);
            for (auto* n : { &a, &b })
                n->setParamValue (NoiseModulatorProcessor::rateHzParamId, 7.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            bool same = true;
            for (int i = 0; i < 40; ++i)
            {
                a.processBlock (buffer, midi); midi.clear();
                b.processBlock (buffer, midi); midi.clear();
                same = same && cellA.last() == cellB.last();
            }
            expect (same, "two free-running nodes with the same Seed must agree sample for sample");
        }
    }

    void runNoiseShapeTests()
    {
        using Noise = NoiseModulatorProcessor;

        // Pure target function: Steps, Bias, Chance.
        {
            Noise::Shape shape;
            shape.seed = 77;
            shape.steps = 3;
            bool onLevels = true;
            for (int64_t k = -50; k < 500; ++k)
            {
                const float v = Noise::targetValue (shape, k);
                onLevels = onLevels && (v == -1.0f || v == 0.0f || v == 1.0f);
            }
            expect (onLevels, "Steps 3 must quantize every target to -1, 0 or +1");

            Noise::Shape up;
            up.seed = 77;
            up.bias = 1.0f;
            double sum = 0.0;
            for (int64_t k = 0; k < 2000; ++k)
                sum += Noise::targetValue (up, k);
            expectGreaterThan (sum / 2000.0, 0.4, "Bias +1 must push the targets well above zero");

            Noise::Shape never;
            never.seed = 77;
            never.chance = 0.0f;
            const float base = Noise::targetValue (never, 0);
            bool constant = true;
            for (int64_t k = 1; k < 300; ++k)
                constant = constant && Noise::targetValue (never, k) == base;
            expect (constant, "Chance 0 must hold one value forever");

            Noise::Shape half;
            half.seed = 77;
            half.chance = 0.5f;
            int changes = 0;
            for (int64_t k = 1; k < 1001; ++k)
                if (Noise::targetValue (half, k) != Noise::targetValue (half, k - 1))
                    ++changes;
            expect (changes > 350 && changes < 650, "Chance 50% must re-roll about every other cycle");
        }

        // Smooth 0 holds inside a cycle, Smooth 1 never holds.
        {
            expectEquals (Noise::rawCurve (-0.5f, 0.5f, 0.0f, 0.99), -0.5f, "Smooth 0 holds to the end of the cycle");
            expectEquals (Noise::rawCurve (-0.5f, 0.5f, 0.5f, 0.25), -0.5f, "Smooth 0.5 holds the first half");
            expectWithinAbsoluteError (Noise::rawCurve (-0.5f, 0.5f, 0.5f, 0.75), 0.0f, 1.0e-6f,
                                       "and is halfway through its glide at three quarters");
            expectWithinAbsoluteError (Noise::rawCurve (-0.5f, 0.5f, 1.0f, 0.5), 0.0f, 1.0e-6f,
                                       "Smooth 1 glides across the whole cycle");
        }

        // Output stage: Unipolar, Amount, Offset, clamp.
        {
            Noise::Shape s;
            s.unipolar = true;
            expectEquals (Noise::outputStage (s, -1.0f), 0.0f, "Unipolar maps -1 to 0");
            expectEquals (Noise::outputStage (s, 1.0f), 1.0f, "and +1 to 1");
            s.unipolar = false;
            s.amount = -1.0f;
            expectEquals (Noise::outputStage (s, 0.25f), -0.25f, "negative Amount inverts");
            s.amount = 1.0f;
            s.offset = 0.75f;
            expectEquals (Noise::outputStage (s, 0.5f), 1.0f, "Offset past the range clamps to +1");
        }

        // Scope: covers the window and agrees with the live output.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            Noise noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 99.0f, 0.0f);   // stepped: the value is flat across the cycle
            std::vector<float> rendered;
            renderNoise (noise, transport, cell, 30, rendered);

            Noise::Scope scope;
            noise.computeScope (scope);
            const int expected = (Noise::scopeCyclesBefore + Noise::scopeCyclesAfter) * Noise::scopeSamplesPerCycle;
            expect ((int) scope.a.size() >= expected && (int) scope.a.size() <= expected + 2,
                    "the scope must cover the whole window on its fixed grid");
            expect (scope.b.size() == scope.a.size(), "Out B shares the grid");

            const auto liveIndex = (int64_t) std::floor (noise.getCurrentPosition() * Noise::scopeSamplesPerCycle);
            const auto j = (size_t) (liveIndex - scope.first);
            expect (j < scope.a.size(), "the live position must sit inside the window");
            if (j < scope.a.size())
                expectWithinAbsoluteError (scope.a[j], rendered.back(), 1.0e-6f,
                                           "the scope at the live position must match the published output");
        }

        // Retrigger: stepped jumps to the next cycle's value at once.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 64.0f);
            noise.setParamValue (Noise::smoothParamId, 0.0f);
            noise.setParamValue (Noise::seedParamId, 5.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            const float before = cell.last();

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 100);
            noise.processBlock (buffer, retrigger);

            Noise::Shape shape;
            shape.seed = 5;
            shape.smooth = 0.0f;
            expectEquals (cell.samples[99], before, "the value holds up to the Note On");
            expectEquals (cell.samples[100], Noise::targetValue (shape, 1), "and takes cycle 1's value at it");
        }
    }

    // One run of a playing 120 BPM transport through a fresh node: both
    // outputs sample by sample and every MIDI event with its absolute
    // sample. `skipBlocks` starts the node that far into the song.
    struct NoiseRun
    {
        std::vector<float> a, b;
        std::vector<juce::MidiMessage> events;
        std::vector<int64_t> eventSamples;
    };

    template <typename Configure>
    static NoiseRun renderNoiseRun (Configure&& configure, int blocks, int skipBlocks = 0)
    {
        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        transport.play();
        transport.advance (skipBlocks * blockSize);

        NoiseModulatorProcessor noise;
        noise.setPlayHead (&transport);
        auto cellA = std::make_unique<SourceValueBlock>();
        auto cellB = std::make_unique<SourceValueBlock>();
        noise.setOutputCell (cellA.get());
        noise.setOutputCellB (cellB.get());
        noise.prepareToPlay (sampleRate, blockSize);
        configure (noise);

        juce::AudioBuffer<float> buffer (0, blockSize);
        NoiseRun run;
        for (int blk = 0; blk < blocks; ++blk)
        {
            juce::MidiBuffer midi;
            noise.processBlock (buffer, midi);
            for (int i = 0; i < cellA->numSamples; ++i)
            {
                run.a.push_back (cellA->samples[(size_t) i]);
                run.b.push_back (cellB->samples[(size_t) i]);
            }
            for (const auto m : midi)
            {
                run.events.push_back (m.getMessage());
                run.eventSamples.push_back ((int64_t) (skipBlocks + blk) * blockSize + m.samplePosition);
            }
            transport.advance (blockSize);
        }
        return run;
    }

    // Every stage of NoiseModulatorProcessor.h's "chain" DESIGN NOTE at once.
    static void configureFullChain (NoiseModulatorProcessor& noise)
    {
        using Noise = NoiseModulatorProcessor;
        noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
        noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
        noise.setParamValue (Noise::seedParamId, 321.0f);
        noise.setParamValue (Noise::smoothParamId, 0.5f);
        noise.setParamValue (Noise::chanceParamId, 0.7f);
        noise.setParamValue (Noise::loopLengthParamId, 8.0f);
        noise.setParamValue (Noise::mutateParamId, 0.2f);
        noise.setParamValue (Noise::spreadParamId, 0.3f);
        noise.setParamValue (Noise::jitterParamId, 0.5f);
        noise.setParamValue (Noise::curveParamId, 2.0f);
        noise.setParamValue (Noise::riseFallParamId, 0.4f);
        noise.setParamValue (Noise::octavesParamId, 3.0f);
        noise.setParamValue (Noise::roughParamId, 0.6f);
        noise.setParamValue (Noise::corrBParamId, 0.3f);
    }

    void runNoiseChainTests()
    {
        using Noise = NoiseModulatorProcessor;

        // Loop: Mutate 0 replays exactly, 100% is plain noise, in between
        // re-draws about that share of the cycles.
        {
            Noise::Shape plain;
            plain.seed = 31;
            Noise::Shape loop = plain;
            loop.loopLength = 8;
            loop.mutate = 0.0f;
            bool repeats = true;
            for (int64_t k = 0; k < 200; ++k)
                repeats = repeats && Noise::targetValue (loop, k) == Noise::targetValue (loop, k + 8);
            expect (repeats, "Mutate 0 must replay the loop exactly");

            loop.mutate = 1.0f;
            bool same = true;
            for (int64_t k = -20; k < 200; ++k)
                same = same && Noise::targetValue (loop, k) == Noise::targetValue (plain, k);
            expect (same, "Mutate 100% must be the plain noise");

            loop.mutate = 0.2f;
            int changed = 0;
            for (int64_t k = 1; k <= 2000; ++k)
                if (Noise::targetValue (loop, k) != Noise::targetValue (loop, k - 8))
                    ++changed;
            expect (changed > 250 && changed < 550, "Mutate 20% must re-draw about a fifth of the cycles");
        }

        // Freeze plays the stored pass, whatever the position.
        {
            Noise::Shape live;
            live.seed = 31;
            live.loopLength = 8;
            live.mutate = 0.3f;
            Noise::Shape frozen = live;
            frozen.frozen = true;
            frozen.freezePass = 5;
            bool keeps = true;
            for (int64_t k = 0; k < 120; ++k)
                keeps = keeps && Noise::targetValue (frozen, k) == Noise::targetValue (live, 5 * 8 + k % 8);
            expect (keeps, "Freeze must keep the pattern of its pass");
        }

        // Spread: 0% collapses to the centre, 100% pushes out.
        {
            Noise::Shape flat;
            flat.seed = 12;
            flat.spread = 0.0f;
            Noise::Shape wide = flat;
            wide.spread = 1.0f;
            bool centred = true;
            double wideMean = 0.0;
            for (int64_t k = 0; k < 1000; ++k)
            {
                centred = centred && std::abs (Noise::targetValue (flat, k)) < 1.0e-6f;
                wideMean += std::abs (Noise::targetValue (wide, k));
            }
            expect (centred, "Spread 0% must hold the centre");
            expectGreaterThan (wideMean / 1000.0, 0.7, "Spread 100% must push values toward the extremes");
        }

        // Jitter: boundaries stay in order, and every position finds the
        // cycle it lies in.
        {
            Noise::Shape s;
            s.seed = 9;
            s.jitter = Noise::maxJitter;
            bool ordered = true, located = true;
            for (int64_t k = -50; k < 500; ++k)
            {
                const double b0 = (double) k + Noise::boundaryOffset (s, Noise::branchA, k);
                const double b1 = (double) (k + 1) + Noise::boundaryOffset (s, Noise::branchA, k + 1);
                ordered = ordered && b1 - b0 >= 0.1 - 1.0e-9;
                const double p = b0 + 0.04;
                const double whole = std::floor (p);
                located = located && Noise::locateCycle (s, Noise::branchA, (int64_t) whole, p - whole) == k;
            }
            expect (ordered, "Jitter must keep every cycle at least a tenth long");
            expect (located, "a position must locate the jittered cycle it lies in");
        }

        // The whole chain stays deterministic and seekable.
        {
            const auto first = renderNoiseRun (configureFullChain, 120);
            const auto second = renderNoiseRun (configureFullChain, 120);
            expect (first.a == second.a && first.b == second.b, "the full chain must replay the same output");
            bool sameEvents = first.events.size() == second.events.size() && first.eventSamples == second.eventSamples;
            for (size_t i = 0; sameEvents && i < first.events.size(); ++i)
                sameEvents = first.events[i].getRawDataSize() == second.events[i].getRawDataSize()
                          && std::memcmp (first.events[i].getRawData(), second.events[i].getRawData(),
                                          (size_t) first.events[i].getRawDataSize()) == 0;
            expect (sameEvents, "Gate Out must replay the same notes");

            constexpr int skipped = 40;
            const auto late = renderNoiseRun (configureFullChain, 120 - skipped, skipped);
            float worstA = 0.0f, worstB = 0.0f;
            for (size_t i = 0; i < late.a.size(); ++i)
            {
                worstA = juce::jmax (worstA, std::abs (late.a[i] - first.a[(size_t) skipped * blockSize + i]));
                worstB = juce::jmax (worstB, std::abs (late.b[i] - first.b[(size_t) skipped * blockSize + i]));
            }
            expectLessThan (worstA, 1.0e-3f, "a node placed mid-song must land on the full chain's values");
            expectLessThan (worstB, 1.0e-3f, "and so must Out B");
        }

        // Scope matches the live output with loop, layers and Spread on.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            Noise noise;
            noise.setPlayHead (&transport);
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            configureNoise (noise, 99.0f, 0.0f);
            noise.setParamValue (Noise::loopLengthParamId, 8.0f);
            noise.setParamValue (Noise::mutateParamId, 0.3f);
            noise.setParamValue (Noise::chanceParamId, 0.6f);
            noise.setParamValue (Noise::spreadParamId, 0.2f);
            noise.setParamValue (Noise::octavesParamId, 2.0f);
            std::vector<float> rendered;
            renderNoise (noise, transport, cell, 30, rendered);

            Noise::Scope scope;
            noise.computeScope (scope);
            const auto liveIndex = (int64_t) std::floor (noise.getCurrentPosition() * scope.samplesPerCycle);
            const auto j = (size_t) (liveIndex - scope.first);
            expect (j < scope.a.size(), "the live position must sit inside the window");
            if (j < scope.a.size())
                expectWithinAbsoluteError (scope.a[j], rendered.back(), 1.0e-6f,
                                           "the scope must run the same chain as the live output");
            expect (! scope.loopStarts.empty(), "Length on must mark the loop pass starts");
        }

        // An old project: every v2 param and port is added, an old "mod"
        // port keeps its id.
        {
            NodeDescriptor d;
            d.kind = NodeKind::NoiseModulator;
            d.id = 7;
            d.ports.push_back ({ Noise::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
            d.ports.push_back ({ Noise::retriggerPortId, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
            d.ports.push_back ({ 3, "Smooth", PortKind::Control, PortDirection::In, 0 });
            d.params.push_back ({ Noise::syncEnabledParamId, "Sync", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
            nodeKindTraits (NodeKind::NoiseModulator).loadState (d, juce::ValueTree {});

            const auto hasPort = [&d] (PortId id) {
                return std::any_of (d.ports.begin(), d.ports.end(), [id] (const PortDescriptor& p) { return p.id == id; });
            };
            expect (hasPort (3) && hasPort (Noise::outBPortId) && hasPort (Noise::gateOutPortId) && hasPort (Noise::sampleInPortId),
                    "loading must add Out B, Gate Out and Sample In and keep the old mod port");

            bool allParams = true;
            for (uint32_t id = Noise::loopLengthParamId; id <= Noise::freezePassParamId; ++id)
                allParams = allParams && std::any_of (d.params.begin(), d.params.end(), [id] (const ParamDescriptor& p) { return p.id == id; });
            expect (allParams, "loading must add every v2 param");

            for (const auto& p : d.params)
            {
                if (p.id == Noise::sampleInParamId)
                    expect (p.mappedControlPort == std::optional<PortId> (Noise::sampleInPortId), "Sample In maps its port");
                if (p.id == Noise::loopLengthParamId)
                    expect (p.stepped && p.defaultValue == 1.0f, "Length loads stepped and Off");
            }
        }
    }

    void runNoiseOutputTests()
    {
        using Noise = NoiseModulatorProcessor;

        const auto synced16th = [] (Noise& noise) {
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
            noise.setParamValue (Noise::seedParamId, 55.0f);
            noise.setParamValue (Noise::smoothParamId, 0.5f);
        };

        // Out B: Corr -100% mirrors Mod Out, +100% copies it, 0 is its own.
        {
            const auto mirror = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::corrBParamId, -1.0f); }, 40);
            const auto copy = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::corrBParamId, 1.0f); }, 40);
            const auto own = renderNoiseRun (synced16th, 40);
            float worstMirror = 0.0f;
            for (size_t i = 0; i < mirror.a.size(); ++i)
                worstMirror = juce::jmax (worstMirror, std::abs (mirror.a[i] + mirror.b[i]));
            expectLessThan (worstMirror, 1.0e-6f, "Corr B -100% must mirror Mod Out");
            expect (copy.a == copy.b, "Corr B +100% must copy Mod Out");
            expect (own.a != own.b, "Corr B 0 must be its own stream");
            expect (own.a == mirror.a, "Corr B must never touch Mod Out");
        }

        // Gate Out: one note per cycle at Chance 100%, Gate Len long, in
        // Root..Root + Range, every note released before the next.
        {
            const auto run = renderNoiseRun ([&] (Noise& n) {
                synced16th (n);
                n.setParamValue (Noise::rootParamId, 60.0f);
                n.setParamValue (Noise::rangeParamId, 12.0f);
            }, 200);

            int ons = 0;
            bool paired = true, inRange = true, halfLong = true;
            bool sounding = false;
            int64_t onAt = 0;
            const double cycleSamples = sampleRate * 60.0 / 120.0 * 0.25;
            for (size_t i = 0; i < run.events.size(); ++i)
            {
                const auto& m = run.events[i];
                if (m.isNoteOn())
                {
                    paired = paired && ! sounding;
                    sounding = true;
                    onAt = run.eventSamples[i];
                    inRange = inRange && m.getNoteNumber() >= 60 && m.getNoteNumber() <= 72;
                    ++ons;
                }
                else if (m.isNoteOff())
                {
                    paired = paired && sounding;
                    sounding = false;
                    halfLong = halfLong && std::abs ((double) (run.eventSamples[i] - onAt) - cycleSamples * 0.5) <= 2.0;
                }
            }
            const double cycles = 200.0 * blockSize / cycleSamples;
            expect (std::abs (ons - (int) std::ceil (cycles)) <= 1, "Gate Out must play one note per cycle at Chance 100%");
            expect (paired, "every Gate Out note must be released before the next one");
            expect (inRange, "Gate Out pitches must stay in Root..Root + Range");
            expect (halfLong, "a note must last Gate Len of its cycle");

            const auto sparse = renderNoiseRun ([&] (Noise& n) { synced16th (n); n.setParamValue (Noise::chanceParamId, 0.3f); }, 200);
            int sparseOns = 0;
            for (const auto& m : sparse.events)
                sparseOns += m.isNoteOn() ? 1 : 0;
            expect (sparseOns > 0 && sparseOns < ons, "Chance must thin out the gates");
        }

        // Stop releases a sounding gate and stays silent.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            synced16th (noise);
            juce::AudioBuffer<float> buffer (0, blockSize);

            juce::MidiBuffer first;
            noise.processBlock (buffer, first);
            expect (! first.isEmpty(), "Play starts with the first cycle's gate");
            transport.advance (blockSize);

            transport.stop();
            juce::MidiBuffer stopped;
            noise.processBlock (buffer, stopped);
            bool released = false;
            for (const auto m : stopped)
                released = released || m.getMessage().isNoteOff();
            expect (released, "Stop must release the sounding gate");

            juce::MidiBuffer still;
            noise.processBlock (buffer, still);
            expect (still.isEmpty(), "Gate Out stays silent while stopped");
        }

        // Retrig Hold freezes the clock while a note is held.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 5.0f);
            noise.setParamValue (Noise::retrigParamId, 2.0f);
            juce::AudioBuffer<float> buffer (0, blockSize);
            for (int i = 0; i < 5; ++i)
            {
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            const double before = noise.getCurrentPosition();

            juce::MidiBuffer press;
            press.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            noise.processBlock (buffer, press);
            expectEquals (noise.getCurrentPosition(), before, "Hold must freeze the clock while a note is held");

            juce::MidiBuffer release;
            release.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
            noise.processBlock (buffer, release);
            expectGreaterThan (noise.getCurrentPosition(), before, "and run again once it is released");
        }

        // Retrig Reset jumps to the start of the next loop pass.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 5.0f);
            noise.setParamValue (Noise::loopLengthParamId, 4.0f);
            noise.setParamValue (Noise::retrigParamId, 1.0f);
            juce::AudioBuffer<float> buffer (0, blockSize);
            for (int i = 0; i < 7; ++i)
            {
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            juce::MidiBuffer note;
            note.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            noise.processBlock (buffer, note);
            const double position = noise.getCurrentPosition();
            const double oneBlock = 5.0 * blockSize / sampleRate;
            expect ((int64_t) std::floor (position) % 4 == 0 && position - std::floor (position) <= oneBlock + 1.0e-9,
                    "Reset must land on the first cycle of a loop pass");
        }

        // Sample In: the input replaces the hash at each cycle start.
        {
            Noise noise;
            SourceValueBlock cell;
            noise.setOutputCell (&cell);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::rateHzParamId, 20.0f);
            noise.setParamValue (Noise::smoothParamId, 0.0f);
            noise.setParamModulated (Noise::sampleInParamId, 2);
            juce::AudioBuffer<float> buffer (0, blockSize);
            std::vector<float> ramp ((size_t) blockSize, -0.4f);
            for (int i = 0; i < 10; ++i)
            {
                noise.setParamValueRamp (Noise::sampleInParamId, ramp.data(), blockSize);
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
            }
            expect (noise.isSampling(), "a modulated Sample In must switch the node to sampling");
            expectWithinAbsoluteError (cell.last(), -0.4f, 1.0e-5f, "Sample & Hold must hold the sampled input");

            Noise::Scope scope;
            noise.computeScope (scope);
            expect (scope.pastOnly, "the scope must draw the past only while sampling");
        }

        runNoiseTransportEdgeTests();
    }

    // Debug pass regressions: the clock and Gate Out around Stop, seeks and
    // loop wraps, and chords on Retrigger.
    void runNoiseTransportEdgeTests()
    {
        using Noise = NoiseModulatorProcessor;
        juce::AudioBuffer<float> buffer (0, blockSize);
        const auto noteOn = [] (juce::MidiBuffer& m, int note) {
            m.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), 0);
        };

        // A Note On while stopped keeps its jump on the next block, Jitter on.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.stop();   // a fresh TransportState plays
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);
            noise.setParamValue (Noise::jitterParamId, Noise::maxJitter);
            noise.setParamValue (Noise::seedParamId, 77.0f);

            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            juce::MidiBuffer note;
            noteOn (note, 60);
            noise.processBlock (buffer, note);
            const double jumped = noise.getCurrentPosition();
            juce::MidiBuffer after;
            noise.processBlock (buffer, after);
            expectEquals (noise.getCurrentPosition(), jumped, "a stopped retrigger must survive the next block");
        }

        // A seek while stopped moves the stopped clock.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.stop();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 0.25f);

            juce::MidiBuffer none;
            noise.processBlock (buffer, none);
            transport.requestSeekBeats (8.0);
            transport.applyPendingSeek();
            juce::MidiBuffer again;
            noise.processBlock (buffer, again);
            expectWithinAbsoluteError (noise.getCurrentPosition(), 32.0, 1.0e-6, "a stopped seek must relock the clock");
        }

        // A loop shorter than one cycle wraps back into the same cycle: its
        // gate fires on every pass.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();
            Noise noise;
            noise.setPlayHead (&transport);
            noise.prepareToPlay (sampleRate, blockSize);
            noise.setParamValue (Noise::syncEnabledParamId, 1.0f);
            noise.setParamValue (Noise::syncDivisionParamId, 4.0f);

            int ons = 0, offs = 0;
            for (int blk = 0; blk < 40; ++blk)
            {
                if (blk > 0 && blk % 8 == 0)
                {
                    transport.requestSeek (0);
                    transport.applyPendingSeek();
                }
                juce::MidiBuffer midi;
                noise.processBlock (buffer, midi);
                for (const auto m : midi)
                {
                    ons += m.getMessage().isNoteOn() ? 1 : 0;
                    offs += m.getMessage().isNoteOff() ? 1 : 0;
                }
                transport.advance (blockSize);
            }
            expectEquals (ons, 5, "every wrap into the same cycle must fire its gate again");
            expectEquals (offs, 4, "and release the note the last pass left on");
        }

        // A chord on Retrigger advances one cycle, like a single note.
        {
            const auto positionAfter = [&] (int notes) {
                Noise noise;
                noise.prepareToPlay (sampleRate, blockSize);
                noise.setParamValue (Noise::rateHzParamId, 5.0f);
                juce::MidiBuffer none;
                noise.processBlock (buffer, none);
                juce::MidiBuffer chord;
                for (int n = 0; n < notes; ++n)
                    noteOn (chord, 60 + n * 4);
                noise.processBlock (buffer, chord);
                return noise.getCurrentPosition();
            };
            expectEquals (positionAfter (3), positionAfter (1), "a chord must retrigger once");
        }

        // Chance 0 never draws: one fixed value, the one the walk found.
        {
            Noise::Shape s;
            s.seed = 41;
            s.chance = 0.0f;
            Noise::Shape almost = s;
            almost.chance = 1.0e-9f;
            bool fixed = true;
            for (int64_t k = -5; k < 300; ++k)
                fixed = fixed && Noise::targetValue (s, k) == Noise::targetValue (almost, k);
            expect (fixed, "Chance 0 must hold the base value");
        }
    }

    void runEnvelopeTest()
    {
        // Idle until triggered: with no Note On ever sent, output must stay
        // exactly 0 and phase must not advance at all - not with no host
        // position (the old free-running default's own fallback case), and
        // not even with a real, PLAYING, tempo-synced TransportState wired
        // in as the playhead, which used to be exactly what started/locked
        // this node's phase before this change. Only MIDI may start it now
        // - see EnvelopeProcessor.h's "why gated rather than free-running"
        // DESIGN NOTE.
        {
            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 40; ++i)
            {
                envelope.processBlock (buffer, midi);
                expectEquals (cell.last(), 0.0f, "with no Note On ever received, output must stay exactly 0");
                expectEquals (envelope.getCurrentPhase(), 0.0f,
                              "phase must not advance without a Note On, with no host position available");
            }
        }
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);
            transport.play();

            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.setPlayHead (&transport);
            envelope.prepareToPlay (sampleRate, blockSize);
            envelope.setParamValue (EnvelopeProcessor::syncEnabledParamId, 1.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;

            for (int i = 0; i < 40; ++i)
            {
                envelope.processBlock (buffer, midi);
                transport.advance (blockSize);
                expectEquals (cell.last(), 0.0f,
                              "a playing, tempo-synced transport must not start the envelope on its own");
                expectEquals (envelope.getCurrentPhase(), 0.0f,
                              "phase must stay at 0 while idle even with a live, advancing host position");
            }
        }

        // A Note On starts the shape (Attack -> Decay -> Sustain), and
        // Sustain then HOLDS at its own level for as long as the note stays
        // held - no auto-release once Decay finishes. This is the bug this
        // fix addresses: the shape used to auto-advance into Release the
        // instant Decay ended, "instead of staying at sustain when note is
        // held." Only a Note Off then starts Release, ramping down to 0
        // and holding there - not "goes through all decay when note is
        // released instead of release," the bug's other reported half.
        {
            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.prepareToPlay (sampleRate, blockSize);
            envelope.setParamValue (EnvelopeProcessor::attackMsParamId, 50.0f);
            envelope.setParamValue (EnvelopeProcessor::decayMsParamId, 100.0f);
            envelope.setParamValue (EnvelopeProcessor::sustainLevelParamId, 0.6f);
            envelope.setParamValue (EnvelopeProcessor::releaseMsParamId, 100.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);

            juce::MidiBuffer trigger;
            trigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            envelope.processBlock (buffer, trigger);   // the Note On that starts everything

            bool allInRange = true;
            float maxValue = 0.0f;

            // Attack(50) + Decay(100) = 150ms; at the test's sampleRate/
            // blockSize (~11.6ms/block) that's reached well within 20
            // blocks, with the note still held throughout (no Note Off
            // sent yet).
            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                const float value = cell.last();

                if (! std::isfinite (value) || value < -0.01f || value > 1.01f)
                    allInRange = false;
                maxValue = juce::jmax (maxValue, value);
            }

            expect (allInRange, "Envelope output must stay finite and within its native unipolar [0, 1]");
            expect (maxValue > 0.9f, "a triggered envelope must reach near its Attack peak (1.0)");
            expectWithinAbsoluteError (cell.last(), 0.6f, 1.0e-4f,
                                       "the shape must settle at exactly Sustain's level once Decay finishes");

            // Hold well past Decay's own end with the note still held - the
            // core of the bug fix: this must NOT auto-advance into Release.
            for (int i = 0; i < 50; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                expectWithinAbsoluteError (cell.last(), 0.6f, 1.0e-4f,
                                           "Sustain must hold at its own level for as long as the note is held, "
                                           "never auto-advancing into Release on its own");
            }

            // Note Off now starts Release - must ramp down from Sustain's
            // level, not restart from Decay.
            juce::MidiBuffer release;
            release.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
            envelope.processBlock (buffer, release);
            expect (cell.last() < 0.6f, "Note Off must immediately start Release, ramping down from Sustain");

            bool reachedZero = false;
            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                if (cell.last() == 0.0f)
                {
                    reachedZero = true;
                    break;
                }
            }
            expect (reachedZero, "Release must actually reach 0 within its own configured time");

            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                expectEquals (cell.last(), 0.0f, "once Release completes, output must hold at exactly 0");
            }
        }

        // MIDI retrigger: a Note On always restarts the shape from Attack,
        // whether it arrives mid-Attack/Decay, while Sustain is holding, or
        // after a previous Release has already finished and gone idle -
        // mirrors Lfo's own retrigger contract for what "restart" means,
        // just gated on held-note state now rather than a free-running
        // cycle.
        {
            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.prepareToPlay (sampleRate, blockSize);
            // Defaults: Attack 10ms, Decay 150ms, Sustain 0.7, Release 300ms.

            juce::AudioBuffer<float> buffer (0, blockSize);

            juce::MidiBuffer trigger;
            trigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            envelope.processBlock (buffer, trigger);

            for (int i = 0; i < 10; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
            }

            const float phaseMidCycle = envelope.getCurrentPhase();
            expect (phaseMidCycle > 0.0f, "phase should be well into the cycle before this retrigger");

            envelope.processBlock (buffer, trigger);   // retrigger mid-cycle (still held - no Note Off sent)
            expect (envelope.getCurrentPhase() < phaseMidCycle,
                    "a Note On mid-cycle should reset phase back down to restart from Attack");
            expect (cell.samples[0] < 0.1f,
                    "restarting Attack from 0 must read near 0 on the very first sample after retrigger");

            // Run well past Decay's own end (Attack+Decay = 160ms, ~14
            // blocks) with the note still held - must settle into Sustain
            // and stay there, never drifting back to the idle phase on its
            // own.
            for (int i = 0; i < 30; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                expect (envelope.getCurrentPhase() > 0.0f,
                        "a held note's Sustain must never drift back to the idle phase on its own");
            }
            expectWithinAbsoluteError (cell.last(), 0.7f, 1.0e-4f, "must have settled at Sustain's default level");

            // A second Note On while already sustaining (e.g. a legato
            // replay) must still restart Attack from level 0, same as any
            // other retrigger.
            const float sustainingPhase = envelope.getCurrentPhase();
            envelope.processBlock (buffer, trigger);
            expect (envelope.getCurrentPhase() < sustainingPhase,
                    "a Note On while sustaining must also restart phase from Attack");
            expect (cell.samples[0] < 0.1f,
                    "restarting Attack from 0 while sustaining must also read near 0 on the first sample");

            // Note Off now releases it; run to completion (Idle, phase back
            // to exactly 0), then confirm a fresh Note On restarts cleanly
            // out of that completed-hold state too.
            juce::MidiBuffer release;
            release.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
            envelope.processBlock (buffer, release);

            bool reachedIdle = false;
            for (int i = 0; i < 100 && ! reachedIdle; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                if (cell.last() == 0.0f)
                    reachedIdle = true;
            }
            expect (reachedIdle, "the released shape must actually reach 0 and go idle within this scan");
            expectEquals (envelope.getCurrentPhase(), 0.0f, "phase must sit at exactly 0 once idle");

            for (int i = 0; i < 20; ++i)
            {
                juce::MidiBuffer noMidi;
                envelope.processBlock (buffer, noMidi);
                expectEquals (cell.last(), 0.0f,
                              "a fully released shape must keep holding at 0, not restart on its own");
            }

            envelope.processBlock (buffer, trigger);   // retrigger after completion
            expect (envelope.getCurrentPhase() > 0.0f,
                    "a Note On after completion must restart the shape out of idle");
        }

        // Sync mode: each of Attack/Decay/Release resolves its OWN division
        // independently against tempo - no shared cycle period left to
        // override them (see EnvelopeProcessor.h's "stage timing" DESIGN
        // NOTE). At 120 BPM with all three set to 1/4 Straight, Attack+Decay
        // resolve to exactly 2 beats (1000ms = 44100 samples); sending Note
        // Off right there (proving Sustain would otherwise hold
        // indefinitely) starts Release, which resolves its own additional
        // beat (500ms = 22050 samples) - reaching Idle at exactly 3 beats
        // total (1500ms = 66150 samples), the same "known BPM, known
        // division, exact sample count" proof DelayProcessorTests' own Sync
        // case uses (runDelayTest).
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);

            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.setPlayHead (&transport);
            envelope.prepareToPlay (sampleRate, blockSize);
            envelope.setParamValue (EnvelopeProcessor::syncEnabledParamId, 1.0f);
            envelope.setParamValue (EnvelopeProcessor::attackDivisionParamId, 3.0f);   // 1/4
            envelope.setParamValue (EnvelopeProcessor::attackNoteModParamId, 0.0f);    // Straight
            envelope.setParamValue (EnvelopeProcessor::decayDivisionParamId, 3.0f);
            envelope.setParamValue (EnvelopeProcessor::decayNoteModParamId, 0.0f);
            envelope.setParamValue (EnvelopeProcessor::releaseDivisionParamId, 3.0f);
            envelope.setParamValue (EnvelopeProcessor::releaseNoteModParamId, 0.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);

            juce::MidiBuffer trigger;
            trigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            envelope.processBlock (buffer, trigger);

            constexpr int noteOffAtSample = 44100;   // Attack(1 beat) + Decay(1 beat) at 120 BPM
            bool noteOffSent = false;
            int elapsedSamples = blockSize;
            int completionSample = -1;

            for (int i = 0; i < 200 && completionSample < 0; ++i)
            {
                juce::MidiBuffer blockMidi;
                if (! noteOffSent && elapsedSamples + blockSize > noteOffAtSample)
                {
                    blockMidi.addEvent (juce::MidiMessage::noteOff (1, 60), noteOffAtSample - elapsedSamples);
                    noteOffSent = true;
                }
                envelope.processBlock (buffer, blockMidi);
                elapsedSamples += blockSize;
                if (noteOffSent && cell.last() == 0.0f)
                    completionSample = elapsedSamples;
            }

            expect (noteOffSent, "the scan must actually reach the point where Note Off is sent");
            expect (completionSample > 0, "the synced shape must actually reach Idle within this scan");
            expectWithinAbsoluteError ((double) completionSample, 66150.0, (double) blockSize,
                                       "120 BPM with every stage set to 1/4 Straight: Attack+Decay (2 beats) held "
                                       "until Note Off, then Release resolving its own additional beat, must "
                                       "reach Idle at exactly 3 beats total (1500ms = 66150 samples)");
        }

        // 0ms Attack: the Attack stage's own floor was intentionally opened
        // from 1ms down to 0 (see EnvelopeProcessor.h's "per-stage curve
        // shape and a 0ms Attack" DESIGN NOTE) - a 0ms Attack must jump
        // straight to (near) full level on the very first processed sample,
        // not linger at some intermediate ramp value.
        {
            EnvelopeProcessor envelope;
            SourceValueBlock cell;
            envelope.setOutputCell (&cell);
            envelope.prepareToPlay (sampleRate, blockSize);
            envelope.setParamValue (EnvelopeProcessor::attackMsParamId, 0.0f);
            envelope.setParamValue (EnvelopeProcessor::decayMsParamId, 200.0f);
            envelope.setParamValue (EnvelopeProcessor::sustainLevelParamId, 0.6f);
            envelope.setParamValue (EnvelopeProcessor::releaseMsParamId, 200.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer trigger;
            trigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            envelope.processBlock (buffer, trigger);

            expect (cell.samples[0] > 0.99f,
                    "a 0ms Attack must reach (near) full level on the very first sample, not ramp up to it");
        }

        // Curve shape: each stage's own linear progress fraction is raised
        // to a curve-dependent exponent before use (curveExponent() in the
        // .cpp) - see EnvelopeProcessor.h's "per-stage curve shape" DESIGN
        // NOTE. Curve never affects phase advancement itself, only the
        // value read out of it, so three otherwise-identical envelopes
        // sampled after the exact same number of processed samples land at
        // the exact same point in the ramp and differ only by their own
        // Curve setting: positive should read higher than linear there,
        // negative lower.
        {
            const auto sampleAfterOneBlock = [this] (float curve) -> float
            {
                EnvelopeProcessor envelope;
                SourceValueBlock cell;
                envelope.setOutputCell (&cell);
                envelope.prepareToPlay (sampleRate, blockSize);
                envelope.setParamValue (EnvelopeProcessor::attackMsParamId, 1000.0f);
                envelope.setParamValue (EnvelopeProcessor::decayMsParamId, 1.0f);
                envelope.setParamValue (EnvelopeProcessor::releaseMsParamId, 1.0f);
                envelope.setParamValue (EnvelopeProcessor::attackCurveParamId, curve);

                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer trigger;
                trigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
                envelope.processBlock (buffer, trigger);
                return cell.last();
            };

            const float linearValue = sampleAfterOneBlock (0.0f);
            const float fastRiseValue = sampleAfterOneBlock (1.0f);
            const float slowStartValue = sampleAfterOneBlock (-1.0f);

            expect (linearValue > 0.0f && linearValue < 1.0f,
                    "the sampled point must be a genuine mid-ramp value, not already at either endpoint");
            expect (fastRiseValue > linearValue,
                    "a positive Curve must read higher than linear this early in Attack (eases in fast)");
            expect (slowStartValue < linearValue,
                    "a negative Curve must read lower than linear this early in Attack (eases in slow)");
        }
    }

    void runCurveLfoOneShotTest()
    {
        // See CurveLfoProcessor.h's "One Shot" DESIGN NOTE.
        const std::array<CurveLfoPoint, 2> ramp { { { 0.0f, -1.0f, 0.0f }, { 0.5f, 1.0f, 0.0f } } };
        expectWithinAbsoluteError (evaluateOneShotCurve (ramp.data(), 2, 0.0f), -1.0f, 1.0e-5f, "starts on the first point");
        expectWithinAbsoluteError (evaluateOneShotCurve (ramp.data(), 2, 0.25f), 0.0f, 1.0e-5f, "an ordinary segment is unchanged");
        expectWithinAbsoluteError (evaluateOneShotCurve (ramp.data(), 2, 0.75f), 1.0f, 1.0e-5f,
                                   "past the last point it holds, where the loop would be heading back down");
        expectWithinAbsoluteError (evaluateOneShotCurve (ramp.data(), 2, 1.0f), 1.0f, 1.0e-5f, "ends on the last point");

        {
            const std::array<float, 5> table { 0.0f, 1.0f, 0.0f, -1.0f, 0.5f };
            expectWithinAbsoluteError (sampleOneShotTable (table.data(), 4, 0.875f), -0.25f, 1.0e-5f,
                                       "interpolates into the extra final entry, never wrapping to table[0]");
            expectWithinAbsoluteError (sampleOneShotTable (table.data(), 4, 1.0f), 0.5f, 1.0e-5f, "phase 1 is the final entry");
            expectWithinAbsoluteError (sampleOneShotTable (table.data(), 4, 3.0f), 0.5f, 1.0e-5f, "past 1 holds the final entry");
        }

        juce::AudioBuffer<float> buffer (0, blockSize);

        // Runs once and holds. No playhead, so prepareToPlay itself is the
        // trigger.
        {
            CurveLfoProcessor curveLfo;
            SourceValueBlock cell;
            curveLfo.setOutputCell (&cell);
            curveLfo.prepareToPlay (sampleRate, blockSize);
            curveLfo.setParamValue (CurveLfoProcessor::rateHzParamId, 2.0f);   // a 22050-sample pass
            curveLfo.setParamValue (CurveLfoProcessor::oneShotParamId, 1.0f);
            curveLfo.setCurve ({ ramp.begin(), ramp.end() });

            bool reachedPeak = false;
            float minAfterPeak = 1.0f;
            for (int i = 0; i < 120; ++i)
            {
                juce::MidiBuffer noMidi;
                curveLfo.processBlock (buffer, noMidi);
                if (reachedPeak)
                    minAfterPeak = juce::jmin (minAfterPeak, cell.last());
                reachedPeak = reachedPeak || cell.last() > 0.99f;
            }
            expect (reachedPeak, "the pass should reach the last point's +1");
            expect (minAfterPeak > 0.99f, "and hold it, never playing the closing segment or looping");
            expectWithinAbsoluteError (curveLfo.getCurrentPhase(), 1.0f, 1.0e-5f, "the phase stops at 1");

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            curveLfo.processBlock (buffer, retrigger);
            expect (cell.samples[0] < -0.99f, "a Note On restarts the pass from the first point");
        }

        // One Shot waits out the Delay: right after it, the pass is at its
        // very start, not a Delay's worth in.
        {
            CurveLfoProcessor curveLfo;
            SourceValueBlock cell;
            curveLfo.setOutputCell (&cell);
            curveLfo.prepareToPlay (sampleRate, blockSize);
            curveLfo.setParamValue (CurveLfoProcessor::rateHzParamId, 2.0f);
            curveLfo.setParamValue (CurveLfoProcessor::oneShotParamId, 1.0f);
            curveLfo.setParamValue (CurveLfoProcessor::delayMsParamId, 100.0f);   // 4410 samples
            curveLfo.setCurve ({ ramp.begin(), ramp.end() });

            juce::MidiBuffer noMidi;
            for (int i = 0; i < 8; ++i)   // through sample 4096
            {
                curveLfo.processBlock (buffer, noMidi);
                expectEquals (cell.last(), 0.0f, "silent through the Delay");
            }
            curveLfo.processBlock (buffer, noMidi);   // ends at 4608, ~200 samples past the Delay
            expect (cell.last() < -0.9f, "the pass starts after the Delay, still near the first point's -1");
        }
    }

    void runCurveLfoDelayRiseTest()
    {
        // A flat +1 curve, so the output is the Delay/Rise gain itself.
        const std::vector<CurveLfoPoint> flat { { 0.0f, 1.0f, 0.0f }, { 0.5f, 1.0f, 0.0f } };
        juce::AudioBuffer<float> buffer (0, blockSize);

        {
            CurveLfoProcessor curveLfo;
            SourceValueBlock cell;
            curveLfo.setOutputCell (&cell);
            curveLfo.prepareToPlay (sampleRate, blockSize);
            curveLfo.setCurve (flat);
            curveLfo.setParamValue (CurveLfoProcessor::delayMsParamId, 100.0f);   // 4410 samples
            curveLfo.setParamValue (CurveLfoProcessor::riseMsParamId, 100.0f);    // 4410 samples

            juce::MidiBuffer noMidi;
            std::vector<float> lastPerBlock;
            for (int i = 0; i < 20; ++i)
            {
                curveLfo.processBlock (buffer, noMidi);
                lastPerBlock.push_back (cell.last());
            }

            expectEquals (lastPerBlock[7], 0.0f, "0 through the Delay, sample 4096");
            expectWithinAbsoluteError (lastPerBlock[12], (6656.0f - 4410.0f) / 4410.0f, 0.01f, "halfway up the linear Rise, sample 6656");
            expectWithinAbsoluteError (lastPerBlock[19], 1.0f, 1.0e-5f, "full once Delay plus Rise has passed");

            juce::MidiBuffer retrigger;
            retrigger.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            curveLfo.processBlock (buffer, retrigger);
            expectEquals (cell.last(), 0.0f, "a Note On restarts the Delay");
        }

        // Synced: beats at the 120 BPM no-playhead fallback, 22050 samples a beat.
        {
            CurveLfoProcessor curveLfo;
            SourceValueBlock cell;
            curveLfo.setOutputCell (&cell);
            curveLfo.prepareToPlay (sampleRate, blockSize);
            curveLfo.setCurve (flat);
            curveLfo.setParamValue (CurveLfoProcessor::syncEnabledParamId, 1.0f);
            curveLfo.setParamValue (CurveLfoProcessor::delayMsParamId, 4000.0f);    // ignored while synced
            curveLfo.setParamValue (CurveLfoProcessor::delayBeatsParamId, 0.25f);   // 5512.5 samples

            juce::MidiBuffer noMidi;
            std::vector<float> lastPerBlock;
            for (int i = 0; i < 11; ++i)
            {
                curveLfo.processBlock (buffer, noMidi);
                lastPerBlock.push_back (cell.last());
            }
            expectEquals (lastPerBlock[9], 0.0f, "still inside a sixteenth's Delay at sample 5120");
            expectEquals (lastPerBlock[10], 1.0f, "past it at sample 5632, the ms Delay ignored");
        }
    }

    void runScaleFitTest()
    {
        // Interval-set sanity: every declared scale's own intervals must
        // start at 0 (the root itself is always in its own scale) and stay
        // within one octave. Scale::Custom falls through scaleIntervals()'s
        // default (a full chromatic set) - its real per-note set comes from
        // customScaleIntervals(mask), covered separately below.
        {
            for (int s = 0; s < ScaleFitProcessor::numScales; ++s)
            {
                const auto intervals = ScaleFitProcessor::scaleIntervals (static_cast<ScaleFitProcessor::Scale> (s));
                expect (! intervals.isEmpty(), "every scale must declare at least one interval");
                expect (intervals.getFirst() == 0, "every scale must include its own root (offset 0)");
                for (const auto interval : intervals)
                    expect (interval >= 0 && interval < 12, "every interval must stay within one octave [0, 12)");
            }
        }

        // New diatonic modes' interval sets: exact semitone offsets, per
        // standard modal theory - same "own root at offset 0" invariant the
        // general sanity loop above already checks, this adds the EXACT
        // expected set per mode rather than just bounds.
        {
            expect (ScaleFitProcessor::scaleIntervals (ScaleFitProcessor::Scale::Dorian)
                        == juce::Array<int> { 0, 2, 3, 5, 7, 9, 10 },
                    "Dorian intervals must match W-H-W-W-W-H-W");
            expect (ScaleFitProcessor::scaleIntervals (ScaleFitProcessor::Scale::Phrygian)
                        == juce::Array<int> { 0, 1, 3, 5, 7, 8, 10 },
                    "Phrygian intervals must match H-W-W-W-H-W-W");
            expect (ScaleFitProcessor::scaleIntervals (ScaleFitProcessor::Scale::Lydian)
                        == juce::Array<int> { 0, 2, 4, 6, 7, 9, 11 },
                    "Lydian intervals must match W-W-W-H-W-W-H");
            expect (ScaleFitProcessor::scaleIntervals (ScaleFitProcessor::Scale::Mixolydian)
                        == juce::Array<int> { 0, 2, 4, 5, 7, 9, 10 },
                    "Mixolydian intervals must match W-W-H-W-W-H-W");
            expect (ScaleFitProcessor::scaleIntervals (ScaleFitProcessor::Scale::Locrian)
                        == juce::Array<int> { 0, 1, 3, 5, 6, 8, 10 },
                    "Locrian intervals must match H-W-W-H-W-W-W");
        }

        // C Major quantization: C, D, E, F, G, A, B pass through unchanged;
        // the black keys snap to their nearest diatonic neighbor.
        {
            const auto scale = ScaleFitProcessor::Scale::Major;
            expect (ScaleFitProcessor::quantizePitch (60, 0, scale) == 60, "C (in C major) must pass through unchanged");
            expect (ScaleFitProcessor::quantizePitch (62, 0, scale) == 62, "D (in C major) must pass through unchanged");
            expect (ScaleFitProcessor::quantizePitch (67, 0, scale) == 67, "G (in C major) must pass through unchanged");
            // C# (61) sits equidistant-ish between C(0) and D(2) but closer
            // to neither by more than 1 semitone each way - nearest is
            // whichever has distance 1; both C and D are distance 1, so the
            // documented "prefer the lower neighbor on a tie" rule applies.
            expect (ScaleFitProcessor::quantizePitch (61, 0, scale) == 60,
                    "C# in C major is equidistant between C and D - must snap to the LOWER neighbor (C) on a tie");
        }

        // Root transposition: the same relative quantization shape, moved
        // to a different root, must land on the transposed scale tones.
        {
            const auto scale = ScaleFitProcessor::Scale::Major;
            // G major: G A B C D E F#. Root = 7 (G).
            expect (ScaleFitProcessor::quantizePitch (67, 7, scale) == 67, "G (in G major) must pass through unchanged");
            // F (65) is not in G major; it sits exactly equidistant (1
            // semitone) between E (64, in-scale) and F# (66, in-scale) -
            // the documented "prefer the lower neighbor on a tie" rule
            // applies, same as the C#-in-C-major case above.
            expect (ScaleFitProcessor::quantizePitch (65, 7, scale) == 64,
                    "F in G major is equidistant between E and F# - must snap to the LOWER neighbor (E) on a tie");
        }

        // Octave wraparound: a pitch far above/below the reference octave
        // must still quantize correctly by wrapping through octaves, not
        // just within [root, root+12).
        {
            const auto scale = ScaleFitProcessor::Scale::MinorPentatonic;
            // A minor pentatonic (root=9): A C D E G. Two octaves up (post-wrap): A5=93.
            const auto result = ScaleFitProcessor::quantizePitch (93, 9, scale);
            expect (result == 93, "the root itself, two octaves up, must still quantize to itself after wrapping");
        }

        // Chromatic must be a no-op - every pitch is already "in scale".
        {
            for (int p = 48; p <= 72; ++p)
                expect (ScaleFitProcessor::quantizePitch (p, 0, ScaleFitProcessor::Scale::Chromatic) == p,
                        "Chromatic scale must never alter any input pitch");
        }

        // Custom scale: Scale::Custom is appended at the end (index 11) so
        // the fixed scales keep their indices.
        {
            expect (ScaleFitProcessor::numScales == 22, "ten scales were appended after Custom");
            expect ((int) ScaleFitProcessor::Scale::Custom == 11,
                    "Scale::Custom must keep index 11 so saved projects keep their meaning");
        }

        // customScaleIntervals: the 12-bit mask (bit i = semitone i above
        // the root is in the scale) expands to an ascending offset list.
        {
            const int cegMask = (1 << 0) | (1 << 4) | (1 << 7);   // a bare major triad
            expect (ScaleFitProcessor::customScaleIntervals (cegMask) == juce::Array<int> { 0, 4, 7 },
                    "set bits become ascending semitone offsets");
            expect (ScaleFitProcessor::customScaleIntervals (0).isEmpty(),
                    "an empty mask yields no intervals (nothing is in scale)");
            expect (ScaleFitProcessor::customScaleIntervals (ScaleFitProcessor::customMaskAllNotes)
                        == juce::Array<int> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
                    "the all-notes mask yields the full chromatic set");
        }

        // Custom quantization: snap to the nearest of the mask's own notes,
        // same lower-neighbor-on-tie and octave-wrap rules as a fixed scale.
        {
            const auto custom = ScaleFitProcessor::Scale::Custom;
            const int cegMask = (1 << 0) | (1 << 4) | (1 << 7);
            expect (ScaleFitProcessor::quantizePitch (60, 0, custom, cegMask) == 60, "C stays C in a {C,E,G} custom scale");
            expect (ScaleFitProcessor::quantizePitch (62, 0, custom, cegMask) == 60,
                    "D is equidistant between C and E - snaps to the LOWER neighbor (C)");
            expect (ScaleFitProcessor::quantizePitch (63, 0, custom, cegMask) == 64, "D# snaps to its nearer neighbor E");
            expect (ScaleFitProcessor::quantizePitch (66, 0, custom, cegMask) == 67, "F# snaps to its nearer neighbor G");
            expect (ScaleFitProcessor::quantizePitch (71, 0, custom, cegMask) == 72,
                    "B is nearer the C above than the G below - wraps up an octave");
        }

        // Custom is relative to Root, exactly like every fixed scale: the
        // same mask rooted at D shifts every result up two semitones.
        {
            const auto custom = ScaleFitProcessor::Scale::Custom;
            const int cegMask = (1 << 0) | (1 << 4) | (1 << 7);
            expect (ScaleFitProcessor::quantizePitch (62, 2, custom, cegMask) == 62, "the root (D) stays put");
            expect (ScaleFitProcessor::quantizePitch (64, 2, custom, cegMask) == 62,
                    "E is equidistant between D and F# in a D-rooted {0,4,7} - snaps to the LOWER neighbor (D)");
        }

        // An empty custom mask means nothing is in scale, so quantizePitch
        // passes every pitch straight through - same as its isEmpty guard.
        {
            for (int p = 48; p <= 72; ++p)
                expect (ScaleFitProcessor::quantizePitch (p, 0, ScaleFitProcessor::Scale::Custom, 0) == p,
                        "an empty custom scale must never alter any input pitch");
        }

        // setParamValue(customMaskParamId): the mask reaches the live
        // quantizer, and out-of-range values are clamped.
        {
            ScaleFitProcessor fit;
            fit.prepareToPlay (sampleRate, blockSize);
            fit.setParamValue (ScaleFitProcessor::rootParamId, 0.0f);
            fit.setParamValue (ScaleFitProcessor::scaleParamId, (float) ScaleFitProcessor::Scale::Custom);
            fit.setParamValue (ScaleFitProcessor::customMaskParamId, (float) ((1 << 0) | (1 << 7)));   // {C, G}

            juce::AudioBuffer<float> buffer (0, blockSize);

            const auto producedPitchFor = [&] (int incoming)
            {
                juce::MidiBuffer in;
                in.addEvent (juce::MidiMessage::noteOn (1, incoming, (juce::uint8) 100), 0);
                fit.processBlock (buffer, in);
                int produced = -1;
                for (const auto metadata : in)
                    if (metadata.getMessage().isNoteOn())
                        produced = metadata.getMessage().getNoteNumber();
                return produced;
            };

            expect (producedPitchFor (62) == 60, "D snaps to C in a live {C,G} custom scale set via setParamValue");

            fit.setParamValue (ScaleFitProcessor::customMaskParamId, -1.0f);   // clamps to 0 -> empty scale
            expect (producedPitchFor (62) == 62, "a negative mask clamps to an empty scale, passing pitches through");
        }

        // Stuck-note safety: a Note Off must reuse the SAME output pitch
        // its matching Note On produced, even if Root/Scale changed live
        // in between - see this class's own DESIGN NOTE.
        {
            ScaleFitProcessor fit;
            fit.prepareToPlay (sampleRate, blockSize);
            fit.setParamValue (ScaleFitProcessor::rootParamId, 0.0f);     // C
            fit.setParamValue (ScaleFitProcessor::scaleParamId, 0.0f);    // Major

            juce::AudioBuffer<float> buffer (0, blockSize);

            // C# (61) in C major snaps to C (60, per the tie rule above).
            juce::MidiBuffer noteOn;
            noteOn.addEvent (juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100), 0);
            fit.processBlock (buffer, noteOn);

            // processBlock() swapped noteOn's contents for the OUTPUT
            // buffer via MidiBuffer::swapWith - noteOn now holds what this
            // node actually emitted, not what was passed in.
            int producedOnPitch = -1;
            for (const auto metadata : noteOn)
            {
                if (metadata.getMessage().isNoteOn())
                    producedOnPitch = metadata.getMessage().getNoteNumber();
            }
            expect (producedOnPitch == 60, "C# in C major must produce output pitch C (60)");

            // Change Root/Scale to something that would quantize pitch 61
            // completely differently now.
            fit.setParamValue (ScaleFitProcessor::rootParamId, 6.0f);      // F#
            fit.setParamValue (ScaleFitProcessor::scaleParamId,
                                (float) ScaleFitProcessor::Scale::Chromatic);   // would pass 61 through unchanged

            juce::MidiBuffer noteOff;
            noteOff.addEvent (juce::MidiMessage::noteOff (1, 61), 0);   // same INCOMING pitch as the Note On
            fit.processBlock (buffer, noteOff);

            int producedOffPitch = -2;
            for (const auto metadata : noteOff)
            {
                if (metadata.getMessage().isNoteOff())
                    producedOffPitch = metadata.getMessage().getNoteNumber();
            }

            expect (producedOffPitch == producedOnPitch,
                    "the Note Off must reuse the exact output pitch its matching Note On produced (60), "
                    "not re-quantize fresh against the now-changed Root/Scale (which would produce a "
                    "different, stuck-note-causing pitch)");
        }

        // Output collisions, per-channel tables, repeated Note On. Each
        // call feeds one block and returns its note events in order.
        {
            struct NoteEvent { bool isOn; int channel; int pitch; };

            const auto run = [] (ScaleFitProcessor& fit, std::initializer_list<juce::MidiMessage> messages)
            {
                juce::AudioBuffer<float> buffer (0, blockSize);
                juce::MidiBuffer midi;
                int pos = 0;
                for (const auto& m : messages)
                    midi.addEvent (m, pos++);
                fit.processBlock (buffer, midi);

                std::vector<NoteEvent> out;
                for (const auto metadata : midi)
                {
                    const auto m = metadata.getMessage();
                    if (m.isNoteOn() || m.isNoteOff())
                        out.push_back ({ m.isNoteOn(), m.getChannel(), m.getNoteNumber() });
                }
                return out;
            };

            const auto makeFit = []
            {
                auto fit = std::make_unique<ScaleFitProcessor>();
                fit->prepareToPlay (sampleRate, blockSize);
                fit->setParamValue (ScaleFitProcessor::rootParamId, 0.0f);    // C
                fit->setParamValue (ScaleFitProcessor::scaleParamId, 0.0f);   // Major
                return fit;
            };

            // C4 and C#4 both land on C4 (60): one Note On out, and the
            // Note Off only once the last source is released.
            {
                auto fit = makeFit();
                auto out = run (*fit, { juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100),
                                        juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100) });
                expect (out.size() == 1 && out[0].isOn && out[0].pitch == 60,
                        "two sources colliding on output 60 must emit exactly one Note On");

                out = run (*fit, { juce::MidiMessage::noteOff (1, 61) });
                expect (out.empty(), "releasing C#4 while C4 still holds output 60 must emit nothing");

                out = run (*fit, { juce::MidiMessage::noteOff (1, 60) });
                expect (out.size() == 1 && ! out[0].isOn && out[0].pitch == 60,
                        "releasing the last source of output 60 must emit its Note Off");
            }

            // Same pitch on two channels keeps two independent mappings.
            {
                auto fit = makeFit();
                run (*fit, { juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100) });   // ch1: 61 -> 60

                fit->setParamValue (ScaleFitProcessor::rootParamId, 1.0f);   // C# major: 61 passes through
                auto out = run (*fit, { juce::MidiMessage::noteOn (2, 61, (juce::uint8) 100) });
                expect (out.size() == 1 && out[0].isOn && out[0].channel == 2 && out[0].pitch == 61,
                        "channel 2's Note On must quantize on its own");

                out = run (*fit, { juce::MidiMessage::noteOff (1, 61) });
                expect (out.size() == 1 && ! out[0].isOn && out[0].channel == 1 && out[0].pitch == 60,
                        "channel 1's Note Off must reuse channel 1's mapping (60), not channel 2's");

                out = run (*fit, { juce::MidiMessage::noteOff (2, 61) });
                expect (out.size() == 1 && ! out[0].isOn && out[0].channel == 2 && out[0].pitch == 61,
                        "channel 2's Note Off must reuse channel 2's mapping (61)");
            }

            // Repeated Note On with a Root change in between: the old
            // output pitch must be released, not stranded.
            {
                auto fit = makeFit();
                run (*fit, { juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100) });   // 61 -> 60

                fit->setParamValue (ScaleFitProcessor::rootParamId, 1.0f);   // now 61 -> 61
                auto out = run (*fit, { juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100) });
                expect (out.size() == 2
                            && ! out[0].isOn && out[0].pitch == 60
                            && out[1].isOn && out[1].pitch == 61,
                        "a repeated Note On must release the old output (60) before starting the new one (61)");

                out = run (*fit, { juce::MidiMessage::noteOff (1, 61) });
                expect (out.size() == 1 && ! out[0].isOn && out[0].pitch == 61,
                        "the final Note Off must hit the latest mapping only");
            }
        }

        // Non-note messages (e.g. a CC) must pass through untouched.
        {
            ScaleFitProcessor fit;
            fit.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer cc;
            cc.addEvent (juce::MidiMessage::controllerEvent (1, 64, 127), 0);   // sustain pedal
            fit.processBlock (buffer, cc);

            bool sawCc = false;
            for (const auto metadata : cc)
                if (metadata.getMessage().isController())
                    sawCc = true;

            expect (sawCc, "a non-note MIDI message (CC) must pass through unmodified");
        }

        runScaleFitAdditionsTest();
    }

    // Appended scales, Snap modes, degree shift, Key/Chord side inputs.
    void runScaleFitAdditionsTest()
    {
        using S = ScaleFitProcessor;
        using Scale = S::Scale;
        using Snap = S::SnapMode;

        // Appended scales: exact sets, indices after Custom.
        {
            const auto is = [] (Scale s, std::initializer_list<int> expected)
            {
                return S::scaleIntervals (s) == juce::Array<int> (expected);
            };
            expect ((int) Scale::MelodicMinor == 12 && (int) Scale::Kumoi == 21, "new scales sit after Custom, 12..21");
            expect (is (Scale::MelodicMinor, { 0, 2, 3, 5, 7, 9, 11 }), "Melodic Minor");
            expect (is (Scale::HarmonicMajor, { 0, 2, 4, 5, 7, 8, 11 }), "Harmonic Major");
            expect (is (Scale::Blues, { 0, 3, 5, 6, 7, 10 }), "Blues");
            expect (is (Scale::WholeTone, { 0, 2, 4, 6, 8, 10 }), "Whole Tone");
            expect (is (Scale::Diminished, { 0, 2, 3, 5, 6, 8, 9, 11 }), "Diminished (whole-half)");
            expect (is (Scale::Hirajoshi, { 0, 2, 3, 7, 8 }), "Hirajoshi");
            expect (is (Scale::In, { 0, 1, 5, 7, 8 }), "In");
            expect (is (Scale::Yo, { 0, 2, 5, 7, 9 }), "Yo");
            expect (is (Scale::Iwato, { 0, 1, 5, 6, 10 }), "Iwato");
            expect (is (Scale::Kumoi, { 0, 2, 3, 7, 9 }), "Kumoi");
        }

        // Snap modes, C major.
        {
            const int major = S::scaleMask (Scale::Major);
            expect (S::fitPitch (61, 0, major, Snap::Nearest, 0) == 60, "Nearest: C# tie goes down to C");
            expect (S::fitPitch (61, 0, major, Snap::Up, 0) == 62, "Up: C# goes to D");
            expect (S::fitPitch (61, 0, major, Snap::Down, 0) == 60, "Down: C# goes to C");
            expect (S::fitPitch (66, 0, major, Snap::Up, 0) == 67, "Up: F# goes to G");
            expect (S::fitPitch (66, 0, major, Snap::Down, 0) == 65, "Down: F# goes to F");
            expect (S::fitPitch (61, 0, major, Snap::Filter, 0) == -1, "Filter: C# is dropped");
            expect (S::fitPitch (62, 0, major, Snap::Filter, 0) == 62, "Filter: D passes");

            // Up/Down cross the octave when the nearest tone is past it.
            const int c = 1 << 0;
            expect (S::fitPitch (71, 0, c, Snap::Up, 0) == 72, "Up wraps to the next octave's C");
            expect (S::fitPitch (61, 0, c, Snap::Down, 0) == 60, "Down from C# lands on C");
            expect (S::fitPitch (59, 0, c, Snap::Down, 0) == 48, "Down from B wraps to the lower C");
        }

        // Degree shift moves along the scale, not by semitones.
        {
            const int major = S::scaleMask (Scale::Major);
            expect (S::fitPitch (60, 0, major, Snap::Nearest, 2) == 64, "C +2 degrees in C major is E");
            expect (S::fitPitch (71, 0, major, Snap::Nearest, 1) == 72, "B +1 degree carries into the next octave");
            expect (S::fitPitch (60, 0, major, Snap::Nearest, -1) == 59, "C -1 degree is the B below");
            expect (S::fitPitch (60, 0, major, Snap::Nearest, 7) == 72, "+7 degrees of a 7-note scale is an octave");
            expect (S::fitPitch (60, 0, major, Snap::Nearest, -14) == 36, "-14 degrees is two octaves down");
            expect (S::fitPitch (61, 0, major, Snap::Nearest, 1) == 62, "snap first (C# -> C), then shift (-> D)");

            const int minorPent = S::scaleMask (Scale::MinorPentatonic);
            expect (S::fitPitch (60, 0, minorPent, Snap::Nearest, 2) == 65, "C +2 in C minor pentatonic is F");
            expect (S::fitPitch (69, 9, S::scaleMask (Scale::Major), Snap::Nearest, 2) == 73,
                    "A +2 in A major is C#: the shift follows the root");

            expect (S::fitPitch (61, 0, 0, Snap::Filter, 3) == 61, "an empty mask passes through untouched");
        }

        juce::AudioBuffer<float> buffer (0, blockSize);

        struct NoteEvent { bool isOn; int pitch; int sample; };
        const auto notesOf = [] (const juce::MidiBuffer& midi)
        {
            std::vector<NoteEvent> out;
            for (const auto metadata : midi)
            {
                const auto m = metadata.getMessage();
                if (m.isNoteOn() || m.isNoteOff())
                    out.push_back ({ m.isNoteOn(), m.getNoteNumber(), metadata.samplePosition });
            }
            return out;
        };

        // Params reach the live processor; Filter drops both On and Off.
        {
            S fit;
            fit.prepareToPlay (sampleRate, blockSize);
            fit.setParamValue (S::snapModeParamId, (float) Snap::Filter);

            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100), 0);
            midi.addEvent (juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100), 1);
            midi.addEvent (juce::MidiMessage::noteOff (1, 61), 2);
            fit.processBlock (buffer, midi);
            auto out = notesOf (midi);
            expect (out.size() == 1 && out[0].isOn && out[0].pitch == 62,
                    "Filter: only the in-scale D plays, and the dropped C#'s Off is dropped too");

            fit.setParamValue (S::snapModeParamId, (float) Snap::Nearest);
            fit.setParamValue (S::degreeShiftParamId, 99.0f);   // clamps to +14
            midi.clear();
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            fit.processBlock (buffer, midi);
            out = notesOf (midi);
            expect (out.size() == 1 && out[0].pitch == 84, "Degrees clamps to +14: C -> C two octaves up");

            fit.setParamValue (S::degreeShiftParamId, 14.0f);
            midi.clear();
            midi.addEvent (juce::MidiMessage::noteOn (1, 120, (juce::uint8) 100), 0);
            fit.processBlock (buffer, midi);
            expect (notesOf (midi).empty(), "a note shifted past 127 is dropped, not clamped out of scale");
        }

        // Feeds one block through a side input, then the main input.
        const auto runBlock = [&] (S& fit, ScaleFitSideInputProcessor& side, juce::MidiBuffer sideMidi, juce::MidiBuffer mainMidi)
        {
            side.processBlock (buffer, sideMidi);
            expect (sideMidi.isEmpty(), "a side input never forwards its notes into the main node");
            fit.processBlock (buffer, mainMidi);
            return notesOf (mainMidi);
        };
        const auto noteOn = [] (int pitch, int sample)
        {
            juce::MidiBuffer b;
            b.addEvent (juce::MidiMessage::noteOn (1, pitch, (juce::uint8) 100), sample);
            return b;
        };
        const auto noteOff = [] (int pitch, int sample)
        {
            juce::MidiBuffer b;
            b.addEvent (juce::MidiMessage::noteOff (1, pitch), sample);
            return b;
        };

        // Key: the lowest held note's pitch class replaces Root.
        {
            S fit;
            fit.prepareToPlay (sampleRate, blockSize);
            ScaleFitSideInputProcessor key (fit.getSideInputs(), ScaleFitSideInputs::Key);

            auto out = runBlock (fit, key, noteOn (62, 0), noteOn (61, 0));   // Key D, play C#
            expect (out.size() == 1 && out[0].pitch == 61, "with Key D held, C# is in D major and passes");
            runBlock (fit, key, {}, noteOff (61, 0));

            out = runBlock (fit, key, noteOn (50, 0), noteOn (66, 0));   // Key D3 and D4 held, play F#
            expect (out.size() == 1 && out[0].pitch == 66, "the lowest held Key note still says D");
            runBlock (fit, key, {}, noteOff (66, 0));

            runBlock (fit, key, noteOff (62, 0), {});
            out = runBlock (fit, key, noteOff (50, 0), noteOn (61, 0));
            expect (out.size() == 1 && out[0].pitch == 60, "with no Key note held, Root C applies again");
            runBlock (fit, key, {}, noteOff (61, 0));

            // Sample accuracy: a Key change mid-block applies from its own
            // offset on, including a main note at that same offset.
            juce::MidiBuffer main;
            main.addEvent (juce::MidiMessage::noteOn (1, 61, (juce::uint8) 100), 5);
            main.addEvent (juce::MidiMessage::noteOn (2, 61, (juce::uint8) 100), 10);
            out = runBlock (fit, key, noteOn (62, 10), main);
            expect (out.size() == 2 && out[0].pitch == 60 && out[1].pitch == 61,
                    "a note before the Key event uses Root C, a note at the Key event's offset uses D");

            // A cut cable forgets the held Key.
            fit.notifySideInputDisconnected (S::keyInPortId);
            juce::MidiBuffer offs;
            offs.addEvent (juce::MidiMessage::noteOff (1, 61), 0);
            offs.addEvent (juce::MidiMessage::noteOff (2, 61), 0);
            runBlock (fit, key, {}, offs);
            out = runBlock (fit, key, {}, noteOn (61, 0));
            expect (out.size() == 1 && out[0].pitch == 60, "after a disconnect, the held Key D is forgotten");
        }

        // Chord: held pitch classes become the scale, absolute.
        {
            S fit;
            fit.prepareToPlay (sampleRate, blockSize);
            fit.setParamValue (S::rootParamId, 2.0f);   // D major from the params
            ScaleFitSideInputProcessor chord (fit.getSideInputs(), ScaleFitSideInputs::Chord);

            juce::MidiBuffer triad;
            triad.addEvent (juce::MidiMessage::noteOn (1, 48, (juce::uint8) 100), 0);   // C
            triad.addEvent (juce::MidiMessage::noteOn (1, 52, (juce::uint8) 100), 0);   // E
            triad.addEvent (juce::MidiMessage::noteOn (1, 55, (juce::uint8) 100), 0);   // G
            auto out = runBlock (fit, chord, triad, noteOn (62, 0));
            expect (out.size() == 1 && out[0].pitch == 60, "D between C and E snaps to C, ignoring D major");
            runBlock (fit, chord, {}, noteOff (62, 0));

            fit.setParamValue (S::degreeShiftParamId, 1.0f);
            out = runBlock (fit, chord, {}, noteOn (64, 0));
            expect (out.size() == 1 && out[0].pitch == 67, "Degrees walks the chord tones: E +1 is G");
            runBlock (fit, chord, {}, noteOff (64, 0));
            fit.setParamValue (S::degreeShiftParamId, 0.0f);

            // All Notes Off on the Chord input releases it, back to D major.
            juce::MidiBuffer allOff;
            allOff.addEvent (juce::MidiMessage::allNotesOff (1), 0);
            out = runBlock (fit, chord, allOff, noteOn (60, 0));
            expect (out.size() == 1 && out[0].pitch == 59,
                    "with the chord released, C is out of D major and its tie goes down to B");
        }
    }

    void runMidiVelocityTest()
    {
        using P = MidiVelocityProcessor;

        // Defaults are identity over the whole Note On range.
        {
            P velocity;
            bool identity = true;
            for (int v = 1; v <= 127; ++v)
                identity = identity && velocity.mapVelocity (v) == v;
            expect (identity, "default Scale 1, Offset 0, Min 1, Max 127 must leave every velocity unchanged");
        }

        // Scale, then Offset, rounded.
        {
            P velocity;
            velocity.setParamValue (P::scaleParamId, 0.5f);
            velocity.setParamValue (P::offsetParamId, 10.4f);   // rounds to 10
            expectEquals (velocity.mapVelocity (100), 60, "100 * 0.5 + 10 = 60");
            expectEquals (velocity.mapVelocity (33), 27, "33 * 0.5 = 16.5 rounds to 17, + 10 = 27");
        }

        // Min/Max clamp, and crossed bounds are swapped.
        {
            P velocity;
            velocity.setParamValue (P::minParamId, 40.0f);
            velocity.setParamValue (P::maxParamId, 90.0f);
            expectEquals (velocity.mapVelocity (10), 40, "below Min pins at Min");
            expectEquals (velocity.mapVelocity (64), 64, "inside the range passes through");
            expectEquals (velocity.mapVelocity (120), 90, "above Max pins at Max");

            velocity.setParamValue (P::minParamId, 90.0f);
            velocity.setParamValue (P::maxParamId, 40.0f);
            expectEquals (velocity.mapVelocity (10), 40, "crossed Min/Max still clamps to the same range");
            expectEquals (velocity.mapVelocity (120), 90, "crossed Min/Max still clamps to the same range");
        }

        // Never 0: a Note On must stay a Note On.
        {
            P velocity;
            velocity.setParamValue (P::scaleParamId, 0.0f);
            velocity.setParamValue (P::offsetParamId, -127.0f);
            expectEquals (velocity.mapVelocity (127), 1, "a fully muted velocity must floor at 1, not 0");
            velocity.setParamValue (P::scaleParamId, 2.0f);
            velocity.setParamValue (P::offsetParamId, 127.0f);
            expectEquals (velocity.mapVelocity (127), 127, "a boosted velocity must cap at 127");
        }

        // processBlock: Note On velocity changes, pitch/channel/timing stay,
        // Note Off and CC pass through untouched.
        {
            P velocity;
            velocity.prepareToPlay (sampleRate, blockSize);
            velocity.setParamValue (P::offsetParamId, -20.0f);

            juce::AudioBuffer<float> buffer (0, blockSize);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (3, 60, (juce::uint8) 100), 5);
            midi.addEvent (juce::MidiMessage::controllerEvent (3, 64, 127), 6);
            midi.addEvent (juce::MidiMessage::noteOff (3, 60, (juce::uint8) 50), 7);
            velocity.processBlock (buffer, midi);

            int events = 0;
            bool onOk = false, ccOk = false, offOk = false;
            for (const auto metadata : midi)
            {
                ++events;
                const auto msg = metadata.getMessage();
                if (msg.isNoteOn())
                    onOk = msg.getVelocity() == 80 && msg.getNoteNumber() == 60 && msg.getChannel() == 3
                           && metadata.samplePosition == 5;
                else if (msg.isController())
                    ccOk = msg.getControllerValue() == 127 && metadata.samplePosition == 6;
                else if (msg.isNoteOff())
                    offOk = msg.getVelocity() == 50 && msg.getNoteNumber() == 60 && metadata.samplePosition == 7;
            }
            expectEquals (events, 3, "no event may be added or dropped");
            expect (onOk, "Note On must leave at velocity 80 with its pitch, channel and position intact");
            expect (ccOk, "a CC must pass through unmodified");
            expect (offOk, "a Note Off must pass through unmodified, release velocity included");
        }
    }

    void runDelayTest()
    {
        // A single impulse with Feedback=0 should reproduce at exactly the
        // configured delay time (200ms = 8820 samples at 44100Hz, an exact
        // integer so linear interpolation introduces zero error) and nowhere
        // else.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 200.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 10240, blockSize, 1.0f, 1.0f);
            expectEquals (indexOfPeak (result, 0), 8820,
                          "a single impulse with no feedback should reproduce at exactly the configured delay time and nowhere else");
            expectWithinAbsoluteError (result.getSample (0, 8820), 1.0f, 0.02f,
                                       "the single echo should be near-unity amplitude with Feedback=0, Wet=1");
            expectWithinAbsoluteError (result.getSample (0, 4410), 0.0f, 0.02f,
                                       "no energy should appear anywhere except at the configured delay time");
        }

        // Feedback>0: successive repeats land at 2x/3x the delay time (100ms
        // = 4410 samples, again an exact integer), attenuated by Feedback^n
        // - the very first repeat is unattenuated (it's just the input's one
        // direct pass through the line), the second is scaled by Feedback
        // once, the third by Feedback squared.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 100.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 50.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 15360, blockSize, 1.0f, 1.0f);
            expectWithinAbsoluteError (result.getSample (0, 4410), 1.0f, 0.02f, "first repeat should be unattenuated");
            expectWithinAbsoluteError (result.getSample (0, 8820), 0.5f, 0.02f, "second repeat should be attenuated by one Feedback factor");
            expectWithinAbsoluteError (result.getSample (0, 13230), 0.25f, 0.02f, "third repeat should be attenuated by Feedback squared");
        }

        // Ping Pong: input enters the Left line only (a mono sum of L/R, so
        // an L-only impulse of 1.0 enters at 0.5) and bounces to Right on
        // the next pass, back to Left on the one after that.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 100.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 80.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 1.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 14000, blockSize, 1.0f, 0.0f);
            expectWithinAbsoluteError (result.getSample (0, 4410), 0.5f, 0.02f,
                                       "ping-pong: the first echo should appear on the Left channel (where the mono-summed input entered)");
            expectWithinAbsoluteError (result.getSample (1, 4410), 0.0f, 0.02f,
                                       "ping-pong: Right channel should be silent at the first echo's position");
            expectWithinAbsoluteError (result.getSample (1, 8820), 0.4f, 0.02f,
                                       "ping-pong: the second echo should bounce to the Right channel, attenuated by Feedback");
            expectWithinAbsoluteError (result.getSample (0, 8820), 0.0f, 0.02f,
                                       "ping-pong: Left channel should be silent at the second echo's position");
        }

        // Freeze: "endlessly cycle the audio in the device's buffer" - once
        // engaged, whatever's already circulating should stop decaying and
        // repeat at constant amplitude, and new input should be ignored
        // entirely. Uses a whole-cycle-length block (cycleSamples, exactly
        // one delay time) per processBlock() call so freeze can be toggled
        // precisely at a cycle boundary, and compares whole-cycle RMS
        // (robust to the burst's own internal shape) rather than a single
        // sample.
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);   // 2205 samples at 44100Hz
            delay.setParamValue (DelayProcessor::feedbackParamId, 90.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);

            constexpr int cycleSamples = 2205;
            delay.prepareToPlay (sampleRate, cycleSamples);

            SineSourceProcessor sine (440.0f, 0.5f);
            sine.prepareToPlay (sampleRate, cycleSamples);
            juce::AudioBuffer<float> buffer (2, cycleSamples);
            juce::MidiBuffer midi;

            // Cycle 0: a burst enters the (empty) line - produces no audible
            // output yet, since the delay time equals the whole window and
            // Wet=1 (pure wet, and nothing's been written to read back yet).
            buffer.clear();
            sine.processBlock (buffer, midi);
            delay.processBlock (buffer, midi);

            std::vector<float> cycleRms;
            for (int cycle = 1; cycle <= 6; ++cycle)
            {
                if (cycle == 4)
                {
                    delay.setParamValue (DelayProcessor::freezeParamId, 1.0f);
                    // Also feeds a much louder burst on the very first
                    // frozen cycle, well above the circulating tail's own
                    // amplitude - Freeze should ignore it entirely (Wet=1
                    // means dry never leaks through directly either).
                    buffer.clear();
                    SineSourceProcessor loudSine (440.0f, 5.0f);
                    loudSine.prepareToPlay (sampleRate, cycleSamples);
                    loudSine.processBlock (buffer, midi);
                }
                else
                {
                    buffer.clear();
                }
                delay.processBlock (buffer, midi);
                cycleRms.push_back (buffer.getRMSLevel (0, 0, cycleSamples));
            }

            // Cycles 1->4 (indices 0..3): still decaying normally - Freeze
            // only takes effect on what gets WRITTEN starting cycle 4, not
            // on what's already committed to be READ during cycle 4.
            expect (cycleRms[0] > cycleRms[1] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (1->2)");
            expect (cycleRms[1] > cycleRms[2] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (2->3)");
            expect (cycleRms[2] > cycleRms[3] * 1.02f, "without freeze, RMS should keep decaying cycle to cycle (3->4)");

            // Cycles 4->6 (indices 3..5): frozen - no further decay, and the
            // loud injected burst during cycle 4 never shows up.
            expectWithinAbsoluteError (cycleRms[3], cycleRms[4], cycleRms[3] * 0.15f,
                                       "once frozen, RMS should stop decaying (cycle 4 ~= cycle 5)");
            expectWithinAbsoluteError (cycleRms[4], cycleRms[5], cycleRms[4] * 0.15f,
                                       "once frozen, RMS should stay constant (cycle 5 ~= cycle 6), even with new input fed in while frozen");
        }

        // Feedback filter: a band-pass filter sitting in the feedback path
        // should leave far more regenerated tail energy for a tone near its
        // center frequency than one well away from it - the effect compounds
        // every pass, so it's an even clearer discriminator here than a
        // single-pass filter test (see runFilterTest).
        {
            auto measureFilteredTailRms = [] (float toneHz) -> float
            {
                DelayProcessor delay;
                delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
                delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
                delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
                delay.setParamValue (DelayProcessor::feedbackParamId, 80.0f);
                delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
                delay.setParamValue (DelayProcessor::filterOnParamId, 1.0f);
                delay.setParamValue (DelayProcessor::filterFreqParamId, 2000.0f);
                delay.setParamValue (DelayProcessor::filterWidthParamId, 3.0f);
                delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
                delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);

                constexpr int cycleSamples = 2205;
                delay.prepareToPlay (sampleRate, cycleSamples);

                SineSourceProcessor sine (toneHz, 0.8f);
                sine.prepareToPlay (sampleRate, cycleSamples);
                juce::AudioBuffer<float> buffer (2, cycleSamples);
                juce::MidiBuffer midi;
                buffer.clear();
                sine.processBlock (buffer, midi);
                delay.processBlock (buffer, midi);   // burst enters

                float lastRms = 0.0f;
                for (int cycle = 0; cycle < 10; ++cycle)
                {
                    buffer.clear();
                    delay.processBlock (buffer, midi);
                    lastRms = buffer.getRMSLevel (0, 0, cycleSamples);
                }
                return lastRms;
            };

            const auto nearCenterTail = measureFilteredTailRms (2000.0f);
            const auto farFromCenterTail = measureFilteredTailRms (80.0f);
            expect (nearCenterTail > farFromCenterTail * 3.0f,
                    "a feedback-loop band-pass filter should leave far more tail energy for a tone near its "
                    "center frequency than one well away from it");
        }

        // Dry/Wet: 0 is a bit-identical passthrough; 1 has no dry impulse
        // energy at time 0 (its echo hasn't arrived yet).
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 0.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (ch, i, (float) std::sin (i * 0.1));

            juce::AudioBuffer<float> original;
            original.makeCopyOf (buffer);

            juce::MidiBuffer midi;
            delay.processBlock (buffer, midi);

            for (int i = 0; i < blockSize; ++i)
                expectWithinAbsoluteError (buffer.getSample (0, i), original.getSample (0, i), 1.0e-5f,
                                           "Dry/Wet = 0 should be a bit-identical passthrough");
        }
        {
            DelayProcessor delay;
            delay.setParamValue (DelayProcessor::syncParamId, 0.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftTimeMsParamId, 50.0f);
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            buffer.clear();
            buffer.setSample (0, 0, 1.0f);
            buffer.setSample (1, 0, 1.0f);

            juce::MidiBuffer midi;
            delay.processBlock (buffer, midi);

            expectWithinAbsoluteError (buffer.getSample (0, 0), 0.0f, 1.0e-5f,
                                       "Dry/Wet = 1 should have no dry impulse energy at time 0 - its echo hasn't arrived yet");
        }

        // Sync: at a known BPM, a synced division resolves to the expected
        // sample-accurate delay time - 120 BPM, Division = 1/4 (index 3,
        // Straight) is exactly one beat = 500ms = 22050 samples at 44100Hz.
        {
            TransportState transport;
            transport.setSampleRate (sampleRate);
            transport.setTempo (120.0);

            DelayProcessor delay;
            delay.setPlayHead (&transport);
            delay.setParamValue (DelayProcessor::syncParamId, 1.0f);
            delay.setParamValue (DelayProcessor::linkParamId, 1.0f);
            delay.setParamValue (DelayProcessor::leftDivisionParamId, 3.0f);   // 1/4
            delay.setParamValue (DelayProcessor::leftNoteModParamId, 0.0f);    // Straight
            delay.setParamValue (DelayProcessor::feedbackParamId, 0.0f);
            delay.setParamValue (DelayProcessor::pingPongParamId, 0.0f);
            delay.setParamValue (DelayProcessor::filterOnParamId, 0.0f);
            delay.setParamValue (DelayProcessor::freezeParamId, 0.0f);
            delay.setParamValue (DelayProcessor::dryWetParamId, 1.0f);
            delay.prepareToPlay (sampleRate, blockSize);

            const auto result = renderImpulseResponse (delay, 24576, blockSize, 1.0f, 1.0f);
            expectEquals (indexOfPeak (result, 0), 22050,
                          "120 BPM, a synced 1/4 (Straight) division should resolve to exactly one beat (500ms)");
        }
    }


    void runMidiNoteActivityTest()
    {
        juce::AudioBuffer<float> buffer (0, 64);
        juce::MidiBuffer midi;

        // Transpose +5: each Note On with the pitch it left as. Note Offs
        // and a repeated note's release are not Note Ons, so not recorded.
        {
            MidiTransposeProcessor proc;
            proc.prepareToPlay (48000.0, 64);
            proc.setParamValue (MidiTransposeProcessor::semitonesParamId, 5.0f);
            expectEquals (proc.readNoteActivity().eventCount, 0, "nothing before the first block");

            midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            midi.addEvent (juce::MidiMessage::noteOff (1, 60, (juce::uint8) 0), 10);
            midi.addEvent (juce::MidiMessage::noteOn (2, 125, (juce::uint8) 30), 20);
            proc.processBlock (buffer, midi);

            const auto a = proc.readNoteActivity();
            expectEquals (a.eventCount, 2);
            expectEquals ((int) a.eventsTotal, 2);
            expect (a.events[0].inNote == 60 && a.events[0].inVelocity == 100
                        && a.events[0].outNote == 65 && a.events[0].outVelocity == 100,
                    "60 at 100 left as 65 at 100");
            expect (a.events[1].inNote == 125 && a.events[1].outNote == 127 && a.events[1].inVelocity == 30,
                    "a shift past 127 records the clamped pitch it left as");
            expectEquals (proc.readNoteActivity().eventCount, 0, "a read consumes the Note Ons");
        }

        // Velocity: the velocity each Note On left with.
        {
            MidiVelocityProcessor proc;
            proc.prepareToPlay (48000.0, 64);
            proc.setParamValue (MidiVelocityProcessor::scaleParamId, 0.5f);
            proc.setParamValue (MidiVelocityProcessor::offsetParamId, 10.0f);

            midi.clear();
            midi.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100), 0);
            proc.processBlock (buffer, midi);
            const auto a = proc.readNoteActivity();
            expectEquals (a.eventCount, 1);
            expect (a.events[0].inNote == 64 && a.events[0].outNote == 64
                        && a.events[0].inVelocity == 100 && a.events[0].outVelocity == 60,
                    "64 at 100 left at 100 * 0.5 + 10 = 60");

            // A reader that falls behind gets the newest capacity Note Ons.
            midi.clear();
            for (int i = 0; i < MidiNoteActivityRing::capacity + 7; ++i)
                midi.addEvent (juce::MidiMessage::noteOn (1, i, (juce::uint8) 100), i);
            proc.processBlock (buffer, midi);
            const auto behind = proc.readNoteActivity();
            expectEquals (behind.eventCount, MidiNoteActivityRing::capacity);
            expectEquals ((int) behind.eventsTotal, 1 + MidiNoteActivityRing::capacity + 7);
            expectEquals ((int) behind.events[0].inNote, 7, "the oldest kept is the 8th of the burst");
            expectEquals ((int) behind.events[(size_t) MidiNoteActivityRing::capacity - 1].inNote,
                          MidiNoteActivityRing::capacity + 6, "the newest is last");
        }
    }

    void runTransposeAftertouchTest()
    {
        MidiTransposeProcessor proc;
        proc.prepareToPlay (48000.0, 64);
        proc.setParamValue (MidiTransposeProcessor::semitonesParamId, 5.0f);

        juce::AudioBuffer<float> buffer (0, 64);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100), 0);
        proc.processBlock (buffer, midi);

        // Semitones moves while the note is held: the aftertouch still
        // follows the pitch actually sounding.
        proc.setParamValue (MidiTransposeProcessor::semitonesParamId, -3.0f);
        midi.clear();
        midi.addEvent (juce::MidiMessage::aftertouchChange (2, 60, 80), 1);
        midi.addEvent (juce::MidiMessage::aftertouchChange (2, 61, 80), 2);   // no such note held
        proc.processBlock (buffer, midi);

        int count = 0;
        bool onSoundingPitch = false;
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            if (! m.isAftertouch())
                continue;
            ++count;
            onSoundingPitch = m.getNoteNumber() == 65 && m.getChannel() == 2 && m.getAfterTouchValue() == 80;
        }
        expectEquals (count, 1, "an aftertouch for a note this node never turned on is dropped");
        expect (onSoundingPitch, "the aftertouch lands on 65, the pitch the Note On produced");
    }
};

static NodeProcessorTests nodeProcessorTests;

} // namespace loom
