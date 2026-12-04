#include "AudioSwitchProcessor.h"
#include "BandSplitterProcessor.h"
#include "ChorusProcessor.h"
#include "CompressorProcessor.h"
#include "CurveLfoProcessor.h"
#include "DelayProcessor.h"
#include "EnvelopeProcessor.h"
#include "FadeProcessor.h"
#include "FilterProcessor.h"
#include "GainProcessor.h"
#include "LfoProcessor.h"
#include "NoiseModulatorProcessor.h"
#include "OscillatorProcessor.h"
#include "PanProcessor.h"
#include "ReverbProcessor.h"
#include "SaturationProcessor.h"
#include "StereoUtilityProcessor.h"
#include "LevelTapProcessor.h"
#include "MeterProcessor.h"
#include "MixerProcessor.h"
#include "SamplerProcessor.h"
#include "DrumKitProcessor.h"
#include "SequencerProcessor.h"
#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{

namespace
{
    constexpr double benchSampleRate = 44100.0;
    constexpr int benchBlockSize = 256;
    // One 256-sample block at 44.1 kHz, in microseconds: the budget each
    // per-block figure below is expressed against.
    constexpr double blockBudgetUs = 1.0e6 * benchBlockSize / benchSampleRate;

    constexpr int warmupBlocks = 300;
    constexpr int blocksPerRep = 2000;
    constexpr int numReps = 9;

    // No-op stereo in/out node, only here so the graph-overhead estimate
    // measures AudioProcessorGraph's own per-node dispatch rather than any
    // real DSP.
    class NullProcessor final : public juce::AudioProcessor
    {
    public:
        NullProcessor()
            : AudioProcessor (BusesProperties()
                                  .withInput ("In", juce::AudioChannelSet::stereo())
                                  .withOutput ("Out", juce::AudioChannelSet::stereo())) {}

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
        using juce::AudioProcessor::processBlock;

        const juce::String getName() const override { return "Null"; }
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
    };

    // Median of numReps timed runs of `blocksPerRep` calls, in microseconds
    // per call. Median rather than mean so one scheduler hiccup in a rep
    // cannot skew the figure.
    double medianUsPerCall (const std::function<void()>& fn)
    {
        for (int i = 0; i < warmupBlocks; ++i)
            fn();

        std::vector<double> reps;
        for (int r = 0; r < numReps; ++r)
        {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < blocksPerRep; ++i)
                fn();
            const auto t1 = std::chrono::steady_clock::now();
            reps.push_back (std::chrono::duration<double, std::micro> (t1 - t0).count() / blocksPerRep);
        }

