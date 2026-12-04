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
    int bitDepth = 24;              // wav: 16, 24 or 32 float. flac: 16 or 24.
    double sampleRate = 48000.0;
    double startBeats = 0.0;
    double endBeats = 0.0;          // must be > startBeats.
    double tailSeconds = 2.0;       // rendered after the range, transport stopped.
    bool normalize = false;         // peak normalize to normalizeDb.
    double normalizeDb = -0.3;
    bool dither = true;             // TPDF, 16-bit only.
};

struct SongExportResult
{
    bool ok = false;
    bool cancelled = false;
    juce::String error;
    juce::File file;
    double peakDb = -100.0;         // of the mix, before normalize.
    double seconds = 0.0;           // length of the written file.
};

/**
    Offline render of the live graph to an audio file.

    DESIGN NOTE: the live graph, since plugin graphs
    can't be cloned. The caller detaches the device.
    Uses renderGraphPasses, so it sounds like playback.

    DESIGN NOTE: render to float temp, then encode.
    Normalize needs the peak first, without RAM cost.

    The tail renders stopped, so effects decay.
    Plugin latency is trimmed from the front.
*/
class SongExporter final : private juce::Thread
{
public:
    SongExporter (juce::AudioProcessorGraph& graph, TransportState& transport, ModulationRouter& router);
    ~SongExporter() override;

    /** Message thread. Device callback must be detached.
        `onFinished` runs on the message thread.
        False without callback on failure; see `error`. */
    bool start (const SongExportSettings& settings, int modulationBlockSamples, int numOutputChannels,
                std::function<void (const SongExportResult&)> onFinished, juce::String& error);

    /** Message thread. Synchronous version, for tests. */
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
    // Worker or blocking thread: both passes.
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
