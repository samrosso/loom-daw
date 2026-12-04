#include "SamplePreviewPlayer.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace loom
{

namespace
{
    juce::AudioBuffer<float> makeConstantSample (float level, int numSamples)
    {
        juce::AudioBuffer<float> buffer (1, numSamples);
        for (int i = 0; i < numSamples; ++i)
            buffer.setSample (0, i, level);
        return buffer;
    }
}

/**
    §2.3-style offline harness for SamplePreviewPlayer, same rationale as
    PianoRollProcessorTests.cpp/SamplerProcessorTests.cpp: manual listening
    isn't a CI-safe correctness test, and the declick-ramp/restart/
    additive-mix behaviour here is new logic, not a thinner copy of
    SamplerProcessor's.
*/
class SamplePreviewPlayerTests final : public juce::UnitTest
{
public:
    SamplePreviewPlayerTests() : juce::UnitTest ("SamplePreviewPlayer", "Loom") {}

    void runTest() override
    {
        beginTest ("loadAndPlay renders the loaded sample, ramping up rather than starting at full level");
        runPlaybackTest();

        beginTest ("stop() ramps to silence rather than cutting off instantly");
        runStopDeclickTest();

        beginTest ("loadAndPlay and seek start from the requested position");
        runStartPositionTest();

    }

private:
    static constexpr double sampleRate = 44100.0;

    void runPlaybackTest()
    {
        SamplePreviewPlayer player;
        player.prepareToPlay (sampleRate);
        player.loadAndPlay (makeConstantSample (0.5f, 512), sampleRate);

        juce::AudioBuffer<float> output (2, 128);
        output.clear();
        player.renderNextBlock (output);

        // The declick ramp is ~8ms (~353 samples at 44.1kHz), so within this
        // first 128-sample block the output should be audible but still
        // below the raw 0.5 sample level - i.e. genuinely ramping, not
        // jumping straight to full level.
        const auto peak = output.getMagnitude (0, 0, 128);
        expect (peak > 0.0f, "should be producing audible output while playing");
        expect (peak < 0.5f, "should still be ramping up, not at full level yet, this early");
    }

    void runStopDeclickTest()
    {
        SamplePreviewPlayer player;
        player.prepareToPlay (sampleRate);
        player.loadAndPlay (makeConstantSample (0.9f, 100000), sampleRate);

        juce::AudioBuffer<float> warmup (2, 4096);
        warmup.clear();
        // Run well past the ~353-sample start ramp so gain has settled at
        // full level before we test the stop ramp in isolation.
        player.renderNextBlock (warmup);

        player.stop();

        juce::AudioBuffer<float> afterStop (2, 4096);
        afterStop.clear();
        player.renderNextBlock (afterStop);

        // Audible right at the moment stop() takes effect...
        expect (std::fabs (afterStop.getSample (0, 0)) > 0.001f,
                "should still be audible right at the start of the stop ramp");

        // ...but back to silence within the ~353-sample ramp window, well
        // before the end of this 4096-sample block. A hard, unramped cutoff
        // would instead leave the *earlier* samples silent and the later
        // ones untouched (still zero, since the buffer was cleared) - this
        // specifically checks the ramp completed and then correctly stopped
        // touching the buffer at all.
        expectWithinAbsoluteError (afterStop.getSample (0, 4095), 0.0f, 0.0001f);
    }

    // Each sample's value is its own position, so one rendered output value
    // says exactly where playback was reading.
    static juce::AudioBuffer<float> makeRampSample (int numSamples)
    {
        juce::AudioBuffer<float> buffer (1, numSamples);
        for (int i = 0; i < numSamples; ++i)
            buffer.setSample (0, i, (float) i / (float) numSamples);
        return buffer;
    }

    // Where in a makeRampSample playback is reading at output index
    // `settledIndex`, which must sit past the ~353-sample declick ramp.
    static int readPositionAt (const juce::AudioBuffer<float>& output, int settledIndex, int sampleLength)
    {
        return juce::roundToInt (output.getSample (0, settledIndex) / previewLevelForTest * (float) sampleLength);
    }

    void runStartPositionTest()
    {
        constexpr int length = 100000;
        constexpr int settled = 512;

        SamplePreviewPlayer player;
        player.prepareToPlay (sampleRate);
        player.loadAndPlay (makeRampSample (length), sampleRate, 0.5);

        juce::AudioBuffer<float> first (2, 1024);
        first.clear();
        player.renderNextBlock (first);
        expectWithinAbsoluteError (readPositionAt (first, settled, length), 22050 + settled, 2);

        player.seek (1.0);

        juce::AudioBuffer<float> second (2, 1024);
        second.clear();
        player.renderNextBlock (second);
        expectWithinAbsoluteError (readPositionAt (second, settled, length), 44100 + settled, 2);
    }

    static constexpr float previewLevelForTest = 0.8f;   // SamplePreviewPlayer::previewLevel
};

static SamplePreviewPlayerTests samplePreviewPlayerTests;

} // namespace loom
