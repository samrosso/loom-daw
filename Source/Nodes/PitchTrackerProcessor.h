#pragma once

#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace loom
{

/**
    Monophonic pitch tracker, backing NodeKind::PitchTracker. Audio in, MIDI
    out: one note at a time, at the nearest semitone, velocity from the
    input level when the note commits. No audio output; the input is only
    analysed. Every setting is an ordinary param (ProjectController::
    buildDescriptor's NodeKind::PitchTracker case).

    DESIGN NOTE, analysis rate: the input is summed to mono, low-passed
    (two Butterworth biquads at lowPassHz) and decimated by an integer
    factor to roughly targetAnalysisRate. The top of the note range
    (maxNote, C6 in Loom's naming) sits well under the decimated Nyquist,
    and the lag search shrinks by the same factor, so YIN stays cheap.

    DESIGN NOTE, detector: YIN (de Cheveigne & Kawahara 2002). Every hop
    (hopSeconds) runs the difference function over the newest 2 * maxLag
    decimated samples, where maxLag is the period of Range Low and minLag
    the period of Range High, so the search never leaves the range. The
    cumulative mean normalised difference picks the first local minimum
    whose parabola-interpolated depth is under yinPickThreshold (else the
    global minimum). Testing the interpolated depth matters at the top of
    the range, where a period falls between two lags and neither sample
    dips far enough. The period is refined by a parabola through the raw
    difference. Confidence is 1 - that depth, compared against the
    Confidence param. estimatePitch is static and pure for the tests.

    DESIGN NOTE, note logic: a hop is "voiced" when its level clears
    Threshold (3 dB lower while a note sounds, so a decaying note does not
    chatter at the gate) and its confidence clears Confidence. A voiced hop
    within noteHysteresis of the sounding note keeps that note; otherwise
    the hop's candidate is its nearest semitone in the range, or "no note".
    A candidate other than the sounding note must persist for Min Length
    before it commits: then Off for the old note and On for the new one land
    at the same sample, Off first. Every Off matches an On this node sent.
*/
class PitchTrackerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t rangeLowParamId = 1;
    static constexpr uint32_t rangeHighParamId = 2;
    static constexpr uint32_t thresholdParamId = 3;
    static constexpr uint32_t confidenceParamId = 4;
    static constexpr uint32_t minLengthParamId = 5;

    // MIDI note numbers (60 = Loom's C3). 24..96 is about 33 Hz to 2.1 kHz.
    static constexpr int minNote = 24;
    static constexpr int maxNote = 96;
    static constexpr int defaultRangeLow = 36;
    static constexpr int defaultRangeHigh = 84;

    static constexpr float minThresholdDb = -80.0f;
    static constexpr float maxThresholdDb = 0.0f;
    static constexpr float defaultThresholdDb = -45.0f;
    static constexpr float defaultConfidence = 0.8f;
    static constexpr float maxMinLengthMs = 250.0f;
    static constexpr float defaultMinLengthMs = 40.0f;

    static constexpr double targetAnalysisRate = 11025.0;
    static constexpr double lowPassHz = 3200.0;
    static constexpr double hopSeconds = 0.005;
    static constexpr float yinPickThreshold = 0.15f;
    static constexpr float noteHysteresis = 0.75f;   // semitones from the sounding note
    static constexpr float gateHysteresisDb = 3.0f;

    [[nodiscard]] static double noteToHz (double note) noexcept;
    [[nodiscard]] static double hzToNote (double hz) noexcept;

    // One YIN estimate over x[0 .. 2 * maxLag). `scratch` holds
    // 2 * (maxLag + 1) floats. note < 0 means no usable period was found.
    struct Estimate
    {
        float note = -1.0f;        // fractional MIDI note
        float confidence = 0.0f;   // 0..1
    };
    [[nodiscard]] static Estimate estimatePitch (const float* x, int minLag, int maxLag,
                                                 double sampleRate, float* scratch) noexcept;

    PitchTrackerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // --- UI display (message thread reads, audio thread writes) -----------
    // Defined in NodeDisplayTypes.h, so NodeStateSnapshot.h needs no processor.
    static constexpr int displayFrames = kPitchTrackerDisplayFrames;   // ring of recent hops
    using DisplayState = PitchTrackerDisplayState;

    // Message thread only, one reader: returns the hops written since the
    // previous call. Plain atomics, no hand-off; a torn frame draws one stale
    // point, the same contract the spectrum readouts use.
    [[nodiscard]] DisplayState readDisplayState() noexcept;

    const juce::String getName() const override { return "Pitch Tracker"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    struct Biquad
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;

        float process (float x) noexcept
        {
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    void resetState() noexcept;
    void analyse (int sample, juce::MidiBuffer& out) noexcept;
    void commit (int candidate, float levelDb, int sample, juce::MidiBuffer& out) noexcept;
    void publishFrame (float note, int sounding) noexcept;

    std::atomic<int> rangeLow { defaultRangeLow };
    std::atomic<int> rangeHigh { defaultRangeHigh };
    std::atomic<float> thresholdDb { defaultThresholdDb };
    std::atomic<float> confidenceMin { defaultConfidence };
    std::atomic<float> minLengthMs { defaultMinLengthMs };

    // --- audio thread only ------------------------------------------------
    double hostRate = 44100.0;
    int decimation = 1;
    double analysisRate = 44100.0;
    int hopSize = 1;            // decimated samples per analysis
    int maxLagCapacity = 2;     // lag of minNote at analysisRate

    std::array<Biquad, 2> lowPass {};
    int decimationPhase = 0;
    int hopPhase = 0;

    std::vector<float> ring;    // decimated history, power-of-two size
    int ringMask = 0;
    int ringWrite = 0;
    int64_t ringFilled = 0;
    std::vector<float> frame;   // newest 2 * maxLag samples, oldest first
    std::vector<float> yinScratch;

    int sounding = -1;
    int pending = -1;
    int64_t pendingSamples = 0;  // input samples the pending candidate has held

    // --- UI display -------------------------------------------------------
    std::atomic<float> displayNote { -1.0f };
    std::atomic<float> displayConfidence { 0.0f };
    std::atomic<float> displayLevel { -100.0f };
    std::atomic<int> displaySounding { -1 };
    std::atomic<float> displayFps { 0.0f };
    std::array<std::atomic<float>, (size_t) displayFrames> framePitchRing {};
    std::array<std::atomic<int>, (size_t) displayFrames> frameNoteRing {};
    std::atomic<uint64_t> framesWritten { 0 };
    uint64_t framesRead = 0;   // message thread only

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PitchTrackerProcessor)
};

} // namespace loom
