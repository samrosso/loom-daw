#include "EnvelopeFollowerProcessor.h"

#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>
#include <limits>
#include <memory>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using Follower = EnvelopeFollowerProcessor;

    // One follower with its own output cell, fed whole blocks from a
    // per-sample generator. The cell is 128 KB, so it lives on the heap.
    struct Harness
    {
        Follower follower;
        std::unique_ptr<SourceValueBlock> cell = std::make_unique<SourceValueBlock>();
        int64_t position = 0;

        Harness()
        {
            follower.setOutputCell (cell.get());
            follower.prepareToPlay (sampleRate, blockSize);
        }

        // Runs `numSamples` of input (both channels from `left`/`right`) and
        // returns the output of the block's last sample.
        float run (int numSamples, const std::function<float (int64_t)>& left,
                   const std::function<float (int64_t)>& right = {})
        {
            juce::AudioBuffer<float> buffer (2, blockSize);
            juce::MidiBuffer midi;
            float last = 0.0f;
            while (numSamples > 0)
            {
                const int n = juce::jmin (numSamples, blockSize);
                buffer.setSize (2, n, false, false, true);
                for (int i = 0; i < n; ++i)
                {
                    const auto t = position + i;
                    const float l = left (t);
                    buffer.setSample (0, i, l);
                    buffer.setSample (1, i, right ? right (t) : l);
                }
                follower.processBlock (buffer, midi);
                last = cell->samples[(size_t) (n - 1)];
                position += n;
                numSamples -= n;
            }
            return last;
        }

        float runConstant (int numSamples, float value)
        {
            return run (numSamples, [value] (int64_t) { return value; });
        }
    };

    float sine (int64_t t, float amplitude, double hz)
    {
        return amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) t / sampleRate);
    }
}

class EnvelopeFollowerProcessorTests final : public juce::UnitTest
{
public:
    EnvelopeFollowerProcessorTests() : juce::UnitTest ("EnvelopeFollowerProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("mapping: Floor maps to 0, 0 dBFS to 1, linear in dB between, Gain shifts it");
        runMappingTest();

        beginTest ("attack: a step rises along 1 - c^n, a 0 ms Attack jumps on the first sample");
        runAttackTest();

        beginTest ("release: the envelope falls along c^n once the input drops");
        runReleaseTest();

        beginTest ("peak vs RMS: a full-scale sine reads 0 dB peak, -3 dB RMS");
        runPeakVsRmsTest();

        beginTest ("display: one frame per 5 ms hop, the hop's input level and output, read once");
        runDisplayTest();

        beginTest ("non-finite input: a NaN or infinity reads as silence and never latches the envelope");
        runNonFiniteInputTest();
    }

private:
    void runMappingTest()
    {
        expectEquals (Follower::mapToOutput (1.0f, 0.0f, -60.0f), 1.0f);
        expectWithinAbsoluteError (Follower::mapToOutput (0.1f, 0.0f, -60.0f), 40.0f / 60.0f, 1.0e-5f, "-20 dB");
        expectWithinAbsoluteError (Follower::mapToOutput (0.001f, 0.0f, -60.0f), 0.0f, 1.0e-5f, "exactly the Floor");
        expectEquals (Follower::mapToOutput (0.0001f, 0.0f, -60.0f), 0.0f, "under the Floor clamps");
        expectEquals (Follower::mapToOutput (2.0f, 0.0f, -60.0f), 1.0f, "over 0 dBFS clamps");
        expectWithinAbsoluteError (Follower::mapToOutput (0.1f, 20.0f, -60.0f), 1.0f, 1.0e-5f, "+20 dB Gain");
        expectWithinAbsoluteError (Follower::mapToOutput (0.1f, 0.0f, -40.0f), 0.5f, 1.0e-5f, "-40 dB Floor");
        expectEquals (Follower::mapToOutput (0.0f, 24.0f, -60.0f), 0.0f, "silence stays 0 under any Gain");
    }

    void runAttackTest()
    {
        Harness h;
        h.follower.setParamValue (Follower::attackParamId, 10.0f);
        h.follower.setParamValue (Follower::releaseParamId, 5000.0f);
        h.runConstant (blockSize, 1.0f);

        const float c = Follower::coefficientFor (10.0f, sampleRate);
        for (const int i : { 0, 47, 479, 511 })
        {
            const float env = 1.0f - std::pow (c, (float) (i + 1));
            expectWithinAbsoluteError (h.cell->samples[(size_t) i], Follower::mapToOutput (env, 0.0f, -60.0f), 1.0e-4f,
                                       "sample " + juce::String (i));
        }
        // 10 ms in: one time constant, 1 - 1/e of full scale.
        expectWithinAbsoluteError (h.cell->samples[479], Follower::mapToOutput (1.0f - std::exp (-1.0f), 0.0f, -60.0f), 1.0e-3f);

        Harness instant;
        instant.follower.setParamValue (Follower::attackParamId, 0.0f);
        instant.runConstant (blockSize, 0.1f);
        expectWithinAbsoluteError (instant.cell->samples[0], 40.0f / 60.0f, 1.0e-5f, "first sample already at -20 dB");
    }

