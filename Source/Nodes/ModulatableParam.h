#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <atomic>
#include <vector>

namespace loom
{

/**
    The dB range of a dB-valued gain param. The descriptor, the knob, the
    project file and every modulation sample are all in dB; only the
    processor's own smoother runs on linear gain, converted once here.
    With silentAtMin, the range's bottom stop is true silence (gain 0)
    rather than a very quiet -60 dB, the same rule ResamplerPlayback's Play
    Gain already applies.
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
    A juce::SmoothedValue<float> wrapper that a ModulationRouter route can
    drive per-sample and de-smooth, without changing behaviour for an
    un-modulated parameter.

    Three modulation modes, set from the message thread via
    setModulationMode() (ParameterizedNode::setParamModulated forwards to it)
    and reconciled on the audio thread in beginBlock():

      0  Unmodulated  - identical to a bare juce::SmoothedValue: 20 ms ramp,
                        getNextValue() returns the smoothed value.
      1  LowQuality   - still smoothed, but at 10 ms, so a per-block
                        modulation step settles faster.
      2  HighQuality  - 0 ms ramp (setTargetValue snaps); when the router
                        publishes a genuine per-sample curve via pushRamp(),
                        getNextValue() returns that curve sample-for-sample.

    Migration from a plain juce::SmoothedValue<float> member:
      - construct with the same initial value
      - prepareToPlay:  sv.reset(sr, 0.02)  ->  param.prepare(sr, maxBlock)
      - processBlock:    add one param.beginBlock() before the sample loop
      - keep every getNextValue() / getCurrentValue() / setTargetValue() call
      - add a setParamValueRamp() case  -> param.pushRamp(values, n)
      - add a setParamModulated() case  -> param.setModulationMode(mode)

    pushRamp / beginBlock / getNextValue / valueForSample run on the audio
    thread only. setModulationMode / setTargetValue run on the message
    thread, the same single-writer contract juce::SmoothedValue already
    lives under across this codebase.
*/
class ModulatableParam
{
public:
    ModulatableParam() = default;
    explicit ModulatableParam (float initialValue) : sv (initialValue) {}

    // Sizes the per-sample ramp scratch and seeds the ramp length for the
    // current mode. maxBlockSize is JUCE's largest expected block. Same
    // "snap current to target" behaviour as a bare juce::SmoothedValue::
    // reset (sr, seconds) - no value-preserving dance here, that is only
    // needed for a mode change mid-playback (see beginBlock()).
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

    // Message thread. The ordinary "knob moved" path - unchanged semantics.
    void setTargetValue (float v) noexcept { sv.setTargetValue (v); }
    void setCurrentAndTargetValue (float v) noexcept { sv.setCurrentAndTargetValue (v); }

    // Message thread. A dB-valued gain param's knob value, smoothed as
    // linear gain - see DecibelRange.
    void setTargetDecibels (float db, DecibelRange range) noexcept { sv.setTargetValue (range.toGain (db)); }

    // Message thread. 0 / 1 / 2 - see class comment.
    void setModulationMode (int newMode) noexcept
    {
        mode.store (juce::jlimit (0, 2, newMode), std::memory_order_relaxed);
    }

    // Audio thread, from ModulationRouter::deliverBlock() via
    // ParameterizedNode::setParamValueRamp. Stages a per-sample curve for
    // the next beginBlock() / getNextValue() pass to consume.
    void pushRamp (const float* values, int numSamples) noexcept
    {
        if (values == nullptr || numSamples <= 0)
            return;

        const int n = juce::jmin (numSamples, (int) rampScratch.size());
        std::copy (values, values + n, rampScratch.begin());
        pendingCount = n;

        // Continuity anchor for any sample past n (only reachable if the
        // block grew past prepare()'s size) and for the block after the
        // ramp stops arriving - exactly FilterProcessor::setParamValueRamp's
        // own fallback.
        sv.setTargetValue (values[numSamples - 1]);
    }

    // Audio thread. pushRamp() for a dB-valued gain param: the router
    // delivers dB samples, converted to linear gain into the same scratch.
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

    // Audio thread, once per processBlock before the sample loop.
    void beginBlock() noexcept
    {
        const int m = mode.load (std::memory_order_relaxed);
        if (m != appliedMode)
        {
            // Remap the ramp length without a value jump: juce::SmoothedValue
            // ::reset() snaps current -> target, so snapshot both around it
            // and restore. A no-op in effect when no ramp is in flight
            // (current == target, the common case).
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

    // Audio thread, per sample. Drop-in for juce::SmoothedValue::getNextValue().
    float getNextValue() noexcept { return valueForSample (sampleCursor++); }

    // Audio thread. Drop-in for juce::SmoothedValue::skip() - advance the
    // block cursor by n samples without needing the values.
    void skip (int n) noexcept
    {
        // Settled and past any router ramp: getNextValue() would return the
        // target n times and change nothing but the cursor.
        if (sampleCursor >= rampThisBlock && ! sv.isSmoothing())
        {
            sampleCursor += juce::jmax (0, n);
            return;
        }

        for (int i = 0; i < n; ++i)
            (void) valueForSample (sampleCursor++);
    }

    // Audio thread. Explicit-index variant for loops that don't advance
    // exactly once per output sample, or want random access into the block.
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

    // Audio thread. Ends this block's router curve at `sampleIndex`, so a
    // setTargetValue() made there takes over from that sample instead of
    // waiting for the curve to run out. sv already holds the last curve
    // sample (valueForSample keeps it in lock-step), so there is no jump.
    void stopRampAt (int sampleIndex) noexcept { rampThisBlock = juce::jlimit (0, rampThisBlock, sampleIndex); }

    // Passthrough reads - identical to juce::SmoothedValue.
    float getCurrentValue() const noexcept { return sv.getCurrentValue(); }
    float getTargetValue() const noexcept  { return sv.getTargetValue(); }

    // How many leading samples of this block are router-driven (0 = none) -
    // OscillatorProcessor consults this to decide whether to recompute pitch
    // per sample rather than once per block.
    int rampSamplesThisBlock() const noexcept { return rampThisBlock; }

    int modulationMode() const noexcept { return mode.load (std::memory_order_relaxed); }

private:
    juce::SmoothedValue<float> sv { 0.0f };
    std::vector<float> rampScratch;   // sized in prepare(), audio-thread only afterwards
    int pendingCount = 0;             // set by pushRamp(), drained by beginBlock()
    int rampThisBlock = 0;            // valid leading samples in rampScratch for THIS block
    int sampleCursor = 0;            // getNextValue() walk position within the block
    double currentSampleRate = 44100.0;
    int appliedMode = -1;             // audio-thread only
    std::atomic<int> mode { 0 };      // 0 / 1 / 2 - message thread writes, audio thread reads
};

} // namespace loom
