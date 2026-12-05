#pragma once

#include "../Graph/TripleBuffer.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    RT-safe one-shot preview player for sample pickers.
    Mixed into output after the graph.

    TripleBuffer hand-off: loadAndPlay() writes, then
    bumps `playToken`. The audio thread diffs it.
    `stopRequested` is consumed via exchange().
    `gain` and `position` are audio-thread only.
*/
class SamplePreviewPlayer
{
public:
    void prepareToPlay (double sampleRate);

    // Message thread. Takes `buffer`; plays from startSeconds.
    void loadAndPlay (juce::AudioBuffer<float> buffer, double sourceSampleRate, double startSeconds = 0.0);

    // Message thread. Replays the loaded sample from `seconds`.
    // Silent if nothing was loaded.
    void seek (double seconds);

    // Message thread. No-op if idle.
    void stop();

    // Any thread. True from start until end or fade-out.
    [[nodiscard]] bool isPlaying() const noexcept;

    // Any thread. Source position at last block.
    [[nodiscard]] double getPositionSeconds() const noexcept;

    // Audio thread. Adds into `output`, never clears.
    void renderNextBlock (juce::AudioBuffer<float>& output);

private:
    struct SampleSlot
    {
        juce::AudioBuffer<float> buffer;   // 0 samples = nothing loaded.
        double sourceSampleRate = 44100.0;
    };

    TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads.

    void renderVoice (juce::AudioBuffer<float>& output, const SampleSlot& slot);

    std::atomic<int> playToken { 0 };
    std::atomic<double> requestedStartSeconds { 0.0 };   // read on a new token.
    std::atomic<bool> stopRequested { false };

    // Audio-thread writer, read from anywhere.
    std::atomic<int> seenToken { 0 };
    std::atomic<bool> voiceActive { false };
    std::atomic<double> positionSeconds { 0.0 };

    // Audio-thread-owned only, from here down.
    bool active = false;
    bool stopping = false;
    double position = 0.0;
    juce::SmoothedValue<float> gain;
    double currentSampleRate = 44100.0;

    static constexpr float previewLevel = 0.8f;   // matches SamplerProcessor's default Gain.
    static constexpr double declickRampSeconds = 0.008;
};

} // namespace loom
