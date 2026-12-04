#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "Analysis/TruePeakDetector.h"
#include "MidiReleaseProcessor.h"

#include <atomic>
#include <memory>
#include <optional>

namespace loom
{

/**
    Pass-through tap on every live edge, for metering.

    Audio: peak `level` holds then decays ~300ms.
    `rmsLevel` is a symmetric ~300ms EMA, worst channel.
    MIDI: note-on sets level to velocity, decaying ~250ms.
    lastNoteNumber stays until the next note; -1 = none.

    All readouts are atomics: audio writes, message reads.
*/
class LevelTapProcessor final : public juce::AudioProcessor
{
public:
    enum class Mode { Audio, Midi };

    // `numChannels` is ignored in Midi mode.
    // `truePeakEnabled` is set only for edges into Output.
    LevelTapProcessor (Mode mode, int numChannels, bool truePeakEnabled = false);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Latest level, [0, 1].
    [[nodiscard]] float getLevel() const noexcept { return level.load (std::memory_order_relaxed); }

    // RMS ballistics, unlike getLevel().
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Per-channel RMS, Audio mode.
    [[nodiscard]] float getRmsLeft() const noexcept { return rmsLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsRight() const noexcept { return rmsRight.load (std::memory_order_relaxed); }

    // Per-channel peak, for split gauges.
    [[nodiscard]] float getPeakLeft() const noexcept { return peakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getPeakRight() const noexcept { return peakRight.load (std::memory_order_relaxed); }

    // 0 unless truePeakEnabled.
    [[nodiscard]] float getTruePeakLeft() const noexcept
    { return truePeakDetector.has_value() ? truePeakDetector->getTruePeakLeft() : 0.0f; }
    [[nodiscard]] float getTruePeakRight() const noexcept
    { return truePeakDetector.has_value() ? truePeakDetector->getTruePeakRight() : 0.0f; }

    // Blocks reaching 0dBFS. Never reset: meters keep baselines.
    [[nodiscard]] uint32_t getClipCount() const noexcept { return clipCount.load (std::memory_order_relaxed); }

    // Dominant tone [0, 1], ~60 Hz to ~12 kHz, log.
    // Frozen while near silent. 0 in Midi mode.
    [[nodiscard]] float getDominantTone() const noexcept
    { return dominantTone.load (std::memory_order_relaxed); }

    // Note behind the last flash, or -1.
    [[nodiscard]] int getLastNoteNumber() const noexcept { return lastNoteNumber.load (std::memory_order_relaxed); }

    // Midi mode only. Used for release on teardown.
    [[nodiscard]] std::shared_ptr<const MidiHeldNotes> getHeldNotes() const noexcept { return heldNotes; }
    [[nodiscard]] bool isMidi() const noexcept { return mode == Mode::Midi; }

    const juce::String getName() const override { return "LevelTap"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return mode == Mode::Midi; }
    bool producesMidi() const override { return mode == Mode::Midi; }
    bool isMidiEffect() const override { return mode == Mode::Midi; }

    // No editor, programs or state.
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
    // BusesProperties is protected, hence a static member.
    static BusesProperties busesFor (Mode mode, int numChannels)
    {
        if (mode == Mode::Midi)
            return BusesProperties();   // no audio buses: pure MIDI pass-through

        return BusesProperties()
            .withInput ("In", juce::AudioChannelSet::discreteChannels (numChannels))
            .withOutput ("Out", juce::AudioChannelSet::discreteChannels (numChannels));
    }

    Mode mode;
    std::atomic<float> level { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };
    std::atomic<float> rmsLeft { 0.0f };
    std::atomic<float> rmsRight { 0.0f };
    std::atomic<int> lastNoteNumber { -1 };

    std::atomic<float> peakLeft { 0.0f };
    std::atomic<float> peakRight { 0.0f };
    std::atomic<uint32_t> clipCount { 0 };

    const bool truePeakEnabled;
    // Audio mode only. The flag gates processing.
    std::optional<TruePeakDetector> truePeakDetector;

    // Spectral tilt [0, 1], 0 = no estimate.
    std::atomic<float> dominantTone { 0.0f };

    // Per-sample exponents from prepareToPlay.
    float peakDecayExponent = 0.0f;
    float rmsSmoothingExponent = 0.0f;

    // Cached coefficients, -1 = none. Audio thread only.
    int cachedBallisticsSamples = -1;
    float cachedDecayCoeff = 0.0f;
    float cachedRmsSmoothingCoeff = 0.0f;

    // Audio thread. Keeps the block seam continuous.
    float lastSampleForTilt = 0.0f;

    // From prepareToPlay: getSampleRate() may be 0.
    float tiltSampleRate = 0.0f;

    // Midi mode. Shared so it outlives the tap.
    std::shared_ptr<MidiHeldNotes> heldNotes;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LevelTapProcessor)
};

} // namespace loom
