#pragma once

#include "BarQuantizedStart.h"
#include "RtTakeWriter.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <memory>

namespace loom
{

/**
    One stereo WAV take, handed between the message thread and the audio
    thread. Backs the Mixer's per-channel record buttons (MixerProcessor),
    one instance per input pair.

    Same two-atomic mailbox RecorderProcessor's "writer lifetime hand-off"
    DESIGN NOTE describes: prepare() opens the file and a
    RtTakeWriter on the message thread and
    publishes it through `readyWriter`; the audio thread picks it up the
    first block it should record, writes through it lock-free, and hands it
    back through `retiredWriter` the first block it should stop; finalize()
    (message thread) reclaims and closes it. No disk I/O, lock, or
    allocation ever runs on the audio thread.

    DESIGN NOTE, pick-up is retried every block, not edge-triggered:
    RecorderProcessor only tries to pick up its prepared writer on the
    exact block its record condition turns true. Arming while transport is
    already playing flips that condition (setParamValue) BEFORE
    ProjectController gets to open the file, so the one pick-up attempt
    finds an empty mailbox and the take never starts. process() here keys
    off `activeWriter` instead: any block that should record but holds no
    writer tries the mailbox again, so a late prepare() still starts the
    take on the next block.

    DESIGN NOTE, finalize() stops the take itself: finalize() raises
    `stopRequested`, which process() treats as "should not record," so the
    audio thread hands the writer back within one block even if the
    channel is still armed and transport still playing (an input removed
    mid-take, say). Without it finalize() would sit out its whole timeout.
    The next prepare() clears it.
*/
class StereoTakeWriter
{
public:
    StereoTakeWriter() = default;
    ~StereoTakeWriter();

    // Message-thread only. Creates `file` (and its parent folder), opens a
    // `bitsPerSample` stereo WAV writer on `thread`, and publishes it for
    // the audio thread. A no-op returning true if a take is already
    // prepared or in flight. If the audio thread already handed a writer
    // back that nobody finalized yet (a disarm reached it through undo,
    // say), that old take is closed first so a fresh one can start.
    bool prepare (const juce::File& file, double sampleRate, int bitsPerSample, juce::TimeSliceThread& thread);

    // Message-thread only. Stops and closes the current take, if any,
    // deleting the file if it never received a sample. Waits at most a
    // bounded wall-clock time for the audio thread to hand the writer back.
    void finalize();

    // Message-thread only.
    [[nodiscard]] bool hasTakeInFlight() const noexcept { return takeInFlight; }

    // Message thread. The next take waits for the next bar line instead of
    // starting on the first block it can - see BarQuantizedStart.
    // cancelStartAtNextBar() drops a wait that hasn't started yet (disarm).
    void requestStartAtNextBar() noexcept { barStart.request(); }
    void cancelStartAtNextBar() noexcept { barStart.cancel(); }

    // Any thread.
    [[nodiscard]] bool isWaitingForBar() const noexcept { return barStart.isPending(); }

    // Audio thread only. Writes `numSamples` of `left`/`right` while
    // `shouldRecord` holds and a writer is available; hands the writer back
    // the first block `shouldRecord` is false. `position`/`sampleRate` only
    // matter while a bar wait is pending, to place the start sample.
    void process (bool shouldRecord, const juce::Optional<juce::AudioPlayHead::PositionInfo>& position,
                  double sampleRate, const float* left, const float* right, int numSamples) noexcept;

    // Any thread.
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }

private:
    void disposeCurrentWriter();

    std::unique_ptr<RtTakeWriter> preparedWriter;   // message-thread only
    juce::File currentTakeFile;   // message-thread only
    bool takeInFlight = false;    // message-thread only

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
