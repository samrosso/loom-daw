#pragma once

#include "../Graph/GraphModel.h"
#include "../Nodes/FreezeProcessors.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{


/** One freeze render: which target, which loop, where the audio goes. */
struct FreezeRenderSettings
{
    NodeId target = invalidNodeId;
    juce::File file;
    double sampleRate = 48000.0;
    double startBeats = 0.0;
    double lengthBeats = 0.0;   // must be > 0
};

struct FreezeRenderResult
{
    bool ok = false;
    bool cancelled = false;
    juce::String error;
    juce::File file;
    double sampleRate = 0.0;
    int numChannels = 0;
    int lengthSamples = 0;
    int numControlChannels = 0;   // Control Out ports recorded beside the audio
    int numMidiEvents = 0;        // MIDI Out events recorded beside the audio
};

/**
    Offline render of one freeze target's output into a seamless loop file.

    Same shape as SongExporter, which it shares offline::begin/end with: the
    caller detaches the audio device, this renders the live graph faster than
    real time on a worker thread, and the caller reattaches the device.

    DESIGN NOTE, the second of two loop passes: the transport loops the range
    [startBeats, startBeats + lengthBeats) and the render runs it twice. Only
    the second pass is kept, so whatever rang past the loop end in the first
    pass (reverb, delay, held notes) is already sounding at the start of the
    second. That is the tail folded into the loop start, done by the graph
    itself instead of by mixing a separate tail render back in.

    DESIGN NOTE, the seam: pass two's start only matches what follows its
    end when the material repeats exactly. A free-running oscillator or LFO
    does not, and a plain loop of pass two would click at every wrap. So
    the render runs seamSeconds into pass three, which is exactly what
    follows pass two's end, and the loop's first samples crossfade from it
    into pass two's own start. The wrap then lands on the true continuation.

    DESIGN NOTE, latency: a temporary FreezeCaptureProcessor is wired straight
    from the target's output channels. It drops the plugin delay accumulated
    up to that point (GraphModel::getFreezeSourceLatency), so sample 0 of the
    file is the start beat exactly. The player that replaces the target has
    no latency, and delay compensation downstream realigns everything else.

    The file is 32-bit float WAV, as many channels as the target's Audio Out
    ports span, at the render rate.

    DESIGN NOTE, MIDI and Control beside the audio: the same pass two of
    the target's MIDI Out is recorded into midiFileFor (a Standard MIDI
    File in beats, so it follows any later tempo), and its Control Out
    values into controlFileFor (float WAV, one channel per port, seam
    folded like the audio). Neither carries plugin delay in the render
    plan, so both start at the loop pass itself. Sidecars rather than new
    project fields: their paths derive from the audio file, so save, load
    and undo needed no change. A render without MIDI or Control deletes a
    stale sidecar of the same name.
*/
class FreezeRenderer final : private juce::Thread
{
public:
    explicit FreezeRenderer (GraphModel& model);
    ~FreezeRenderer() override;

    /** Message thread. The audio device callback must already be detached.
        `onFinished` runs on the message thread once the graph is released.
        False (and no callback) when already running or setup failed;
        `error` says why. */
    bool start (const FreezeRenderSettings& settings, int modulationBlockSamples, int numOutputChannels,
                std::function<void (const FreezeRenderResult&)> onFinished, juce::String& error);

    /** Message thread. start() on the calling thread, start to finish. For tests. */
    FreezeRenderResult runBlocking (const FreezeRenderSettings& settings, int modulationBlockSamples, int numOutputChannels);

    void cancel() noexcept { cancelRequested.store (true, std::memory_order_relaxed); }

    /** Message thread. Cancels, waits for the worker and releases the graph
        now, without ever calling the onFinished callback. For a caller that
        is going away mid-render. */
    void abandon();
    [[nodiscard]] bool isRunning() const noexcept { return running.load (std::memory_order_relaxed); }
    [[nodiscard]] float getProgress() const noexcept { return progress.load (std::memory_order_relaxed); }

    static constexpr int renderBlockSize = 512;

    // Longest loop one freeze may hold, which bounds the capture buffer.
    static constexpr double maxLoopSeconds = 600.0;

    // The seam crossfade, capped at a quarter of the loop.
    static constexpr double seamSeconds = 0.02;

    // The sidecars of a freeze audio file. Their extensions cannot collide
    // with another freeze's .wav.
    static juce::File midiFileFor (const juce::File& audioFile) { return audioFile.withFileExtension ("mid"); }
    static juce::File controlFileFor (const juce::File& audioFile) { return audioFile.withFileExtension ("freezectl"); }

    // Message thread. The sidecars of `audioFile`, empty when absent.
    // Events come back sorted, beats within [0, lengthBeats).
    static std::vector<FrozenMidiEvent> readMidiSidecar (const juce::File& audioFile, double lengthBeats);
    static juce::AudioBuffer<float> readControlSidecar (const juce::File& audioFile);

    static constexpr int midiTicksPerQuarter = 15360;

private:
    void run() override;

    bool prepare (juce::String& error);   // message thread
    FreezeRenderResult render();          // worker (or blocking) thread
    void release();                       // message thread

    GraphModel& model;

    FreezeRenderSettings settings;
    int modulationBlock = 0;
    int numOutputs = 2;
    double previousSampleRate = 44100.0;
    bool prepared = false;

    // The capture's graph node, held so the processor outlives a graph
    // cleared mid-render. `capture` points into it.
    juce::AudioProcessorGraph::Node::Ptr captureNode;
    FreezeCaptureProcessor* capture = nullptr;

    // Records the target's Control Out cells after every render pass.
    struct ControlRecorder;
    std::unique_ptr<ControlRecorder> controlRecorder;
    int64_t totalSamples = 0;
    int loopLength = 0;
    int seamSamples = 0;

    std::function<void (const FreezeRenderResult&)> finished;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);

    std::atomic<bool> running { false };
    std::atomic<bool> cancelRequested { false };
    std::atomic<float> progress { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FreezeRenderer)
};

} // namespace loom
