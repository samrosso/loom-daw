#include "ChorusProcessor.h"
#include "FlangerProcessor.h"
#include "ModFxLfo.h"
#include "PhaserProcessor.h"

#include "../App/ProjectController.h"
#include "../Persistence/ProjectState.h"
#include "../Persistence/ProjectStateIds.h"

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

    struct TestPlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };

    float sine (int64_t t, double hz)
    {
        return 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) t / sampleRate);
    }

    // Runs `numSamples` through `processor` in whole blocks, both channels
    // from `left` / `right` (right defaults to left), and returns the
    // output as two vectors.
    std::array<std::vector<float>, 2> renderFx (juce::AudioProcessor& processor, int numSamples,
                                              const std::function<float (int64_t)>& left,
                                              const std::function<float (int64_t)>& right = {})
    {
        std::array<std::vector<float>, 2> out;
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        for (int64_t start = 0; start < numSamples; start += blockSize)
        {
            const int n = (int) juce::jmin ((int64_t) blockSize, numSamples - start);
            buffer.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i)
            {
                const auto t = start + i;
                buffer.setSample (0, i, left (t));
                buffer.setSample (1, i, right ? right (t) : left (t));
            }
            processor.processBlock (buffer, midi);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                    out[(size_t) ch].push_back (buffer.getSample (ch, i));
        }
        return out;
    }

    float rms (const std::vector<float>& v, size_t from)
    {
        double sum = 0.0;
        for (size_t i = from; i < v.size(); ++i)
            sum += (double) v[i] * v[i];
        return v.size() > from ? (float) std::sqrt (sum / (double) (v.size() - from)) : 0.0f;
    }
}

class ModFxTests final : public juce::UnitTest
{
public:
    void runPhaserStageWakeTest()
    {
        PhaserProcessor phaser;
        phaser.prepareToPlay (sampleRate, blockSize);
        phaser.setParamValue (PhaserProcessor::depthParamId, 0.0f);
        phaser.setParamValue (PhaserProcessor::feedbackParamId, 0.0f);
        phaser.setParamValue (PhaserProcessor::mixParamId, 1.0f);
        phaser.setParamValue (PhaserProcessor::stagesParamId, (float) PhaserProcessor::maxStagesIndex);

        // Load all 12 stages with a loud tone.
        renderFx (phaser, blockSize * 20, [] (int64_t t) { return sine (t, 300.0); });

        // Two stages over silence until those two have rung out.
        phaser.setParamValue (PhaserProcessor::stagesParamId, 0.0f);
        renderFx (phaser, blockSize * 20, [] (int64_t) { return 0.0f; });

        // Back to 12 over silence: the woken stages must add nothing.
        phaser.setParamValue (PhaserProcessor::stagesParamId, (float) PhaserProcessor::maxStagesIndex);
        const auto out = renderFx (phaser, blockSize, [] (int64_t) { return 0.0f; });
        float peak = 0.0f;
        for (const auto& channel : out)
            for (const auto v : channel)
                peak = juce::jmax (peak, std::abs (v));
        expect (peak < 1.0e-6f, "silence stays silent after a Stages increase, peak " + juce::String (peak));
    }

    // One word, so test.ps1 -Filter can name it (Main.cpp splits on spaces).
    ModFxTests() : juce::UnitTest ("ModFx", "Nodes") {}

