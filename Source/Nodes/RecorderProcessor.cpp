#include "RecorderProcessor.h"

#include "DspCoefficients.h"

#include <cmath>
#include <limits>
#include <utility>

namespace loom
{

namespace
{
    // Same ballistics as LevelTapProcessor.cpp.
    constexpr float meterReleaseSeconds = 0.3f;
    constexpr float meterRmsSmoothingSeconds = 0.3f;

    // Live waveform bucket rate.
    constexpr double waveformTargetBucketsPerSecond = 12.0;

    using dspcoeff::decayCoeffFor;
    using dspcoeff::smoothingCoeffFor;

    // Scans every call, so takes never collide.
    juce::File nextTakeFile (const juce::File& folder)
    {
        int highest = 0;

        for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, "Take *.wav"))
        {
            const auto numberText = file.getFileNameWithoutExtension().fromFirstOccurrenceOf ("Take ", false, false);
            if (numberText.containsOnly ("0123456789"))
                highest = juce::jmax (highest, numberText.getIntValue());
        }

        return folder.getChildFile ("Take " + juce::String (highest + 1) + ".wav");
    }
}

RecorderProcessor::RecorderProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    backgroundThread.startThread();
}

RecorderProcessor::~RecorderProcessor()
{
    // Already out of the graph: reclaim directly.
    readyWriter.store (nullptr, std::memory_order_relaxed);
    retiredWriter.store (nullptr, std::memory_order_relaxed);
    activeWriter = nullptr;

    if (takeInFlight)
        disposeCurrentWriter();
}

void RecorderProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    inputGain.prepare (sampleRate, samplesPerBlock);   // 20ms ramp

    // Audio is stopped here. Other-rate writers must retire.
    if (sampleRate != currentTakeRate)
    {
        auto* stale = readyWriter.exchange (nullptr, std::memory_order_acq_rel);
        if (stale == nullptr)
            stale = std::exchange (activeWriter, nullptr);

        if (stale != nullptr)
        {
            retiredWriter.store (stale, std::memory_order_release);
            recording.store (false, std::memory_order_relaxed);
        }
    }

    captureScratch.setSize (2, juce::jmax (1, samplesPerBlock), false, false, true);
    captureScratch.clear();

    peakDecayCoeff = decayCoeffFor (sampleRate, samplesPerBlock, meterReleaseSeconds);
    rmsSmoothingCoeff = smoothingCoeffFor (sampleRate, samplesPerBlock, meterRmsSmoothingSeconds);
    peakLevel.store (0.0f, std::memory_order_relaxed);
    rmsLevel.store (0.0f, std::memory_order_relaxed);

    waveformSamplesPerBucket = juce::jmax (1, (int) std::lround (sampleRate / waveformTargetBucketsPerSecond));
    waveformAccumMin = std::numeric_limits<float>::max();
    waveformAccumMax = std::numeric_limits<float>::lowest();
    waveformAccumSamples = 0;
}

void RecorderProcessor::releaseResources() {}

void RecorderProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int channelsToCapture = juce::jmin (numChannels, 2);

    inputGain.beginBlock();

    // --- Input Gain into stereo captureScratch ---
    if (channelsToCapture <= 0)
    {
        captureScratch.clear (0, numSamples);
        inputGain.skip (numSamples);
    }
    else
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = inputGain.getNextValue();
            for (int ch = 0; ch < channelsToCapture; ++ch)
                captureScratch.setSample (ch, i, buffer.getSample (ch, i) * g);
        }

        // Writer needs two channels: duplicate mono.
        if (channelsToCapture == 1)
            captureScratch.copyFrom (1, 0, captureScratch, 0, 0, numSamples);
    }

    // Meter post-gain. Coefficients follow pass length,
    // since sub-blocks are shorter than prepared.
    peakDecayCoeff = decayCoeffFor (currentSampleRate, numSamples, meterReleaseSeconds);
    rmsSmoothingCoeff = smoothingCoeffFor (currentSampleRate, numSamples, meterRmsSmoothingSeconds);
    const auto peak = captureScratch.getMagnitude (0, numSamples);
    const auto currentPeak = peakLevel.load (std::memory_order_relaxed);
    peakLevel.store (peak >= currentPeak ? peak : currentPeak * peakDecayCoeff, std::memory_order_relaxed);

    float blockRms = 0.0f;
    for (int ch = 0; ch < captureScratch.getNumChannels(); ++ch)
        blockRms = juce::jmax (blockRms, captureScratch.getRMSLevel (ch, 0, numSamples));
    const auto currentRms = rmsLevel.load (std::memory_order_relaxed);
    rmsLevel.store (currentRms + (blockRms - currentRms) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // --- record start/stop, see the header ---
    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();
    const bool shouldRecord = armed.load (std::memory_order_relaxed) && transportPlaying;

    // Keyed off activeWriter, not an edge: arming
    // while playing precedes the file opening.
    // Bar-quantized takes may start mid-block.
    int writeOffset = 0;

    if (! shouldRecord)
        barStart.forgetTarget();

    if (shouldRecord && activeWriter == nullptr)
    {
        writeOffset = barStart.startOffset (position, currentSampleRate, numSamples);
        auto* w = writeOffset < numSamples ? readyWriter.exchange (nullptr, std::memory_order_acq_rel) : nullptr;
        if (w != nullptr)
        {
            activeWriter = w;
            barStart.consume();
            recordedSamples.store (0, std::memory_order_relaxed);
            recording.store (true, std::memory_order_relaxed);

            // Reset waveform and bump its generation.
            waveformBucketCount.store (0, std::memory_order_release);
            waveformGeneration.fetch_add (1, std::memory_order_release);
            waveformAccumMin = std::numeric_limits<float>::max();
            waveformAccumMax = std::numeric_limits<float>::lowest();
            waveformAccumSamples = 0;
        }
        // else: nothing prepared; retry next block.
    }
    else if (! shouldRecord && activeWriter != nullptr)
    {
        retiredWriter.store (activeWriter, std::memory_order_release);
        activeWriter = nullptr;
        recording.store (false, std::memory_order_relaxed);
    }

    if (activeWriter != nullptr && channelsToCapture > 0)
    {
        const float* channelPtrs[2] = { captureScratch.getReadPointer (0, writeOffset),
                                        captureScratch.getReadPointer (1, writeOffset) };
        const int samplesToWrite = numSamples - writeOffset;

        // A full FIFO drops, padded with silence later.
        if (activeWriter->write (channelPtrs, samplesToWrite))
            everWroteSamples.store (true, std::memory_order_relaxed);
        recordedSamples.fetch_add (samplesToWrite, std::memory_order_relaxed);

        // --- Live waveform: ~12Hz min/max buckets ---
        for (int i = writeOffset; i < numSamples; ++i)
        {
            const float s0 = captureScratch.getSample (0, i);
            const float s1 = captureScratch.getSample (1, i);
            waveformAccumMin = juce::jmin (waveformAccumMin, s0, s1);
            waveformAccumMax = juce::jmax (waveformAccumMax, s0, s1);

            if (++waveformAccumSamples >= waveformSamplesPerBucket)
            {
                const int count = waveformBucketCount.load (std::memory_order_relaxed);   // audio-only read
                if (count < maxWaveformBuckets)
                {
                    waveformBuckets[(size_t) count] = { waveformAccumMin, waveformAccumMax };
                    waveformBucketCount.store (count + 1, std::memory_order_release);
                }
                waveformAccumMin = std::numeric_limits<float>::max();
                waveformAccumMax = std::numeric_limits<float>::lowest();
                waveformAccumSamples = 0;
            }
        }
    }

    // Monitor carries pre-gain input, else silence.
    if (! monitorEnabled.load (std::memory_order_relaxed))
        buffer.clear();
}

void RecorderProcessor::setParamValue (uint32_t paramId, float value)
{
    // Side-effect free: restore calls this too.
    if (paramId == armParamId)
    {
        armed.store (value >= 0.5f, std::memory_order_relaxed);
        if (value < 0.5f)
            barStart.cancel();
    }
    else if (paramId == monitorParamId)
        monitorEnabled.store (value >= 0.5f, std::memory_order_relaxed);
    else if (paramId == inputGainParamId)
        inputGain.setTargetDecibels (value, inputGainRange);
    else if (paramId == bitDepthParamId)
        bitDepthChoice.store (juce::jlimit (0, 2, static_cast<int> (std::lround (value))), std::memory_order_relaxed);
}

void RecorderProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == inputGainParamId)
        inputGain.pushRampDecibels (values, numSamples, inputGainRange);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void RecorderProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == inputGainParamId)
        inputGain.setModulationMode (mode);
}

