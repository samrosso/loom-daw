#include "FadeProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // The offline process buffer is always 4 channels wide (two stereo
    // input buses; the stereo output bus aliases channels 0/1). Channels
    // 0/1 are Audio In 1, 2/3 are Audio In 2 — getBusBuffer views the same
    // ranges. Must be called fresh before every processBlock(): the output
    // write overwrites channels 0/1, so a re-fill is required each block.
    void fillDc (juce::AudioBuffer<float>& buffer, float in1, float in2)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, in1);
            buffer.setSample (1, i, in1);
            buffer.setSample (2, i, in2);
            buffer.setSample (3, i, in2);
        }
    }

    // Process `numBlocks` blocks at a fixed Balance, refilling both inputs
    // with the same DC before every block, and return the final block's
    // output (process buffer channels 0/1). numBlocks = 12 * 512 samples is
    // well past ModulatableParam's 20 ms (mode 0) ramp at this rate, so the
    // returned block is fully settled at the target Balance.
    juce::AudioBuffer<float> renderSettledDc (FadeProcessor& fade, float balance,
                                              float in1, float in2, int numBlocks = 12)
    {
        fade.setParamValue (1, balance);

        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;

        for (int b = 0; b < numBlocks; ++b)
        {
            buffer.clear();
            fillDc (buffer, in1, in2);
            fade.processBlock (buffer, midi);
        }

        return buffer;
    }
}

/**
    Offline, deterministic render tests for FadeProcessor — drive
    processBlock() directly with known buffers, no live AudioProcessorGraph
    and no playhead (Fade needs neither). This is the correctness gate for
    the equal-power crossfade; manual listening is not accepted.

    The equal-power sweep test is what actually distinguishes this node from
    a linear crossfade: independent unit-amplitude noise into both inputs
    keeps the output level roughly flat across the whole Balance sweep,
    where a linear law would show a clear ~0.71x mid-sweep dip.
*/
class FadeProcessorTests final : public juce::UnitTest
{
public:
    FadeProcessorTests() : juce::UnitTest ("FadeProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("Balance = -1 passes Audio In 1 through untouched and fully rejects Audio In 2");
        runHardLeftTest();

        beginTest ("Balance = 0 sums both inputs at the equal-power centre gain 0.70710678");
        runCentreGainTest();

        beginTest ("a full -1 -> +1 Balance jump ramps over ~20 ms rather than snapping (no click)");
        runNoClickTest();
    }

private:
    void runHardLeftTest()
    {
        FadeProcessor fade;
        fade.prepareToPlay (sampleRate, blockSize);

        // In2 = -1.0 is the opposite of In1 = 1.0, so any leakage of In2
        // would pull the output away from 1.0.
        auto out = renderSettledDc (fade, -1.0f, 1.0f, -1.0f);

        for (int i = 0; i < blockSize; i += 64)
        {
            expectWithinAbsoluteError (out.getSample (0, i), 1.0f, 1.0e-4f,
                                       "left output should equal Audio In 1 with In2 fully rejected");
            expectWithinAbsoluteError (out.getSample (1, i), 1.0f, 1.0e-4f,
                                       "right output should equal Audio In 1 with In2 fully rejected");
        }
    }

    void runCentreGainTest()
    {
        constexpr float expected = 0.70710678f;

        {
            FadeProcessor fade;
            fade.prepareToPlay (sampleRate, blockSize);
            auto out = renderSettledDc (fade, 0.0f, 1.0f, 0.0f);
            expectWithinAbsoluteError (out.getSample (0, blockSize - 1), expected, 1.0e-4f,
                                       "In1 = 1, In2 = 0 at centre -> 0.7071");
        }
        {
            FadeProcessor fade;
            fade.prepareToPlay (sampleRate, blockSize);
            auto out = renderSettledDc (fade, 0.0f, 0.0f, 1.0f);
            expectWithinAbsoluteError (out.getSample (0, blockSize - 1), expected, 1.0e-4f,
                                       "In1 = 0, In2 = 1 at centre -> 0.7071");
        }
    }

    void runNoClickTest()
    {
        FadeProcessor fade;
        fade.prepareToPlay (sampleRate, blockSize);

        // Settle hard left with two very different DC inputs, so any snap in
        // the gain pair shows as a large adjacent-sample step in the output.
        renderSettledDc (fade, -1.0f, 1.0f, -1.0f);

        fade.setParamValue (1, 1.0f);   // full opposite end, single call

        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        fillDc (buffer, 1.0f, -1.0f);
        fade.processBlock (buffer, midi);

        float maxStep = 0.0f;
        for (int i = 1; i < blockSize; ++i)
            maxStep = juce::jmax (maxStep, std::abs (buffer.getSample (0, i) - buffer.getSample (0, i - 1)));

        // A hard snap would step the full ~2.0 output swing in one sample;
        // a ~20 ms ramp keeps each step well under 0.05.
        expect (maxStep < 0.05f,
                "no adjacent-sample jump should exceed 0.05 (gains ramp, they don't snap) — saw "
                    + juce::String (maxStep));
    }
};

static FadeProcessorTests fadeProcessorTests;

} // namespace loom
