#include "ParametricEqProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <complex>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using Eq = ParametricEqProcessor;
    using Field = Eq::BandField;

    // Every band switched off, so a test configures exactly the bands it
    // means to measure against an otherwise transparent node.
    void allBandsOff (Eq& eq)
    {
        for (int b = 0; b < Eq::numBands; ++b)
            eq.setParamValue (Eq::bandParamId (b, Field::On), 0.0f);
    }

    void setBand (Eq& eq, int band, Eq::BandType type, float freq, float gainDb, float q, Eq::Slope slope = Eq::Slope::Slope12)
    {
        eq.setParamValue (Eq::bandParamId (band, Field::Type), (float) type);
        eq.setParamValue (Eq::bandParamId (band, Field::Freq), freq);
        eq.setParamValue (Eq::bandParamId (band, Field::Gain), gainDb);
        eq.setParamValue (Eq::bandParamId (band, Field::Q), q);
        eq.setParamValue (Eq::bandParamId (band, Field::Slope), (float) slope);
        eq.setParamValue (Eq::bandParamId (band, Field::On), 1.0f);
    }

    // Steady-state gain in dB of a unit sine at `freqHz` through `eq`:
    // renders 60 blocks (~0.64 s, well past the 20 ms smoothers and any
    // filter transient), measures RMS over the last 20.
    double measureGainDb (Eq& eq, double freqHz)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        double phase = 0.0;
        const double inc = juce::MathConstants<double>::twoPi * freqHz / sampleRate;
        double sumOut = 0.0, sumIn = 0.0;

        for (int block = 0; block < 60; ++block)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto x = (float) std::sin (phase);
                phase += inc;
                buffer.setSample (0, i, x);
                buffer.setSample (1, i, x);
                if (block >= 40)
                    sumIn += (double) x * x;
            }

            eq.processBlock (buffer, midi);

            if (block >= 40)
                for (int i = 0; i < blockSize; ++i)
                    sumOut += (double) buffer.getSample (0, i) * buffer.getSample (0, i);
        }

        return 10.0 * std::log10 (juce::jmax (1.0e-20, sumOut) / sumIn);
    }

    // |H(f)| in dB of a designBand() cascade, evaluated at z = e^(jw).
    double responseDb (const std::array<Eq::Section, Eq::maxSections>& sections, int count, double freqHz)
    {
        const std::complex<double> z1 = std::polar (1.0, -juce::MathConstants<double>::twoPi * freqHz / sampleRate);
        const std::complex<double> z2 = z1 * z1;
        double db = 0.0;
        for (int s = 0; s < count; ++s)
        {
            const auto& c = sections[(size_t) s];
            const auto h = (c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2);
            db += 20.0 * std::log10 (std::abs (h));
        }
        return db;
    }
}

/**
    Offline, deterministic render tests for ParametricEqProcessor: drive
    processBlock() directly with steady sines, and check designBand()'s
    coefficients analytically. These are the correctness gate for the band
    types, cut slopes and output gain.
*/
class ParametricEqProcessorTests final : public juce::UnitTest
{
public:
    ParametricEqProcessorTests() : juce::UnitTest ("ParametricEqProcessor", "Loom") {}