        std::sort (reps.begin(), reps.end());
        return reps[reps.size() / 2];
    }

    enum class Signal { Music, Silent };

    // A deterministic stand-in for real program material: a sine plus a
    // little broadband noise, a different pitch per channel pair so no two
    // channels are identical. Channels at or above `liveChannels` stay
    // silent, which is exactly what AudioProcessorGraph hands a node for an
    // unconnected input.
    void fillSource (juce::AudioBuffer<float>& source, Signal signal, int liveChannels)
    {
        source.clear();
        if (signal == Signal::Silent)
            return;

        juce::Random rng (1234);
        for (int ch = 0; ch < juce::jmin (liveChannels, source.getNumChannels()); ++ch)
        {
            const double freq = 220.0 * (1.0 + 0.5 * (ch % 4));
            auto* d = source.getWritePointer (ch);
            for (int n = 0; n < source.getNumSamples(); ++n)
                d[n] = 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * freq * n / benchSampleRate)
                       + 0.1f * (rng.nextFloat() * 2.0f - 1.0f);
        }
    }

    struct CaseOptions
    {
        Signal signal = Signal::Music;
        int liveChannels = 2;
        std::function<void (juce::MidiBuffer&, int blockIndex)> fillMidi;
        std::function<void()> perBlock;
    };

    // Runs `processor` in isolation for the configured number of blocks and
    // returns the median microseconds per block, with the cost of refilling
    // the work buffer each block (needed because most nodes write in place)
    // measured separately and subtracted.
    double benchProcessor (juce::AudioProcessor& processor, int numChannels, const CaseOptions& options)
    {
        processor.setRateAndBufferSizeDetails (benchSampleRate, benchBlockSize);
        processor.prepareToPlay (benchSampleRate, benchBlockSize);

        juce::AudioBuffer<float> source (juce::jmax (0, numChannels), benchBlockSize);
        juce::AudioBuffer<float> work (juce::jmax (0, numChannels), benchBlockSize);
        fillSource (source, options.signal, options.liveChannels);
        juce::MidiBuffer midi;
        int blockIndex = 0;

        auto refill = [&]
        {
            for (int ch = 0; ch < numChannels; ++ch)
                work.copyFrom (ch, 0, source, ch, 0, benchBlockSize);
        };

        auto fn = [&]
        {
            refill();
            midi.clear();
            if (options.fillMidi)
                options.fillMidi (midi, blockIndex);
            ++blockIndex;
            if (options.perBlock)
                options.perBlock();
            processor.processBlock (work, midi);
        };

        auto baseline = [&]
        {
            refill();
            midi.clear();
        };

        const double total = medianUsPerCall (fn);
        const double base = medianUsPerCall (baseline);
        processor.releaseResources();
        return juce::jmax (0.0, total - base);
    }

    // Chain of `numNodes` no-op stereo nodes between graph IO nodes, median
    // microseconds per block through the whole graph.
    double benchGraphChain (int numNodes)
    {
        juce::AudioProcessorGraph graph;
        graph.setPlayConfigDetails (2, 2, benchSampleRate, benchBlockSize);

        using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
        auto* in = graph.addNode (std::make_unique<IO> (IO::audioInputNode)).get();
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();

        auto previous = in->nodeID;
        for (int i = 0; i < numNodes; ++i)
        {
            auto* node = graph.addNode (std::make_unique<NullProcessor>()).get();
            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { previous, ch }, { node->nodeID, ch } });
            previous = node->nodeID;
        }
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { previous, ch }, { out->nodeID, ch } });

        graph.prepareToPlay (benchSampleRate, benchBlockSize);

        juce::AudioBuffer<float> source (2, benchBlockSize);
        juce::AudioBuffer<float> work (2, benchBlockSize);
        fillSource (source, Signal::Music, 2);
        juce::MidiBuffer midi;

        const double total = medianUsPerCall ([&]
        {
            for (int ch = 0; ch < 2; ++ch)
                work.copyFrom (ch, 0, source, ch, 0, benchBlockSize);
            midi.clear();
            graph.processBlock (work, midi);
        });
        const double base = medianUsPerCall ([&]
        {
            for (int ch = 0; ch < 2; ++ch)
                work.copyFrom (ch, 0, source, ch, 0, benchBlockSize);
            midi.clear();
        });

        graph.releaseResources();
        return juce::jmax (0.0, total - base);
    }

    std::vector<MidiNoteDescriptor> makeSixteenStepPattern()
    {
        std::vector<MidiNoteDescriptor> notes;
        for (int i = 0; i < 16; ++i)
        {
            MidiNoteDescriptor n;
            n.pitch = 60;
            n.startBeat = 0.25 * i;
            n.lengthBeats = 0.2;
            n.velocity = 0.8f;
            notes.push_back (n);
        }
        return notes;
    }

    juce::AudioBuffer<float> makeSampleBuffer()
    {
        juce::AudioBuffer<float> sample (2, (int) (5.0 * benchSampleRate));
        juce::Random rng (99);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto* d = sample.getWritePointer (ch);
            for (int n = 0; n < sample.getNumSamples(); ++n)
                d[n] = 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * 330.0 * (1.0 + 0.1 * ch) * n / benchSampleRate)
                       + 0.1f * (rng.nextFloat() * 2.0f - 1.0f);
        }
        return sample;
    }
}

