#include "LoudnessMeter.h"

#include <cmath>

namespace loom
{

/** Standalone tests: no graph or AudioProcessor needed. */
class LoudnessMeterTests final : public juce::UnitTest
{
public:
    LoudnessMeterTests() : juce::UnitTest ("LoudnessMeter", "Loom") {}

    void runTest() override
    {
        beginTest ("A -23 LUFS 1kHz sine (both channels identical) reads -23 integrated, within tolerance");
        runMinus23LufsSineTest();

        beginTest ("Silence below the -70 LUFS absolute gate does not drag the integrated reading down");
        runSilenceGateTest();
    }

private:
    // 1 kHz sine on both channels, phase continuous across blocks.
    static void feedSine (LoudnessMeter& meter, double sampleRate, float amplitude, double seconds)
    {
        constexpr int blockSize = 512;
        juce::AudioBuffer<float> tone (2, blockSize);
        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 1000.0 / sampleRate;
        const int numBlocks = (int) std::ceil (seconds * sampleRate / blockSize);

        for (int b = 0; b < numBlocks; ++b)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                const float s = amplitude * (float) std::sin (phase);
                tone.setSample (0, n, s);
                tone.setSample (1, n, s);
                phase += delta;
            }
            meter.process (tone);
        }
    }

    static void feedSilence (LoudnessMeter& meter, int numBlocks, int blockSize = 512)
    {
        juce::AudioBuffer<float> silence (2, blockSize);
        silence.clear();
        for (int b = 0; b < numBlocks; ++b)
            meter.process (silence);
    }

    void runMinus23LufsSineTest()
    {
        LoudnessMeter meter;
        constexpr double sampleRate = 48000.0;
        meter.prepare (sampleRate);

        // L = -0.691 + 10*log10(z), solved for -23. K gain ~0 dB.
        const float targetLufs = -23.0f;
        const double zTarget = std::pow (10.0, (targetLufs + 0.691) / 10.0);
        const float amplitude = (float) std::sqrt (zTarget);

        feedSine (meter, sampleRate, amplitude, 5.0);

        expectWithinAbsoluteError (meter.getIntegratedLufs(), targetLufs, 1.5f,
                                   "a sine constructed for -23 LUFS should read close to -23 integrated - "
                                   "tolerance absorbs K-weighting's own small gain deviation from 0dB at 1kHz "
                                   "plus the 0.1 LU histogram quantization");
    }

    void runSilenceGateTest()
    {
        LoudnessMeter meter;
        constexpr double sampleRate = 48000.0;
        meter.prepare (sampleRate);

        feedSine (meter, sampleRate, 0.1f, 3.0);

        // The 400 ms window keeps a tail after silence.
        // Flush it before taking the silent baseline.
        feedSilence (meter, 400);   // 400 * 512 / 48000 ~= 4.3s
        const float integratedAfterSettle = meter.getIntegratedLufs();
        expect (integratedAfterSettle > -70.0f, "sanity: the sine portion should still be reflected in the "
                                                 "integrated reading once the transient tail has flushed");

        // Steady silence reads -100 LUFS, which lufsToBin() rejects.
        feedSilence (meter, 200);   // 200 * 512 / 48000 ~= 2.1s more

        expectEquals (meter.getIntegratedLufs(), integratedAfterSettle,
                      "once truly silent, further silent blocks must never be added to the gated histogram, so "
                      "the integrated reading should stay exactly where it settled, not keep dragging toward "
                      "silence");
    }
};

static LoudnessMeterTests loudnessMeterTests;

} // namespace loom
