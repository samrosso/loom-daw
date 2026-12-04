#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Log-spaced-band spectrum analyzer, extracted from `FilterProcessor`'s
    former private nested `BandAnalyzer` (see `FilterProcessor.h`'s own
    spectrum DESIGN NOTE) for the Meter node views design's Phase 3
    ("Spectrum family") so `MeterProcessor` can reuse the exact same
    analysis `FilterNode.tsx`'s overlay already relies on, instead of a
    second, potentially-diverging implementation. Behaviour is preserved
    exactly for `FilterProcessor`'s own use (order 9 / 512-point, 24
    bands) — its existing tests, unchanged, are what guard this extraction.

    `fftOrder` and `bandCount` are now constructor arguments rather than
    `FilterProcessor`'s old `static constexpr` members, so `MeterProcessor`
    can ask for a different resolution (order 11 / 2048-point,
    `kMeterSpectrumBandCount` = 96 bands — reads well both as spectrum bars
    and as spectrogram rows) with no duplicated code.

    A mono-sum ring buffer accumulates samples; at most one windowed FFT
    fires per `fftSize` accumulated samples, so cost stays bounded at
    roughly `sampleRate / fftSize` transforms per second regardless of host
    block size. Hann window, log-spaced band fold (20 Hz .. min(20 kHz,
    Nyquist)), fall-off ballistics (~0.35s to drop a band 60dB) are all
    applied audio-thread-side so published values are already paintable,
    normalised to [0, 1] (0 = at/below -100 dBFS, 1 = 0 dBFS).

    The FFT engine, window and scratch buffer are deliberately NOT owned
    here — caller-owned and shared, exactly as `FilterProcessor` already
    shares one set across its two measurement points (pre/post-filter). A
    caller with only one measurement point (`MeterProcessor`) just owns one
    of each itself.

    `bands` is a heap array of `std::atomic<float>` sized once at
    construction (message-thread only, never reallocated) rather than a
    `std::vector<std::atomic<float>>` — `std::atomic<float>` is neither
    copyable nor movable, which a `std::vector` needs to support
    reallocation even though this class never triggers one; a raw sized
    array sidesteps the question entirely. Written only by the audio thread
    (`feedBlock`), read only by the message thread (`copyBands`) — same
    single-writer/single-reader contract every other level readout in this
    codebase already uses.
*/
class SpectrumAnalyzer
{
public:
    SpectrumAnalyzer (int fftOrder, int bandCount);

    // Message-thread only, like every other node's prepareToPlay.
    void prepare (double sampleRate);

    // Audio-thread only, no allocation. Same shared fft/window/scratch
    // contract `FilterProcessor::BandAnalyzer` already established — see
    // this class's own comment for why they stay caller-owned.
    void feedBlock (const juce::AudioBuffer<float>& buffer,
                     juce::dsp::FFT& fft,
                     juce::dsp::WindowingFunction<float>& window,
                     std::vector<float>& scratch) noexcept;

    // Message-thread only. Fills `dest` with exactly getBandCount() values.
    void copyBands (float* dest) const noexcept;

    // Any thread. How long a band takes to fall 60 dB once its signal goes
    // (0.35 s unless set). Takes effect at the next transform.
    void setReleaseSeconds (double seconds) noexcept;

    [[nodiscard]] int getBandCount() const noexcept { return bandCount; }

private:
    const int fftSize;
    const int bandCount;

    std::vector<float> ring;   // fftSize - circular mono history
    int ringWrite = 0;         // audio-thread only - next slot (== oldest sample)
    int samplesSinceFft = 0;   // audio-thread only - hop accumulator
    std::vector<int> bandEdgeBins;   // audio-thread only - set in prepare, bandCount+1 entries
    std::atomic<float> decayPerHop { 0.0f };   // per hop, from releaseSeconds
    std::atomic<double> releaseSeconds { 0.35 };
    double hopsPerSecond = 0.0;                // set in prepare
    std::unique_ptr<std::atomic<float>[]> bands;   // bandCount entries, sized once at construction

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpectrumAnalyzer)
};

} // namespace loom
