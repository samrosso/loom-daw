#include "SaturationProcessor.h"
#include "../Graph/Render/LoomProcessorGraph.h"

#include "../App/ProjectController.h"

#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include <cmath>
#include <functional>

namespace loom
{

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;

    using P = SaturationProcessor;
    using Mode = SaturationProcessor::Mode;

    // Params that colour the output in ways a test about something else
    // does not want: Auto Gain off, everything else at its default.
    void neutral (P& p)
    {
        p.setParamValue (P::autoGainParamId, 0.0f);
    }

    // Runs `numBlocks` blocks of a per-sample generator through `p`, Key In
    // silent unless `key` is given. `sink` sees every output frame.
    void runThrough (P& p, int numBlocks, const std::function<float (int64_t n, int ch)>& source,
                 const std::function<void (int64_t n, float l, float r)>& sink,
                 const std::function<float (int64_t n)>& key = {},
                 const std::function<void (int block)>& beforeBlock = {})
    {
        juce::AudioBuffer<float> buffer (4, blockSize);
        juce::MidiBuffer midi;
        int64_t n0 = 0;
        for (int b = 0; b < numBlocks; ++b)
        {
            if (beforeBlock)
                beforeBlock (b);

            buffer.clear();
            for (int i = 0; i < blockSize; ++i)
            {
                buffer.setSample (0, i, source (n0 + i, 0));
                buffer.setSample (1, i, source (n0 + i, 1));
                if (key)
                {
                    buffer.setSample (2, i, key (n0 + i));
                    buffer.setSample (3, i, key (n0 + i));
                }
            }

            p.processBlock (buffer, midi);

            for (int i = 0; i < blockSize; ++i)
                sink (n0 + i, buffer.getSample (0, i), buffer.getSample (1, i));
            n0 += blockSize;
        }
    }

    float sine (int64_t n, double freq, float amplitude)
    {
        return amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * freq * (double) n / sampleRate);
    }

    struct Stats
    {
        double sumSquares = 0.0;
        int64_t count = 0;
        float maxAbs = 0.0f;
        float maxJump = 0.0f;
        bool finite = true;
        float last = 0.0f;
        bool haveLast = false;

        void add (float v)
        {
            if (! std::isfinite (v))
                finite = false;
            sumSquares += (double) v * (double) v;
            ++count;
            maxAbs = juce::jmax (maxAbs, std::abs (v));
            if (haveLast)
                maxJump = juce::jmax (maxJump, std::abs (v - last));
            last = v;
            haveLast = true;
        }

        float rms() const { return count > 0 ? (float) std::sqrt (sumSquares / (double) count) : 0.0f; }
    };
}

class SaturationProcessorTests final : public juce::UnitTest
{
public:
    SaturationProcessorTests() : juce::UnitTest ("SaturationProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Mix 0 with FIR: output equals input delayed by the reported latency");
        runDryFirTest();

        beginTest ("Every mode at +-10 input and +48 dB drive: bounded, finite");
        runBoundedTest();

        beginTest ("Bias 0.8: output DC under -60 dBFS after one second");
        runBiasDcTest();

        beginTest ("Morph 0 is pure Mode A, Morph 1 is pure Mode B");
        runMorphTest();

        beginTest ("Mode switch crossfades: no jump above the steady-state slew");
        runModeSwitchTest();

        beginTest ("Oversampling switch while running: finite, faded, no jump");
        runEngineSwitchTest();

        beginTest ("Latency per factor and filter, graph total follows setParam");
        runLatencyTest();

        beginTest ("Dynamics follows the main input unwired, Key In when wired");
        runKeyInTest();

        beginTest ("Feedback 0.95 in every mode stays bounded over 10 s of noise");
        runFeedbackStabilityTest();

    }

