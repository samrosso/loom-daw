#include "StereoTakeWriter.h"

#include <utility>

namespace loom
{

StereoTakeWriter::~StereoTakeWriter()
{
    // The processor is already out of the graph.
    readyWriter.store (nullptr, std::memory_order_relaxed);
    retiredWriter.store (nullptr, std::memory_order_relaxed);
    activeWriter = nullptr;

    if (takeInFlight)
        disposeCurrentWriter();
}

bool StereoTakeWriter::prepare (const juce::File& file, double sampleRate, int bitsPerSample,
                                juce::TimeSliceThread& thread)
{
    if (takeInFlight)
    {
        if (retiredWriter.exchange (nullptr, std::memory_order_acq_rel) == nullptr)
            return true;   // still prepared or recording: idempotent

        disposeCurrentWriter();
    }

    if (sampleRate <= 0.0)
    {
        juce::Logger::writeToLog ("StereoTakeWriter::prepare: no sample rate yet, refusing to start a take");
        return false;
    }

    if (! file.getParentDirectory().createDirectory().wasOk())
    {
        juce::Logger::writeToLog ("StereoTakeWriter::prepare: cannot create folder: "
                                  + file.getParentDirectory().getFullPathName());
        return false;
    }

    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    if (stream == nullptr)
    {
        juce::Logger::writeToLog ("StereoTakeWriter::prepare: cannot open output stream: " + file.getFullPathName());
        return false;
    }

    juce::WavAudioFormat wavFormat;
    using Opts = juce::AudioFormatWriterOptions;
    auto options = Opts{}.withSampleRate (sampleRate).withNumChannels (2).withBitsPerSample (bitsPerSample);
    if (bitsPerSample == 32)
        options = options.withSampleFormat (Opts::SampleFormat::floatingPoint);

    auto writer = wavFormat.createWriterFor (stream, options);
    if (writer == nullptr)
    {
        juce::Logger::writeToLog ("StereoTakeWriter::prepare: format rejected writer creation: " + file.getFullPathName());
        return false;
    }

    if (! thread.isThreadRunning())
        thread.startThread();

    preparedWriter = std::make_unique<RtTakeWriter> (writer.release(), thread, 32768);
    currentTakeFile = file;
    takeSampleRate = sampleRate;
    everWroteSamples.store (false, std::memory_order_relaxed);
    takeInFlight = true;
    stopRequested.store (false, std::memory_order_release);
    readyWriter.store (preparedWriter.get(), std::memory_order_release);
    return true;
}

void StereoTakeWriter::retireIfRateDiffers (double sampleRate) noexcept
{
    if (sampleRate == takeSampleRate)
        return;

    auto* stale = readyWriter.exchange (nullptr, std::memory_order_acq_rel);
    if (stale == nullptr)
        stale = std::exchange (activeWriter, nullptr);

    if (stale != nullptr)
    {
        retiredWriter.store (stale, std::memory_order_release);
        recording.store (false, std::memory_order_relaxed);
    }
}

void StereoTakeWriter::finalize()
{
    if (! takeInFlight)
        return;

    // Raise first, so a racing pick-up hands back.
    stopRequested.store (true, std::memory_order_release);

    if (readyWriter.exchange (nullptr, std::memory_order_acq_rel) != nullptr)
    {
        disposeCurrentWriter();
        return;
    }

    // Bounded message-thread wait.
    const auto deadline = juce::Time::getMillisecondCounter() + 250;
    while (juce::Time::getMillisecondCounter() < deadline)
    {
        if (retiredWriter.exchange (nullptr, std::memory_order_acq_rel) != nullptr)
        {
            disposeCurrentWriter();
            return;
        }
        juce::Thread::sleep (1);
    }

    juce::Logger::writeToLog ("StereoTakeWriter::finalize: timed out waiting for the audio thread to release "
                              "its writer (is the audio engine running?) - leaving "
                              + currentTakeFile.getFullPathName() + " as the audio thread last left it");
}

void StereoTakeWriter::process (bool shouldRecord, const juce::Optional<juce::AudioPlayHead::PositionInfo>& position,
                                double sampleRate, const float* left, const float* right, int numSamples) noexcept
{
    const bool record = shouldRecord && ! stopRequested.load (std::memory_order_acquire);

    if (! record)
    {
        barStart.forgetTarget();
        if (activeWriter != nullptr)
        {
            retiredWriter.store (activeWriter, std::memory_order_release);
            activeWriter = nullptr;
            recording.store (false, std::memory_order_relaxed);
        }
        return;
    }

    int offset = 0;
    if (activeWriter == nullptr)
    {
        offset = barStart.startOffset (position, sampleRate, numSamples);
        if (offset >= numSamples)
            return;   // waiting for the bar line

        activeWriter = readyWriter.exchange (nullptr, std::memory_order_acq_rel);
        if (activeWriter == nullptr)
            return;   // nothing prepared yet: silence, not a guess
        barStart.consume();
        recording.store (true, std::memory_order_relaxed);
    }

    if (left == nullptr)
        return;

    const float* channels[2] = { left + offset, (right != nullptr ? right : left) + offset };

    // A full FIFO drops rather than blocks.
    if (activeWriter->write (channels, numSamples - offset))
        everWroteSamples.store (true, std::memory_order_relaxed);
}

void StereoTakeWriter::disposeCurrentWriter()
{
    const bool wroteAnything = everWroteSamples.load (std::memory_order_relaxed);

    if (preparedWriter != nullptr && preparedWriter->getDroppedSamples() > 0)
        juce::Logger::writeToLog ("StereoTakeWriter: the disk fell behind, "
                                  + juce::String (preparedWriter->getDroppedSamples())
                                  + " samples were replaced by silence in " + currentTakeFile.getFullPathName());

    preparedWriter.reset();   // drains, writes owed silence, closes the file

    if (! wroteAnything && currentTakeFile.existsAsFile())
        currentTakeFile.deleteFile();   // same empty-take cleanup RecorderProcessor does

    currentTakeFile = juce::File();
    takeInFlight = false;
    recording.store (false, std::memory_order_relaxed);
}

} // namespace loom
