#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Log-spaced spectrum analyzer shared by Filter and Meter.

    At most one windowed FFT per `fftSize` samples.
    So cost is bounded for any block size.
    Ballistics run on audio, publishing paintable [0, 1].
    0 is -100 dBFS or below, 1 is 0 dBFS.

    FFT, window and scratch are caller-owned and shared.

    `bands` is a raw array: atomics suit no vector.
    Audio writes it, message thread reads.
*/
class SpectrumAnalyzer
{
public:
    SpectrumAnalyzer (int fftOrder, int bandCount);

    // Message-thread only, like every other node's prepareToPlay.
    void prepare (double sampleRate);

    // Audio thread, no allocation. fft, window, scratch are caller's.
    void feedBlock (const juce::AudioBuffer<float>& buffer,
                     juce::dsp::FFT& fft,
                     juce::dsp::WindowingFunction<float>& window,
                     std::vector<float>& scratch) noexcept;

    // Message-thread only. Fills `dest` with exactly getBandCount() values.
    void copyBands (float* dest) const noexcept;

    // Any thread. 60 dB fall time, from the next transform.
    void setReleaseSeconds (double seconds) noexcept;

    [[nodiscard]] int getBandCount() const noexcept { return bandCount; }

private:
    const int fftSize;
    const int bandCount;

    std::vector<float> ring;   // circular mono history
    int ringWrite = 0;         // audio thread: oldest slot
    int samplesSinceFft = 0;   // audio thread: hop count
    std::vector<int> bandEdgeBins;   // audio thread, from prepare
    std::atomic<float> decayPerHop { 0.0f };   // per hop, from releaseSeconds
    std::atomic<double> releaseSeconds { 0.35 };
    double hopsPerSecond = 0.0;                // set in prepare
    std::unique_ptr<std::atomic<float>[]> bands;   // bandCount entries, sized once at construction

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpectrumAnalyzer)
};

} // namespace loom
