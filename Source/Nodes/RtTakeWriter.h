#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace loom
{

/**
    A take file writer the audio thread can feed without ever taking a lock.
    Replaces juce::AudioFormatWriter::ThreadedWriter for the Recorder and
    the Mixer's channel takes.

    DESIGN NOTE, why not ThreadedWriter: its write() ends in
    TimeSliceThread::notify(), which signals a juce::WaitableEvent, and that
    locks a std::mutex. So every recording block took a lock on the audio
    thread, one the writer thread also waits on. Here write() is a plain
    AbstractFifo push and nothing more; the background thread finds new data
    by polling every few milliseconds (useTimeSlice's return value), which
    the 32768-sample FIFO (about 0.7 s at 48 kHz) absorbs easily.

    DESIGN NOTE, a full FIFO keeps the timeline: when the disk falls behind
    long enough to fill the FIFO, the block that does not fit is dropped as
    before, but its length is remembered and written as silence once there
    is room again. The take keeps its length and everything after the stall
    stays in time, where the old drop made the file shorter and slid the
    rest early. getDroppedSamples() reports the total for the log.

    Ownership follows ThreadedWriter: the constructor takes the
    AudioFormatWriter, the destructor (message thread, once the audio thread
    has handed the writer back) drains the FIFO, writes any silence still
    owed, and closes the file.
*/
class RtTakeWriter final : private juce::TimeSliceClient
{
public:
    RtTakeWriter (juce::AudioFormatWriter* writerToOwn, juce::TimeSliceThread& threadIn, int fifoSamples)
        : writer (writerToOwn),
          thread (threadIn),
          fifo (fifoSamples),
          buffer ((int) writerToOwn->getNumChannels(), fifoSamples)
    {
        buffer.clear();
        thread.addTimeSliceClient (this);
    }

    ~RtTakeWriter() override
    {
        thread.removeTimeSliceClient (this);

        while (writePendingData() == 0)
        {}

        // Silence still owed from a stall the FIFO never had room to cover.
        if (pendingGap > 0)
        {
            buffer.clear();
            while (pendingGap > 0)
            {
                const int n = (int) juce::jmin<int64_t> (pendingGap, buffer.getNumSamples());
                writer->writeFromAudioSampleBuffer (buffer, 0, n);
                pendingGap -= n;
            }
        }

        writer.reset();   // flushes and closes the file
    }

    // Audio thread only. Never locks, allocates or blocks. Returns false
    // when this block did not fit; it is then written later as silence.
    bool write (const float* const* data, int numSamples) noexcept
    {
        if (numSamples <= 0)
            return true;

        int freeSpace = fifo.getFreeSpace();

        if (pendingGap > 0)
        {
            const int n = (int) juce::jmin<int64_t> (pendingGap, freeSpace);
            if (n > 0)
            {
                int start1, size1, start2, size2;
                fifo.prepareToWrite (n, start1, size1, start2, size2);
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                {
                    if (size1 > 0) buffer.clear (ch, start1, size1);
                    if (size2 > 0) buffer.clear (ch, start2, size2);
                }
                fifo.finishedWrite (size1 + size2);
                pendingGap -= size1 + size2;
                freeSpace -= size1 + size2;
            }
        }

        if (pendingGap > 0 || numSamples > freeSpace)
        {
            pendingGap += numSamples;
            droppedSamples.fetch_add (numSamples, std::memory_order_relaxed);
            return false;
        }

        int start1, size1, start2, size2;
        fifo.prepareToWrite (numSamples, start1, size1, start2, size2);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            if (size1 > 0) buffer.copyFrom (ch, start1, data[ch], size1);
            if (size2 > 0) buffer.copyFrom (ch, start2, data[ch] + size1, size2);
        }
        fifo.finishedWrite (size1 + size2);
        return true;
    }

    // Any thread. Samples dropped by a full FIFO over this take's life.
    [[nodiscard]] int64_t getDroppedSamples() const noexcept { return droppedSamples.load (std::memory_order_relaxed); }

private:
    // Background thread (and the destructor's final drain). Returns 0 when
    // it wrote something, so the thread calls again at once, else the wait
    // in ms before the next poll.
    int useTimeSlice() override { return writePendingData(); }

    int writePendingData()
    {
        const int ready = fifo.getNumReady();
        if (ready <= 0)
            return pollIntervalMs;

        int start1, size1, start2, size2;
        fifo.prepareToRead (juce::jmin (ready, fifo.getTotalSize() / 4), start1, size1, start2, size2);

        if (size1 > 0)
            writer->writeFromAudioSampleBuffer (buffer, start1, size1);
        if (size2 > 0)
            writer->writeFromAudioSampleBuffer (buffer, start2, size2);

        fifo.finishedRead (size1 + size2);
        return 0;
    }

    static constexpr int pollIntervalMs = 5;

    std::unique_ptr<juce::AudioFormatWriter> writer;
    juce::TimeSliceThread& thread;
    juce::AbstractFifo fifo;
    juce::AudioBuffer<float> buffer;

    // Audio-thread owned while the take records; the destructor reads it
    // only after the writer was handed back through an acquire/release
    // pointer exchange (RecorderProcessor / StereoTakeWriter mailboxes).
    int64_t pendingGap = 0;
    std::atomic<int64_t> droppedSamples { 0 };

    JUCE_DECLARE_NON_COPYABLE (RtTakeWriter)
};

} // namespace loom
