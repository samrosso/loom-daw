#include "VocoderProcessor.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>
#include <vector>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using V = VocoderProcessor;
    using Signal = std::function<float (int64_t)>;

    Signal sine (float hz, float amplitude)
    {
        return [hz, amplitude] (int64_t n)
        {
            return amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) n / sampleRate);
        };
    }

    Signal silence() { return [] (int64_t) { return 0.0f; }; }

    // Feeds `carrier` into bus 0 and `modulator` into bus 1 for `numBlocks`
    // blocks and returns the left output of the last `keepBlocks` blocks.
    std::vector<float> render (VocoderProcessor& v, const Signal& carrier, const Signal& modulator,
                               int numBlocks, int keepBlocks = 4)
    {
        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        std::vector<float> out;
        int64_t n = 0;

        for (int b = 0; b < numBlocks; ++b)
        {
            for (int i = 0; i < blockSize; ++i, ++n)
            {
                const auto c = carrier (n);
                const auto m = modulator (n);
                buffer.setSample (0, i, c);
                buffer.setSample (1, i, c);
                buffer.setSample (2, i, m);
                buffer.setSample (3, i, m);
            }

            v.processBlock (buffer, midi);

            if (b >= numBlocks - keepBlocks)
                for (int i = 0; i < blockSize; ++i)
                    out.push_back (buffer.getSample (0, i));
        }

        return out;
    }

    float rms (const std::vector<float>& x)
    {
        double sum = 0.0;
        for (const auto s : x)
            sum += (double) s * s;
        return x.empty() ? 0.0f : (float) std::sqrt (sum / (double) x.size());
    }

    // Amplitude of the `hz` component of `x` (Goertzel).
    float toneAmplitude (const std::vector<float>& x, float hz)
    {
        const auto w = juce::MathConstants<double>::twoPi * hz / sampleRate;
        const auto coeff = 2.0 * std::cos (w);
        double s1 = 0.0, s2 = 0.0;
        for (const auto s : x)
        {
            const auto s0 = (double) s + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const auto power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
        return (float) (2.0 * std::sqrt (juce::jmax (0.0, power)) / (double) x.size());
    }

    void prepare (VocoderProcessor& v)
    {
        v.prepareToPlay (sampleRate, blockSize);
    }
}

class VocoderProcessorTests final : public juce::UnitTest
{
public:
    VocoderProcessorTests() : juce::UnitTest ("VocoderProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Band centres are log-spaced from Low Freq to High Freq");
        runBandCentreTest();

        beginTest ("The band nearest a modulator tone reads loudest");
        runBandDisplayTest();

        beginTest ("A silent modulator gives a silent output");
        runSilentModulatorTest();

        beginTest ("The carrier only passes where the modulator has energy");
        runSpectralFollowTest();

        beginTest ("Formant +12 moves the carrier band an octave up");
        runFormantTest();

        beginTest ("Sibilance passes the modulator's high end");
        runSibilanceTest();

        beginTest ("Freeze holds the band envelopes after the modulator stops");
        runFreezeTest();

        beginTest ("Mix 0 passes the carrier dry");
        runDryTest();

        beginTest ("Internal carriers: deterministic and near unity level");
        runInternalCarrierTest();
    }

