#include "LoomAudioEngine.h"
#include "../Graph/GraphModel.h"
#include "../Nodes/ChorusProcessor.h"
#include "../Nodes/CompressorProcessor.h"
#include "../Nodes/DelayProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/GainProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/ReverbProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../PluginHosting/PluginHost.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <unordered_set>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int maxBlock = 1024;
    constexpr int warmupCallbacks = 50;
    constexpr int callbacksPerRep = 150;
    constexpr int numReps = 7;

    // Device and sub-block pairs. 32 is worst case.
    struct Config { int device; int sub; };
    constexpr Config configs[] = { { 256, 128 }, { 512, 128 }, { 1024, 128 }, { 512, 32 } };

    double budgetUs (int numSamples) { return 1.0e6 * numSamples / sampleRate; }

    // Chord every half second, in global sample time.
    void addChordEvents (juce::MidiBuffer& midi, juce::int64 start, int numSamples)
    {
        constexpr int period = 24000, offAt = 19200;
        for (int i = 0; i < numSamples; ++i)
        {
            const auto phase = (start + i) % period;
            if (phase == 0)
                for (int note : { 48, 55, 60 })
                    midi.addEvent (juce::MidiMessage::noteOn (1, note, 0.8f), i);
            else if (phase == offAt)
                for (int note : { 48, 55, 60 })
                    midi.addEvent (juce::MidiMessage::noteOff (1, note), i);
        }
    }

    // Sine plus noise on two channels, else silence.
    void fillMusic (juce::AudioBuffer<float>& b, juce::int64 start, int numSamples)
    {
        b.clear();
        for (int ch = 0; ch < juce::jmin (2, b.getNumChannels()); ++ch)
        {
            auto* d = b.getWritePointer (ch);
            const double freq = ch == 0 ? 220.0 : 330.0;
            for (int i = 0; i < numSamples; ++i)
            {
                const auto t = (double) (start + i);
                d[i] = 0.4f * (float) std::sin (juce::MathConstants<double>::twoPi * freq * t / sampleRate)
                       + 0.05f * (float) std::sin (t * 12.9898);
            }
        }
    }

    struct SplitResult { double wholeUs = 0.0, splitUs = 0.0; };

    double median (std::vector<double> v)
    {
        std::sort (v.begin(), v.end());
        return v[v.size() / 2];
    }

    // Whole versus split calls, alternating per rep
    // to cancel drift. Median microseconds per callback.
    SplitResult benchSplit (juce::AudioProcessor& processor, int numChannels, bool wantsMidi, Config c)
    {
        juce::AudioBuffer<float> work (juce::jmax (1, numChannels), maxBlock);
        juce::MidiBuffer midi;
        juce::int64 clock = 0;

        auto runWhole = [&]
        {
            fillMusic (work, clock, c.device);
            midi.clear();
            if (wantsMidi)
                addChordEvents (midi, clock, c.device);
            juce::AudioBuffer<float> view (work.getArrayOfWritePointers(), work.getNumChannels(), 0, c.device);
            processor.processBlock (view, midi);
            clock += c.device;
        };

        auto runSplit = [&]
        {
            fillMusic (work, clock, c.device);
            for (int offset = 0; offset < c.device; offset += c.sub)
            {
                const int n = juce::jmin (c.sub, c.device - offset);
                midi.clear();
                if (wantsMidi)
                    addChordEvents (midi, clock, n);
                juce::AudioBuffer<float> view (work.getArrayOfWritePointers(), work.getNumChannels(), offset, n);
                processor.processBlock (view, midi);
                clock += n;
            }
        };

        auto timeIt = [&] (const std::function<void()>& fn)
        {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < callbacksPerRep; ++i)
                fn();
            const auto t1 = std::chrono::steady_clock::now();
            return std::chrono::duration<double, std::micro> (t1 - t0).count() / callbacksPerRep;
        };

        for (int i = 0; i < warmupCallbacks; ++i) { runWhole(); runSplit(); }

        std::vector<double> whole, split;
        for (int r = 0; r < numReps; ++r)
        {
            whole.push_back (timeIt (runWhole));
            split.push_back (timeIt (runSplit));
        }

        return { median (whole), median (split) };
    }

    // addChordEvents on its own clock, for instruments.
    class ChordSource final : public juce::AudioProcessor
    {
    public:
        ChordSource() : juce::AudioProcessor (BusesProperties()) {}

        const juce::String getName() const override { return "ChordSource"; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) override
        {
            midi.clear();
            addChordEvents (midi, clock, b.getNumSamples());
            clock += b.getNumSamples();
        }
        using juce::AudioProcessor::processBlock;
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return true; }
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
        juce::int64 clock = 0;
    };

    // Dev-machine plugins; missing ones are skipped.
    // Override via <temp>/loom-bench-plugins.txt.
    juce::StringArray pluginPaths()
    {
        const auto overrideFile = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("loom-bench-plugins.txt");
        if (overrideFile.existsAsFile())
        {
            juce::StringArray lines;
            lines.addLines (overrideFile.loadFileAsString());
            lines.trim();
            lines.removeEmptyStrings();
            return lines;
        }

        const juce::String vst3 = "C:\\Program Files\\Common Files\\VST3\\";
        const juce::String clap = "C:\\Program Files\\Common Files\\CLAP\\";
        return {
            vst3 + "Serum2.vst3",
            vst3 + "LennarDigital\\Sylenth1.vst3",
            vst3 + "Kick 3.vst3",
            vst3 + "FabFilter\\FabFilter Pro-Q 4.vst3",
            clap + "FabFilter\\FabFilter Pro-Q 4.clap",
            vst3 + "FabFilter\\FabFilter Pro-C 3.vst3",
            vst3 + "FabFilter\\FabFilter Pro-L 2.vst3",
            vst3 + "FabFilter\\FabFilter Pro-R 2.vst3",
            vst3 + "FabFilter\\FabFilter Saturn 2.vst3",
            vst3 + "FabFilter\\FabFilter Timeless 3.vst3",
            vst3 + "FabFilter\\FabFilter Volcano 3.vst3",
            vst3 + "OTT.vst3",
            vst3 + "D16 Group\\Toraverb2.vst3",
            vst3 + "D16 Group\\Decimort2.vst3",
            vst3 + "Noise Engineering\\Ruina.vst3",
        };
    }

    bool isInstrument (const juce::AudioProcessor& p)
    {
        return p.acceptsMidi() && p.getTotalNumInputChannels() == 0;
    }
}

