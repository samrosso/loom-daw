#include "SpectrumAnalyzer.h"

#include <algorithm>
#include <cmath>

namespace loom
{

SpectrumAnalyzer::SpectrumAnalyzer (int fftOrderIn, int bandCountIn)
    : fftSize (1 << fftOrderIn), bandCount (bandCountIn),
      bandEdgeBins ((size_t) bandCountIn + 1, 0),
      bands (std::make_unique<std::atomic<float>[]> ((size_t) bandCountIn))
{
}

void SpectrumAnalyzer::prepare (double sampleRate)
{
    ring.assign ((size_t) fftSize, 0.0f);
    ringWrite = 0;
    samplesSinceFft = 0;
    for (int i = 0; i < bandCount; ++i)
        bands[(size_t) i].store (0.0f, std::memory_order_relaxed);

    // Log-spaced band edges (20 Hz .. min(20 kHz, Nyquist)) as FFT bin
    // indices - bin i sits at i * sampleRate / fftSize Hz. Bin 0 (DC) and
    // anything past fftSize/2 are clamped out. These edges line up with
    // FilterNode.tsx's own log Hz axis (xToHz, 20..20000), so band b simply
    // occupies normalised x [b/N, (b+1)/N] on the overlay.
    const double lo = 20.0;
    const double hi = juce::jmin (20000.0, sampleRate * 0.5);
    const double ratio = juce::jmax (1.0001, hi / lo);
    const int maxBin = fftSize / 2;
    for (int e = 0; e <= bandCount; ++e)
    {
        const double f = lo * std::pow (ratio, (double) e / (double) bandCount);
        const int bin = (int) std::lround (f * (double) fftSize / sampleRate);
        bandEdgeBins[(size_t) e] = juce::jlimit (1, maxBin, bin);
    }

    // Fall-off applied once per hop (one hop == fftSize samples). ~0.35 s to
    // drop a band 60 dB - same "wall-clock, not block-count" derivation
    // LevelTapProcessor::decayExponentFor uses.
    hopsPerSecond = sampleRate / (double) fftSize;
    setReleaseSeconds (releaseSeconds.load (std::memory_order_relaxed));
}

void SpectrumAnalyzer::setReleaseSeconds (double seconds) noexcept
{
    releaseSeconds.store (seconds, std::memory_order_relaxed);
    if (hopsPerSecond > 0.0)
        decayPerHop.store ((float) std::pow (0.001, 1.0 / juce::jmax (1.0, hopsPerSecond * seconds)), std::memory_order_relaxed);
}

void SpectrumAnalyzer::feedBlock (const juce::AudioBuffer<float>& buffer,
                                   juce::dsp::FFT& fft,
                                   juce::dsp::WindowingFunction<float>& window,
                                   std::vector<float>& scratch) noexcept
{
    if (ring.empty())
        return;

    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    for (int i = 0; i < numSamples; ++i)
    {
        float mono = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
            mono += buffer.getReadPointer (ch)[i];
        if (numChannels > 1)
            mono /= (float) numChannels;

        ring[(size_t) ringWrite] = mono;
        if (++ringWrite >= fftSize)
            ringWrite = 0;
    }

    samplesSinceFft += numSamples;
    if (samplesSinceFft < fftSize)
        return;
    samplesSinceFft = 0;

    // Chronological copy (ringWrite == oldest sample) into the first half of
    // the shared scratch buffer; zero the upper half the in-place transform
    // uses as workspace.
    for (int i = 0; i < fftSize; ++i)
    {
        int idx = ringWrite + i;
        if (idx >= fftSize)
            idx -= fftSize;
        scratch[(size_t) i] = ring[(size_t) idx];
    }
    std::fill (scratch.begin() + fftSize, scratch.end(), 0.0f);

    // The window is DC-normalised (juce::dsp::WindowingFunction's default),
    // so its coherent gain is 1, and performFrequencyOnlyForwardTransform
    // applies no 1/N scaling - a full-scale bin-centred sine therefore lands
    // near fftSize/2 in its bin, so dividing by that reads ~0 dBFS at unity.
    window.multiplyWithWindowingTable (scratch.data(), (size_t) fftSize);
    fft.performFrequencyOnlyForwardTransform (scratch.data(), true);

    const float norm = 1.0f / (float) (fftSize / 2);

    const float decay = decayPerHop.load (std::memory_order_relaxed);
    for (int band = 0; band < bandCount; ++band)
    {
        const int loBin = bandEdgeBins[(size_t) band];
        const int hiBin = juce::jmax (loBin + 1, bandEdgeBins[(size_t) band + 1]);

        // Max-of-bins (not average) so a narrow peak still registers on a
        // deliberately coarse band display.
        float peak = 0.0f;
        for (int bin = loBin; bin < hiBin; ++bin)
            peak = juce::jmax (peak, scratch[(size_t) bin]);

        const float db = juce::Decibels::gainToDecibels (peak * norm, -100.0f);
        const float target = juce::jlimit (0.0f, 1.0f, (db + 100.0f) / 100.0f);

        const float prev = bands[(size_t) band].load (std::memory_order_relaxed);
        const float next = target >= prev ? target : prev * decay;
        bands[(size_t) band].store (next, std::memory_order_relaxed);
    }
}

void SpectrumAnalyzer::copyBands (float* dest) const noexcept
{
    for (int i = 0; i < bandCount; ++i)
        dest[i] = bands[(size_t) i].load (std::memory_order_relaxed);
}

} // namespace loom
