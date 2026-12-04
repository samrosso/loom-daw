#include "GateProcessor.h"

#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using G = GateProcessor;

    // Feeds a sine of `amplitude` into the main bus (and `sideAmplitude`
    // into Sidechain) for `numBlocks` blocks; returns the last block's
    // output RMS over its input RMS, i.e. the gain applied. A ratio, since a
    // 512-sample block holds no whole number of 440 Hz periods.
    float renderSine (GateProcessor& gate, float amplitude, int numBlocks, float sideAmplitude = 0.0f)
    {
        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        float ratio = 0.0f;
        int64_t n = 0;

        for (int b = 0; b < numBlocks; ++b)
        {
            buffer.clear();
            for (int i = 0; i < blockSize; ++i, ++n)
            {
                const auto phase = juce::MathConstants<double>::twoPi * (double) n / sampleRate;
                const auto s = amplitude * (float) std::sin (440.0 * phase);
                const auto k = sideAmplitude * (float) std::sin (110.0 * phase);
                buffer.setSample (0, i, s);
                buffer.setSample (1, i, s);
                buffer.setSample (2, i, k);
                buffer.setSample (3, i, k);
            }

            const auto inRms = buffer.getRMSLevel (0, 0, blockSize);
            gate.processBlock (buffer, midi);
            ratio = inRms > 0.0f ? buffer.getRMSLevel (0, 0, blockSize) / inRms : 0.0f;
        }

        return ratio;
    }

    void setDefaults (GateProcessor& gate, G::Mode mode)
    {
        gate.prepareToPlay (sampleRate, blockSize);
        gate.setParamValue (G::modeParamId, (float) mode);
        gate.setParamValue (G::thresholdParamId, -30.0f);
        gate.setParamValue (G::rangeParamId, 80.0f);
        gate.setParamValue (G::ratioParamId, 2.0f);
        gate.setParamValue (G::attackParamId, 0.5f);
        gate.setParamValue (G::holdParamId, 10.0f);
        gate.setParamValue (G::releaseParamId, 20.0f);
        gate.setParamValue (G::hysteresisParamId, 3.0f);
    }
}

class GateProcessorTests final : public juce::UnitTest
{
public:
    GateProcessorTests() : juce::UnitTest ("GateProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Gate: above threshold passes at unity, below closes by Range");
        runGateOpenCloseTest();

        beginTest ("Gate: Hysteresis keeps it open between the two thresholds");
        runHysteresisTest();

        beginTest ("Expander: Ratio sets the downward slope, capped by Range");
        runExpanderTest();

        beginTest ("Sidechain: a loud key opens the gate on a quiet main input");
        runSidechainTest();
    }

private:
    void runGateOpenCloseTest()
    {
        GateProcessor gate;
        setDefaults (gate, G::Mode::Gate);

        const auto loud = renderSine (gate, 0.5f, 10);   // ~-6 dBFS
        expectWithinAbsoluteError (loud, 1.0f, 0.01f, "open at unity");
        expectWithinAbsoluteError (gate.getCurrentGainReductionDb(), 0.0f, 0.01f);

        const auto quiet = renderSine (gate, 0.01f, 20);   // -40 dBFS
        expect (quiet < 0.001f, "closed by ~80 dB: " + juce::String (quiet));
        expect (gate.getCurrentGainReductionDb() > 60.0f);
    }

    void runHysteresisTest()
    {
        // Threshold -30, Hysteresis 6: opens at -30, stays open down to -36.
        GateProcessor gate;
        setDefaults (gate, G::Mode::Gate);
        gate.setParamValue (G::hysteresisParamId, 6.0f);

        renderSine (gate, 0.1f, 10);                                   // -20 dBFS: opens
        const auto between = renderSine (gate, juce::Decibels::decibelsToGain (-33.0f), 20);
        expectWithinAbsoluteError (between, 1.0f, 0.01f, "stays open inside the hysteresis band");

        // From closed, the same level must not open it.
        GateProcessor closed;
        setDefaults (closed, G::Mode::Gate);
        closed.setParamValue (G::hysteresisParamId, 6.0f);
        renderSine (closed, 0.001f, 20);
        const auto fromClosed = renderSine (closed, juce::Decibels::decibelsToGain (-33.0f), 20);
        expect (fromClosed < 0.01f, "does not open below Threshold");
    }

    void runExpanderTest()
    {
        // -40 dBFS input, Threshold -30, Ratio 2: 10 dB under, so 10 dB more
        // reduction. The 10 ms detector release ripples a little on a sine.
        GateProcessor expander;
        setDefaults (expander, G::Mode::Expander);
        const auto out = renderSine (expander, 0.01f, 20);
        expectWithinAbsoluteError (juce::Decibels::gainToDecibels (out), -10.0f, 1.0f);

        // Ratio 4 with Range 12: 30 dB wanted, capped at 12.
        GateProcessor capped;
        setDefaults (capped, G::Mode::Expander);
        capped.setParamValue (G::ratioParamId, 4.0f);
        capped.setParamValue (G::rangeParamId, 12.0f);
        const auto cappedOut = renderSine (capped, 0.01f, 20);
        expectWithinAbsoluteError (juce::Decibels::gainToDecibels (cappedOut), -12.0f, 0.2f);

        // Above threshold: unity.
        GateProcessor above;
        setDefaults (above, G::Mode::Expander);
        const auto loud = renderSine (above, 0.5f, 10);
        expectWithinAbsoluteError (loud, 1.0f, 0.01f);
    }

    void runSidechainTest()
    {
        GateProcessor gate;
        setDefaults (gate, G::Mode::Gate);
        gate.setKeyInputWired (true);
        const auto keyed = renderSine (gate, 0.01f, 20, 0.5f);
        expectWithinAbsoluteError (keyed, 1.0f, 0.01f, "opened by the key");

        // Key goes silent while still wired: the gate closes even on a LOUD
        // main input. It used to fall back to the main input here and open.
        const auto keySilent = renderSine (gate, 0.5f, 20, 0.0f);
        expect (keySilent < 0.001f, "a wired, silent key keeps the gate shut: " + juce::String (keySilent));

        // Unplugged: the main input is the detector again.
        gate.setKeyInputWired (false);
        const auto selfKeyed = renderSine (gate, 0.5f, 20, 0.0f);
        expectWithinAbsoluteError (selfKeyed, 1.0f, 0.01f, "unwired, the loud main input opens it");

        // ...and an unwired key bus is ignored even if it carries signal.
        const auto ignoredKey = renderSine (gate, 0.01f, 20, 0.5f);
        expect (ignoredKey < 0.001f, "an unwired key bus never opens the gate");
    }
};

static GateProcessorTests gateProcessorTests;

} // namespace loom