/**
    Offline per-kind cost benchmark for the native audio nodes, not a
    pass/fail test: it records microseconds per 256-sample block at 44.1 kHz
    for each processor run in isolation, and expresses each as a percent of
    the 5.8 ms block budget.

    Gated on the `--bench-nodes` command-line flag (Main.cpp runs only the
    "LoomBench" category for it) so the ordinary `--run-tests` pass, which
    runs every registered UnitTest, skips it entirely and adds no assertions
    or run time. Results are written to loom.log and to
    <temp>/loom-bench-nodes.txt, since Loom.exe's stdout is not capturable.
*/
class NodeBenchTests final : public juce::UnitTest
{
public:
    NodeBenchTests() : juce::UnitTest ("NodeBench", "LoomBench") {}

    void runTest() override
    {
        auto* app = juce::JUCEApplicationBase::getInstance();
        if (app == nullptr || ! app->getCommandLineParameters().contains ("--bench-nodes"))
            return;

        beginTest ("per-kind microseconds per 256-sample block");
        runBench();
    }

private:
    juce::String report;

    // MixerProcessor::processBlock was restructured (pair-outer with a
    // constant-gain fast path) purely for speed and must stay bit-identical.
    // This drives it and a verbatim copy of the previous sample-outer loop
    // with the same moving levels, a modulation ramp, a mute and full-scale
    // random input on all 32 channels, and compares every output sample.
    void runMixerParity()
    {
        constexpr int numPairs = MixerProcessor::maxInputs;

        MixerProcessor mixer;
        mixer.setRateAndBufferSizeDetails (benchSampleRate, benchBlockSize);
        mixer.prepareToPlay (benchSampleRate, benchBlockSize);

        std::array<ModulatableParam, numPairs> ref;
        for (auto& level : ref)
        {
            level.setCurrentAndTargetValue (1.0f);
            level.prepare (benchSampleRate, benchBlockSize);
        }

        mixer.setParamModulated (2, 2);
        ref[1].setModulationMode (2);

        juce::Random rng (4321);
        juce::AudioBuffer<float> a (numPairs * 2, benchBlockSize), b (numPairs * 2, benchBlockSize);
        juce::MidiBuffer midi;
        std::vector<float> rampDb ((size_t) benchBlockSize), rampGain ((size_t) benchBlockSize);
        bool mutedThree = false;
        int mismatches = 0;

        for (int block = 0; block < 80; ++block)
        {
            auto setLevel = [&] (int pair, float db)
            {
                mixer.setParamValue ((uint32_t) pair + 1, db);
                ref[(size_t) pair].setTargetValue (
                    (pair == 3 && mutedThree) ? 0.0f
                        : juce::Decibels::decibelsToGain (juce::jlimit (MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb, db)));
            };

            if (block % 7 == 0)  setLevel (0, rng.nextFloat() * 23.0f - 20.0f);
            if (block % 11 == 0) setLevel (5, rng.nextFloat() * 23.0f - 20.0f);
            if (block == 20)
            {
                mutedThree = true;
                mixer.setParamValue (MixerProcessor::muteParamBase + 4, 1.0f);
                ref[3].setTargetValue (0.0f);
            }
            if (block == 50)
            {
                mutedThree = false;
                mixer.setParamValue (MixerProcessor::muteParamBase + 4, 0.0f);
                ref[3].setTargetValue (1.0f);   // storedLevel for pair 3 was never changed: unity
            }
            if (block % 5 == 0)
            {
                for (size_t i = 0; i < rampDb.size(); ++i)
                {
                    rampDb[i] = -30.0f + 25.0f * (float) i / (float) rampDb.size() + rng.nextFloat();
                    rampGain[i] = juce::Decibels::decibelsToGain (
                        juce::jlimit (MixerProcessor::minLevelDb, MixerProcessor::maxLevelDb, rampDb[i]));
                }
                mixer.setParamValueRamp (2, rampDb.data(), benchBlockSize);
                ref[1].pushRamp (rampGain.data(), benchBlockSize);
            }

            for (int ch = 0; ch < numPairs * 2; ++ch)
                for (int i = 0; i < benchBlockSize; ++i)
                    a.setSample (ch, i, rng.nextFloat() * 2.0f - 1.0f);
            b.makeCopyOf (a);

            mixer.processBlock (a, midi);

            // Verbatim copy of the pre-optimisation loop.
            auto* const* channelData = b.getArrayOfWritePointers();
            const int numChannels = b.getNumChannels();
            for (auto& level : ref)
                level.beginBlock();
            for (int i = 0; i < benchBlockSize; ++i)
            {
                float mixL = 0.0f, mixR = 0.0f;
                for (int pair = 0; pair < numPairs; ++pair)
                {
                    const auto l = ref[(size_t) pair].getNextValue();
                    const auto chL = pair * 2;
                    const auto chR = chL + 1;
                    mixL += (chL < numChannels ? channelData[chL][i] : 0.0f) * l;
                    mixR += (chR < numChannels ? channelData[chR][i] : 0.0f) * l;
                }
                channelData[0][i] = mixL;
                if (numChannels > 1)
                    channelData[1][i] = mixR;
            }

            for (int ch = 0; ch < 2; ++ch)
                if (std::memcmp (a.getReadPointer (ch), b.getReadPointer (ch), sizeof (float) * (size_t) benchBlockSize) != 0)
                    ++mismatches;
        }

        expectEquals (mismatches, 0, "Mixer output must be bit-identical to the pre-optimisation loop");
        report << "Mixer parity vs reference loop: " << (mismatches == 0 ? "bit-identical" : "MISMATCH") << "\n";
    }

