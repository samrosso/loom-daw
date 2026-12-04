#include "TruePeakDetector.h"

#include <cmath>

namespace loom
{

/**
    Standalone tests, no GraphModel/graph involved — this class has no
    juce::AudioProcessor dependency, only an AudioBuffer in / atomics out.
*/
class TruePeakDetectorTests final : public juce::UnitTest
{
public:
    TruePeakDetectorTests() : juce::UnitTest ("TruePeakDetector", "Loom") {}

    void runTest() override
    {
        beginTest ("A DC signal reports its own level as the true peak, within FIR passband ripple tolerance");
        runDcSignalTest();

        beginTest ("A signal whose true continuous peak falls between sample points reads a true peak clearly "
                   "above its own raw sample-domain peak");
        runInterSamplePeakExceedsSamplePeakTest();
    }

private:
    void runDcSignalTest()
    {
        TruePeakDetector detector (1);
        constexpr double sampleRate = 48000.0;
        constexpr int blockSize = 512;
        detector.prepare (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (1, blockSize);
        buffer.clear();
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (0, i, 0.5f);

        for (int i = 0; i < 10; ++i)
            detector.process (buffer);

        expectWithinAbsoluteError (detector.getTruePeakLeft(), 0.5f, 0.03f,
                                   "a constant DC signal's oversampled reconstruction should stay at its own level");
        expectWithinAbsoluteError (detector.getTruePeakRight(), 0.5f, 0.03f,
                                   "a mono channel's true peak should mirror into Right, same convention as "
                                   "LevelTapProcessor::rmsRight");
    }

    void runInterSamplePeakExceedsSamplePeakTest()
    {
        TruePeakDetector detector (1);
        constexpr double sampleRate = 48000.0;
        constexpr int blockSize = 512;
        detector.prepare (sampleRate, blockSize);

        // A sine at exactly sampleRate/4 (4 samples per cycle), phase-offset
        // by 45 degrees so every sample lands at a slope, never at the
        // waveform's true peak (which sits between samples). Raw
        // sample-domain magnitude is amplitude*sin(pi/4) ~= 0.707*amplitude;
        // the true continuous peak is the full amplitude, so a correct 4x
        // oversampled reconstruction should read noticeably higher than the
        // raw samples ever do.
        constexpr float amplitude = 0.99f;
        const double freqHz = sampleRate / 4.0;
        const double phase = juce::MathConstants<double>::pi / 4.0;

        juce::AudioBuffer<float> buffer (1, blockSize);
        float rawSamplePeak = 0.0f;
        for (int n = 0; n < blockSize; ++n)
        {
            const double angle = 2.0 * juce::MathConstants<double>::pi * freqHz * (double) n / sampleRate + phase;
            const float sample = amplitude * static_cast<float> (std::sin (angle));
            buffer.setSample (0, n, sample);
            rawSamplePeak = juce::jmax (rawSamplePeak, std::abs (sample));
        }

        for (int i = 0; i < 10; ++i)
            detector.process (buffer);

        expectWithinAbsoluteError (rawSamplePeak, amplitude * 0.7071f, 0.01f,
                                   "sanity: this fixture's own raw sample peak should sit near sin(pi/4) of the "
                                   "amplitude, not the amplitude itself");
        expect (detector.getTruePeakLeft() > rawSamplePeak + 0.15f,
                "the oversampled true peak should read clearly above the raw sample-domain peak for a signal "
                "whose real peak falls between sample points");
        expect (detector.getTruePeakLeft() <= amplitude + 0.05f,
                "the true peak should not overshoot the signal's own real amplitude by more than FIR ripple");
    }
};

static TruePeakDetectorTests truePeakDetectorTests;

} // namespace loom
