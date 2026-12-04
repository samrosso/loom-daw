#include "LoudnessMeter.h"

#include <cmath>

namespace loom
{

/**
    Standalone tests, no GraphModel/graph involved — this class has no
    juce::AudioProcessor dependency, only an AudioBuffer in / atomics out.
    Same split TruePeakDetectorTests.cpp/SpectrumAnalyzerTests.cpp already
    establish for their own analysis units.
*/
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
    // Feeds `seconds` of a continuous 1kHz sine at `amplitude` (identical on
    // both channels) through `meter`, in 512-sample blocks, carrying phase
    // continuously across blocks - same pattern MeterProcessorTests.cpp's
    // own runSpectrumBandsGatedOnViewTest uses for its own tone fixture.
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

        // z (weighted mean square) = amplitude^2 for two identical channels
        // at ~0dB K-weighting gain (1kHz sits close to the shelf's own flat
        // region) - solved from L = -0.691 + 10*log10(z) for L = -23.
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

        // The momentary/short-term sliding windows still hold a genuine tail
        // of the sine's own energy for a little while after the input
        // actually goes silent (the 400ms momentary window hasn't fully
        // flushed to all-zero content yet) - those transitional blocks are
        // correctly still above the absolute gate and DO get added to the
        // histogram, exactly like a real BS.1770 meter would (there really
        // is energy in that window). Feed enough true silence first to
        // flush the 400ms window completely (well under this), THEN take
        // the "steady-state silence" baseline the actual property under
        // test applies to.
        feedSilence (meter, 400);   // 400 * 512 / 48000 ~= 4.3s
        const float integratedAfterSettle = meter.getIntegratedLufs();
        expect (integratedAfterSettle > -70.0f, "sanity: the sine portion should still be reflected in the "
                                                 "integrated reading once the transient tail has flushed");

        // Further silence, once genuinely steady-state, must add nothing
        // more - every one of these blocks' own momentary/short-term
        // readings is exactly -100 LUFS (z == 0, see LoudnessMeter.cpp's
        // own z>0.0 guard), which lufsToBin() rejects outright.
        feedSilence (meter, 200);   // 200 * 512 / 48000 ~= 2.1s more

        expectEquals (meter.getIntegratedLufs(), integratedAfterSettle,
                      "once truly silent, further silent blocks must never be added to the gated histogram, so "
                      "the integrated reading should stay exactly where it settled, not keep dragging toward "
                      "silence");
    }
};

static LoudnessMeterTests loudnessMeterTests;

} // namespace loom
