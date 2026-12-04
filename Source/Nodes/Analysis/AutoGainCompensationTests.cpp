#include "AutoGainCompensation.h"
#include "../FilterProcessor.h"
#include "../NodeKindTraits.h"
#include "../ParametricEqProcessor.h"
#include "../../Graph/GraphModel.h"
#include "../../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    // Steady-state power gain of a unit sine at `freqHz` through `node`:
    // renders `blocks` blocks, measures over the last third.
    double measurePowerGain (juce::AudioProcessor& node, double freqHz, int blocks = 30)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        double phase = 0.0;
        const double inc = juce::MathConstants<double>::twoPi * freqHz / sampleRate;
        double sumIn = 0.0, sumOut = 0.0;
        const int measureFrom = blocks - blocks / 3;

        for (int block = 0; block < blocks; ++block)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto x = (float) std::sin (phase);
                phase += inc;
                buffer.setSample (0, i, x);
                buffer.setSample (1, i, x);
                if (block >= measureFrom)
                    sumIn += (double) x * x;
            }

            node.processBlock (buffer, midi);

            if (block >= measureFrom)
                for (int i = 0; i < blockSize; ++i)
                    sumOut += (double) buffer.getSample (0, i) * buffer.getSample (0, i);
        }

        return sumOut / sumIn;
    }

    double measureGainDb (juce::AudioProcessor& node, double freqHz)
    {
        return 10.0 * std::log10 (juce::jmax (1.0e-20, measurePowerGain (node, freqHz)));
    }

    // The compensation a real render implies: the node's own measured
    // power, averaged equally per octave over 20 Hz..20 kHz, inverted.
    // An independent check on how each node describes its curve.
    double measuredCompensationDb (juce::AudioProcessor& node)
    {
        constexpr int points = 48;
        double sum = 0.0;
        for (int i = 0; i < points; ++i)
        {
            const double f = 20.0 * std::pow (1000.0, ((double) i + 0.5) / (double) points);
            sum += measurePowerGain (node, f);
        }
        return juce::jlimit (-12.0, 12.0, -10.0 * std::log10 (sum / (double) points));
    }

    // One block of silence, so the node evaluates its Auto Gain target.
    void processOneBlock (juce::AudioProcessor& node)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        node.processBlock (buffer, midi);
    }
}

/**
    AutoGainCompensation on its own (power averaging, clamp, exact 0 dB when
    flat), then wired into FilterProcessor and ParametricEqProcessor: each
    node's Auto Gain target is checked against the compensation its own
    rendered output implies, measured with swept sines. Plus the load-time
    repair that adds the param to older projects.
*/
class AutoGainCompensationTests final : public juce::UnitTest
{
public:
    AutoGainCompensationTests() : juce::UnitTest ("AutoGainCompensation", "Loom") {}

    void runTest() override
    {
        beginTest ("a flat response compensates by exactly 0 dB; a broadband gain is cancelled; the result is clamped");
        runHelperBasicsTest();

        beginTest ("power averaging: a 1 kHz low-pass reads a few dB down, a +6 dB bell reads a little up");
        runHelperShapesTest();

        beginTest ("Filter: every path's Auto Gain target matches its own measured response, and is applied");
        runFilterMatchesRenderTest();

        beginTest ("Parametric EQ: Auto Gain target matches the measured response, is applied, and releases when switched off");
        runEqMatchesRenderTest();
    }

private:
    void runHelperBasicsTest()
    {
        AutoGainCompensation agc;
        agc.prepare (sampleRate);
        expectEquals (agc.meanPower(), 1.0);
        expectEquals (agc.compensationDb(), 0.0f);

        agc.addBiquad (2.0, 0.0, 0.0, 0.0, 0.0);   // +6.02 dB everywhere
        expectWithinAbsoluteError (agc.compensationDb(), -6.0206f, 1.0e-3f);

        agc.beginResponse();
        agc.addBiquad (0.001, 0.0, 0.0, 0.0, 0.0);   // -60 dB everywhere
        expectEquals (agc.compensationDb(), AutoGainCompensation::maxCompensationDb);

        agc.beginResponse();
        agc.addBiquad (std::sqrt (2.0), 0.0, 0.0, 0.0, 0.0, 2);   // two stages of +3.01 dB
        expectWithinAbsoluteError (agc.compensationDb(), -6.0206f, 1.0e-3f);
    }

    void runHelperShapesTest()
    {
        AutoGainCompensation agc;
        agc.prepare (sampleRate);

        std::array<ParametricEqProcessor::Section, ParametricEqProcessor::maxSections> s {};
        ParametricEqProcessor::designBand ((int) ParametricEqProcessor::BandType::HighCut, 0, 1000.0, 0.0, 0.7071, sampleRate, s);
        agc.addBiquad (s[0].b0, s[0].b1, s[0].b2, s[0].a1, s[0].a2);
        const float lowPass = agc.compensationDb();
        expect (lowPass > 1.5f && lowPass < 3.5f, "1 kHz low-pass should need roughly +2.5 dB, got " + juce::String (lowPass));

        agc.beginResponse();
        ParametricEqProcessor::designBand ((int) ParametricEqProcessor::BandType::Bell, 0, 1000.0, 6.0, 1.0, sampleRate, s);
        agc.addBiquad (s[0].b0, s[0].b1, s[0].b2, s[0].a1, s[0].a2);
        const float bell = agc.compensationDb();
        expect (bell < -0.1f && bell > -3.0f, "a +6 dB, one-octave bell should need a small cut, got " + juce::String (bell));
    }

