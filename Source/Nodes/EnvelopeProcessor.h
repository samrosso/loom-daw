#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <bitset>

namespace loom
{

struct SourceValueBlock;

/**
    MIDI-gated ADSR control source, NodeKind::Envelope.
    Note On restarts Attack. Sustain holds while keys do.

    DESIGN NOTE: never free-runs. The play head gives BPM only.
    DESIGN NOTE: each stage has its own ms or note length.
    DESIGN NOTE: output is unipolar [0, 1]; the router depends on it.
    DESIGN NOTE: Curve warps stage progress. 0ms Attack is safe.
    DESIGN NOTE: heldPitches is a set, not a count:
    repeated Note Ons would otherwise strand the gate open.
*/
class EnvelopeProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Named for ModulationRouter cell lookup.
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t syncEnabledParamId = 1;
    static constexpr uint32_t attackMsParamId = 2;
    static constexpr uint32_t attackDivisionParamId = 3;
    static constexpr uint32_t attackNoteModParamId = 4;
    static constexpr uint32_t decayMsParamId = 5;
    static constexpr uint32_t decayDivisionParamId = 6;
    static constexpr uint32_t decayNoteModParamId = 7;
    static constexpr uint32_t sustainLevelParamId = 8;
    static constexpr uint32_t releaseMsParamId = 9;
    static constexpr uint32_t releaseDivisionParamId = 10;
    static constexpr uint32_t releaseNoteModParamId = 11;

    // [-1, 1], 0 = linear. Appended so ids don't renumber.
    static constexpr uint32_t attackCurveParamId = 12;
    static constexpr uint32_t decayCurveParamId = 13;
    static constexpr uint32_t releaseCurveParamId = 14;

    // Knob taper toggle only. The processor ignores it.
    // It drives ParamDescriptor::logarithmic on Sustain.
    static constexpr uint32_t sustainLogParamId = 15;

    // [0, 1]. At 1 the peak equals note velocity.
    // Default 0 keeps older projects sounding the same.
    static constexpr uint32_t velocityParamId = 16;

    // Matches DelayProcessor::NoteMod.
    enum class NoteMod { Straight = 0, Dotted = 1, Triplet = 2 };

    EnvelopeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Set once. May be null.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Position in the drawn ADSR, [0, 1], UI only.
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Envelope"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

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
    std::atomic<int> syncEnabled { 0 };    // 0/1, stepped

    std::atomic<float> attackMs { 10.0f };
    std::atomic<int> attackDivision { 3 };   // index into beatsPerDivision
    std::atomic<int> attackNoteMod { 0 };    // NoteMod, stepped

    std::atomic<float> decayMs { 150.0f };
    std::atomic<int> decayDivision { 3 };
    std::atomic<int> decayNoteMod { 0 };

    std::atomic<float> sustainLevel { 0.7f };   // a level, never tempo based

    std::atomic<float> releaseMs { 300.0f };
    std::atomic<int> releaseDivision { 3 };
    std::atomic<int> releaseNoteMod { 0 };

    std::atomic<float> attackCurve { 0.0f };    // [-1, 1], 0 = linear
    std::atomic<float> decayCurve { 0.0f };
    std::atomic<float> releaseCurve { 0.0f };
    std::atomic<float> velocityAmount { 0.0f };

    SourceValueBlock* outputCell = nullptr;   // not owned
    std::atomic<float> currentPhase { 0.0f };   // [0, 1] layout position

    // Audio-thread only.
    enum class EnvelopeStage { Idle, Attack, Decay, Sustain, Release };
    EnvelopeStage stage = EnvelopeStage::Idle;
    double stagePhase = 0.0;          // [0, 1].
    float envelopeLevel = 0.0f;       // output, [0, 1].
    float releaseStartLevel = 0.0f;   // level at Release.
    float notePeak = 1.0f;            // last Note On's peak.
    std::bitset<128> heldPitches;     // open Note Ons.
    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvelopeProcessor)
};

} // namespace loom