    void runTest() override
    {
        beginTest ("ModFxLfo: free Rate increment, synced lock to ppq, re-lock on a jump, free-runs while stopped");
        runLfoTest();

        beginTest ("Phaser: Mix 0 is the dry signal exactly, Mix 1 keeps an allpass chain's level");
        runPhaserLevelTest();

        beginTest ("Phaser: two stages at a fixed Freq cancel a sine at that Freq");
        runPhaserNotchTest();

        beginTest ("Phaser: stages woken by a Stages increase start clean, not with a stale tail");
        runPhaserStageWakeTest();

        beginTest ("Flanger: Mix 0 is dry, Depth 0 Mix 1 is a pure Delay, the comb cancels sr/(2d)");
        runFlangerDelayTest();

        beginTest ("Chorus: Mix 0 is dry, Depth 0 is a pure Delay, Feedback keeps juce::dsp::Chorus's sign");
        runChorusDelayTest();

        beginTest ("Chorus: Stereo 0 sweeps both channels alike, Stereo 0.5 splits them");
        runChorusStereoTest();

        beginTest ("Chorus: an M11 save gets Sync, synced Rate, Delay and Stereo at their legacy values");
        runChorusMigrationTest();
    }

private:
    void runLfoTest()
    {
        ModFxLfo lfo;
        lfo.prepare (sampleRate);
        expectWithinAbsoluteError (lfo.beginBlock (nullptr, blockSize, false, 2.0f, 4.0f), 2.0 / sampleRate, 1.0e-12);

        // No play head: synced falls back to 120 BPM. 4 beats = 2 s cycle.
        expectWithinAbsoluteError (lfo.beginBlock (nullptr, blockSize, true, 2.0f, 4.0f), 0.5 / sampleRate, 1.0e-12);

        TestPlayHead head;
        head.info.setBpm (90.0);
        head.info.setIsPlaying (true);
        head.info.setPpqPosition (2.0);
        head.info.setTimeInSamples (0);

        lfo.prepare (sampleRate);
        const double inc = lfo.beginBlock (&head, blockSize, true, 1.0f, 4.0f);
        expectWithinAbsoluteError (inc, (90.0 / 60.0 / 4.0) / sampleRate, 1.0e-12);
        expectWithinAbsoluteError (lfo.getPhase(), 0.5, 1.0e-9, "ppq 2 of a 4-beat cycle is half way");

        for (int i = 0; i < blockSize; ++i)
            lfo.next (inc);
        const double afterBlock = lfo.getPhase();

        // Continuous next block: no re-lock, phase keeps integrating.
        head.info.setTimeInSamples (blockSize);
        head.info.setPpqPosition (9.0);   // ignored, not a jump
        lfo.beginBlock (&head, blockSize, true, 1.0f, 4.0f);
        expectWithinAbsoluteError (lfo.getPhase(), afterBlock, 1.0e-9, "no re-lock without a jump");

        // A seek: re-lock to the new ppq.
        head.info.setTimeInSamples (100000);
        head.info.setPpqPosition (3.0);
        lfo.beginBlock (&head, blockSize, true, 1.0f, 4.0f);
        expectWithinAbsoluteError (lfo.getPhase(), 0.75, 1.0e-9, "a jump re-locks");

        // Stopped: phase keeps moving, it is not pinned to 0.
        head.info.setIsPlaying (false);
        const double stoppedInc = lfo.beginBlock (&head, blockSize, true, 1.0f, 4.0f);
        const double before = lfo.getPhase();
        lfo.next (stoppedInc);
        expect (lfo.getPhase() > before, "free-runs while stopped");
    }

