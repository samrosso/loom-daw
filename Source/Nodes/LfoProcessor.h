#pragma once

#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SyncRelock.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    Free or synced LFO, NodeKind::Lfo.
    Accepts MIDI on Retrigger.

    DESIGN NOTE: output cells belong to ModulationRouter.
    DESIGN NOTE: stopped pins phase 0.
    No host position free-runs.
    DESIGN NOTE: Note On resets phase at its sample.
    DESIGN NOTE: Phase, Amount, Offset never mutate `phase`.
*/
class LfoProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    // Named so GraphModel can find the output cell.
    static constexpr uint32_t modOutPortId = 1;

    static constexpr uint32_t rateHzParamId = 1;
    static constexpr uint32_t waveformParamId = 2;
    static constexpr uint32_t syncEnabledParamId = 3;

    // Raw value is the cycle in beats. Name is legacy.
    static constexpr uint32_t syncDivisionParamId = 4;
    static constexpr uint32_t phaseOffsetParamId = 5;

    // Id 500 is the shared Quality param.
    static constexpr uint32_t amountParamId = 6;
    static constexpr uint32_t offsetParamId = 7;

    enum class Waveform { Sine = 0, Triangle = 1, Square = 2, Saw = 3 };

    LfoProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. See SyncRelock.h.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { syncRelock.setRateBaseCell (cell); }

    // Set once. May be null.
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // Cycle position [0, 1).
    float getCurrentPhase() const noexcept { return currentPhase.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "LFO"; }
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
    std::atomic<float> rateHz { 1.0f };
    std::atomic<int> waveform { 0 };       // a Waveform.
    std::atomic<int> syncEnabled { 0 };    // stepped 0/1.
    std::atomic<float> syncLengthBeats { 1.0f };   // beats per cycle.
    std::atomic<float> phaseOffset { 0.0f };   // turns.
    std::atomic<float> amount { 1.0f };   // attenuverter, before offset.
    std::atomic<float> offset { 0.0f };   // DC bias, then clamped.

    SourceValueBlock* outputCell = nullptr;   // not owned
    std::atomic<float> currentPhase { 0.0f };   // [0, 1)

    // Audio-thread only.
    double phase = 0.0;         // [0, 1)
    bool phaseLockedToTransport = false;
    PlayheadJumpDetector jumpDetector;   // re-lock after seek or wrap
    SyncRelockDetector syncRelock;       // see SyncRelock.h
    RelockDeclick relockDeclick;
    double currentSampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LfoProcessor)
};

} // namespace loom
