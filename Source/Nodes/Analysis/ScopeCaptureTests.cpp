#include "ScopeCapture.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace loom
{

/**
    Standalone tests, no GraphModel/graph involved — this class has no
    juce::AudioProcessor dependency, only an AudioBuffer in / atomics out.
    Same split TruePeakDetectorTests.cpp/SpectrumAnalyzerTests.cpp already
    establish for their own analysis units.
*/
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
        scope.setWindowMs (30.0f);   // 1440 samples - several periods of the 100Hz tone below

        double phase = 0.0;

        // Enough for several trigger+capture cycles to complete.
        feedTone (scope, sampleRate, 0.6f, 100.0, 0.15, phase);

        std::vector<float> minA (kMeterScopeFrameCount), maxA (kMeterScopeFrameCount);
        scope.copyFrame (minA.data(), maxA.data());

        // More than one full window's worth (1440 samples ~= 30ms) of
        // further feed, guaranteeing at least one more complete trigger+
        // capture cycle happened between the two snapshots.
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
        scope.setWindowMs (144.0f);   // 1440 samples over 128 buckets - 11.25 samples/bucket

        // Free-run fires after 500ms (5000 samples at 10kHz) of no usable
        // zero-cross - true silence never crosses the hysteresis threshold,
        // so this deterministically starts a capture at a known sample.
        juce::AudioBuffer<float> silence (2, 500);
        silence.clear();
        for (int i = 0; i < 10; ++i)
            scope.process (silence);   // 10 * 500 = 5000 samples exactly

        // The capture is now in flight, with captured index 0 already
        // filled (the free-run's own trigger sample, silence = 0). Feed the
        // remaining 1439 samples of this window, all silent except captured
        // index 700 (well inside a single bucket - 1440/128 = 11.25 samples
        // wide, so a single spike is always strictly narrower than one
        // bucket) - a bare min/max-free decimation (plain stride pick) would
        // very likely skip this sample entirely.
        juce::AudioBuffer<float> rest (2, 1439);
        rest.clear();
        constexpr int spikeIndexWithinRest = 699;   // captured window index 699 + 1 (already-consumed index 0) = 700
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