    void runPhaserLevelTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 440.0); };
        {
            PhaserProcessor phaser;
            phaser.setParamValue (PhaserProcessor::mixParamId, 0.0f);
            phaser.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (phaser, blockSize * 4, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[0].size(); ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (out[0][i] - input ((int64_t) i)));
            expectEquals (maxDiff, 0.0f, "Mix 0 is bit-exact dry");
        }
        {
            PhaserProcessor phaser;
            phaser.setParamValue (PhaserProcessor::mixParamId, 1.0f);
            phaser.setParamValue (PhaserProcessor::feedbackParamId, 0.0f);
            phaser.setParamValue (PhaserProcessor::stagesParamId, (float) PhaserProcessor::maxStagesIndex);
            phaser.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (phaser, (int) sampleRate, input);
            expectWithinAbsoluteError (rms (out[0], 4800), 0.5f / std::sqrt (2.0f), 0.01f,
                                       "an allpass chain keeps the level while it sweeps");
        }
    }

    void runPhaserNotchTest()
    {
        PhaserProcessor phaser;
        phaser.setParamValue (PhaserProcessor::depthParamId, 0.0f);
        phaser.setParamValue (PhaserProcessor::freqParamId, 1000.0f);
        phaser.setParamValue (PhaserProcessor::feedbackParamId, 0.0f);
        phaser.setParamValue (PhaserProcessor::stagesParamId, 0.0f);   // 2 stages
        phaser.setParamValue (PhaserProcessor::mixParamId, 0.5f);
        phaser.prepareToPlay (sampleRate, blockSize);

        const auto at = renderFx (phaser, 24000, [] (int64_t t) { return sine (t, 1000.0); });
        expect (rms (at[0], 4800) < 0.002f, "two stages are -180 degrees at Freq: a full notch");

        phaser.prepareToPlay (sampleRate, blockSize);
        const auto off = renderFx (phaser, 24000, [] (int64_t t) { return sine (t, 100.0); });
        expect (rms (off[0], 4800) > 0.3f, "far below Freq passes");

        expectWithinAbsoluteError (PhaserProcessor::allpassCoefficient ((float) (sampleRate / 4.0), sampleRate), 0.0f, 1.0e-6f,
                                   "fs/4 break frequency is coefficient 0");
    }

    void runFlangerDelayTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 440.0); };
        {
            FlangerProcessor flanger;
            flanger.setParamValue (FlangerProcessor::mixParamId, 0.0f);
            flanger.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (flanger, blockSize * 4, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[0].size(); ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (out[0][i] - input ((int64_t) i)));
            expectEquals (maxDiff, 0.0f, "Mix 0 is bit-exact dry");
        }

        // 1 ms at 48 kHz = 48 samples, an integer delay: the Hermite read
        // returns the stored sample exactly.
        constexpr int delaySamples = 48;
        {
            FlangerProcessor flanger;
            flanger.setParamValue (FlangerProcessor::depthParamId, 0.0f);
            flanger.setParamValue (FlangerProcessor::delayParamId, 1.0f);
            flanger.setParamValue (FlangerProcessor::feedbackParamId, 0.0f);
            flanger.setParamValue (FlangerProcessor::mixParamId, 1.0f);
            flanger.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (flanger, blockSize, [] (int64_t t) { return t == 0 ? 1.0f : 0.0f; });
            expectWithinAbsoluteError (out[0][(size_t) delaySamples], 1.0f, 1.0e-5f, "the impulse comes out 1 ms later");
            float elsewhere = 0.0f;
            for (size_t i = 0; i < out[0].size(); ++i)
                if (i != (size_t) delaySamples)
                    elsewhere = juce::jmax (elsewhere, std::abs (out[0][i]));
            expect (elsewhere < 1.0e-5f, "and nowhere else");
        }
        {
            FlangerProcessor flanger;
            flanger.setParamValue (FlangerProcessor::depthParamId, 0.0f);
            flanger.setParamValue (FlangerProcessor::delayParamId, 1.0f);
            flanger.setParamValue (FlangerProcessor::feedbackParamId, 0.0f);
            flanger.setParamValue (FlangerProcessor::mixParamId, 0.5f);
            flanger.prepareToPlay (sampleRate, blockSize);
            const double notchHz = sampleRate / (2.0 * delaySamples);
            const auto out = renderFx (flanger, 24000, [notchHz] (int64_t t) { return sine (t, notchHz); });
            expect (rms (out[0], 4800) < 1.0e-4f, "half a cycle of delay cancels against dry");
        }
    }

    void runChorusDelayTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 440.0); };
        {
            ChorusProcessor chorus;
            chorus.setParamValue (ChorusProcessor::mixParamId, 0.0f);
            chorus.setParamValue (ChorusProcessor::stereoParamId, 0.5f);
            chorus.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (chorus, blockSize * 4, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[1].size(); ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (out[1][i] - input ((int64_t) i)));
            expectEquals (maxDiff, 0.0f, "Mix 0 is bit-exact dry");
        }

        // The legacy 7 ms centre is 336 samples at 48 kHz, an integer delay,
        // so the Hermite read and JUCE's linear one both return it exactly.
        constexpr int delaySamples = 336;
        const auto impulse = [] (int64_t t) { return t == 0 ? 1.0f : 0.0f; };
        ChorusProcessor chorus;
        chorus.setParamValue (ChorusProcessor::depthParamId, 0.0f);
        chorus.setParamValue (ChorusProcessor::feedbackParamId, 0.5f);
        chorus.setParamValue (ChorusProcessor::mixParamId, 1.0f);
        chorus.prepareToPlay (sampleRate, blockSize);
        const auto out = renderFx (chorus, blockSize * 2, impulse);
        expectWithinAbsoluteError (out[0][(size_t) delaySamples], 1.0f, 1.0e-5f, "the impulse comes out at Delay");
        expectWithinAbsoluteError (out[0][(size_t) (2 * delaySamples)], -0.5f, 1.0e-5f,
                                   "positive Feedback returns the echo inverted");

        // The same settings through the class this node used to wrap. Its
        // loop carries one extra sample, so its second echo is one later.
        juce::dsp::Chorus<float> legacy;
        legacy.setDepth (0.0f);
        legacy.setFeedback (0.5f);
        legacy.setMix (1.0f);
        legacy.prepare ({ sampleRate, (juce::uint32) blockSize, 2 });
        juce::AudioBuffer<float> buffer (2, blockSize);
        std::vector<float> legacyOut;
        for (int start = 0; start < blockSize * 2; start += blockSize)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (ch, i, impulse (start + i));
            juce::dsp::AudioBlock<float> block (buffer);
            legacy.process (juce::dsp::ProcessContextReplacing<float> (block));
            for (int i = 0; i < blockSize; ++i)
                legacyOut.push_back (buffer.getSample (0, i));
        }
        expectWithinAbsoluteError (legacyOut[(size_t) delaySamples], out[0][(size_t) delaySamples], 1.0e-5f,
                                   "same first echo as juce::dsp::Chorus");
        expectWithinAbsoluteError (legacyOut[(size_t) (2 * delaySamples + 1)], out[0][(size_t) (2 * delaySamples)], 1.0e-5f,
                                   "same second echo, same sign, as juce::dsp::Chorus");
    }

    void runChorusStereoTest()
    {
        const auto input = [] (int64_t t) { return sine (t, 440.0); };
        const auto channelDiff = [&] (float stereo)
        {
            ChorusProcessor chorus;
            chorus.setParamValue (ChorusProcessor::depthParamId, 0.5f);
            chorus.setParamValue (ChorusProcessor::rateParamId, 2.0f);
            chorus.setParamValue (ChorusProcessor::stereoParamId, stereo);
            chorus.setParamValue (ChorusProcessor::mixParamId, 1.0f);
            chorus.prepareToPlay (sampleRate, blockSize);
            const auto out = renderFx (chorus, 24000, input);
            float maxDiff = 0.0f;
            for (size_t i = 0; i < out[0].size(); ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (out[0][i] - out[1][i]));
            return maxDiff;
        };
        expectEquals (channelDiff (0.0f), 0.0f, "one LFO for both channels, like the old node");
        expect (channelDiff (0.5f) > 0.1f, "opposite sweeps differ");
    }

    void runChorusMigrationTest()
    {
        // A Chorus as the juce::dsp::Chorus build saved it: params 1..4.
        NodeDescriptor old;
        old.id = 1;
        old.kind = NodeKind::Chorus;
        old.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        old.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        for (auto p : ChorusProcessor::makeParams())
            if (p.id <= ChorusProcessor::mixParamId)
                old.params.push_back (p);

        ProjectState saved;
        saved.addNode (old);
        auto tree = juce::ValueTree::fromXml (saved.toXmlString());
        expectEquals (ProjectState::migrateLegacyParams (tree), 4, "four params are appended");
        expectEquals (ProjectState::migrateLegacyParams (tree), 0, "a second pass is a no-op");

        NodeDescriptor loaded;
        for (const auto& child : tree)
            if (child.hasType (VT::Node))
                if (const auto d = ProjectState::nodeDescriptorFromValueTree (child); d.kind == NodeKind::Chorus)
                    loaded = d;

        const auto valueOf = [&loaded] (uint32_t id)
        {
            for (const auto& p : loaded.params)
                if (p.id == id)
                    return p.defaultValue;
            return -1.0f;
        };
        expectEquals (valueOf (ChorusProcessor::syncParamId), 0.0f, "free-running, as before");
        expectEquals (valueOf (ChorusProcessor::delayParamId), 7.0f, "JUCE's 7 ms centre");
        expectEquals (valueOf (ChorusProcessor::stereoParamId), 0.0f, "one LFO for both channels");
        expectEquals ((int) loaded.params.size(), (int) ChorusProcessor::makeParams().size(), "every param present");
    }
};

static ModFxTests modFxTests;

} // namespace loom