    void row (const juce::String& name, double us)
    {
        const auto line = name.paddedRight (' ', 52) + juce::String (us, 2).paddedLeft (' ', 10) + " us/block"
                        + juce::String (100.0 * us / blockBudgetUs, 3).paddedLeft (' ', 10) + " %";
        report << line << "\n";
    }

    void runBench()
    {
        report << "NodeBench: 44100 Hz, 256 samples, budget " << juce::String (blockBudgetUs, 1) << " us\n";
        runMixerParity();

        // LevelTapProcessor: audio (true peak off / on), loud and silent
        // input, then MIDI mode with and without a note-on per block.
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2, false);
            row ("LevelTap audio, tp off, music", benchProcessor (tap, 2, {}));
        }
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2, false);
            CaseOptions o; o.signal = Signal::Silent;
            row ("LevelTap audio, tp off, silent", benchProcessor (tap, 2, o));
        }
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2, true);
            row ("LevelTap audio, tp on, music", benchProcessor (tap, 2, {}));
        }
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Audio, 2, true);
            CaseOptions o; o.signal = Signal::Silent;
            row ("LevelTap audio, tp on, silent", benchProcessor (tap, 2, o));
        }
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Midi, 0, false);
            row ("LevelTap midi, no events", benchProcessor (tap, 0, {}));
        }
        {
            LevelTapProcessor tap (LevelTapProcessor::Mode::Midi, 0, false);
            CaseOptions o;
            o.fillMidi = [] (juce::MidiBuffer& m, int) { m.addEvent (juce::MidiMessage::noteOn (1, 60, 0.8f), 10); };
            row ("LevelTap midi, note-on every block", benchProcessor (tap, 0, o));
        }

        // MixerProcessor: 32-channel bus, 4 live inputs (8 channels).
        {
            MixerProcessor mixer;
            CaseOptions o; o.liveChannels = 8;
            row ("Mixer, 4 live inputs of 16", benchProcessor (mixer, 32, o));
        }
        {
            MixerProcessor mixer;
            CaseOptions o; o.signal = Signal::Silent;
            row ("Mixer, silent", benchProcessor (mixer, 32, o));
        }

        // SamplerProcessor: a 5 s looped stereo sample loaded, idle and with
        // 1 and 4 voices sounding.
        for (int voices : { 0, 1, 4 })
        {
            SamplerProcessor sampler;
            sampler.setSample (makeSampleBuffer(), benchSampleRate);
            sampler.setParamValue (SamplerProcessor::loopParamId, 1.0f);

            CaseOptions o;
            o.fillMidi = [voices] (juce::MidiBuffer& m, int blockIndex)
            {
                if (blockIndex == 0)
                    for (int v = 0; v < voices; ++v)
                        m.addEvent (juce::MidiMessage::noteOn (1, 60 + 2 * v, 0.8f), 0);
            };

            const auto us = benchProcessor (sampler, 2, o);
            row ("Sampler, " + juce::String (voices) + " voice(s), looped"
                     + (sampler.getCurrentPlaybackFraction() >= 0.0f ? "" : " (idle)"),
                 us);
        }

        // DrumKitProcessor: all 16 pads loaded with the 5 s stereo sample and
        // all 16 hit every sixteenth at 140 BPM, so every pad retriggers
        // through its steal fade four times a beat. Once on the mix, once
        // with half the pads on their own ports.
        for (bool halfOnPorts : { false, true })
        {
            DrumKitProcessor kit;
            const auto sample = std::make_shared<juce::AudioBuffer<float>> (makeSampleBuffer());
            for (int pad = 0; pad < DrumKitProcessor::numPads; ++pad)
            {
                kit.setPadSample (pad, sample, benchSampleRate);
                if (halfOnPorts && pad % 2 == 1)
                    kit.setParamValue (DrumKitProcessor::paramId (pad, DrumKitProcessor::outputLocal), 1.0f);
            }

            CaseOptions o;
            o.signal = Signal::Silent;
            o.fillMidi = [] (juce::MidiBuffer& m, int blockIndex)
            {
                const double sixteenth = benchSampleRate * 60.0 / 140.0 / 4.0;
                const double blockStart = (double) blockIndex * benchBlockSize;
                const auto first = (long long) std::ceil (blockStart / sixteenth);
                for (auto k = first; (double) k * sixteenth < blockStart + benchBlockSize; ++k)
                {
                    const int offset = juce::jlimit (0, benchBlockSize - 1, (int) ((double) k * sixteenth - blockStart));
                    for (int pad = 0; pad < DrumKitProcessor::numPads; ++pad)
                        m.addEvent (juce::MidiMessage::noteOn (1, DrumKitProcessor::firstNote + pad, 0.8f), offset);
                }
            };

            row (juce::String ("Drum Kit, 16 pads every 1/16 at 140 BPM") + (halfOnPorts ? ", 8 on ports" : ""),
                 benchProcessor (kit, DrumKitProcessor::numOutputChannels, o));
        }

        // SequencerProcessor: 16 steps over a 4 beat loop, transport playing
        // and stopped.
        for (bool playing : { true, false })
        {
            TransportState transport;
            transport.setTempo (120.0);
            transport.setSampleRate (benchSampleRate);
            if (! playing)
                transport.stop();

            SequencerProcessor sequencer;
            sequencer.setPlayHead (&transport);
            sequencer.setPattern (makeSixteenStepPattern(), 4.0);

            CaseOptions o;
            o.perBlock = [&transport] { transport.advance (benchBlockSize); };
            row (juce::String ("Sequencer, 16 steps, transport ") + (playing ? "playing" : "stopped"),
                 benchProcessor (sequencer, 0, o));
        }

        // FilterProcessor, default settings.
        {
            FilterProcessor filter;
            row ("Filter, default, music", benchProcessor (filter, 2, {}));
        }
        {
            FilterProcessor filter;
            CaseOptions o; o.signal = Signal::Silent;
            row ("Filter, default, silent", benchProcessor (filter, 2, o));
        }

        // CurveLfoProcessor: five-point drawn curve, publishing to a cell.
        {
            CurveLfoProcessor lfo;
            auto cell = std::make_unique<SourceValueBlock>();
            lfo.setOutputCell (cell.get());
            lfo.setCurve ({ { 0.0f, 0.0f, 0.0f }, { 0.25f, 1.0f, 0.3f }, { 0.5f, 0.2f, -0.3f },
                            { 0.75f, 0.8f, 0.0f }, { 0.95f, 0.0f, 0.0f } });
            lfo.setParamValue (CurveLfoProcessor::rateHzParamId, 2.0f);
            row ("CurveLfo, 5 points", benchProcessor (lfo, 0, {}));
        }

        // MeterProcessor, default (Level) view.
        {
            MeterProcessor meter;
            row ("Meter, Level view, music", benchProcessor (meter, 2, {}));
        }

        // Every remaining native audio/control node at default settings,
        // on its own full bus width, so the table ranks all kinds.
        {
            auto busWidth = [] (juce::AudioProcessor& p)
            {
                return juce::jmax (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
            };
            auto plain = [&] (const juce::String& name, juce::AudioProcessor& p)
            {
                row (name, benchProcessor (p, busWidth (p), {}));
            };

            { GainProcessor p;          plain ("Gain, default", p); }
            { PanProcessor p;           plain ("Pan, default", p); }
            { FadeProcessor p;          plain ("Fade, default", p); }
            { StereoUtilityProcessor p; plain ("StereoUtility, default", p); }
            { CompressorProcessor p;    plain ("Compressor, default", p); }
            {
                SaturationProcessor p;
                p.setParamValue (SaturationProcessor::oversamplingParamId, 0.0f);
                plain ("Saturation, Off", p);
            }
            { SaturationProcessor p;    plain ("Saturation, default (4x IIR)", p); }
            {
                SaturationProcessor p;
                p.setParamValue (SaturationProcessor::oversamplingParamId, 4.0f);
                p.setParamValue (SaturationProcessor::osFilterParamId, 1.0f);
                plain ("Saturation, 16x FIR", p);
            }
            { ChorusProcessor p;        plain ("Chorus, default", p); }
            { ReverbProcessor p;        plain ("Reverb, legacy (v1 stages only)", p); }
            {
                ReverbProcessor p;
                for (const auto& param : ReverbProcessor::makeParams())
                    p.setParamValue (param.id, param.defaultValue);
                plain ("Reverb, new-node defaults (Early on)", p);
            }
            {
                ReverbProcessor p;
                p.setParamValue (ReverbProcessor::earlyParamId, 0.4f);
                p.setParamValue (ReverbProcessor::bassDecayParamId, 1.5f);
                p.setParamValue (ReverbProcessor::duckParamId, 6.0f);
                p.setParamValue (ReverbProcessor::shimmerParamId, 0.5f);
                plain ("Reverb, every v2 stage on", p);
            }
            { DelayProcessor p;         plain ("Delay, default", p); }
            {
                DelayProcessor p;
                p.setParamValue (DelayProcessor::filterOnParamId, 1.0f);
                plain ("Delay, feedback filter on", p);
            }
            { BandSplitterProcessor p;  plain ("BandSplitter, default", p); }
            { AudioSwitchProcessor p;   plain ("AudioSwitch, default", p); }
            { LfoProcessor p;           plain ("Lfo, default (no cell)", p); }
            {
                LfoProcessor p;
                auto cell = std::make_unique<SourceValueBlock>();
                p.setOutputCell (cell.get());
                plain ("Lfo, default, publishing", p);
            }
            {
                NoiseModulatorProcessor p;
                auto cell = std::make_unique<SourceValueBlock>();
                p.setOutputCell (cell.get());
                plain ("NoiseModulator, default, publishing", p);
            }
            {
                EnvelopeProcessor p;
                auto cell = std::make_unique<SourceValueBlock>();
                p.setOutputCell (cell.get());
                CaseOptions o;
                o.fillMidi = [] (juce::MidiBuffer& m, int blockIndex)
                {
                    if (blockIndex % 40 == 0)  m.addEvent (juce::MidiMessage::noteOn (1, 60, 0.8f), 0);
                    if (blockIndex % 40 == 20) m.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
                };
                row ("Envelope, retriggered, publishing", benchProcessor (p, busWidth (p), o));
            }

            for (int unison : { 1, 7 })
                for (int notes : { 0, 1, 6 })
                {
                    OscillatorProcessor p;
                    p.setParamValue (OscillatorProcessor::unisonVoicesParamId, (float) unison);
                    CaseOptions o;
                    o.fillMidi = [notes] (juce::MidiBuffer& m, int blockIndex)
                    {
                        if (blockIndex == 0)
                            for (int v = 0; v < notes; ++v)
                                m.addEvent (juce::MidiMessage::noteOn (1, 48 + 4 * v, 0.8f), 0);
                    };
                    row ("Oscillator, " + juce::String (notes) + " note(s), unison " + juce::String (unison),
                         benchProcessor (p, busWidth (p), o));
                }

            // The other waveforms, and the 4x oversampled FM path (channel
            // 0 of the work buffer is FM In, fed the music signal).
            auto oscCase = [&] (const juce::String& name, int wave, int notes, int unison, float fmAmount)
            {
                OscillatorProcessor p;
                p.setParamValue (OscillatorProcessor::waveformParamId, (float) wave);
                p.setParamValue (OscillatorProcessor::unisonVoicesParamId, (float) unison);
                p.setParamValue (OscillatorProcessor::unisonDetuneParamId, 20.0f);
                p.setParamValue (OscillatorProcessor::fmAmountParamId, fmAmount);
                CaseOptions o;
                o.fillMidi = [notes] (juce::MidiBuffer& m, int blockIndex)
                {
                    if (blockIndex == 0)
                        for (int v = 0; v < notes; ++v)
                            m.addEvent (juce::MidiMessage::noteOn (1, 48 + 4 * v, 0.8f), 0);
                };
                row (name, benchProcessor (p, busWidth (p), o));
            };

            oscCase ("Oscillator triangle, 6 notes, unison 7", 1, 6, 7, 0.0f);
            oscCase ("Oscillator square, 6 notes, unison 7", 2, 6, 7, 0.0f);
            oscCase ("Oscillator saw, 6 notes, unison 7", 3, 6, 7, 0.0f);
            oscCase ("Oscillator noise, 6 notes, unison 7", 4, 6, 7, 0.0f);
            oscCase ("Oscillator custom, 6 notes, unison 7", 5, 6, 7, 0.0f);
            oscCase ("Oscillator sine FM, 6 notes, unison 1", 0, 6, 1, 1.0f);
            oscCase ("Oscillator saw FM, 6 notes, unison 7", 3, 6, 7, 1.0f);

            // The overhaul's stages on top of the 6-note unison 7 saw.
            auto overhaulCase = [&] (const juce::String& name, std::initializer_list<std::pair<uint32_t, float>> params)
            {
                OscillatorProcessor p;
                p.setParamValue (OscillatorProcessor::waveformParamId, 3.0f);
                p.setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
                p.setParamValue (OscillatorProcessor::unisonDetuneParamId, 20.0f);
                for (const auto& [id, value] : params)
                    p.setParamValue (id, value);
                CaseOptions o;
                o.fillMidi = [] (juce::MidiBuffer& m, int blockIndex)
                {
                    if (blockIndex == 0)
                        for (int v = 0; v < 6; ++v)
                            m.addEvent (juce::MidiMessage::noteOn (1, 48 + 4 * v, 0.8f), 0);
                };
                row (name, benchProcessor (p, busWidth (p), o));
            };

            using O = OscillatorProcessor;
            overhaulCase ("Oscillator saw spread, 6 notes, unison 7", { { O::unisonSpreadParamId, 1.0f }, { O::unisonBlendParamId, 0.7f } });
            overhaulCase ("Oscillator saw + B + sub, 6 notes, unison 7", { { O::abMixParamId, 0.5f }, { O::subLevelParamId, -6.0f } });
            overhaulCase ("Oscillator saw all stages, 6 notes, unison 7", { { O::unisonSpreadParamId, 1.0f }, { O::abMixParamId, 0.5f },
                                                                            { O::ringParamId, 0.2f }, { O::subLevelParamId, -6.0f },
                                                                            { O::driftParamId, 0.5f } });
        }

        // Graph dispatch overhead: slope of a chain of no-op nodes.
        {
            const double few = benchGraphChain (8);
            const double many = benchGraphChain (64);
            row ("Graph chain, 8 no-op nodes (total)", few);
            row ("Graph chain, 64 no-op nodes (total)", many);
            row ("Graph per-node overhead (slope)", juce::jmax (0.0, (many - few) / 56.0));
        }

        juce::Logger::writeToLog ("\n" + report);
        juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getChildFile ("loom-bench-nodes.txt")
            .replaceWithText (report);
    }
};

static NodeBenchTests nodeBenchTests;

} // namespace loom
