#pragma once

#include "../Graph/TripleBuffer.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    RT-safe, single-voice, one-shot audio preview player backing the Sampler
    node's picker popover (SamplerNode.tsx). Clicking a sample in the
    catalogue plays it without loading it into any node or touching
    GraphModel/ProjectState. Mixed additively into LoomAudioEngine's output
    after AudioProcessorGraph::processBlock(); see that class's comment for
    why that slot.

    Reuses SamplerProcessor's TripleBuffer sample hand-off:
    message-thread writer via loadAndPlay(), audio-thread reader via
    renderNextBlock() claiming the latest slot once per block, per
    docs/agents/conventions.md's "triple buffering for a value with a
    multi-field invariant" rule. Much simpler though: one voice, no MIDI,
    no polyphony, no ADSR, no looping, no pitch control. Play this buffer
    at native pitch, once, then go idle.

    The Files tab's preview strip (FileBrowser.tsx) also starts playback part
    way in (seek()) and draws a playhead from isPlaying() and
    getPositionSeconds(), both safe from the message thread and refreshed
    once per rendered block.

    `playToken` is how the audio thread learns a new preview should start:
    loadAndPlay() bumps it (release) after publishing the new slot, and
    renderNextBlock() diffs it against the last value it saw (acquire) to
    move to the requested start and begin. `stopRequested` is a plain
    atomic flag, per TransportState's "atomics for simple shared state"
    precedent, consumed once per observation via exchange(). Both `gain`
    (the start/stop declick ramp) and `position` are touched only from the
    audio thread, gain's setTargetValue() calls included, so there is no
    cross-thread use of juce::SmoothedValue here, unlike the
    message-thread-sets/audio-thread-reads pattern a knob-driven param uses.
*/
class SamplePreviewPlayer
{
public:
    void prepareToPlay (double sampleRate);

    // Message-thread only. Takes ownership of `buffer` (moved into the next
    // triple-buffer slot) and requests playback from `startSeconds`.
    void loadAndPlay (juce::AudioBuffer<float> buffer, double sourceSampleRate, double startSeconds = 0.0);

    // Message-thread only. Plays the loaded sample from `seconds`, whether it
    // is still playing or already finished, with no new decode. Ramps in like
    // any start. Renders nothing if no sample was ever loaded.
    void seek (double seconds);

    // Message-thread only. A no-op if nothing is currently playing.
    void stop();

    // Any thread. True from a loadAndPlay()/seek() until the sample ends or
    // stop()'s fade has finished, so a start still waiting for its first
    // block already reads as playing.
    [[nodiscard]] bool isPlaying() const noexcept;

    // Any thread. Position in the source file, as of the last rendered block.
    [[nodiscard]] double getPositionSeconds() const noexcept;

    // Audio thread only — mixes this preview's output additively into
    // `output` (does not clear it first; caller has already rendered into
    // it). No-op while idle.
    void renderNextBlock (juce::AudioBuffer<float>& output);

private:
    struct SampleSlot
    {
        juce::AudioBuffer<float> buffer;   // 0 samples = "nothing loaded"
        double sourceSampleRate = 44100.0;
    };

    TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads

    void renderVoice (juce::AudioBuffer<float>& output, const SampleSlot& slot);

    std::atomic<int> playToken { 0 };
    std::atomic<double> requestedStartSeconds { 0.0 };   // read when a new token is seen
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

    static constexpr float previewLevel = 0.8f;   // matches SamplerProcessor's default Gain param
    static constexpr double declickRampSeconds = 0.008;
};

} // namespace loom
