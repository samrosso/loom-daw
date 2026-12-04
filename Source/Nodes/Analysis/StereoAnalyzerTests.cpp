#include "StereoAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace loom
{

/**
    Standalone tests, no GraphModel/graph involved — this class has no
    juce::AudioProcessor dependency, only an AudioBuffer in / atomics out.
    Same split TruePeakDetectorTests.cpp/SpectrumAnalyzerTests.cpp already
    establish for their own analysis units.
*/
class StereoAnalyzerTests final : public juce::UnitTest
{
public:
    StereoAnalyzerTests() : juce::UnitTest ("StereoAnalyzer", "Loom") {}

    void runTest() override
    {
        beginTest ("Identical L and R read correlation +1, and width 0 (mono)");
        runIdenticalChannelsTest();

        beginTest ("Independent noise on L and R reads correlation near 0");
        runIndependentNoiseTest();

        beginTest ("A NaN/Inf block does not leave correlation or width stuck at NaN");
        runNonFiniteRecoveryTest();
    }

    void runNonFiniteRecoveryTest()
    {
        StereoAnalyzer analyzer;
        analyzer.prepare (48000.0);

        feedNoiseOrTone (analyzer, 1, 512, [] (juce::AudioBuffer<float>& buffer)
        {
            buffer.clear();
            buffer.setSample (0, 5, std::numeric_limits<float>::quiet_NaN());
            buffer.setSample (1, 9, std::numeric_limits<float>::infinity());
        });

        feedNoiseOrTone (analyzer, 200, 512, [] (juce::AudioBuffer<float>& buffer)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float s = 0.5f * (float) std::sin (0.05 * n);
                buffer.setSample (0, n, s);
                buffer.setSample (1, n, s);
            }
        });

        expect (std::isfinite (analyzer.getCorrelation()) && std::isfinite (analyzer.getWidth()),
                "readings recover to finite values");
        expect (analyzer.getCorrelation() > 0.9f, "identical channels read correlation near +1 again");
    }

private:
    static void feedNoiseOrTone (StereoAnalyzer& analyzer, int numBlocks, int blockSize,
                                 const std::function<void (juce::AudioBuffer<float>&)>& fill)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        for (int b = 0; b < numBlocks; ++b)
        {
            fill (buffer);
            analyzer.process (buffer, false);
        }
    }

    void runIdenticalChannelsTest()
    {
        StereoAnalyzer analyzer;
        constexpr double sampleRate = 48000.0;
        analyzer.prepare (sampleRate);

        double phase = 0.0;
        const double delta = 2.0 * juce::MathConstants<double>::pi * 200.0 / sampleRate;
        feedNoiseOrTone (analyzer, 200, 512, [&] (juce::AudioBuffer<float>& buffer)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float s = 0.5f * (float) std::sin (phase);
                buffer.setSample (0, n, s);
                buffer.setSample (1, n, s);
                phase += delta;
            }
        });

        expectWithinAbsoluteError (analyzer.getCorrelation(), 1.0f, 0.01f,
                                   "identical L/R content should read correlation +1 (mono-identical)");
        expectWithinAbsoluteError (analyzer.getWidth(), 0.0f, 0.0001f,
                                   "side energy is exactly 0 for identical L/R, so width should read exactly 0");
    }

    void runIndependentNoiseTest()
    {
        StereoAnalyzer analyzer;
        constexpr double sampleRate = 48000.0;
        analyzer.prepare (sampleRate);

        juce::Random randomL (1234), randomR (5678);
        feedNoiseOrTone (analyzer, 400, 512, [&] (juce::AudioBuffer<float>& buffer)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                buffer.setSample (0, n, randomL.nextFloat() * 2.0f - 1.0f);
                buffer.setSample (1, n, randomR.nextFloat() * 2.0f - 1.0f);
            }
        });

        expect (std::abs (analyzer.getCorrelation()) < 0.25f,
                "two independently-seeded noise channels should read correlation near 0");
    }
};

static StereoAnalyzerTests stereoAnalyzerTests;

} // namespace loom
