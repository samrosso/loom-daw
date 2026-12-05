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
    Monophonic pitch tracker: audio in, MIDI out.

    DESIGN NOTE: low-passed and decimated, keeping YIN cheap.
    DESIGN NOTE: YIN picks the first interpolated minimum
    under threshold. estimatePitch is pure for tests.
    DESIGN NOTE: gate hysteresis and Min Length stop chatter.
    Offs precede Ons, always matched.
*/
class PitchTrackerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t rangeLowParamId = 1;
    static constexpr uint32_t rangeHighParamId = 2;
    static constexpr uint32_t thresholdParamId = 3;
    static constexpr uint32_t confidenceParamId = 4;
    static constexpr uint32_t minLengthParamId = 5;

    // MIDI notes, 60 is C3. About 33 Hz to 2.1 kHz.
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
    static constexpr float noteHysteresis = 0.75f;   // semitones
    static constexpr float gateHysteresisDb = 3.0f;

    [[nodiscard]] static double noteToHz (double note) noexcept;
    [[nodiscard]] static double hzToNote (double hz) noexcept;

    // `scratch` holds `2 * (maxLag + 1)`. Negative note: none.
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

    // --- UI display: audio writes, message reads ----------------------------
    static constexpr int displayFrames = kPitchTrackerDisplayFrames;   // ring of recent hops
    using DisplayState = PitchTrackerDisplayState;

    // Message thread, one reader. New hops since last call.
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
    int hopSize = 1;            // decimated samples
    int maxLagCapacity = 2;     // lag of minNote at analysisRate

    std::array<Biquad, 2> lowPass {};
    int decimationPhase = 0;
    int hopPhase = 0;

    std::vector<float> ring;    // decimated history, power-of-two size
    int ringMask = 0;
    int ringWrite = 0;
    int64_t ringFilled = 0;
    std::vector<float> frame;   // newest samples, oldest first
    std::vector<float> yinScratch;

    int sounding = -1;
    int pending = -1;
    int64_t pendingSamples = 0;  // input samples the candidate has held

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
