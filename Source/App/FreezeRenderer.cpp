#include "FreezeRenderer.h"

#include <cmath>

#include "LoomAudioEngine.h"
#include "OfflineRender.h"
#include "../Nodes/FreezeProcessors.h"

namespace loom
{

struct FreezeRenderer::ControlRecorder final : RenderPassObserver
{
    ControlRecorder (std::vector<SourceValueBlock*> controlCells, int64_t skipSamples, int lengthSamples)
        : cells (std::move (controlCells)),
          captured (juce::jmax (1, (int) cells.size()), juce::jmax (0, lengthSamples)),
          skip (skipSamples)
    {
        captured.clear();
    }

    // A cell holds the pass just rendered; a source that wrote nothing
    // this pass (none yet) leaves 0.
    void passRendered (int numSamples) noexcept override
    {
        const int64_t blockStart = seen;
        seen += numSamples;

        const int64_t from = juce::jmax (blockStart, skip);
        const int64_t to = juce::jmin (blockStart + numSamples, skip + captured.getNumSamples());
        for (int64_t t = from; t < to; ++t)
        {
            const int i = (int) (t - blockStart);
            for (size_t c = 0; c < cells.size(); ++c)
            {
                const auto* cell = cells[c];
                float value = 0.0f;
                if (cell != nullptr && cell->numSamples > 0)
                    value = i < cell->numSamples ? cell->samples[(size_t) i] : cell->last();
                captured.setSample ((int) c, (int) (t - skip), value);
            }
        }
    }

    std::vector<SourceValueBlock*> cells;
    juce::AudioBuffer<float> captured;
    const int64_t skip;
    int64_t seen = 0;
};

namespace
{
    // The loop's first samples fade from the third pass's start (what
    // really follows the loop's last sample) into the second pass's own.
    // Equal-gain raised cosine; the two runs are near copies.
    void foldSeam (juce::AudioBuffer<float>& audio, int loopLength, int seamSamples)
    {
        for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        {
            auto* data = audio.getWritePointer (ch);
            for (int k = 0; k < seamSamples; ++k)
            {
                const float w = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * (float) k / (float) seamSamples);
                data[k] = data[loopLength + k] * (1.0f - w) + data[k] * w;
            }
        }
    }

    // Written beside the target and swapped in at the end, like the export.
    juce::String writeFloatWav (const juce::File& file, const juce::AudioBuffer<float>& audio, int length, double sampleRate)
    {
        juce::TemporaryFile output (file);
        {
            std::unique_ptr<juce::OutputStream> stream (output.getFile().createOutputStream());
            if (stream == nullptr)
                return "Cannot write " + file.getFullPathName();

            juce::WavAudioFormat wav;
            using Opts = juce::AudioFormatWriterOptions;
            const auto options = Opts{}.withSampleRate (sampleRate).withNumChannels (audio.getNumChannels())
                                        .withBitsPerSample (32).withSampleFormat (Opts::SampleFormat::floatingPoint);
            auto writer = wav.createWriterFor (stream, options);
            if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, length))
                return "Writing " + file.getFileName() + " failed";
        }

        if (! output.overwriteTargetFileWithTemporary())
            return "Cannot replace " + file.getFullPathName();
        return {};
    }

    juce::String writeMidiFile (const juce::File& file, const juce::MidiBuffer& events, int loopLength, double lengthBeats)
    {
        juce::MidiMessageSequence sequence;
        const double ticksPerSample = lengthBeats * FreezeRenderer::midiTicksPerQuarter / (double) loopLength;
        for (const auto metadata : events)
        {
            auto message = metadata.getMessage();
            message.setTimeStamp ((double) metadata.samplePosition * ticksPerSample);
            sequence.addEvent (message);
        }

        juce::MidiFile midiFile;
        midiFile.setTicksPerQuarterNote (FreezeRenderer::midiTicksPerQuarter);
        midiFile.addTrack (sequence);

        juce::TemporaryFile output (file);
        {
            std::unique_ptr<juce::OutputStream> stream (output.getFile().createOutputStream());
            if (stream == nullptr || ! midiFile.writeTo (*stream))
                return "Cannot write " + file.getFullPathName();
        }

        if (! output.overwriteTargetFileWithTemporary())
            return "Cannot replace " + file.getFullPathName();
        return {};
    }
}