    void runReleaseTest()
    {
        Harness h;
        h.follower.setParamValue (Follower::attackParamId, 0.0f);
        h.follower.setParamValue (Follower::releaseParamId, 100.0f);
        h.runConstant (blockSize, 1.0f);
        expectEquals (h.cell->samples[(size_t) blockSize - 1], 1.0f);

        h.runConstant (blockSize, 0.0f);
        const float c = Follower::coefficientFor (100.0f, sampleRate);
        for (const int i : { 0, 255, 511 })
            expectWithinAbsoluteError (h.cell->samples[(size_t) i],
                                       Follower::mapToOutput (std::pow (c, (float) (i + 1)), 0.0f, -60.0f), 1.0e-4f,
                                       "sample " + juce::String (i));

        // Long after: below the Floor, back to 0.
        expectEquals (h.runConstant ((int) sampleRate * 2, 0.0f), 0.0f);
    }

    void runPeakVsRmsTest()
    {
        auto tone = [] (int64_t t) { return sine (t, 1.0f, 1000.0); };

        Harness peak;
        peak.follower.setParamValue (Follower::attackParamId, 0.0f);
        peak.follower.setParamValue (Follower::releaseParamId, 5000.0f);
        expectWithinAbsoluteError (peak.run ((int) sampleRate, tone), 1.0f, 1.0e-3f, "peak of a full-scale sine is 0 dB");

        Harness rms;
        rms.follower.setParamValue (Follower::rmsParamId, (float) Follower::Mode::Rms);
        rms.follower.setParamValue (Follower::attackParamId, 50.0f);
        rms.follower.setParamValue (Follower::releaseParamId, 50.0f);
        const float expected = Follower::mapToOutput (std::sqrt (0.5f), 0.0f, -60.0f);
        expectWithinAbsoluteError (rms.run ((int) sampleRate, tone), expected, 2.0e-3f, "RMS of a full-scale sine is -3 dB");
    }

    void runNonFiniteInputTest()
    {
        for (const auto mode : { Follower::Mode::Peak, Follower::Mode::Rms })
        {
            const juce::String name = mode == Follower::Mode::Rms ? "RMS" : "Peak";
            for (const float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
            {
                Harness h;
                h.follower.setParamValue (Follower::rmsParamId, (float) mode);
                h.follower.setParamValue (Follower::attackParamId, 0.0f);
                h.follower.setParamValue (Follower::releaseParamId, 1.0f);

                h.runConstant (blockSize, bad);
                bool finite = true;
                for (int i = 0; i < blockSize; ++i)
                    finite = finite && std::isfinite (h.cell->samples[(size_t) i]);
                expect (finite, name + ": the output stays finite while the input is broken");

                // The upstream recovers: the follower reads the real level again.
                expectWithinAbsoluteError (h.runConstant (blockSize, 0.1f), 40.0f / 60.0f, 1.0e-4f,
                                           name + ": -20 dB once the input is finite again");
            }
        }
    }

    void runDisplayTest()
    {
        Harness h;
        h.follower.setParamValue (Follower::attackParamId, 0.0f);
        h.follower.setParamValue (Follower::releaseParamId, 100.0f);
        h.follower.setParamValue (Follower::gainParamId, 6.0f);

        const int hop = (int) std::round (sampleRate * Follower::displayHopSeconds);
        expect (h.follower.readDisplayState().frameCount == 0, "nothing before the first block");

        // Ten hops at -20 dB, then ten silent ones.
        h.runConstant (hop * 10, 0.1f);
        h.runConstant (hop * 10, 0.0f);
        const auto state = h.follower.readDisplayState();
        expectEquals (state.frameCount, 20);
        expectEquals ((int) state.framesTotal, 20);
        expectWithinAbsoluteError (state.framesPerSecond, 200.0f, 1.0e-3f);

        // The hop's largest output is its first sample's, which the cell holds.
        expectWithinAbsoluteError (state.frameInput[0], 0.1f, 1.0e-6f, "input is the detector's pre-Gain level");
        expectWithinAbsoluteError (state.frameOutput[0], Follower::mapToOutput (0.1f, 6.0f, -60.0f), 1.0e-5f, "output after Gain");
        expectEquals (state.frameInput[10], 0.0f, "silent hop");
        const float c = Follower::coefficientFor (100.0f, sampleRate);
        expectWithinAbsoluteError (state.frameOutput[10], Follower::mapToOutput (0.1f * c, 6.0f, -60.0f), 1.0e-4f,
                                   "the release tail's first silent hop starts one sample in");
        expect (state.frameOutput[19] < state.frameOutput[10], "the tail falls");

        expectEquals (h.follower.readDisplayState().frameCount, 0, "a read consumes the hops");

        // A reader that falls behind gets the newest displayFrames hops.
        h.runConstant (hop * (Follower::displayFrames + 7), 0.5f);
        const auto behind = h.follower.readDisplayState();
        expectEquals (behind.frameCount, Follower::displayFrames);
        expectEquals ((int) behind.framesTotal, 20 + Follower::displayFrames + 7);
    }
};

static EnvelopeFollowerProcessorTests envelopeFollowerProcessorTests;

} // namespace loom
