#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace loom
{

/**
    Lock-free take writer fed from the audio thread.

    DESIGN NOTE: ThreadedWriter::write() locks a mutex
    via notify(). So this one polls instead.
    DESIGN NOTE: dropped blocks become silence,
    keeping the timeline.

    The destructor, on the message thread, drains and closes.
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

        // Silence still owed from a stall.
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

    // Audio thread. False means written later as silence.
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

    // Any thread.
    [[nodiscard]] int64_t getDroppedSamples() const noexcept { return droppedSamples.load (std::memory_order_relaxed); }

private:
    // 0 after writing, else ms before polling.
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

    // Audio-owned while recording; destructor reads after handback.
    int64_t pendingGap = 0;
    std::atomic<int64_t> droppedSamples { 0 };

    JUCE_DECLARE_NON_COPYABLE (RtTakeWriter)
};

} // namespace loom