private:
    void runDryFirTest()
    {
        for (int os = 1; os <= P::maxOversamplingIndex; ++os)
        {
            P p;
            p.setParamValue (P::mixParamId, 0.0f);
            p.setParamValue (P::oversamplingParamId, (float) os);
            p.setParamValue (P::osFilterParamId, 1.0f);
            p.prepareToPlay (sampleRate, blockSize);
            const auto latency = p.getLatencySamples();
            expect (latency > 0, "FIR reports latency at OS index " + juce::String (os));

            int mismatches = 0;
            runThrough (p, 8, [] (int64_t n, int) { return sine (n, 440.0, 0.5f); },
                    [&] (int64_t n, float l, float)
                    {
                        const float expected = n >= latency ? sine (n - latency, 440.0, 0.5f) : 0.0f;
                        if (l != expected)
                            ++mismatches;
                    });
            expectEquals (mismatches, 0, "pure delay at OS index " + juce::String (os));
        }
    }

    void runBoundedTest()
    {
        for (int mode = 0; mode < P::modeCount; ++mode)
        {
            for (const float level : { 10.0f, -10.0f })
            {
                P p;
                p.setParamValue (P::modeAParamId, (float) mode);
                p.setParamValue (P::driveParamId, 48.0f);
                p.prepareToPlay (sampleRate, blockSize);

                Stats stats;
                runThrough (p, 20, [level] (int64_t n, int) { return level * (0.5f + 0.5f * sine (n, 110.0, 1.0f)); },
                        [&] (int64_t, float l, float r) { stats.add (l); stats.add (r); });
                expect (stats.finite, "finite, mode " + juce::String (mode));
                expect (stats.maxAbs < 64.0f, "bounded, mode " + juce::String (mode) + ": " + juce::String (stats.maxAbs));
            }

            // The pure shaper itself: inside [-1, 1] and never NaN.
            for (const float x : { -1.0e30f, -1.0e4f, -10.0f, -1.0f, 0.0f, 0.3f, 1.0f, 10.0f, 1.0e4f, 1.0e30f,
                                   std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() })
            {
                for (const float s : { 0.0f, 0.5f, 1.0f })
                {
                    const float y = P::shape ((Mode) mode, x, s, nullptr);
                    expect (std::isfinite (y) && std::abs (y) <= 1.0f, "shape bounded, mode " + juce::String (mode));
                }
            }
        }
    }

    void runBiasDcTest()
    {
        for (const auto mode : { Mode::Soft, Mode::Tube, Mode::Rectify, Mode::Fuzz })
        {
            P p;
            neutral (p);
            p.setParamValue (P::modeAParamId, (float) mode);
            p.setParamValue (P::biasParamId, 0.8f);
            p.prepareToPlay (sampleRate, blockSize);

            const int blocks = (int) (sampleRate / blockSize) + 10;
            double sum = 0.0;
            int64_t count = 0;
            runThrough (p, blocks, [] (int64_t n, int) { return sine (n, 200.0, 0.5f); },
                    [&] (int64_t n, float l, float)
                    {
                        // The last 0.1 s, a whole number of 200 Hz cycles.
                        if (n >= (int64_t) blocks * blockSize - 4800)
                        {
                            sum += l;
                            ++count;
                        }
                    });
            const auto dc = std::abs (sum / (double) count);
            expect (dc < 0.001, "DC " + juce::String (dc) + " in mode " + juce::String ((int) mode));
        }
    }

    void runMorphTest()
    {
        const auto run = [] (Mode a, Mode b, float morph, float shapeA, float shapeB)
        {
            std::vector<float> out;
            P p;
            p.setParamValue (P::modeAParamId, (float) a);
            p.setParamValue (P::modeBParamId, (float) b);
            p.setParamValue (P::morphParamId, morph);
            p.setParamValue (P::shapeAParamId, shapeA);
            p.setParamValue (P::shapeBParamId, shapeB);
            p.prepareToPlay (sampleRate, blockSize);
            runThrough (p, 6, [] (int64_t n, int) { return sine (n, 300.0, 0.6f); },
                    [&] (int64_t, float l, float) { out.push_back (l); });
            return out;
        };

        expect (run (Mode::Tube, Mode::Fold, 0.0f, 0.3f, 0.8f) == run (Mode::Tube, Mode::Crush, 0.0f, 0.3f, 0.1f),
                "Morph 0: Mode B and Shape B play no part");
        expect (run (Mode::Soft, Mode::Fold, 1.0f, 0.2f, 0.7f) == run (Mode::Fold, Mode::Hard, 0.0f, 0.7f, 0.1f),
                "Morph 1 equals Mode B alone");
    }

    // The largest sample-to-sample step of a 220 Hz sine through Mode
    // `before` then `after`, with the switch landing at block 6.
    float switchJump (Mode before, Mode after, float& steadyJump)
    {
        P p;
        neutral (p);
        p.setParamValue (P::modeAParamId, (float) before);
        p.prepareToPlay (sampleRate, blockSize);

        // Jumps measured against the previous output sample, whichever
        // region it fell in, so the step into the crossfade counts too.
        float steadyMax = 0.0f, duringMax = 0.0f, last = 0.0f;
        runThrough (p, 20, [] (int64_t n, int) { return sine (n, 220.0, 0.5f); },
                [&] (int64_t n, float l, float)
                {
                    const int64_t switchAt = 6 * blockSize;
                    const float jump = std::abs (l - last);
                    last = l;
                    if (n < 1000)
                        return;   // startup
                    if (n >= switchAt && n < switchAt + 4800)
                        duringMax = juce::jmax (duringMax, jump);
                    else
                        steadyMax = juce::jmax (steadyMax, jump);
                },
                {},
                [&] (int block)
                {
                    if (block == 6)
                        p.setParamValue (P::modeAParamId, (float) after);
                });
        steadyJump = steadyMax;
        return duringMax;
    }

    void runModeSwitchTest()
    {
        for (const auto& pair : { std::pair { Mode::Soft, Mode::Crush }, std::pair { Mode::Hard, Mode::Rectify },
                                  std::pair { Mode::SineFold, Mode::Tube } })
        {
            float steady = 0.0f;
            const float during = switchJump (pair.first, pair.second, steady);
            expect (during <= steady * 1.25f + 1.0e-3f,
                    "switch " + juce::String ((int) pair.first) + " -> " + juce::String ((int) pair.second)
                        + ": " + juce::String (during) + " vs steady " + juce::String (steady));
        }
    }

    void runEngineSwitchTest()
    {
        P p;
        neutral (p);
        p.setParamValue (P::modeAParamId, (float) Mode::Soft);
        p.setParamValue (P::driveParamId, 6.0f);
        p.prepareToPlay (sampleRate, blockSize);

        // Off -> 4x IIR -> 16x FIR -> 2x FIR -> Off, one change every 4 blocks.
        const std::array<std::pair<int, int>, 4> steps { { { 2, 0 }, { 4, 1 }, { 1, 1 }, { 0, 0 } } };
        Stats stats, steady;
        int silentRun = 0, longestSilent = 0;
        runThrough (p, 24, [] (int64_t n, int) { return sine (n, 220.0, 0.5f); },
                [&] (int64_t n, float l, float)
                {
                    stats.add (l);
                    if (n < 4 * blockSize && n > 1000)
                        steady.add (l);
                    silentRun = l == 0.0f ? silentRun + 1 : 0;
                    longestSilent = juce::jmax (longestSilent, silentRun);
                },
                {},
                [&] (int block)
                {
                    if (block >= 4 && block % 4 == 0 && block / 4 - 1 < (int) steps.size())
                    {
                        const auto& s = steps[(size_t) (block / 4 - 1)];
                        p.setParamValue (P::oversamplingParamId, (float) s.first);
                        p.setParamValue (P::osFilterParamId, (float) s.second);
                    }
                });

        expect (stats.finite, "finite through every swap");
        expect (stats.maxJump <= steady.maxJump * 1.5f + 1.0e-3f,
                "no click: " + juce::String (stats.maxJump) + " vs steady " + juce::String (steady.maxJump));
        // A swap is a 2 ms fade out, a hold while the fresh engine refills,
        // and a 2 ms fade in: never a whole block of silence.
        expect (longestSilent <= P::latencyFor (4, 1) + 18, "silent run " + juce::String (longestSilent));
    }

    void runLatencyTest()
    {
        for (int os = 0; os <= P::maxOversamplingIndex; ++os)
        {
            expectEquals (P::latencyFor (os, 0), 0, "IIR reports 0");

            int expected = 0;
            if (os > 0)
            {
                juce::dsp::Oversampling<float> engine (2, (size_t) os,
                                                       juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple, true, true);
                engine.initProcessing (blockSize);
                expected = (int) std::lround (engine.getLatencyInSamples());
                expect (expected > 0);
            }
            expectEquals (P::latencyFor (os, 1), expected, "FIR at OS index " + juce::String (os));
        }

        ProjectController controller;
        const auto node = controller.addNode (NodeKind::Saturation, {});
        const auto output = controller.addNode (NodeKind::Output, {});
        expect (controller.connectEdge (node, P::audioOutPortId, output, 1) != invalidEdgeId);

        auto& graph = controller.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        expectEquals (graph.getLatencySamples(), 0, "default 4x IIR");

        controller.setParam (node, P::osFilterParamId, 1.0f);
        expectEquals (graph.getLatencySamples(), P::latencyFor (2, 1), "4x FIR after the filter change");

        controller.setParam (node, P::oversamplingParamId, 4.0f);
        expectEquals (graph.getLatencySamples(), P::latencyFor (4, 1), "16x FIR after the factor change");

        controller.undo (sampleRate, blockSize);
        expectEquals (graph.getLatencySamples(), P::latencyFor (2, 1), "undo restores 4x FIR");

        graph.releaseResources();
    }

    float keyedRms (float dynamics, bool loudKey, bool wired)
    {
        P p;
        p.setKeyInputWired (wired);
        neutral (p);
        p.setParamValue (P::modeAParamId, (float) Mode::Soft);
        p.setParamValue (P::driveParamId, 0.0f);
        p.setParamValue (P::dynamicsParamId, dynamics);
        p.setParamValue (P::oversamplingParamId, 0.0f);
        p.prepareToPlay (sampleRate, blockSize);

        Stats stats;
        runThrough (p, 20, [] (int64_t n, int) { return sine (n, 300.0, 0.05f); },
                [&] (int64_t n, float l, float) { if (n > 4 * blockSize) stats.add (l); },
                loudKey ? std::function<float (int64_t)> ([] (int64_t n) { return sine (n, 80.0, 1.0f); })
                        : std::function<float (int64_t)> ([] (int64_t) { return 0.0f; }));
        return stats.rms();
    }

    void runKeyInTest()
    {
        const auto flat = keyedRms (0.0f, false, false);
        const auto selfKeyed = keyedRms (1.0f, false, false);
        const auto keyed = keyedRms (1.0f, true, true);
        expect (selfKeyed > flat * 1.5f, "Dynamics lifts drive from the main input: "
                                         + juce::String (selfKeyed) + " vs " + juce::String (flat));
        expect (keyed > selfKeyed * 1.5f, "a loud Key In drives harder than the quiet main input: "
                                          + juce::String (keyed) + " vs " + juce::String (selfKeyed));
        expect (keyedRms (0.0f, true, true) == flat, "with Dynamics at 0, Key In changes nothing");

        // Wired but silent: the key reads as silence, not as the main input.
        const auto silentKey = keyedRms (1.0f, false, true);
        expect (silentKey < selfKeyed / 1.5f, "a wired, silent Key In must not fall back to the main input: "
                                              + juce::String (silentKey) + " vs " + juce::String (selfKeyed));

        // Unwired, a loud key bus is ignored.
        expect (keyedRms (1.0f, true, false) == selfKeyed, "an unwired Key In bus is ignored");
    }

    void runFeedbackStabilityTest()
    {
        const int blocks = (int) (10.0 * sampleRate / blockSize);
        for (int mode = 0; mode < P::modeCount; ++mode)
        {
            P p;
            p.setParamValue (P::modeAParamId, (float) mode);
            p.setParamValue (P::feedbackParamId, 0.95f);
            p.setParamValue (P::driveParamId, 24.0f);
            p.prepareToPlay (sampleRate, blockSize);

            juce::Random rng (77 + mode);
            Stats stats;
            runThrough (p, blocks, [&rng] (int64_t, int) { return rng.nextFloat() * 2.0f - 1.0f; },
                    [&] (int64_t, float l, float r) { stats.add (l); stats.add (r); });
            expect (stats.finite && stats.maxAbs < 64.0f,
                    "mode " + juce::String (mode) + " peak " + juce::String (stats.maxAbs));
        }
    }

};

static SaturationProcessorTests saturationProcessorTests;

} // namespace loom