/**
    Costs of Modulation block sub-blocking. Not pass/fail.

    Runs per processor, then whole graphs.
    Gated on `--bench-subblock`. Results go to loom.log
    and <temp>/loom-bench-subblock.txt.
*/
class SubBlockBenchTests final : public juce::UnitTest
{
public:
    SubBlockBenchTests() : juce::UnitTest ("SubBlockBench", "LoomBench") {}

    void runTest() override
    {
        auto* app = juce::JUCEApplicationBase::getInstance();
        if (app == nullptr || ! app->getCommandLineParameters().contains ("--bench-subblock"))
            return;

        beginTest ("whole-callback vs sub-block rendering cost");
        runBench();
    }

private:
    juce::String report;

    void header()
    {
        using S = juce::String;
        report << S ("name").paddedRight (' ', 40) << S ("dev/sub").paddedLeft (' ', 9)
               << S ("whole us").paddedLeft (' ', 11) << S ("split us").paddedLeft (' ', 11)
               << S ("extra us").paddedLeft (' ', 11) << S ("extra %").paddedLeft (' ', 9)
               << S ("% budget").paddedLeft (' ', 10) << "\n";
    }

    void row (const juce::String& name, Config c, SplitResult r)
    {
        const double extra = r.splitUs - r.wholeUs;
        report << name.substring (0, 39).paddedRight (' ', 40)
               << (juce::String (c.device) + "/" + juce::String (c.sub)).paddedLeft (' ', 9)
               << juce::String (r.wholeUs, 1).paddedLeft (' ', 11)
               << juce::String (r.splitUs, 1).paddedLeft (' ', 11)
               << juce::String (extra, 1).paddedLeft (' ', 11)
               << juce::String (r.wholeUs > 0.0 ? 100.0 * extra / r.wholeUs : 0.0, 1).paddedLeft (' ', 9)
               << juce::String (100.0 * extra / budgetUs (c.device), 2).paddedLeft (' ', 10) << "\n";
    }

