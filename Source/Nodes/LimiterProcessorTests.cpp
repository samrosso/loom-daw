#include "LimiterProcessor.h"

#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    struct Render
    {
        float peak = 0.0f;
        float lastBlockRms = 0.0f;
    };

    // Feeds a sine of `amplitude` through `limiter` for `numBlocks` blocks.
    Render renderSine (LimiterProcessor& limiter, float amplitude, int numBlocks, float freq = 440.0f)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        Render r;
        int64_t n = 0;

        for (int b = 0; b < numBlocks; ++b)
        {
            for (int i = 0; i < blockSize; ++i, ++n)
            {
                const auto s = amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * freq * (double) n / sampleRate);
                buffer.setSample (0, i, s);
                buffer.setSample (1, i, s);
            }

            limiter.processBlock (buffer, midi);
            r.peak = juce::jmax (r.peak, buffer.getMagnitude (0, blockSize));
            r.lastBlockRms = buffer.getRMSLevel (0, 0, blockSize);
        }

        return r;
    }
}

class LimiterProcessorTests final : public juce::UnitTest
{
public:
    LimiterProcessorTests() : juce::UnitTest ("LimiterProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Ceiling holds on a hot sine at every lookahead, including 0");
        runCeilingTest();

        beginTest ("Below the ceiling, audio passes bit-exact, delayed by the lookahead");
        runPassThroughTest();

        beginTest ("A transient's peak is caught before it arrives, not clipped");
        runTransientTest();
    }

private:
    void runCeilingTest()
    {
        for (const float lookaheadMs : { 0.0f, 2.0f, 10.0f })
        {
            LimiterProcessor limiter;
            limiter.setParamValue (LimiterProcessor::lookaheadParamId, lookaheadMs);
            limiter.setParamValue (LimiterProcessor::ceilingParamId, -6.0f);
            limiter.setParamValue (LimiterProcessor::inputGainParamId, 12.0f);
            limiter.prepareToPlay (sampleRate, blockSize);

            const auto r = renderSine (limiter, 0.9f, 40);
            const auto ceiling = juce::Decibels::decibelsToGain (-6.0f);
            expect (r.peak <= ceiling + 1.0e-6f,
                    "peak " + juce::String (r.peak) + " exceeds ceiling at lookahead " + juce::String (lookaheadMs));
            expect (r.lastBlockRms > ceiling * 0.5f, "limited, not silenced");
        }
    }

    void runPassThroughTest()
    {
        LimiterProcessor limiter;
        limiter.setParamValue (LimiterProcessor::lookaheadParamId, 2.0f);
        limiter.prepareToPlay (sampleRate, blockSize);
        const auto lookahead = LimiterProcessor::lookaheadSamplesFor (2.0f, sampleRate);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        buffer.setSample (0, 10, 0.5f);
        buffer.setSample (1, 20, -0.25f);
        limiter.processBlock (buffer, midi);

        expectEquals (buffer.getSample (0, 10 + lookahead), 0.5f);
        expectEquals (buffer.getSample (1, 20 + lookahead), -0.25f);
        expectEquals (buffer.getSample (0, 10), 0.0f);
        expectEquals (limiter.getCurrentGainReductionDb(), 0.0f);
    }

    void runTransientTest()
    {
        // A single full-scale spike after silence: with lookahead the gain
        // ramps down before the spike reaches the output, so the spike's
        // own sample comes out at the ceiling, and the samples before it are
        // already attenuated (the ramp), rather than the spike being clipped
        // flat on its own.
        LimiterProcessor limiter;
        limiter.setParamValue (LimiterProcessor::lookaheadParamId, 2.0f);
        limiter.setParamValue (LimiterProcessor::ceilingParamId, -6.0f);
        limiter.prepareToPlay (sampleRate, blockSize);
        const auto lookahead = LimiterProcessor::lookaheadSamplesFor (2.0f, sampleRate);
        const auto ceiling = juce::Decibels::decibelsToGain (-6.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        for (int i = 0; i < blockSize; ++i)
            buffer.setSample (0, i, 0.1f);
        buffer.setSample (0, 200, 1.0f);
        limiter.processBlock (buffer, midi);

        const auto spike = buffer.getSample (0, 200 + lookahead);
        expect (spike <= ceiling + 1.0e-6f && spike > ceiling * 0.95f, "spike lands at the ceiling: " + juce::String (spike));
        const auto before = buffer.getSample (0, 200 + lookahead - lookahead / 2);
        expect (before < 0.1f && before > 0.05f, "gain already ramping down half a lookahead early: " + juce::String (before));
    }
};

static LimiterProcessorTests limiterProcessorTests;

} // namespace loom
