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
    double lengthBeats = 0.0;   // must be > 0.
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
    int numControlChannels = 0;   // Control Out ports recorded.
    int numMidiEvents = 0;        // MIDI Out events recorded.
};

/**
    Offline render of one freeze target into a loop.
    Caller detaches the device first, like SongExporter.
    Output is 32-bit float WAV at render rate.
    DESIGN NOTE: renders the loop twice, keeping pass two.
    So pass one's tail folds into the start.
    DESIGN NOTE: free-running sources click at the wrap.
    So pass three crossfades into the loop start.
    DESIGN NOTE: capture drops the target's plugin latency.
    DESIGN NOTE: MIDI and Control use sidecar files.
*/
class FreezeRenderer final : private juce::Thread
{
public:
    explicit FreezeRenderer (GraphModel& model);
    ~FreezeRenderer() override;

    /** Message thread. Device callback must be detached.
        `onFinished` runs on the message thread.
        False without callback on failure; see `error`. */
    bool start (const FreezeRenderSettings& settings, int modulationBlockSamples, int numOutputChannels,
                std::function<void (const FreezeRenderResult&)> onFinished, juce::String& error);

    /** Message thread. Synchronous version, for tests. */
    FreezeRenderResult runBlocking (const FreezeRenderSettings& settings, int modulationBlockSamples, int numOutputChannels);

    void cancel() noexcept { cancelRequested.store (true, std::memory_order_relaxed); }

    /** Message thread. Cancel, wait and release. Skips onFinished. */
    void abandon();
    [[nodiscard]] bool isRunning() const noexcept { return running.load (std::memory_order_relaxed); }
    [[nodiscard]] float getProgress() const noexcept { return progress.load (std::memory_order_relaxed); }

    static constexpr int renderBlockSize = 512;

    // Bounds the capture buffer.
    static constexpr double maxLoopSeconds = 600.0;

    // Seam crossfade, capped at a quarter loop.
    static constexpr double seamSeconds = 0.02;

    // Sidecar extensions can't collide with freeze .wav files.
    static juce::File midiFileFor (const juce::File& audioFile) { return audioFile.withFileExtension ("mid"); }
    static juce::File controlFileFor (const juce::File& audioFile) { return audioFile.withFileExtension ("freezectl"); }

    // Message thread. Empty when absent.
    // Events sorted, beats in [0, lengthBeats).
    static std::vector<FrozenMidiEvent> readMidiSidecar (const juce::File& audioFile, double lengthBeats);
    static juce::AudioBuffer<float> readControlSidecar (const juce::File& audioFile);

    static constexpr int midiTicksPerQuarter = 15360;

private:
    void run() override;

    bool prepare (juce::String& error);   // message thread.
    FreezeRenderResult render();          // worker or blocking thread.
    void release();                       // message thread.

    GraphModel& model;

    FreezeRenderSettings settings;
    int modulationBlock = 0;
    int numOutputs = 2;
    double previousSampleRate = 44100.0;
    bool prepared = false;

    // Keeps `capture` alive if the graph clears mid-render.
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
