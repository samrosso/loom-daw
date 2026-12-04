#include "SpectrumAnalyzer.h"

#include <algorithm>
#include <cmath>

namespace loom
{

/**
    Standalone tests, no GraphModel/graph involved — this class has no
    juce::AudioProcessor dependency, only an AudioBuffer in / atomics out.
    FilterProcessor's own extraction of this exact analysis is guarded
    separately by NodeProcessorTests.cpp's existing spectrum tests, run
    unchanged against the extracted class through FilterProcessor's public
    copyInputSpectrumBands/copyOutputSpectrumBands — this file only proves
    the class itself, driven directly at MeterProcessor's own resolution
    (order 11 / 96 bands), which FilterProcessor never exercises.
*/
class SpectrumAnalyzerTests final : public juce::UnitTest
{
public:
    SpectrumAnalyzerTests() : juce::UnitTest ("SpectrumAnalyzer", "Loom") {}

    void runTest() override
    {
        beginTest ("A 1kHz sine lands its energy in the expected band, and a band well away from it reads far lower");
        run1kHzSineLandsInExpectedBandTest();

        beginTest ("Silence after a loud signal decays the bands, they do not stay pinned");
        runDecayTest();
    }

private:
    static int expectedBandFor (double freqHz, double sampleRate, int bandCount)
    {
        const double lo = 20.0;
        const double hi = juce::jmin (20000.0, sampleRate * 0.5);
        const double ratio = hi / lo;
        const int b = (int) std::floor ((double) bandCount * std::log (freqHz / lo) / std::log (ratio));
        return juce::jlimit (0, bandCount - 1, b);
    }

    void run1kHzSineLandsInExpectedBandTest()
    {
        constexpr double sampleRate = 48000.0;
        constexpr int fftOrder = 11;    // matches MeterProcessor's own resolution
        constexpr int bandCount = 96;   // matches kMeterSpectrumBandCount
        constexpr int fftSize = 1 << fftOrder;
        constexpr int blockSize = 512;

        SpectrumAnalyzer analyzer (fftOrder, bandCount);
        analyzer.prepare (sampleRate);

        juce::dsp::FFT fft (fftOrder);
        juce::dsp::WindowingFunction<float> window ((size_t) fftSize, juce::dsp::WindowingFunction<float>::hann);
        std::vector<float> scratch ((size_t) fftSize * 2, 0.0f);

        constexpr double freqHz = 1000.0;
        juce::AudioBuffer<float> buffer (1, blockSize);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * freqHz / sampleRate;

        // Enough blocks for several full fftSize hops to have accumulated
        // and transformed, so the fall-off ballistics have settled near the
        // sine's true steady-state level.
        for (int i = 0; i < (fftSize / blockSize) * 4; ++i)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                buffer.setSample (0, n, 0.8f * (float) std::sin (phase));
                phase += delta;
            }
            analyzer.feedBlock (buffer, fft, window, scratch);
        }

        std::vector<float> bands ((size_t) bandCount, 0.0f);
        analyzer.copyBands (bands.data());

        const auto expectedBand = (size_t) expectedBandFor (freqHz, sampleRate, bandCount);
        expect (bands[expectedBand] > 0.6f,
                "the band containing 1kHz should read a strong, clearly-nonzero level for a sustained tone");

        const auto farBand = (expectedBand + 20 < (size_t) bandCount) ? expectedBand + 20 : expectedBand - 20;
        expect (bands[farBand] < bands[expectedBand] - 0.3f,
                "a band well away from 1kHz should read clearly lower than the band that actually contains it");
    }

    void runDecayTest()
    {
        constexpr double sampleRate = 48000.0;
        constexpr int fftOrder = 9;
        constexpr int bandCount = 24;
        constexpr int fftSize = 1 << fftOrder;
        constexpr int blockSize = 512;

        SpectrumAnalyzer analyzer (fftOrder, bandCount);
        analyzer.prepare (sampleRate);

        juce::dsp::FFT fft (fftOrder);
        juce::dsp::WindowingFunction<float> window ((size_t) fftSize, juce::dsp::WindowingFunction<float>::hann);
        std::vector<float> scratch ((size_t) fftSize * 2, 0.0f);

        juce::AudioBuffer<float> loud (1, blockSize);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 1000.0 / sampleRate;
        for (int i = 0; i < 20; ++i)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                loud.setSample (0, n, 0.8f * (float) std::sin (phase));
                phase += delta;
            }
            analyzer.feedBlock (loud, fft, window, scratch);
        }

        std::vector<float> chargedBands ((size_t) bandCount, 0.0f);
        analyzer.copyBands (chargedBands.data());
        const float chargedMax = *std::max_element (chargedBands.begin(), chargedBands.end());
        expect (chargedMax > 0.5f, "sanity: a sustained tone should have charged at least one band well up");

        juce::AudioBuffer<float> silence (1, blockSize);
        silence.clear();
        for (int i = 0; i < 200; ++i)
            analyzer.feedBlock (silence, fft, window, scratch);

        std::vector<float> decayedBands ((size_t) bandCount, 0.0f);
        analyzer.copyBands (decayedBands.data());
        const float decayedMax = *std::max_element (decayedBands.begin(), decayedBands.end());
        expect (decayedMax < chargedMax * 0.1f,
                "200 silent hops should have decayed every band well below its charged level");
    }
};

static SpectrumAnalyzerTests spectrumAnalyzerTests;

} // namespace loom