std::vector<FrozenMidiEvent> FreezeRenderer::readMidiSidecar (const juce::File& audioFile, double lengthBeats)
{
    std::vector<FrozenMidiEvent> events;
    const auto file = midiFileFor (audioFile);
    juce::FileInputStream stream (file);
    juce::MidiFile midiFile;
    if (! file.existsAsFile() || ! stream.openedOk() || ! midiFile.readFrom (stream, false))
        return events;

    const int timeFormat = midiFile.getTimeFormat();
    if (timeFormat <= 0 || lengthBeats <= 0.0)
        return events;

    for (int t = 0; t < midiFile.getNumTracks(); ++t)
        if (const auto* track = midiFile.getTrack (t))
            for (const auto* holder : *track)
            {
                const auto& message = holder->message;
                const double beat = message.getTimeStamp() / (double) timeFormat;
                if (! message.isMetaEvent() && beat >= 0.0 && beat < lengthBeats)
                    events.push_back ({ beat, message });
            }

    std::stable_sort (events.begin(), events.end(),
                      [] (const FrozenMidiEvent& a, const FrozenMidiEvent& b) { return a.beat < b.beat; });
    return events;
}

juce::AudioBuffer<float> FreezeRenderer::readControlSidecar (const juce::File& audioFile)
{
    const auto file = controlFileFor (audioFile);
    if (! file.existsAsFile())
        return {};

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (new juce::FileInputStream (file), true));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0
        || (double) reader->lengthInSamples > maxLoopSeconds * reader->sampleRate + 1.0)
        return {};

    juce::AudioBuffer<float> control ((int) reader->numChannels, (int) reader->lengthInSamples);
    if (! reader->read (&control, 0, control.getNumSamples(), 0, true, true))
        return {};
    return control;
}

FreezeRenderer::FreezeRenderer (GraphModel& m)
    : juce::Thread ("Loom freeze render"), model (m)
{
}

FreezeRenderer::~FreezeRenderer()
{
    alive->store (false, std::memory_order_relaxed);
    cancel();
    stopThread (10000);

    if (running.exchange (false, std::memory_order_relaxed))
        release();
}

void FreezeRenderer::abandon()
{
    finished = nullptr;
    cancel();
    stopThread (10000);

    if (running.exchange (false, std::memory_order_relaxed))
        release();
}

bool FreezeRenderer::start (const FreezeRenderSettings& s, int modulationBlockSamples, int numOutputChannels,
                            std::function<void (const FreezeRenderResult&)> onFinished, juce::String& error)
{
    if (running.load (std::memory_order_relaxed))
    {
        error = "A freeze is already rendering";
        return false;
    }

    if (isThreadRunning())
        waitForThreadToExit (2000);

    settings = s;
    modulationBlock = modulationBlockSamples;
    numOutputs = juce::jmax (2, numOutputChannels);

    if (! prepare (error))
        return false;

    finished = std::move (onFinished);
    running.store (true, std::memory_order_relaxed);
    startThread (juce::Thread::Priority::high);
    return true;
}

FreezeRenderResult FreezeRenderer::runBlocking (const FreezeRenderSettings& s, int modulationBlockSamples, int numOutputChannels)
{
    FreezeRenderResult result;
    result.file = s.file;

    if (running.load (std::memory_order_relaxed))
    {
        result.error = "A freeze is already rendering";
        return result;
    }

    settings = s;
    modulationBlock = modulationBlockSamples;
    numOutputs = juce::jmax (2, numOutputChannels);

    if (! prepare (result.error))
        return result;

    running.store (true, std::memory_order_relaxed);
    result = render();
    release();
    running.store (false, std::memory_order_relaxed);
    return result;
}

bool FreezeRenderer::prepare (juce::String& error)
{
    cancelRequested.store (false, std::memory_order_relaxed);
    progress.store (0.0f, std::memory_order_relaxed);
    capture = nullptr;

    if (settings.file == juce::File{})
    {
        error = "No freeze file";
        return false;
    }

    if (! (settings.lengthBeats > 0.0 && settings.startBeats >= 0.0))
    {
        error = "The freeze range is empty";
        return false;
    }

    if (! (settings.sampleRate >= 8000.0 && settings.sampleRate <= 192000.0))
    {
        error = "Unsupported sample rate";
        return false;
    }

    auto& graph = model.getAudioProcessorGraph();
    auto& transport = model.getTransportState();

    previousSampleRate = offline::begin (graph, transport, numOutputs, settings.sampleRate, renderBlockSize);
    prepared = true;

    // Read after prepare: a plugin may report a rate-dependent latency.
    const auto source = model.getFreezeSource (settings.target);
    const int latency = model.getFreezeSourceLatency (settings.target);
    const int64_t loopSamples = transport.beatsToSamples (settings.startBeats + settings.lengthBeats)
                                - transport.beatsToSamples (settings.startBeats);

    if (! source.has_value())
        error = "This node has no audio output to freeze";
    else if (loopSamples <= 0)
        error = "The freeze range is empty";
    else if ((double) loopSamples / settings.sampleRate > maxLoopSeconds)
        error = "The freeze range is longer than " + juce::String ((int) maxLoopSeconds / 60) + " minutes";

    // The seam crossfade's length: a short run of the third pass, the true
    // continuation of the second pass's end. See this class's DESIGN NOTE.
    loopLength = (int) loopSamples;
    seamSamples = juce::jmin ((int) std::lround (seamSeconds * settings.sampleRate), loopLength / 4);

    if (error.isEmpty())
    {
        // MIDI and Control: pass two itself, no latency (see the DESIGN NOTE).
        auto processor = std::make_unique<FreezeCaptureProcessor> (source->numChannels, (int64_t) latency + loopSamples,
                                                                   loopLength + seamSamples, loopSamples, loopLength);
        auto* raw = processor.get();
        captureNode = model.addFreezeCapture (settings.target, std::move (processor));
        if (captureNode != nullptr)
            capture = raw;
        else
            error = "Cannot attach the freeze capture";
    }

    if (error.isEmpty())
    {
        auto cells = model.getFreezeControlCells (settings.target);
        if (! cells.empty())
            controlRecorder = std::make_unique<ControlRecorder> (std::move (cells), loopSamples, loopLength + seamSamples);
    }

    if (error.isNotEmpty())
    {
        release();
        return false;
    }

    totalSamples = (int64_t) latency + 2 * loopSamples + seamSamples;

    transport.setSongRegion (false, 0.0, true, settings.startBeats, settings.startBeats + settings.lengthBeats);
    transport.requestSeekBeats (settings.startBeats);
    transport.playNow();
    return true;
}