bool RecorderProcessor::armAndPrepare (const juce::File& folder)
{
    // Never touches `armed`.
    if (takeInFlight)
    {
        // Close an unfinalized writer from undo, else it blocks takes.
        if (retiredWriter.exchange (nullptr, std::memory_order_acq_rel) == nullptr)
            return true;   // already prepared, idempotent

        disposeCurrentWriter();
    }

    if (currentSampleRate <= 0.0)
    {
        juce::Logger::writeToLog ("RecorderProcessor::armAndPrepare: no sample rate yet, refusing to start a take");
        return false;
    }

    if (! folder.createDirectory().wasOk())
    {
        juce::Logger::writeToLog ("RecorderProcessor::armAndPrepare: cannot create folder: " + folder.getFullPathName());
        return false;
    }

    const auto file = nextTakeFile (folder);

    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    if (stream == nullptr)
    {
        juce::Logger::writeToLog ("RecorderProcessor::armAndPrepare: cannot open output stream: " + file.getFullPathName());
        return false;
    }

    const int depthChoice = juce::jlimit (0, 2, bitDepthChoice.load (std::memory_order_relaxed));
    const int bits = depthChoice == 0 ? 16 : (depthChoice == 1 ? 24 : 32);
    currentTakeBits = bits;   // read in disposeCurrentWriter()
    currentTakeRate = currentSampleRate;

    juce::WavAudioFormat wavFormat;
    using Opts = juce::AudioFormatWriterOptions;
    auto options = Opts{}.withSampleRate (currentSampleRate).withNumChannels (2).withBitsPerSample (bits);
    if (bits == 32)
        options = options.withSampleFormat (Opts::SampleFormat::floatingPoint);

    auto writer = wavFormat.createWriterFor (stream, options);
    if (writer == nullptr)
    {
        juce::Logger::writeToLog ("RecorderProcessor::armAndPrepare: format rejected writer creation: " + file.getFullPathName());
        return false;
    }

    // ThreadedWriter takes ownership of the writer.
    preparedWriter = std::make_unique<RtTakeWriter> (writer.release(), backgroundThread, 32768);
    currentTakeFile = file;
    everWroteSamples.store (false, std::memory_order_relaxed);
    recordedSamples.store (0, std::memory_order_relaxed);
    takeInFlight = true;
    readyWriter.store (preparedWriter.get(), std::memory_order_release);
    return true;
}

void RecorderProcessor::finalizeActiveTake()
{
    // Never disarms: Stop keeps the node armed.
    if (! takeInFlight)
        return;

    // Never picked up by audio: reclaim directly.
    if (readyWriter.exchange (nullptr, std::memory_order_acq_rel) != nullptr)
    {
        disposeCurrentWriter();
        return;
    }

    // Bounded wait for audio to return the pointer.
    // Message thread only.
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

    juce::Logger::writeToLog ("RecorderProcessor::finalizeActiveTake: timed out waiting for the audio thread "
                              "to release its writer (is the audio engine running?) - leaving "
                              + currentTakeFile.getFullPathName() + " as the audio thread last left it");
}

void RecorderProcessor::disposeCurrentWriter()
{
    const bool wroteAnything = everWroteSamples.load (std::memory_order_relaxed);

    if (preparedWriter != nullptr && preparedWriter->getDroppedSamples() > 0)
        juce::Logger::writeToLog ("RecorderProcessor: the disk fell behind, "
                                  + juce::String (preparedWriter->getDroppedSamples())
                                  + " samples were replaced by silence in " + currentTakeFile.getFullPathName());

    preparedWriter.reset();   // drains, writes silence, closes

    if (wroteAnything)
    {
        // Read after close, for correct size,
        // before clearing the file.
        TakeRecord record;
        record.file = currentTakeFile;
        record.fileName = currentTakeFile.getFileName();
        record.durationSeconds = currentTakeRate > 0.0
            ? static_cast<double> (recordedSamples.load (std::memory_order_relaxed)) / currentTakeRate : 0.0;
        record.sizeBytes = currentTakeFile.getSize();
        record.recordedAt = juce::Time::getCurrentTime();
        record.bitDepth = currentTakeBits;
        takeHistory.push_back (std::move (record));
    }
    else if (currentTakeFile.existsAsFile())
    {
        currentTakeFile.deleteFile();   // see the header's "empty-file cleanup" DESIGN NOTE
    }

    currentTakeFile = juce::File();
    takeInFlight = false;
    recording.store (false, std::memory_order_relaxed);
}

double RecorderProcessor::getElapsedRecordSeconds() const noexcept
{
    if (currentSampleRate <= 0.0)
        return 0.0;

    return static_cast<double> (recordedSamples.load (std::memory_order_relaxed)) / currentSampleRate;
}

RecorderProcessor::WaveformDelta RecorderProcessor::getWaveformSince (int sinceCount) const
{
    WaveformDelta result;
    result.generation = waveformGeneration.load (std::memory_order_acquire);
    const int count = waveformBucketCount.load (std::memory_order_acquire);
    result.count = count;

    const int from = juce::jlimit (0, count, sinceCount);
    result.minPeaks.reserve ((size_t) (count - from));
    result.maxPeaks.reserve ((size_t) (count - from));
    for (int i = from; i < count; ++i)
    {
        result.minPeaks.push_back (waveformBuckets[(size_t) i].minPeak);
        result.maxPeaks.push_back (waveformBuckets[(size_t) i].maxPeak);
    }
    return result;
}

juce::File RecorderProcessor::getTakeFile (int takeIndex) const
{
    if (takeIndex < 0 || takeIndex >= static_cast<int> (takeHistory.size()))
        return {};
    return takeHistory[(size_t) takeIndex].file;
}

} // namespace loom
