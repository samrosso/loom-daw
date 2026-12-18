#pragma once

#include "BarQuantizedStart.h"
#include "RtTakeWriter.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <memory>

namespace loom
{

/**
    One stereo take for a Mixer pair.
    Writers cross threads via two atomics.

    DESIGN NOTE, pick-up retries every block.
    since the file may open late.

    DESIGN NOTE, finalize() stops the take itself.
*/
class StereoTakeWriter
{
public:
    StereoTakeWriter() = default;
    ~StereoTakeWriter();

    // Message thread. No-op if prepared or in flight.
    // Closes an unfinalized returned take first.
    bool prepare (const juce::File& file, double sampleRate, int bitsPerSample, juce::TimeSliceThread& thread);

    // Message thread. Bounded wait. Deletes empty takes.
    void finalize();

    // Message-thread only. False once the writer returned.
    [[nodiscard]] bool hasTakeInFlight() const noexcept
    {
        return takeInFlight && retiredWriter.load (std::memory_order_acquire) == nullptr;
    }

    // Only while process() cannot run.
    void retireIfRateDiffers (double sampleRate) noexcept;

    // Message thread. Next take waits for a bar line.
    void requestStartAtNextBar() noexcept { barStart.request(); }
    void cancelStartAtNextBar() noexcept { barStart.cancel(); }

    // Any thread.
    [[nodiscard]] bool isWaitingForBar() const noexcept { return barStart.isPending(); }

    // Audio thread only. `position` matters while bar-waiting.
    void process (bool shouldRecord, const juce::Optional<juce::AudioPlayHead::PositionInfo>& position,
                  double sampleRate, const float* left, const float* right, int numSamples) noexcept;

    // Any thread.
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }

private:
    void disposeCurrentWriter();

    std::unique_ptr<RtTakeWriter> preparedWriter;   // message-thread only
    juce::File currentTakeFile;   // message-thread only
    bool takeInFlight = false;    // message-thread only
    double takeSampleRate = 0.0;  // the open file's rate.

    std::atomic<RtTakeWriter*> readyWriter { nullptr };
    std::atomic<RtTakeWriter*> retiredWriter { nullptr };
    RtTakeWriter* activeWriter = nullptr;   // audio-thread only

    BarQuantizedStart barStart;
    std::atomic<bool> stopRequested { false };
    std::atomic<bool> recording { false };
    std::atomic<bool> everWroteSamples { false };

    JUCE_DECLARE_NON_COPYABLE (StereoTakeWriter)
};

} // namespace loom
