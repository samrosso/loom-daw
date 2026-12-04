#include "RecorderProcessor.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // Same derivation as LevelTapProcessor.cpp's own decayCoeffFor/
    // smoothingCoeffFor (a per-block multiplier reaching ~0.1% of the
    // starting value after `seconds`, independent of sample rate/block
    // size) — duplicated rather than shared since those helpers are
    // anonymous-namespace-private to that file, not exported. See this
    // class's own "Peak/RMS meter" comment in the header.
    constexpr float meterReleaseSeconds = 0.3f;
    constexpr float meterRmsSmoothingSeconds = 0.3f;

    // Live waveform bucket rate — see the class's own "live waveform
    // hand-off" DESIGN NOTE. The middle of the requested 10-15Hz coarse
    // range, a plain round number.
    constexpr double waveformTargetBucketsPerSecond = 12.0;

    float decayCoeffFor (double sampleRate, int samplesPerBlock, float releaseSeconds)
    {
        if (sampleRate <= 0.0 || samplesPerBlock <= 0)
            return 0.0f;

        const auto blocksPerRelease = (releaseSeconds * sampleRate) / static_cast<double> (samplesPerBlock);
        return static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, blocksPerRelease)));
    }

    float smoothingCoeffFor (double sampleRate, int samplesPerBlock, float seconds)
    {
        return 1.0f - decayCoeffFor (sampleRate, samplesPerBlock, seconds);
    }

    // "Take N.wav" auto-numbering — see the class's own "take numbering"
    // DESIGN NOTE. Scans fresh every call rather than keeping an in-memory
    // counter, so numbering survives a restart/reload and never collides
    // with a file a previous session already created.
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
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    backgroundThread.startThread();
}

RecorderProcessor::~RecorderProcessor()
{
    // By the time a processor is destroyed it has already been pulled out
    // of the live graph (GraphModel tears down nodes before deleting them),
    // so unlike finalizeActiveTake()'s normal-operation contract there is
    // no concurrent audio-thread access left to wait out — a direct
    // synchronous reclaim is safe here even though it mirrors that
    // method's shape.
    readyWriter.store (nullptr, std::memory_order_relaxed);
    retiredWriter.store (nullptr, std::memory_order_relaxed);
    activeWriter = nullptr;

    if (takeInFlight)
        disposeCurrentWriter();
}

void RecorderProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    inputGain.prepare (sampleRate, samplesPerBlock);   // 20ms - same ramp GainProcessor's own gain param uses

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

    // --- Input Gain -> captureScratch (always exactly stereo) ---
    // Same per-sample-outer/per-channel-inner loop shape GainProcessor uses
    // — inputGain.getNextValue() must advance exactly once per sample, not
    // once per channel.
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

        // A mono input bus still has to feed the writer's fixed 2-channel
        // format (see the header's "writer lifetime hand-off" DESIGN NOTE)
        // — duplicate channel 0 into channel 1 rather than leaving it
        // stale, same "no null channel pointer" contract
        // ThreadedWriter::write()'s own doc comment requires.
        if (channelsToCapture == 1)
            captureScratch.copyFrom (1, 0, captureScratch, 0, 0, numSamples);
    }

    // --- Peak/RMS meter, measured post-gain (what's actually hitting the
    // take file) — LevelTapProcessor's exact ballistics, see this class's
    // own header comment for why this duplicates rather than shares that
    // file's private helpers. The coefficients follow this pass's own
    // length: the engine renders sub-blocks shorter than the prepared block,
    // and coefficients fixed at prepare time made the meter fall faster.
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

    // --- transport-driven record start/stop edge detection — see the
    // header's "writer lifetime hand-off" DESIGN NOTE for the full
    // protocol. Reads TransportState the same way PianoRollProcessor/
    // LfoProcessor do, via the shared AudioPlayHead every live node gets
    // bound to (GraphModel's constructor).
    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();
    const bool shouldRecord = armed.load (std::memory_order_relaxed) && transportPlaying;

    // Pick-up keys off activeWriter, not a record-condition edge: arming
    // while transport already plays flips `armed` (setParamValue) before
    // ProjectController gets to open the file, so an edge-triggered single
    // attempt would find the mailbox empty and the take would never start.
    // Retrying every block that should record but holds no writer starts a
    // late-prepared take on the next block instead. Same rule as
    // StereoTakeWriter::process().
    // Ctrl+click arm: the take may begin partway through this block, at
    // the bar line, or not in this block at all - see BarQuantizedStart.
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

            // Reset the live waveform for the new take — see the class's
            // own "live waveform hand-off" DESIGN NOTE for why the
            // generation bump (not just the count reset) is what
            // RecorderNode.tsx's accumulator relies on to detect this.
            waveformBucketCount.store (0, std::memory_order_release);
            waveformGeneration.fetch_add (1, std::memory_order_release);
            waveformAccumMin = std::numeric_limits<float>::max();
            waveformAccumMax = std::numeric_limits<float>::lowest();
            waveformAccumSamples = 0;
        }
        // else: nothing prepared yet (armAndPrepare() failed, or hasn't
        // run yet) - silent/not-recording for this block, tried again on
        // the next, same "silence, not a hang, on failure" precedent §2.3
        // establishes project-wide.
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

        // write() returns false only if its FIFO is momentarily full - the
        // block is dropped rather than blocking the audio thread, and
        // RtTakeWriter writes the same length of silence once there is
        // room, so the take's length still counts it (see its DESIGN NOTE).
        if (activeWriter->write (channelPtrs, samplesToWrite))
            everWroteSamples.store (true, std::memory_order_relaxed);
        recordedSamples.fetch_add (samplesToWrite, std::memory_order_relaxed);

        // --- Live waveform: decimate into ~12Hz min/max buckets, combined
        // across both captured channels (matches ProjectController::
        // getSampleWaveformWindow's own convention) — see the class's own
        // "live waveform hand-off" DESIGN NOTE for the release/acquire
        // publish protocol below.
        for (int i = writeOffset; i < numSamples; ++i)
        {
            const float s0 = captureScratch.getSample (0, i);
            const float s1 = captureScratch.getSample (1, i);
            waveformAccumMin = juce::jmin (waveformAccumMin, s0, s1);
            waveformAccumMax = juce::jmax (waveformAccumMax, s0, s1);

            if (++waveformAccumSamples >= waveformSamplesPerBucket)
            {
                const int count = waveformBucketCount.load (std::memory_order_relaxed);   // audio-thread-only read, relaxed is fine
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

    // --- Monitor: Audio Out carries the dry (pre-gain) input at unity when
    // on, silence when off - Input Gain never reaches Audio Out, only the
    // captured copy above. See the header's own "Monitor vs. Input Gain"
    // DESIGN NOTE.
    if (! monitorEnabled.load (std::memory_order_relaxed))
        buffer.clear();
}

void RecorderProcessor::setParamValue (uint32_t paramId, float value)
{
    // Deliberately side-effect-free (no file I/O here) even for Arm - see
    // the header's own "Arm vs. the actual record side effect" DESIGN
    // NOTE. This is called generically by the project-load/undo/redo
    // restore loop, which must never itself start writing a take file.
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
    // Deliberately does NOT touch the `armed` atomic - see the header's own
    // "Arm vs. the actual record side effect" DESIGN NOTE. Every caller
    // (ProjectController::play()/setParam()) only ever invokes this once
    // `armed` is already true via the generic setParamValue() path.
    if (takeInFlight)
    {
        // A writer the audio thread already handed back that nobody
        // finalized (a disarm that reached it through undo/redo, which
        // never calls finalizeActiveTake()) would otherwise block every
        // new take until the next transport stop. Close it and start fresh.
        if (retiredWriter.exchange (nullptr, std::memory_order_acq_rel) == nullptr)
            return true;   // already have a fresh take ready/active - idempotent, see header comment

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
    currentTakeBits = bits;   // read back in disposeCurrentWriter() - see its own take-history comment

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

    // ThreadedWriter takes ownership of the raw AudioFormatWriter* - see
    // its own doc comment and the header's "writer lifetime hand-off"
    // DESIGN NOTE.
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
    // Deliberately does NOT touch the `armed` atomic - a plain transport
    // stop must finalize the current take's FILE without disarming the
    // node, so it's ready to start a fresh take the next time playback
    // resumes (see the header's own DESIGN NOTE and
    // ProjectController::stop()'s call site). Disarming, when it happens,
    // goes through the ordinary setParamValue() path.
    if (! takeInFlight)
        return;

    // Never picked up by the audio thread at all (armed then disarmed/
    // stopped before transport ever reached a playing block) - reclaim
    // directly, no audio-thread involvement ever happened for this pointer.
    if (readyWriter.exchange (nullptr, std::memory_order_acq_rel) != nullptr)
    {
        disposeCurrentWriter();
        return;
    }

    // Bounded wall-clock wait for the audio thread to hand back the
    // pointer it's using (see the header's "writer lifetime hand-off"
    // DESIGN NOTE) - message-thread only, never called from processBlock,
    // so blocking briefly here is the same allowed exception §2.3's own
    // "wall-clock-bounded spinning" rule already carves out for a
    // non-audio thread waiting on something outside its control.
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

    preparedWriter.reset();   // drains, writes owed silence, closes the file (RtTakeWriter's destructor)

    if (wroteAnything)
    {
        // See the class's own "take history" DESIGN NOTE. Read AFTER
        // preparedWriter.reset() above so the file is fully flushed/closed
        // (a correct sizeBytes) and BEFORE currentTakeFile is cleared below.
        // recordedSamples is still this take's own value here - a new take
        // can't be armAndPrepare()'d (which would reset it) until this
        // finalizeActiveTake() call has fully returned, since both are
        // message-thread-only and called strictly sequentially by
        // ProjectController.
        TakeRecord record;
        record.file = currentTakeFile;
        record.fileName = currentTakeFile.getFileName();
        record.durationSeconds = currentSampleRate > 0.0
            ? static_cast<double> (recordedSamples.load (std::memory_order_relaxed)) / currentSampleRate : 0.0;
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
