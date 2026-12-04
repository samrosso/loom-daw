#include "ScopeCapture.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace loom
{

/** Standalone tests: no graph or AudioProcessor needed. */
class ScopeCaptureTests final : public juce::UnitTest
{
public:
    ScopeCaptureTests() : juce::UnitTest ("ScopeCapture", "Loom") {}

    void runTest() override
    {
        beginTest ("A periodic signal captured twice produces the same phase, proving the trigger works");
        runSamePhaseTwiceTest();

        beginTest ("A transient narrower than one decimation bucket survives in that bucket's min/max pair");
        runNarrowTransientSurvivesTest();
    }

private:
    static void feedTone (ScopeCapture& scope, double sampleRate, float amplitude, double freqHz, double seconds,
                          double& phase)
    {
        constexpr int blockSize = 256;
        juce::AudioBuffer<float> buffer (2, blockSize);
        const double delta = 2.0 * juce::MathConstants<double>::pi * freqHz / sampleRate;
        const int numBlocks = (int) std::ceil (seconds * sampleRate / blockSize);

        for (int b = 0; b < numBlocks; ++b)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                const float s = amplitude * (float) std::sin (phase);
                buffer.setSample (0, n, s);
                buffer.setSample (1, n, s);
                phase += delta;
            }
            scope.process (buffer);
        }
    }

    void runSamePhaseTwiceTest()
    {
        ScopeCapture scope;
        constexpr double sampleRate = 48000.0;
        scope.prepare (sampleRate, 512);
        scope.setWindowMs (30.0f);   // several periods of the 100 Hz tone

        double phase = 0.0;

        // Enough for several trigger+capture cycles to complete.
        feedTone (scope, sampleRate, 0.6f, 100.0, 0.15, phase);

        std::vector<float> minA (kMeterScopeFrameCount), maxA (kMeterScopeFrameCount);
        scope.copyFrame (minA.data(), maxA.data());

        // Over one window, so another capture surely happens.
        feedTone (scope, sampleRate, 0.6f, 100.0, 0.08, phase);

        std::vector<float> minB (kMeterScopeFrameCount), maxB (kMeterScopeFrameCount);
        scope.copyFrame (minB.data(), maxB.data());

        for (int i = 0; i < kMeterScopeFrameCount; ++i)
        {
            expectWithinAbsoluteError (maxB[i], maxA[i], 0.1f,
                                       "a steady periodic signal's rising zero-cross trigger should fire at the "
                                       "same phase every cycle, so two later captures should show the same "
                                       "waveform shape, not a sliding one");
            expectWithinAbsoluteError (minB[i], minA[i], 0.1f, "same for the min half of each bucket's pair");
        }
    }

    void runNarrowTransientSurvivesTest()
    {
        ScopeCapture scope;
        constexpr double sampleRate = 10000.0;
        scope.prepare (sampleRate, 512);
        scope.setWindowMs (144.0f);   // 11.25 samples per bucket

        // Silence free-runs at 500 ms: a known capture start.
        juce::AudioBuffer<float> silence (2, 500);
        silence.clear();
        for (int i = 0; i < 10; ++i)
            scope.process (silence);   // 10 * 500 = 5000 samples exactly

        // Spike at captured index 700, narrower than a bucket.
        // A plain stride pick would likely miss it.
        juce::AudioBuffer<float> rest (2, 1439);
        rest.clear();
        constexpr int spikeIndexWithinRest = 699;   // window index 700
        constexpr float spikeAmplitude = 5.0f;
        rest.setSample (0, spikeIndexWithinRest, spikeAmplitude);
        rest.setSample (1, spikeIndexWithinRest, spikeAmplitude);
        scope.process (rest);

        std::vector<float> minFrame (kMeterScopeFrameCount), maxFrame (kMeterScopeFrameCount);
        scope.copyFrame (minFrame.data(), maxFrame.data());

        // Captured window index 700 falls in bucket floor(700*128/1440) = 62.
        constexpr int spikeBucket = 62;
        expectWithinAbsoluteError (maxFrame[(size_t) spikeBucket], spikeAmplitude, 0.01f,
                                   "the bucket containing the narrow spike should report it as its own max, "
                                   "even though most of that bucket's other samples are silent");
        expectWithinAbsoluteError (minFrame[(size_t) spikeBucket], 0.0f, 0.01f,
                                   "that same bucket's min should stay at the silent floor - only its max "
                                   "should reflect the spike");

        expect (std::abs (maxFrame[0]) < 0.01f, "sanity: an unrelated bucket far from the spike should read silent");
    }
};

static ScopeCaptureTests scopeCaptureTests;

} // namespace loom
