#include "SongExporter.h"

#include "LoomAudioEngine.h"
#include "OfflineRender.h"

#include <cmath>

namespace loom
{

namespace
{
    // Share of the progress bar the render pass gets. The encode pass only
    // reads one float file and writes another, a small fraction of the time.
    constexpr float renderWeight = 0.95f;

    constexpr int encodeChunkSamples = 16384;
    constexpr int exportChannels = 2;   // the Output node's stereo pair
}

SongExporter::SongExporter (juce::AudioProcessorGraph& g, TransportState& t, ModulationRouter& r)
    : juce::Thread ("Loom song export"), graph (g), transport (t), router (r)
{
}

SongExporter::~SongExporter()
{
    alive->store (false, std::memory_order_relaxed);
    cancel();
    stopThread (10000);

    // Quit mid-export: the posted completion will never run, so put the
    // graph back here. The device is being closed by the caller anyway.
    if (running.exchange (false, std::memory_order_relaxed))
        release();
}

juce::String SongExporter::validate (const SongExportSettings& s)
{
    if (s.file == juce::File{})
        return "No file chosen";

    if (s.format == SongExportSettings::Format::wav)
    {
        if (s.bitDepth != 16 && s.bitDepth != 24 && s.bitDepth != 32)
            return "WAV bit depth must be 16, 24 or 32";
    }
    else if (s.bitDepth != 16 && s.bitDepth != 24)
    {
        return "FLAC bit depth must be 16 or 24";
    }

    if (! (s.sampleRate >= 8000.0 && s.sampleRate <= 192000.0))
        return "Unsupported sample rate";

    if (! (s.startBeats >= 0.0 && s.endBeats > s.startBeats))
        return "The range is empty";

    if (! (s.tailSeconds >= 0.0 && s.tailSeconds <= 60.0))
        return "The tail must be 0 to 60 seconds";

    if (! (s.normalizeDb >= -24.0 && s.normalizeDb <= 0.0))
        return "The normalize target must be -24 to 0 dB";

    return {};
}

bool SongExporter::start (const SongExportSettings& s, int modulationBlockSamples, int numOutputChannels,
                          std::function<void (const SongExportResult&)> onFinished, juce::String& error)
{
    if (running.load (std::memory_order_relaxed))
    {
        error = "An export is already running";
        return false;
    }

    error = validate (s);
    if (error.isNotEmpty())
        return false;

    // The previous run posts its completion just before its thread exits.
    if (isThreadRunning())
        waitForThreadToExit (2000);

    settings = s;
    modulationBlock = modulationBlockSamples;
    numOutputs = juce::jmax (exportChannels, numOutputChannels);

    if (! prepare (error))
        return false;

    finished = std::move (onFinished);
    running.store (true, std::memory_order_relaxed);
    startThread (juce::Thread::Priority::high);
    return true;
}

SongExportResult SongExporter::runBlocking (const SongExportSettings& s, int modulationBlockSamples, int numOutputChannels)
{
    SongExportResult result;
    result.file = s.file;

    if (running.load (std::memory_order_relaxed))
    {
        result.error = "An export is already running";
        return result;
    }

    result.error = validate (s);
    if (result.error.isNotEmpty())
        return result;

    settings = s;
    modulationBlock = modulationBlockSamples;
    numOutputs = juce::jmax (exportChannels, numOutputChannels);

    if (! prepare (result.error))
        return result;

    running.store (true, std::memory_order_relaxed);
    result = renderAndEncode();
    release();
    running.store (false, std::memory_order_relaxed);
    return result;
}

bool SongExporter::prepare (juce::String& error)
{
    juce::ignoreUnused (error);

    cancelRequested.store (false, std::memory_order_relaxed);
    encoding.store (false, std::memory_order_relaxed);
    progress.store (0.0f, std::memory_order_relaxed);

    // Prepared here, on the message thread, so the render sequence is built
    // synchronously before the worker starts.
    previousSampleRate = offline::begin (graph, transport, numOutputs, settings.sampleRate, renderBlockSize);

    transport.setSongRegion (true, settings.endBeats, false, 0.0, 0.0);
    transport.requestSeekBeats (settings.startBeats);
    transport.playNow();
    return true;
}

void SongExporter::release()
{
    offline::end (graph, transport, previousSampleRate);
}

void SongExporter::run()
{
    const auto result = renderAndEncode();

    auto aliveFlag = alive;
    juce::MessageManager::callAsync ([this, aliveFlag, result]
    {
        if (! aliveFlag->load (std::memory_order_relaxed))
            return;

        release();
        running.store (false, std::memory_order_relaxed);

        auto callback = std::move (finished);
        finished = nullptr;
        if (callback)
            callback (result);
    });
}

SongExportResult SongExporter::renderAndEncode()
{
    SongExportResult result;
    result.file = settings.file;

    const double sampleRate = settings.sampleRate;
    const int64_t latency = juce::jmax (0, graph.getLatencySamples());
    const int64_t rangeSamples = transport.beatsToSamples (settings.endBeats) - transport.beatsToSamples (settings.startBeats);
    const int64_t tailSamples = (int64_t) std::llround (settings.tailSeconds * sampleRate);
    const int64_t wanted = juce::jmax<int64_t> (1, rangeSamples + tailSamples);
    const int64_t total = latency + wanted;

    // --- Pass 1: render to a float temp file, tracking the peak ----------
    juce::TemporaryFile renderFile (".wav");
    float peak = 0.0f;
    juce::WavAudioFormat wav;

    {
        std::unique_ptr<juce::OutputStream> stream (renderFile.getFile().createOutputStream());
        if (stream == nullptr)
        {
            result.error = "Cannot create a temporary render file";
            return result;
        }

        using Opts = juce::AudioFormatWriterOptions;
        const auto options = Opts{}.withSampleRate (sampleRate).withNumChannels (exportChannels)
                                    .withBitsPerSample (32).withSampleFormat (Opts::SampleFormat::floatingPoint);
        auto writer = wav.createWriterFor (stream, options);
        if (writer == nullptr)
        {
            result.error = "Cannot write the temporary render file";
            return result;
        }

        juce::AudioBuffer<float> block (numOutputs, renderBlockSize);
        juce::MidiBuffer midi;
        juce::ScopedNoDenormals noDenormals;

        for (int64_t done = 0; done < total;)
        {
            if (cancelRequested.load (std::memory_order_relaxed) || threadShouldExit())
            {
                result.cancelled = true;
                return result;
            }

            const int n = (int) juce::jmin<int64_t> (renderBlockSize, total - done);
            block.clear();
            LoomAudioEngine::renderGraphPasses (graph, transport, router, block.getArrayOfWritePointers(),
                                                numOutputs, n, modulationBlock, midi);

            // The first `latency` samples are the plugins' own delay, not music.
            const int skip = (int) juce::jlimit<int64_t> (0, n, latency - done);
            if (n > skip)
            {
                const float* channels[exportChannels] = { block.getReadPointer (0, skip), block.getReadPointer (1, skip) };
                for (int ch = 0; ch < exportChannels; ++ch)
                    peak = juce::jmax (peak, block.getMagnitude (ch, skip, n - skip));

                if (! writer->writeFromFloatArrays (channels, exportChannels, n - skip))
                {
                    result.error = "Writing the temporary render file failed";
                    return result;
                }
            }

            done += n;
            progress.store (renderWeight * (float) ((double) done / (double) total), std::memory_order_relaxed);
        }
    }

    result.peakDb = juce::Decibels::gainToDecibels ((double) peak, -100.0);

    // --- Pass 2: encode the requested format --------------------------------
    encoding.store (true, std::memory_order_relaxed);

    std::unique_ptr<juce::AudioFormatReader> reader (
        wav.createReaderFor (new juce::FileInputStream (renderFile.getFile()), true));
    if (reader == nullptr)
    {
        result.error = "Cannot read the temporary render file";
        return result;
    }

    const float gain = (settings.normalize && peak > 1.0e-6f)
                           ? (float) (juce::Decibels::decibelsToGain (settings.normalizeDb) / (double) peak)
                           : 1.0f;

    std::unique_ptr<juce::AudioFormat> format;
    if (settings.format == SongExportSettings::Format::flac)
        format = std::make_unique<juce::FlacAudioFormat>();
    else
        format = std::make_unique<juce::WavAudioFormat>();

    // Written beside the target and swapped in at the end, so a failed or
    // cancelled export never leaves a half file where the old one was.
    juce::TemporaryFile output (settings.file);

    {
        std::unique_ptr<juce::OutputStream> stream (output.getFile().createOutputStream());
        if (stream == nullptr)
        {
            result.error = "Cannot write to " + settings.file.getFullPathName();
            return result;
        }

        using Opts = juce::AudioFormatWriterOptions;
        auto options = Opts{}.withSampleRate (sampleRate).withNumChannels (exportChannels).withBitsPerSample (settings.bitDepth);
        if (settings.bitDepth == 32)
            options = options.withSampleFormat (Opts::SampleFormat::floatingPoint);

        auto writer = format->createWriterFor (stream, options);
        if (writer == nullptr)
        {
            result.error = "The " + format->getFormatName() + " encoder rejected these settings";
            return result;
        }

        const bool dither = settings.dither && settings.bitDepth == 16;
        const float lsb = 1.0f / 32768.0f;
        juce::Random random (0x10045);
        juce::AudioBuffer<float> chunk (exportChannels, encodeChunkSamples);
        const int64_t length = reader->lengthInSamples;

        for (int64_t pos = 0; pos < length;)
        {
            if (cancelRequested.load (std::memory_order_relaxed) || threadShouldExit())
            {
                result.cancelled = true;
                return result;
            }

            const int n = (int) juce::jmin<int64_t> (encodeChunkSamples, length - pos);
            if (! reader->read (&chunk, 0, n, pos, true, true))
            {
                result.error = "Reading the temporary render file failed";
                return result;
            }

            if (gain != 1.0f)
                chunk.applyGain (0, n, gain);

            // TPDF: the difference of two uniform values spans +-1 LSB.
            if (dither)
                for (int ch = 0; ch < exportChannels; ++ch)
                {
                    auto* data = chunk.getWritePointer (ch);
                    for (int i = 0; i < n; ++i)
                        data[i] += (random.nextFloat() - random.nextFloat()) * lsb;
                }

            if (! writer->writeFromAudioSampleBuffer (chunk, 0, n))
            {
                result.error = "Writing " + settings.file.getFileName() + " failed";
                return result;
            }

            pos += n;
            progress.store (renderWeight + (1.0f - renderWeight) * (float) ((double) pos / (double) length),
                            std::memory_order_relaxed);
        }
    }

    reader.reset();

    if (! output.overwriteTargetFileWithTemporary())
    {
        result.error = "Cannot replace " + settings.file.getFullPathName();
        return result;
    }

    result.ok = true;
    result.seconds = (double) wanted / sampleRate;
    progress.store (1.0f, std::memory_order_relaxed);
    return result;
}

} // namespace loom