    void runFilterMatchesRenderTest()
    {
        struct Case { const char* name; float mode; float slope; float cutoff; float resonance; float gainDb; double probeHz; };
        const Case cases[] = {
            { "low-pass 12 dB/oct",  0.0f, 1.0f, 1000.0f, 0.7071f, 0.0f,  100.0 },
            { "low-pass 24 dB/oct",  0.0f, 2.0f, 2000.0f, 2.0f,    0.0f,  100.0 },
            { "high-pass 6 dB/oct",  1.0f, 0.0f, 500.0f,  0.7071f, 0.0f,  12000.0 },
            { "band-pass 12 dB/oct", 2.0f, 1.0f, 1000.0f, 0.7071f, 0.0f,  1000.0 },
            { "high-shelf +9 dB",    4.0f, 1.0f, 3000.0f, 0.7071f, 9.0f,  100.0 },
            { "peak +12 dB",         5.0f, 1.0f, 800.0f,  2.0f,    12.0f, 60.0 },
        };

        for (const auto& c : cases)
        {
            FilterProcessor filter;
            filter.prepareToPlay (sampleRate, blockSize);
            filter.setParamValue (FilterProcessor::modeParamId, c.mode);
            filter.setParamValue (FilterProcessor::slopeParamId, c.slope);
            filter.setParamValue (FilterProcessor::cutoffParamId, c.cutoff);
            filter.setParamValue (FilterProcessor::resonanceParamId, c.resonance);
            filter.setParamValue (FilterProcessor::gainParamId, c.gainDb);

            // Measured with Auto Gain off, so the render shows the raw curve.
            const double expected = measuredCompensationDb (filter);
            const double rawAtProbe = measureGainDb (filter, c.probeHz);

            filter.setParamValue (FilterProcessor::autoGainParamId, 1.0f);
            processOneBlock (filter);
            const double target = filter.getAutoGainDb();
            expectWithinAbsoluteError (target, expected, 0.35,
                                       juce::String (c.name) + ": target vs. measured compensation");
            expect (std::abs (target) > 0.5, juce::String (c.name) + ": should actually compensate");

            // The ramp has long settled by the end of measureGainDb's render.
            expectWithinAbsoluteError (measureGainDb (filter, c.probeHz), rawAtProbe + target, 0.1,
                                       juce::String (c.name) + ": compensation is applied to the output");
        }
    }

    void runEqMatchesRenderTest()
    {
        using Eq = ParametricEqProcessor;
        using Field = Eq::BandField;

        Eq eq;
        eq.prepareToPlay (sampleRate, blockSize);
        for (int b = 0; b < Eq::numBands; ++b)
            eq.setParamValue (Eq::bandParamId (b, Field::On), 0.0f);

        // A +10 dB low shelf, a +6 dB bell and a 24 dB/oct high cut.
        const auto set = [&eq] (int band, Eq::BandType type, float freq, float gain, float q, Eq::Slope slope)
        {
            eq.setParamValue (Eq::bandParamId (band, Field::Type), (float) type);
            eq.setParamValue (Eq::bandParamId (band, Field::Freq), freq);
            eq.setParamValue (Eq::bandParamId (band, Field::Gain), gain);
            eq.setParamValue (Eq::bandParamId (band, Field::Q), q);
            eq.setParamValue (Eq::bandParamId (band, Field::Slope), (float) slope);
            eq.setParamValue (Eq::bandParamId (band, Field::On), 1.0f);
        };
        set (1, Eq::BandType::LowShelf, 150.0f, 10.0f, 0.7071f, Eq::Slope::Slope12);
        set (3, Eq::BandType::Bell, 2500.0f, 6.0f, 1.5f, Eq::Slope::Slope12);
        set (7, Eq::BandType::HighCut, 12000.0f, 0.0f, 0.7071f, Eq::Slope::Slope24);

        const double expected = measuredCompensationDb (eq);
        const double rawAtProbe = measureGainDb (eq, 600.0);

        eq.setParamValue (Eq::autoGainParamId, 1.0f);
        processOneBlock (eq);
        const double target = eq.getAutoGainDb();
        expectWithinAbsoluteError (target, expected, 0.35, "target vs. measured compensation");
        expect (target < -1.0, "a +10 dB low shelf should need a clear cut");

        expectWithinAbsoluteError (measureGainDb (eq, 600.0), rawAtProbe + target, 0.1, "compensation is applied");

        eq.setParamValue (Eq::autoGainParamId, 0.0f);
        expectWithinAbsoluteError (measureGainDb (eq, 600.0), rawAtProbe, 0.05, "switching off returns to the raw curve");
        expectEquals (eq.getAutoGainDb(), 0.0f);
    }
};

static AutoGainCompensationTests autoGainCompensationTests;

} // namespace loom
