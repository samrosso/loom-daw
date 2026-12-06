#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <atomic>
#include <vector>

namespace loom
{

/**
    dB range of a gain param. Everything is dB
    except the processor's linear smoother.
    silentAtMin makes the bottom gain 0.
*/
struct DecibelRange
{
    float minDb = -60.0f;
    float maxDb = 12.0f;
    bool silentAtMin = true;

    float toGain (float db) const noexcept
    {
        const auto clamped = juce::jlimit (minDb, maxDb, db);
        if (silentAtMin && clamped <= minDb)
            return 0.0f;
        return juce::Decibels::decibelsToGain (clamped, -200.0f);
    }
};

/**
    SmoothedValue that a router route can drive.
    Modes: 0 20 ms, 1 10 ms, 2 per-sample ramps.

    pushRamp, beginBlock, getNextValue: audio thread.
    setModulationMode, setTargetValue: message thread.
    Call beginBlock() before each sample loop.
*/
class ModulatableParam
{
public:
    ModulatableParam() = default;
    explicit ModulatableParam (float initialValue) : sv (initialValue) {}

    // Sizes ramp scratch. Snaps current to target.
    void prepare (double sampleRate, int maxBlockSize)
    {
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        rampScratch.assign ((size_t) juce::jmax (1, maxBlockSize), 0.0f);
        pendingCount = 0;
        rampThisBlock = 0;
        sampleCursor = 0;

        const int m = mode.load (std::memory_order_relaxed);
        sv.reset (currentSampleRate, m == 2 ? 0.0 : (m == 1 ? 0.01 : 0.02));
        appliedMode = m;
    }

    // Message thread.
    void setTargetValue (float v) noexcept { sv.setTargetValue (v); }
    void setCurrentAndTargetValue (float v) noexcept { sv.setCurrentAndTargetValue (v); }

    // Message thread. Smoothed as linear gain.
    void setTargetDecibels (float db, DecibelRange range) noexcept { sv.setTargetValue (range.toGain (db)); }

    // Message thread. 0, 1 or 2.
    void setModulationMode (int newMode) noexcept
    {
        mode.store (juce::jlimit (0, 2, newMode), std::memory_order_relaxed);
    }

    // Audio thread. Stages a per-sample curve.
    void pushRamp (const float* values, int numSamples) noexcept
    {
        if (values == nullptr || numSamples <= 0)
            return;

        const int n = juce::jmin (numSamples, (int) rampScratch.size());
        std::copy (values, values + n, rampScratch.begin());
        pendingCount = n;

        // Anchor for samples past n and later blocks.
        sv.setTargetValue (values[numSamples - 1]);
    }

    // Audio thread. dB samples become linear gain.
    void pushRampDecibels (const float* values, int numSamples, DecibelRange range) noexcept
    {
        if (values == nullptr || numSamples <= 0)
            return;

        const int n = juce::jmin (numSamples, (int) rampScratch.size());
        for (int i = 0; i < n; ++i)
            rampScratch[(size_t) i] = range.toGain (values[i]);
        pendingCount = n;

        sv.setTargetValue (range.toGain (values[numSamples - 1]));
    }

    // Audio thread, once per block.
    void beginBlock() noexcept
    {
        const int m = mode.load (std::memory_order_relaxed);
        if (m != appliedMode)
        {
            // reset() snaps the value, so restore it.
            const float cur = sv.getCurrentValue();
            const float tgt = sv.getTargetValue();
            sv.reset (currentSampleRate, m == 2 ? 0.0 : (m == 1 ? 0.01 : 0.02));
            sv.setCurrentAndTargetValue (cur);
            if (tgt != cur)
                sv.setTargetValue (tgt);
            appliedMode = m;
        }

        rampThisBlock = pendingCount;
        pendingCount = 0;
        sampleCursor = 0;
    }

    // Audio thread, per sample.
    float getNextValue() noexcept { return valueForSample (sampleCursor++); }

    // Audio thread. Like SmoothedValue::skip().
    void skip (int n) noexcept
    {
        // Settled: only the cursor would change.
        if (sampleCursor >= rampThisBlock && ! sv.isSmoothing())
        {
            sampleCursor += juce::jmax (0, n);
            return;
        }

        for (int i = 0; i < n; ++i)
            (void) valueForSample (sampleCursor++);
    }

    // Audio thread. Random access variant.
    float valueForSample (int i) noexcept
    {
        if (i >= 0 && i < rampThisBlock)
        {
            const float v = rampScratch[(size_t) i];
            sv.setCurrentAndTargetValue (v);   // keep sv in lock-step
            return v;
        }

        return sv.getNextValue();
    }

    // Audio thread. Ends the curve at `sampleIndex`.
    // A new target then takes over smoothly.
    void stopRampAt (int sampleIndex) noexcept { rampThisBlock = juce::jlimit (0, rampThisBlock, sampleIndex); }

    // Passthrough reads.
    float getCurrentValue() const noexcept { return sv.getCurrentValue(); }
    float getTargetValue() const noexcept  { return sv.getTargetValue(); }

    // Router-driven leading samples this block, 0 none.
    int rampSamplesThisBlock() const noexcept { return rampThisBlock; }

    // After beginBlock(): every sample this block equals getTargetValue().
    bool isSettled() const noexcept
    {
        return rampThisBlock == 0 && sv.getCurrentValue() == sv.getTargetValue();
    }

    int modulationMode() const noexcept { return mode.load (std::memory_order_relaxed); }

private:
    juce::SmoothedValue<float> sv { 0.0f };
    std::vector<float> rampScratch;   // audio-only after prepare()
    int pendingCount = 0;             // pushed, awaiting beginBlock()
    int rampThisBlock = 0;            // valid rampScratch samples
    int sampleCursor = 0;
    double currentSampleRate = 44100.0;
    int appliedMode = -1;             // audio-thread only
    std::atomic<int> mode { 0 };      // message writes, audio reads
};

} // namespace loom