    void runTest() override
    {
        beginTest ("default bands are flat: the node passes audio through bit for bit");
        runDefaultIsTransparentTest();

        beginTest ("a +12 dB Bell boosts its own frequency by 12 dB and leaves far-away tones alone");
        runBellTest();

        beginTest ("Low Shelf and High Shelf reach their gain on their own side and stay flat on the other");
        runShelfTest();

        beginTest ("Low Cut / High Cut slopes: 12, 24 and 48 dB/oct get steeper, Butterworth -3 dB at the corner");
        runCutSlopeTest();

    }

private:
    void runDefaultIsTransparentTest()
    {
        Eq eq;
        eq.prepareToPlay (sampleRate, blockSize);

        juce::Random rng (1234);
        juce::AudioBuffer<float> buffer (2, blockSize), reference (2, blockSize);
        juce::MidiBuffer midi;
        for (int block = 0; block < 8; ++block)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (ch, i, rng.nextFloat() * 2.0f - 1.0f);
            reference.makeCopyOf (buffer);
            eq.processBlock (buffer, midi);

            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    expectEquals (buffer.getSample (ch, i), reference.getSample (ch, i));
        }
    }

    void runBellTest()
    {
        Eq eq;
        eq.prepareToPlay (sampleRate, blockSize);
        allBandsOff (eq);
        setBand (eq, 2, Eq::BandType::Bell, 1000.0f, 12.0f, 1.0f);

        expectWithinAbsoluteError (measureGainDb (eq, 1000.0), 12.0, 0.2, "bell centre should be +12 dB");
        expectWithinAbsoluteError (measureGainDb (eq, 60.0), 0.0, 0.3, "60 Hz should be untouched by a 1 kHz bell");
        expectWithinAbsoluteError (measureGainDb (eq, 15000.0), 0.0, 0.3, "15 kHz should be untouched by a 1 kHz bell");
    }

    void runShelfTest()
    {
        {
            Eq eq;
            eq.prepareToPlay (sampleRate, blockSize);
            allBandsOff (eq);
            setBand (eq, 1, Eq::BandType::LowShelf, 200.0f, -9.0f, 0.7071f);
            expectWithinAbsoluteError (measureGainDb (eq, 30.0), -9.0, 0.3, "low shelf floor");
            expectWithinAbsoluteError (measureGainDb (eq, 5000.0), 0.0, 0.2, "above a low shelf stays flat");
        }
        {
            Eq eq;
            eq.prepareToPlay (sampleRate, blockSize);
            allBandsOff (eq);
            setBand (eq, 6, Eq::BandType::HighShelf, 3000.0f, 6.0f, 0.7071f);
            expectWithinAbsoluteError (measureGainDb (eq, 16000.0), 6.0, 0.3, "high shelf ceiling");
            expectWithinAbsoluteError (measureGainDb (eq, 100.0), 0.0, 0.2, "below a high shelf stays flat");
        }
    }

    void runCutSlopeTest()
    {
        std::array<Eq::Section, Eq::maxSections> sections {};
        double previousStopDb = 0.0;

        for (const auto slope : { Eq::Slope::Slope12, Eq::Slope::Slope24, Eq::Slope::Slope48 })
        {
            const int count = Eq::designBand ((int) Eq::BandType::LowCut, (int) slope, 1000.0, 0.0, 0.7071, sampleRate, sections);
            expectEquals (count, slope == Eq::Slope::Slope12 ? 1 : slope == Eq::Slope::Slope24 ? 2 : 4);

            expectWithinAbsoluteError (responseDb (sections, count, 1000.0), -3.01, 0.05, "Butterworth corner is -3 dB");
            expectWithinAbsoluteError (responseDb (sections, count, 16000.0), 0.0, 0.1, "passband well above the corner is flat");

            // Two octaves below the corner: ~24/48/96 dB down per slope.
            const double nominal = slope == Eq::Slope::Slope12 ? 24.0 : slope == Eq::Slope::Slope24 ? 48.0 : 96.0;
            const double stopDb = responseDb (sections, count, 250.0);
            expectWithinAbsoluteError (stopDb, -nominal, 1.0, "stopband attenuation two octaves down");
            expect (stopDb < previousStopDb, "each slope step must be steeper than the last");
            previousStopDb = stopDb;
        }

        // The rendered path agrees with the analytic one.
        Eq eq;
        eq.prepareToPlay (sampleRate, blockSize);
        allBandsOff (eq);
        setBand (eq, 7, Eq::BandType::HighCut, 1000.0f, 0.0f, 0.7071f, Eq::Slope::Slope24);
        // Bilinear frequency warping makes a digital cut slightly steeper
        // than the analog -48 dB this high up (~-48.9 dB at 48 kHz).
        expectWithinAbsoluteError (measureGainDb (eq, 4000.0), -48.0, 1.5, "rendered 24 dB/oct high cut two octaves up");
        expectWithinAbsoluteError (measureGainDb (eq, 100.0), 0.0, 0.1, "rendered high cut passband");
    }

};

static ParametricEqProcessorTests parametricEqProcessorTests;

} // namespace loom
