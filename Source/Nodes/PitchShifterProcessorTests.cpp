#include "PitchShifterProcessor.h"
#include "../Graph/Render/LoomProcessorGraph.h"

#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <functional>

namespace loom
{

namespace
{
    using P = PitchShifterProcessor;

    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    float sine (int64_t t, double hz)
    {
        return 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) t / sampleRate);
    }

    std::array<std::vector<float>, 2> renderShifter (P& processor, int numSamples, const std::function<float (int64_t)>& input)
    {
        std::array<std::vector<float>, 2> out;
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        for (int64_t start = 0; start < numSamples; start += blockSize)
        {
            const int n = (int) juce::jmin ((int64_t) blockSize, numSamples - start);
            buffer.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i)
                for (int ch = 0; ch < 2; ++ch)
                    buffer.setSample (ch, i, input (start + i));
            processor.processBlock (buffer, midi);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                    out[(size_t) ch].push_back (buffer.getSample (ch, i));
        }
        return out;
    }

    // Hann-windowed single-bin DFT: the amplitude of a sinusoid at `hz`
    // in v[from, from + length).
    float amplitudeAt (const std::vector<float>& v, size_t from, size_t length, double hz)
    {
        double re = 0.0, im = 0.0, windowSum = 0.0;
        for (size_t n = 0; n < length; ++n)
        {
            const double w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * (double) n / (double) length);
            const double angle = juce::MathConstants<double>::twoPi * hz * (double) n / sampleRate;
            re += w * v[from + n] * std::cos (angle);
            im -= w * v[from + n] * std::sin (angle);
            windowSum += w;
        }
        return (float) (2.0 * std::sqrt (re * re + im * im) / windowSum);
    }

    float rms (const std::vector<float>& v, size_t from, size_t to)
    {
        double sum = 0.0;
        for (size_t i = from; i < to; ++i)
            sum += (double) v[i] * v[i];
        return to > from ? (float) std::sqrt (sum / (double) (to - from)) : 0.0f;
    }

    void setup (P& p, P::Mode mode, float semitones, float cents = 0.0f)
    {
        p.setParamValue (P::modeParamId, (float) mode);
        p.setParamValue (P::semitonesParamId, semitones);
        p.setParamValue (P::fineParamId, cents);
        p.prepareToPlay (sampleRate, blockSize);
    }
}

class PitchShifterProcessorTests final : public juce::UnitTest
{
public:
    PitchShifterProcessorTests() : juce::UnitTest ("PitchShifterProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Latency: Live reports none, HQ reports fftSize, a Mode change re-reports it");
        runLatencyTest();

        beginTest ("Mix 0: Live is bit-exact dry, HQ is dry delayed by exactly its latency");
        runDryTest();

        beginTest ("HQ at 0 semitones reproduces the input delayed by its latency");
        runHqIdentityTest();

        beginTest ("Both modes move a sine to the shifted frequency, Semitones and Fine");
        runShiftTest();

        beginTest ("Feedback keeps shifted copies ringing after the input stops, and stays bounded");
        runFeedbackTest();

        beginTest ("Extreme settings and a Mode switch stay finite, the switch fades in");
        runExtremeAndSwitchTest();

        beginTest ("Graph: a Mode change moves the graph's latency, undo restores it");
        runGraphLatencyTest();
    }

