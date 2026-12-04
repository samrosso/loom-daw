#pragma once

#include "../Graph/ModulationRouter.h"
#include "../Graph/TransportState.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <functional>
#include <memory>

namespace loom
{

/** What one song export renders and how it encodes it. */
struct SongExportSettings
{
    enum class Format { wav, flac };

    juce::File file;
    Format format = Format::wav;
    int bitDepth = 24;              // wav: 16, 24 or 32 (32 = float). flac: 16 or 24.
    double sampleRate = 48000.0;
    double startBeats = 0.0;
    double endBeats = 0.0;          // must be > startBeats
    double tailSeconds = 2.0;       // rendered after the range with the transport stopped
    bool normalize = false;         // peak normalize to normalizeDb
    double normalizeDb = -0.3;
    bool dither = true;             // TPDF, 16-bit only
};

struct SongExportResult
{
    bool ok = false;
    bool cancelled = false;
    juce::String error;
    juce::File file;
    double peakDb = -100.0;         // of the rendered mix, before normalize
    double seconds = 0.0;           // length of the written file
};

/**
    Offline song export: renders the live AudioProcessorGraph faster than
    real time into an audio file.

    DESIGN NOTE, the live graph, not a copy: every node, plugin and sandbox
    worker is already set up in the one graph, and cloning a graph with
    out-of-process plugins is not something this codebase can do. So the
    caller detaches the audio device callback first (MainComponent), this
    class prepares the graph non-realtime at the export rate, a worker
    thread becomes the "audio thread" for the duration, and the caller
    reattaches the device afterwards, which re-prepares the graph at the
    device rate. Rendering goes through LoomAudioEngine::renderGraphPasses,
    the device callback's own loop, so sub-blocks, song end and modulation
    behave exactly like playback.

    DESIGN NOTE, two passes: the render pass writes 32-bit float to a temp
    file and tracks the peak; the encode pass reads it back, applies the
    normalize gain and dither, and writes the requested format. Normalize
    needs the peak before the first output sample, and the temp file keeps
    a long song out of memory.

    The range is played with the transport running and the song end set to
    the range end, loop off. The transport auto-stops there, exactly as at
    a real song end, and the tail renders stopped so notes release and
    effects decay. The graph's total plugin latency is rendered on top and
    dropped from the front of the file, so the file starts on the downbeat.
*/
class SongExporter final : private juce::Thread
{
public:
    SongExporter (juce::AudioProcessorGraph& graph, TransportState& transport, ModulationRouter& router);
    ~SongExporter() override;

    /** Message thread. The audio device callback must already be detached.
        Prepares the graph, then renders on a worker thread. `onFinished`
        runs on the message thread once the graph is released again. False
        (and no callback) when already running or the settings are invalid;
        `error` says why. */
    bool start (const SongExportSettings& settings, int modulationBlockSamples, int numOutputChannels,
                std::function<void (const SongExportResult&)> onFinished, juce::String& error);

    /** Message thread. Same work as start(), on the calling thread, start to
        finish. For tests. */
    SongExportResult runBlocking (const SongExportSettings& settings, int modulationBlockSamples, int numOutputChannels);

    void cancel() noexcept { cancelRequested.store (true, std::memory_order_relaxed); }
    [[nodiscard]] bool isRunning() const noexcept { return running.load (std::memory_order_relaxed); }

    /** 0..1 across both passes. Any thread. */
    [[nodiscard]] float getProgress() const noexcept { return progress.load (std::memory_order_relaxed); }

    /** True while the encode pass runs. Any thread. */
    [[nodiscard]] bool isEncoding() const noexcept { return encoding.load (std::memory_order_relaxed); }

    [[nodiscard]] static juce::String validate (const SongExportSettings& settings);

    static constexpr int renderBlockSize = 512;

private:
    void run() override;

    // Message thread: graph and transport set up for the offline run.
    bool prepare (juce::String& error);
    // Worker (or blocking) thread: both passes.
    SongExportResult renderAndEncode();
    // Message thread: graph released, transport stopped and rate restored.
    void release();

    juce::AudioProcessorGraph& graph;
    TransportState& transport;
    ModulationRouter& router;

    SongExportSettings settings;
    int modulationBlock = 0;
    int numOutputs = 2;
    double previousSampleRate = 44100.0;

    std::function<void (const SongExportResult&)> finished;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);

    std::atomic<bool> running { false };
    std::atomic<bool> encoding { false };
    std::atomic<bool> cancelRequested { false };
    std::atomic<float> progress { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SongExporter)
};

} // namespace loom