private:
    void runBandCentreTest()
    {
        expectWithinAbsoluteError (V::bandCentreHz (0, 16, 100.0f, 8000.0f), 100.0f, 0.01f);
        expectWithinAbsoluteError (V::bandCentreHz (15, 16, 100.0f, 8000.0f), 8000.0f, 0.5f);
        const auto ratioA = V::bandCentreHz (5, 16, 100.0f, 8000.0f) / V::bandCentreHz (4, 16, 100.0f, 8000.0f);
        const auto ratioB = V::bandCentreHz (11, 16, 100.0f, 8000.0f) / V::bandCentreHz (10, 16, 100.0f, 8000.0f);
        expectWithinAbsoluteError (ratioA, ratioB, 0.001f);
        expectEquals (V::bandCountForIndex (V::defaultBandsIndex), 16);
        expectEquals (V::bandCountForIndex (99), 32);
    }

    void runBandDisplayTest()
    {
        V v;
        prepare (v);
        render (v, silence(), sine (1000.0f, 0.5f), 40);

        std::array<float, V::maxBands> levels {};
        const auto count = v.getBandLevels (levels.data());
        expectEquals (count, 16);

        int loudest = 0;
        for (int b = 1; b < count; ++b)
            if (levels[(size_t) b] > levels[(size_t) loudest])
                loudest = b;

        int nearest = 0;
        for (int b = 1; b < count; ++b)
            if (std::abs (std::log2 (V::bandCentreHz (b, count, 100.0f, 8000.0f) / 1000.0f))
                < std::abs (std::log2 (V::bandCentreHz (nearest, count, 100.0f, 8000.0f) / 1000.0f)))
                nearest = b;

        expectEquals (loudest, nearest);
        expect (levels[(size_t) loudest] > 0.8f, "loudest band near the top of the display: " + juce::String (levels[(size_t) loudest]));
        expect (levels[0] < levels[(size_t) loudest] * 0.5f, "a far band reads much lower");
        expectEquals (levels[16], 0.0f, "entries past the band count are zero");
    }

    void runSilentModulatorTest()
    {
        V v;
        prepare (v);
        const auto out = render (v, sine (220.0f, 0.5f), silence(), 20);
        expect (rms (out) < 1.0e-5f, "silent: " + juce::String (rms (out)));
    }

    void runSpectralFollowTest()
    {
        // Carrier holds 500 Hz and 3 kHz; the modulator only 3 kHz.
        V v;
        prepare (v);
        const auto a = sine (500.0f, 0.3f);
        const auto b = sine (3000.0f, 0.3f);
        const auto out = render (v, [&] (int64_t n) { return a (n) + b (n); }, sine (3000.0f, 0.5f), 40, 8);

        const auto passed = toneAmplitude (out, 3000.0f);
        const auto blocked = toneAmplitude (out, 500.0f);
        expect (passed > 0.01f, "3 kHz passes: " + juce::String (passed));
        // Default 16 bands cross at -3 dB, so the carrier still leaks
        // through the active bands' skirts: 20 dB is the honest bar.
        expect (passed > blocked * 10.0f, "500 Hz is >20 dB down: " + juce::String (passed) + " vs " + juce::String (blocked));
    }

    void runFormantTest()
    {
        // Carrier holds 1 kHz and 2 kHz; the modulator 1 kHz. 32 bands, so
        // an octave away sits well outside the band skirts.
        const auto a = sine (1000.0f, 0.3f);
        const auto b = sine (2000.0f, 0.3f);
        const Signal carrier = [&] (int64_t n) { return a (n) + b (n); };
        constexpr float bands32 = 5.0f;

        V flat;
        prepare (flat);
        flat.setParamValue (V::bandsParamId, bands32);
        const auto flatOut = render (flat, carrier, sine (1000.0f, 0.5f), 40, 8);
        expect (toneAmplitude (flatOut, 1000.0f) > toneAmplitude (flatOut, 2000.0f) * 10.0f, "unshifted: 1 kHz wins");

        V shifted;
        prepare (shifted);
        shifted.setParamValue (V::bandsParamId, bands32);
        shifted.setParamValue (V::formantParamId, 12.0f);
        const auto shiftedOut = render (shifted, carrier, sine (1000.0f, 0.5f), 40, 8);
        expect (toneAmplitude (shiftedOut, 2000.0f) > toneAmplitude (shiftedOut, 1000.0f) * 10.0f, "shifted: 2 kHz wins");
    }

    void runSibilanceTest()
    {
        V off;
        prepare (off);
        const auto dark = render (off, silence(), sine (9000.0f, 0.5f), 20);
        expect (rms (dark) < 1.0e-5f, "no carrier, no sibilance: silent");

        V on;
        prepare (on);
        on.setParamValue (V::sibilanceParamId, 1.0f);
        const auto bright = render (on, silence(), sine (9000.0f, 0.5f), 20);
        expectWithinAbsoluteError (toneAmplitude (bright, 9000.0f), 0.5f, 0.05f, "9 kHz passes at unity");

        const auto low = render (on, silence(), sine (500.0f, 0.5f), 20);
        expect (rms (low) < 0.01f, "500 Hz is filtered out: " + juce::String (rms (low)));
    }

    void runFreezeTest()
    {
        const auto carrier = sine (1000.0f, 0.5f);

        V v;
        prepare (v);
        render (v, carrier, sine (1000.0f, 0.5f), 40);
        v.setParamValue (V::freezeParamId, 1.0f);
        const auto frozen = render (v, carrier, silence(), 40);
        expect (rms (frozen) > 0.05f, "frozen keeps sounding: " + juce::String (rms (frozen)));

        v.setParamValue (V::freezeParamId, 0.0f);
        const auto released = render (v, carrier, silence(), 60);
        expect (rms (released) < 1.0e-3f, "unfrozen decays: " + juce::String (rms (released)));
    }

    void runDryTest()
    {
        V v;
        prepare (v);
        v.setParamValue (V::mixParamId, 0.0f);
        v.prepareToPlay (sampleRate, blockSize);   // start the smoother at 0

        const auto carrier = sine (440.0f, 0.5f);
        const auto out = render (v, carrier, sine (1000.0f, 0.5f), 4, 1);
        const int64_t first = 3 * blockSize;
        float maxError = 0.0f;
        for (size_t i = 0; i < out.size(); ++i)
            maxError = juce::jmax (maxError, std::abs (out[i] - carrier (first + (int64_t) i)));
        expect (maxError < 1.0e-5f, "dry matches the carrier: " + juce::String (maxError));
    }

    void runInternalCarrierTest()
    {
        // A broadband modulator: a 1 kHz-ish chord at about -12 dBFS.
        const auto m1 = sine (300.0f, 0.1f);
        const auto m2 = sine (1100.0f, 0.1f);
        const auto m3 = sine (2700.0f, 0.1f);
        const Signal voice = [&] (int64_t n) { return m1 (n) + m2 (n) + m3 (n); };

        for (const auto carrier : { V::Carrier::Saw, V::Carrier::Noise })
        {
            V a, b;
            for (auto* v : { &a, &b })
            {
                prepare (*v);
                v->setParamValue (V::carrierParamId, (float) carrier);
            }

            const auto outA = render (a, silence(), voice, 40, 8);
            const auto outB = render (b, silence(), voice, 40, 8);
            expect (outA == outB, "deterministic");

            const auto level = juce::Decibels::gainToDecibels (rms (outA));
            const auto modulatorLevel = juce::Decibels::gainToDecibels (0.1f * std::sqrt (1.5f));   // three 0.1 sines
            logMessage ("Vocoder internal carrier " + juce::String ((int) carrier) + " out " + juce::String (level, 1)
                        + " dBFS, modulator " + juce::String (modulatorLevel, 1) + " dBFS");
            expect (std::abs (level - modulatorLevel) < 6.0f, "within 6 dB of the modulator: " + juce::String (level, 1) + " dBFS");
        }
    }
};

static VocoderProcessorTests vocoderProcessorTests;

} // namespace loom