void FreezeRenderer::release()
{
    capture = nullptr;
    model.removeFreezeCapture();
    captureNode = nullptr;
    controlRecorder.reset();

    if (prepared)
    {
        offline::end (model.getAudioProcessorGraph(), model.getTransportState(), previousSampleRate);
        prepared = false;
    }
}

void FreezeRenderer::run()
{
    const auto result = render();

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

FreezeRenderResult FreezeRenderer::render()
{
    FreezeRenderResult result;
    result.file = settings.file;
    result.sampleRate = settings.sampleRate;

    if (capture == nullptr)
    {
        result.error = "No freeze capture";
        return result;
    }

    auto& graph = model.getAudioProcessorGraph();
    auto& transport = model.getTransportState();
    auto& router = model.getModulationRouter();

    juce::AudioBuffer<float> block (numOutputs, renderBlockSize);
    juce::MidiBuffer midi;
    juce::ScopedNoDenormals noDenormals;

    for (int64_t done = 0; done < totalSamples;)
    {
        if (cancelRequested.load (std::memory_order_relaxed) || threadShouldExit())
        {
            result.cancelled = true;
            return result;
        }

        const int n = (int) juce::jmin<int64_t> (renderBlockSize, totalSamples - done);
        block.clear();
        LoomAudioEngine::renderGraphPasses (graph, transport, router, block.getArrayOfWritePointers(),
                                            numOutputs, n, modulationBlock, midi, nullptr, controlRecorder.get());
        done += n;
        progress.store (0.95f * (float) ((double) done / (double) totalSamples), std::memory_order_relaxed);
    }

    if (! capture->isComplete())
    {
        result.error = "The freeze render ended early";
        return result;
    }

    auto& audio = capture->getCaptured();
    foldSeam (audio, loopLength, seamSamples);

    result.numChannels = audio.getNumChannels();
    result.lengthSamples = loopLength;

    if (! settings.file.getParentDirectory().createDirectory())
    {
        result.error = "Cannot create " + settings.file.getParentDirectory().getFullPathName();
        return result;
    }

    if (result.error = writeFloatWav (settings.file, audio, loopLength, settings.sampleRate); result.error.isNotEmpty())
        return result;

    // The sidecars. A render without one removes a stale file of the name.
    const auto controlFile = controlFileFor (settings.file);
    if (controlRecorder != nullptr)
    {
        foldSeam (controlRecorder->captured, loopLength, seamSamples);
        result.numControlChannels = controlRecorder->captured.getNumChannels();
        if (result.error = writeFloatWav (controlFile, controlRecorder->captured, loopLength, settings.sampleRate);
            result.error.isNotEmpty())
            return result;
    }
    else
    {
        controlFile.deleteFile();
    }

    const auto& midiEvents = capture->getCapturedMidi();
    const auto midiFile = midiFileFor (settings.file);
    result.numMidiEvents = midiEvents.getNumEvents();
    if (result.numMidiEvents > 0)
    {
        if (result.error = writeMidiFile (midiFile, midiEvents, loopLength, settings.lengthBeats); result.error.isNotEmpty())
            return result;
    }
    else
    {
        midiFile.deleteFile();
    }

    result.ok = true;
    progress.store (1.0f, std::memory_order_relaxed);
    return result;
}

} // namespace loom