private:
    void runLatencyTest()
    {
        expectEquals (P::latencyForMode ((int) P::Mode::Live), 0);
        expectEquals (P::latencyForMode ((int) P::Mode::HighQuality), P::fftSize);

        P p;
        setup (p, P::Mode::HighQuality, 0.0f);
        expectEquals (p.getLatencySamples(), P::fftSize, "HQ after prepare");
        expect (! p.syncLatencyToMode(), "nothing moved");

        p.setParamValue (P::modeParamId, (float) P::Mode::Live);
        expect (p.syncLatencyToMode(), "Live moves it");
        expectEquals (p.getLatencySamples(), 0);
    }

    void runDryTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 440.0); };
        {
            P p;
            p.setParamValue (P::mixParamId, 0.0f);
            setup (p, P::Mode::Live, 7.0f);
            const auto out = renderShifter (p, blockSize * 8, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[0].size(); ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (out[0][i] - input ((int64_t) i)));
            expectEquals (maxDiff, 0.0f, "Live Mix 0 is bit-exact dry");
        }
        {
            P p;
            p.setParamValue (P::mixParamId, 0.0f);
            setup (p, P::Mode::HighQuality, 7.0f);
            const auto out = renderShifter (p, blockSize * 12, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[1].size(); ++i)
            {
                const auto t = (int64_t) i - P::fftSize;
                maxDiff = juce::jmax (maxDiff, std::abs (out[1][i] - (t >= 0 ? input (t) : 0.0f)));
            }
            expectEquals (maxDiff, 0.0f, "HQ Mix 0 is dry delayed by fftSize, bit-exact");
        }
    }

    void runHqIdentityTest()
    {
        const auto input = [] (int64_t t) { return 0.6f * sine (t, 440.0) + 0.3f * sine (t, 1234.5); };
        P p;
        setup (p, P::Mode::HighQuality, 0.0f);
        const auto out = renderShifter (p, 48000, input);

        // Past the first fftSize of output, every sample has all four
        // overlapping frames behind it.
        float maxDiff = 0.0f;
        for (size_t i = 2 * P::fftSize; i < out[0].size(); ++i)
            maxDiff = juce::jmax (maxDiff, std::abs (out[0][i] - input ((int64_t) i - P::fftSize)));
        expect (maxDiff < 1.0e-3f, "identity within 1e-3, got " + juce::String (maxDiff));
    }

    void checkShift (P::Mode mode, float semitones, float cents, const juce::String& label)
    {
        constexpr double sourceHz = 440.0;
        const double targetHz = sourceHz * std::pow (2.0, ((double) semitones + 0.01 * cents) / 12.0);

        P p;
        setup (p, mode, semitones, cents);
        const auto out = renderShifter (p, 48000, [] (int64_t t) { return sine (t, sourceHz); });

        constexpr size_t from = 8192, length = 32768;
        const auto atTarget = amplitudeAt (out[0], from, length, targetHz);
        const auto atSource = amplitudeAt (out[0], from, length, sourceHz);
        expect (atTarget > 0.25f, label + ": target amplitude " + juce::String (atTarget));
        expect (atSource < 0.1f * atTarget, label + ": source left " + juce::String (atSource));
    }

    void runShiftTest()
    {
        for (auto mode : { P::Mode::Live, P::Mode::HighQuality })
        {
            const juce::String name = mode == P::Mode::Live ? "Live" : "HQ";
            checkShift (mode, 12.0f, 0.0f, name + " +12");
            checkShift (mode, -7.0f, 0.0f, name + " -7");
            checkShift (mode, 3.0f, 50.0f, name + " +3.5");
        }
    }

    void runFeedbackTest()
    {
        constexpr int burst = 8192;
        const auto input = [] (int64_t t) { return t < burst ? sine (t, 440.0) : 0.0f; };

        for (auto mode : { P::Mode::Live, P::Mode::HighQuality })
        {
            const juce::String name = mode == P::Mode::Live ? "Live" : "HQ";
            // Every pass through the engine has gone by once this much has.
            const size_t settled = (size_t) (burst + 2 * P::fftSize + 8000);
            const size_t end = settled + 4096;

            P dry;
            setup (dry, mode, 5.0f);
            const auto plain = renderShifter (dry, (int) end, input);
            expect (rms (plain[0], settled, end) < 1.0e-4f, name + ": no feedback, silent after the burst");

            P wet;
            wet.setParamValue (P::feedbackParamId, 0.7f);
            setup (wet, mode, 5.0f);
            const auto ringing = renderShifter (wet, (int) end, input);
            expect (rms (ringing[0], settled, end) > 1.0e-3f, name + ": feedback still rings");

            P hot;
            hot.setParamValue (P::feedbackParamId, P::maxFeedback);
            setup (hot, mode, 0.0f);
            const auto bounded = renderShifter (hot, 96000, [] (int64_t t) { return sine (t, 220.0); });
            float peak = 0.0f;
            for (auto v : bounded[0])
                peak = juce::jmax (peak, std::abs (v));
            expect (std::isfinite (peak) && peak < 8.0f, name + ": max feedback bounded, peak " + juce::String (peak));
        }
    }

    void runExtremeAndSwitchTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 3000.0) + 0.5f * sine (t, 60.0); };
        for (auto mode : { P::Mode::Live, P::Mode::HighQuality })
            for (float semis : { -P::maxSemitones, P::maxSemitones })
            {
                P p;
                p.setParamValue (P::windowParamId, P::minWindowMs);
                setup (p, mode, semis, semis > 0.0f ? P::maxCents : -P::maxCents);
                const auto out = renderShifter (p, 24000, input);
                bool finite = true;
                for (auto v : out[0])
                    finite = finite && std::isfinite (v) && std::abs (v) < 4.0f;
                expect (finite, "finite and bounded at " + juce::String (semis));
            }

        P p;
        setup (p, P::Mode::HighQuality, 4.0f);
        renderShifter (p, 8192, [] (int64_t t) { return sine (t, 440.0); });
        p.setParamValue (P::modeParamId, (float) P::Mode::Live);
        const auto after = renderShifter (p, 4096, [] (int64_t t) { return sine (t, 440.0); });
        expectEquals (after[0][0], 0.0f, "first sample after a switch is faded out");
        expect (rms (after[0], (size_t) P::modeFadeSamples + 2048, after[0].size()) > 0.1f, "then the new engine plays");
    }

    void runGraphLatencyTest()
    {
        ProjectController controller;
        const auto node = controller.addNode (NodeKind::PitchShifter, {});
        const auto output = controller.addNode (NodeKind::Output, {});
        expect (controller.connectEdge (node, 2, output, 1) != invalidEdgeId);

        auto& graph = controller.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        expectEquals (graph.getLatencySamples(), P::fftSize, "default HQ");

        controller.setParam (node, P::modeParamId, (float) P::Mode::Live);
        expectEquals (graph.getLatencySamples(), 0, "Live after the change");

        controller.undo (sampleRate, blockSize);
        expectEquals (graph.getLatencySamples(), P::fftSize, "undo restores HQ");

        graph.releaseResources();
    }
};

static PitchShifterProcessorTests pitchShifterProcessorTests;

} // namespace loom
