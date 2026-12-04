#include "SongExporter.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Graph/GraphModel.h"

#include <juce_core/juce_core.h>

#include <memory>

namespace loom
{

namespace
{
    // Writes the play head's sample position, scaled, into both channels
    // while the transport plays, and 0 while it is stopped. A file sample
    // therefore says exactly which song sample it came from, and the tail
    // reads as silence. `latency` is only reported, never applied, so the
    // exporter's latency skip shows up as a shifted first value.
    class PositionStub final : public juce::AudioProcessor
    {
    public:
        static constexpr double scale = 1.0e-6;

        explicit PositionStub (int latency = 0, float constant = 0.0f)
            : juce::AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
              reportedLatency (latency), constantValue (constant)
        {
            setLatencySamples (latency);
        }

        const juce::String getName() const override { return "PositionStub"; }
        void prepareToPlay (double, int) override { setLatencySamples (reportedLatency); }
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
        {
            b.clear();
            auto* ph = getPlayHead();
            const auto pos = ph != nullptr ? ph->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
            if (! pos.hasValue() || ! pos->getIsPlaying())
                return;

            const auto start = pos->getTimeInSamples().orFallback (0);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                for (int i = 0; i < b.getNumSamples(); ++i)
                    b.setSample (ch, i, constantValue != 0.0f ? constantValue : (float) ((double) (start + i) * scale));
        }
        using juce::AudioProcessor::processBlock;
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
        int reportedLatency = 0;
        float constantValue = 0.0f;
    };

    struct Rig
    {
        GraphModel model;

        explicit Rig (int latency = 0, float constant = 0.0f)
        {
            model.getTransportState().setTempo (120.0);
            auto& graph = model.getAudioProcessorGraph();
            graph.setPlayConfigDetails (0, 2, 44100.0, 512);

            auto* stubNode = graph.addNode (std::make_unique<PositionStub> (latency, constant)).get();
            auto* outNode = graph.addNode (
                std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
                    juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode)).get();
            for (int ch = 0; ch < 2; ++ch)
                graph.addConnection ({ { stubNode->nodeID, ch }, { outNode->nodeID, ch } });
        }

        SongExportResult run (const SongExportSettings& settings)
        {
            SongExporter exporter (model.getAudioProcessorGraph(), model.getTransportState(), model.getModulationRouter());
            return exporter.runBlocking (settings, 0, 2);
        }
    };

    juce::File tempTarget (const juce::String& extension)
    {
        return juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getNonexistentChildFile ("LoomSongExportTest", extension);
    }

    std::unique_ptr<juce::AudioFormatReader> openReader (const juce::File& file)
    {
        std::unique_ptr<juce::AudioFormat> format;
        if (file.hasFileExtension ("flac"))
            format = std::make_unique<juce::FlacAudioFormat>();
        else
            format = std::make_unique<juce::WavAudioFormat>();
        return std::unique_ptr<juce::AudioFormatReader> (format->createReaderFor (new juce::FileInputStream (file), true));
    }
}

class SongExporterTests final : public juce::UnitTest
{
public:
    SongExporterTests() : juce::UnitTest ("SongExporter", "Loom") {}

    void runTest() override
    {
        beginTest ("range plays with the transport running, the tail renders stopped");
        {
            Rig rig;
            SongExportSettings s;
            s.file = tempTarget (".wav");
            s.bitDepth = 32;
            s.sampleRate = 48000.0;
            s.startBeats = 0.0;
            s.endBeats = 4.0;          // 2 s at 120 BPM = 96000 samples
            s.tailSeconds = 0.5;       // 24000 samples

            const auto result = rig.run (s);
            expect (result.ok, result.error);
            expectWithinAbsoluteError (result.seconds, 2.5, 1.0e-9);

            auto reader = openReader (s.file);
            expect (reader != nullptr);
            if (reader != nullptr)
            {
                expectEquals ((int) reader->lengthInSamples, 120000);
                expectEquals ((int) reader->numChannels, 2);
                expectEquals (reader->sampleRate, 48000.0);

                juce::AudioBuffer<float> buf (2, 120000);
                reader->read (&buf, 0, 120000, 0, true, true);

                expectWithinAbsoluteError (buf.getSample (0, 0), 0.0f, 1.0e-9f);
                expectWithinAbsoluteError (buf.getSample (1, 1000), (float) (1000 * PositionStub::scale), 1.0e-7f);
                expectWithinAbsoluteError (buf.getSample (0, 95999), (float) (95999 * PositionStub::scale), 1.0e-7f);
                expectEquals (buf.getMagnitude (0, 96000, 24000), 0.0f);
            }

            // The transport is left stopped and back at its old rate.
            expect (! rig.model.getTransportState().isPlaying());
            expectEquals (rig.model.getTransportState().getSampleRate(), 44100.0);
            s.file.deleteFile();
        }

        beginTest ("a start offset seeks, and plugin latency is dropped from the front");
        {
            Rig rig (100);
            SongExportSettings s;
            s.file = tempTarget (".wav");
            s.bitDepth = 32;
            s.sampleRate = 48000.0;
            s.startBeats = 4.0;        // sample 96000
            s.endBeats = 8.0;
            s.tailSeconds = 0.0;

            const auto result = rig.run (s);
            expect (result.ok, result.error);

            auto reader = openReader (s.file);
            expect (reader != nullptr);
            if (reader != nullptr)
            {
                expectEquals ((int) reader->lengthInSamples, 96000);
                juce::AudioBuffer<float> buf (2, 4);
                reader->read (&buf, 0, 4, 0, true, true);
                expectWithinAbsoluteError (buf.getSample (0, 0), (float) ((96000 + 100) * PositionStub::scale), 1.0e-7f);
            }
            s.file.deleteFile();
        }

        beginTest ("16-bit FLAC with peak normalize");
        {
            Rig rig (0, 0.25f);
            SongExportSettings s;
            s.file = tempTarget (".flac");
            s.format = SongExportSettings::Format::flac;
            s.bitDepth = 16;
            s.sampleRate = 44100.0;
            s.endBeats = 2.0;
            s.tailSeconds = 0.0;
            s.normalize = true;
            s.normalizeDb = -0.3;

            const auto result = rig.run (s);
            expect (result.ok, result.error);
            expectWithinAbsoluteError (result.peakDb, juce::Decibels::gainToDecibels (0.25), 0.01);

            auto reader = openReader (s.file);
            expect (reader != nullptr);
            if (reader != nullptr)
            {
                expectEquals ((int) reader->bitsPerSample, 16);
                juce::AudioBuffer<float> buf (2, 1000);
                reader->read (&buf, 0, 1000, 1000, true, true);
                const auto target = (float) juce::Decibels::decibelsToGain (-0.3);
                expectWithinAbsoluteError (buf.getMagnitude (0, 0, 1000), target, 1.0e-3f);
            }
            s.file.deleteFile();
        }
    }
};

static SongExporterTests songExporterTests;

} // namespace loom