    void flush()
    {
        juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getChildFile ("loom-bench-subblock.txt")
            .replaceWithText (report);
    }

    void benchAll (const juce::String& name, juce::AudioProcessor& p, bool wantsMidi)
    {
        const int channels = juce::jmax (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
        p.setRateAndBufferSizeDetails (sampleRate, maxBlock);
        p.prepareToPlay (sampleRate, maxBlock);
        for (const auto c : configs)
            row (name, c, benchSplit (p, channels, wantsMidi, c));
        p.releaseResources();
        flush();
    }

    void runBench()
    {
        report << "SubBlockBench: " << juce::String (sampleRate, 0) << " Hz. "
               << "extra = split - whole, per device callback. % budget = extra / callback duration.\n\n";
        report << "Part 1: one processor in isolation\n";
        header();

        { FilterProcessor p;      benchAll ("native Filter", p, false); }
        { SaturationProcessor p;  benchAll ("native Saturation 4x IIR", p, false); }
        { ChorusProcessor p;      benchAll ("native Chorus", p, false); }
        { DelayProcessor p;       benchAll ("native Delay", p, false); }
        { ReverbProcessor p;      benchAll ("native Reverb", p, false); }
        { CompressorProcessor p;  benchAll ("native Compressor", p, false); }
        { GainProcessor p;        benchAll ("native Gain", p, false); }
        {
            OscillatorProcessor p;
            p.setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
            benchAll ("native Oscillator 3 notes unison 7", p, true);
        }

        PluginHost host;

        for (const auto& path : pluginPaths())
        {
            const auto format = PluginHost::formatNameForPath (path);
            if (format.isEmpty() || ! juce::File (path).exists())
            {
                report << "  skipped, not found: " << path << "\n";
                continue;
            }

            auto result = host.loadPlugin (path, format, sampleRate, maxBlock);
            if (result.instance == nullptr)
            {
                report << "  skipped, load failed: " << path << " (" << result.error << ")\n";
                continue;
            }

            auto& p = *result.instance;
            const auto name = format + " " + result.description.name;
            benchAll (name, p, isInstrument (p));
        }

        report << "\nPart 2: whole graph through renderGraphPasses, route live, setting 128 vs 0\n";
        header();
        runGraphBench ("graph native chain", host, false);
        runGraphBench ("graph plugin chain", host, true);

        juce::Logger::writeToLog ("\n" + report);
        flush();
    }

    // Synth into a typical insert chain, up to six plugins.
    void runGraphBench (const juce::String& name, PluginHost& host, bool usePlugins)
    {
        GraphModel model;
        auto& transport = model.getTransportState();
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        transport.play();

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, maxBlock);

        std::vector<std::unique_ptr<juce::AudioProcessor>> chain;
        if (usePlugins)
        {
            std::unique_ptr<juce::AudioProcessor> instrument;
            int effects = 0;
            for (const auto& path : pluginPaths())
            {
                const auto format = PluginHost::formatNameForPath (path);
                if (format.isEmpty() || ! juce::File (path).exists() || path.endsWithIgnoreCase (".clap"))
                    continue;
                auto result = host.loadPlugin (path, format, sampleRate, maxBlock);
                if (result.instance == nullptr)
                    continue;
                if (isInstrument (*result.instance))
                {
                    if (instrument == nullptr)
                        instrument = std::move (result.instance);
                }
                else if (effects < 6)
                {
                    chain.push_back (std::move (result.instance));
                    ++effects;
                }
            }
            if (instrument == nullptr)
            {
                report << "  " << name << ": skipped, no instrument plugin loaded\n";
                return;
            }
            chain.insert (chain.begin(), std::move (instrument));
        }
        else
        {
            auto osc = std::make_unique<OscillatorProcessor>();
            osc->setParamValue (OscillatorProcessor::unisonVoicesParamId, 7.0f);
            chain.push_back (std::move (osc));
            chain.push_back (std::make_unique<FilterProcessor>());
            chain.push_back (std::make_unique<SaturationProcessor>());
            chain.push_back (std::make_unique<ChorusProcessor>());
            chain.push_back (std::make_unique<DelayProcessor>());
            chain.push_back (std::make_unique<ReverbProcessor>());
            chain.push_back (std::make_unique<CompressorProcessor>());
        }

        juce::String members;
        for (auto& p : chain)
            members << (members.isEmpty() ? "" : " > ") << p->getName();

        using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
        auto* out = graph.addNode (std::make_unique<IO> (IO::audioOutputNode)).get();
        auto* chord = graph.addNode (std::make_unique<ChordSource>()).get();

        juce::AudioProcessorGraph::NodeID previous {};
        std::uint32_t firstUid = 0;
        bool first = true;
        for (auto& p : chain)
        {
            auto* node = graph.addNode (std::move (p)).get();
            if (first)
                graph.addConnection ({ { chord->nodeID, juce::AudioProcessorGraph::midiChannelIndex },
                                       { node->nodeID, juce::AudioProcessorGraph::midiChannelIndex } });
            else
                for (int ch = 0; ch < 2; ++ch)
                    graph.addConnection ({ { previous, ch }, { node->nodeID, ch } });
            if (first)
                firstUid = node->nodeID.uid;
            previous = node->nodeID;
            first = false;
        }
        for (int ch = 0; ch < 2; ++ch)
            graph.addConnection ({ { previous, ch }, { out->nodeID, ch } });

        graph.prepareToPlay (sampleRate, maxBlock);

        // An empty route engages sub-blocking.
        ModulationSnapshot snapshot;
        snapshot.count = 1;
        model.getModulationRouter().publish (std::move (snapshot));
        model.getModulationRouter().deliverBlock();

        juce::AudioBuffer<float> buffer (2, maxBlock);
        float* channels[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
        juce::MidiBuffer midi;

        for (const auto c : configs)
        {
            auto run = [&] (int setting)
            {
                buffer.clear();
                LoomAudioEngine::renderGraphPasses (graph, transport, model.getModulationRouter(),
                                                    channels, 2, c.device, setting, midi);
            };
            auto timeIt = [&] (int setting)
            {
                const auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i < callbacksPerRep; ++i)
                    run (setting);
                const auto t1 = std::chrono::steady_clock::now();
                return std::chrono::duration<double, std::micro> (t1 - t0).count() / callbacksPerRep;
            };

            // Phased: the first node is the sub-block one.
            auto& renderer = graph.getRenderer();
            const auto phased = [&] (bool on)
            {
                renderer.setSubBlockFamilies (on ? std::unordered_set<std::uint32_t> { firstUid }
                                                 : std::unordered_set<std::uint32_t> {});
            };

            for (int i = 0; i < warmupCallbacks; ++i) { run (0); run (c.sub); }

            std::vector<double> whole, split, phasedSplit;
            for (int r = 0; r < numReps; ++r)
            {
                whole.push_back (timeIt (0));
                split.push_back (timeIt (c.sub));
                phased (true);
                phasedSplit.push_back (timeIt (c.sub));
                phased (false);
            }
            row (name, c, { median (whole), median (split) });
            row (name + " phased", c, { median (whole), median (phasedSplit) });
        }
        report << "  " << name << ": " << members << " (phased: only the first is a sub-block node)\n";
        flush();

        graph.releaseResources();
    }
};

static SubBlockBenchTests subBlockBenchTests;

} // namespace loom
