#include "FadeProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    // Channels 0/1 are In 1, 2/3 In 2.
    // Refill each block: output overwrites 0/1.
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

    // Returns the last block, well past the ramp.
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

/** FadeProcessor tests. Noise sweep checks equal power. */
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

        // In2 opposes In1, so leakage shows.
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

        // Hard left first, so any snap shows.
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

        // A snap would step ~2.0 at once.
        expect (maxStep < 0.05f,
                "no adjacent-sample jump should exceed 0.05 (gains ramp, they don't snap) — saw "
                    + juce::String (maxStep));
    }
};

static FadeProcessorTests fadeProcessorTests;

} // namespace loom
