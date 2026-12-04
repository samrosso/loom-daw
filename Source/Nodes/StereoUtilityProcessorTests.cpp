#include "StereoUtilityProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using Utility = StereoUtilityProcessor;

    // Feeds `numSamples` of per-sample L/R input through the processor and
    // returns the last block's output.
    juce::AudioBuffer<float> run (Utility& utility, int numSamples,
                                  const std::function<float (int64_t)>& left,
                                  const std::function<float (int64_t)>& right)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        int64_t position = 0;
        while (numSamples > 0)
        {
            const int n = juce::jmin (numSamples, blockSize);
            buffer.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i)
            {
                buffer.setSample (0, i, left (position + i));
                buffer.setSample (1, i, right (position + i));
            }
            utility.processBlock (buffer, midi);
            position += n;
            numSamples -= n;
        }
        return buffer;
    }

    float sine (int64_t t, float hz) { return 0.5f * std::sin (juce::MathConstants<float>::twoPi * hz * (float) t / (float) sampleRate); }

    // Deterministic white noise in [-0.5, 0.5], uncorrelated with `sine`.
    float noise (int64_t t)
    {
        auto x = (uint32_t) (t * 2654435761u + 12345u);
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return (float) (x & 0xffffu) / 65535.0f - 0.5f;
    }
} // namespace

class StereoUtilityProcessorTests final : public juce::UnitTest
{
public:
    StereoUtilityProcessorTests() : juce::UnitTest ("StereoUtilityProcessor", "Loom") {}

    void runTest() override
    {
        const auto left = [] (int64_t t) { return sine (t, 220.0f); };
        const auto right = [] (int64_t t) { return noise (t); };
        const auto mono = [] (int64_t t) { return sine (t, 220.0f); };

        beginTest ("Defaults pass the input through unchanged");
        {
            Utility u;
            u.prepareToPlay (sampleRate, blockSize);
            const auto out = run (u, blockSize * 3, left, right);
            const int64_t start = blockSize * 2;
            for (int i = 0; i < blockSize; i += 37)
            {
                expectWithinAbsoluteError (out.getSample (0, i), left (start + i), 1.0e-6f);
                expectWithinAbsoluteError (out.getSample (1, i), right (start + i), 1.0e-6f);
            }
        }

        beginTest ("Width 0 collapses to the mid signal, Width 2 doubles the side");
        {
            Utility narrow;
            narrow.prepareToPlay (sampleRate, blockSize);
            narrow.setParamValue (Utility::widthParamId, 0.0f);
            auto out = run (narrow, (int) sampleRate / 2, left, right);
            const int64_t start = (int64_t) sampleRate / 2 - out.getNumSamples();
            for (int i = 0; i < out.getNumSamples(); i += 37)
            {
                const float mid = 0.5f * (left (start + i) + right (start + i));
                expectWithinAbsoluteError (out.getSample (0, i), mid, 1.0e-5f);
                expectWithinAbsoluteError (out.getSample (1, i), mid, 1.0e-5f);
            }

            Utility wide;
            wide.prepareToPlay (sampleRate, blockSize);
            wide.setParamValue (Utility::widthParamId, 2.0f);
            out = run (wide, (int) sampleRate / 2, left, right);
            for (int i = 0; i < out.getNumSamples(); i += 37)
            {
                const float l = left (start + i), r = right (start + i);
                expectWithinAbsoluteError (out.getSample (0, i) - out.getSample (1, i), 2.0f * (l - r), 1.0e-5f);
                expectWithinAbsoluteError (out.getSample (0, i) + out.getSample (1, i), l + r, 1.0e-5f);
            }
        }

        beginTest ("Invert flips one channel, Trim Gain scales both in dB");
        {
            Utility u;
            u.prepareToPlay (sampleRate, blockSize);
            u.setParamValue (Utility::invertLParamId, 1.0f);
            u.setParamValue (Utility::trimGainParamId, -6.0f);
            const auto out = run (u, (int) sampleRate / 2, left, right);
            const int64_t start = (int64_t) sampleRate / 2 - out.getNumSamples();
            const float g = juce::Decibels::decibelsToGain (-6.0f);
            for (int i = 0; i < out.getNumSamples(); i += 37)
            {
                expectWithinAbsoluteError (out.getSample (0, i), -left (start + i) * g, 1.0e-5f);
                expectWithinAbsoluteError (out.getSample (1, i), right (start + i) * g, 1.0e-5f);
            }
        }

        beginTest ("The analyzer reads the output, not the input");
        {
            // Uncorrelated input, narrowed to mono: the output is in phase.
            Utility narrow;
            narrow.prepareToPlay (sampleRate, blockSize);
            narrow.setParamValue (Utility::widthParamId, 0.0f);
            run (narrow, (int) sampleRate * 4, left, right);   // the 300 ms EMAs forget the first ramp
            expectWithinAbsoluteError (narrow.getCorrelation(), 1.0f, 1.0e-3f, "mono output correlates fully");
            expectWithinAbsoluteError (narrow.getWidth(), 0.0f, 1.0e-4f, "mono output has no side");

            std::array<float, (size_t) kMeterGoniometerPointCount> x {}, y {};
            narrow.copyGoniometerPoints (x.data(), y.data());
            float maxAbsX = 0.0f, maxAbsY = 0.0f;
            for (size_t i = 0; i < x.size(); ++i)
            {
                maxAbsX = juce::jmax (maxAbsX, std::abs (x[i]));
                maxAbsY = juce::jmax (maxAbsY, std::abs (y[i]));
            }
            expect (maxAbsX < 1.0e-5f, "a mono output draws a vertical goniometer line");
            expect (maxAbsY > 0.1f, "with points along the mid axis");

            // Mono input with one side inverted: out of phase.
            Utility inverted;
            inverted.prepareToPlay (sampleRate, blockSize);
            inverted.setParamValue (Utility::invertRParamId, 1.0f);
            run (inverted, (int) sampleRate * 2, mono, mono);
            expectWithinAbsoluteError (inverted.getCorrelation(), -1.0f, 1.0e-3f, "inverted mono anti-correlates");

            // Untouched uncorrelated input sits near zero.
            Utility plain;
            plain.prepareToPlay (sampleRate, blockSize);
            run (plain, (int) sampleRate * 2, left, right);
            expect (std::abs (plain.getCorrelation()) < 0.2f, "uncorrelated input reads near 0");
            expect (plain.getWidth() > 0.5f, "and has real side energy");
        }
    }
};

static StereoUtilityProcessorTests stereoUtilityProcessorTests;

} // namespace loom
