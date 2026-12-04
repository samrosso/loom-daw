#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

struct SourceValueBlock;

/**
    MIDI to Control: Pitch, Velocity, CC, Aftertouch, Bend.
    Omni.

    DESIGN NOTE: Pitch maps Low..High to 0..1.
    DESIGN NOTE: last-note priority. Pitch and Velocity
    hold after release, per the user.
    DESIGN NOTE: Bend is bipolar; the others unipolar.
    DESIGN NOTE: extrapolate is cleared, since the router's
    guess overshoots MIDI steps.
    Output cells are owned as in LfoProcessor.h.
*/
class MidiToControlProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum Output { pitch = 0, velocity, cc, aftertouch, bend, numOutputs };

    static constexpr uint32_t midiInPortId = 1;
    // Output N is port firstOutPortId + N.
    static constexpr uint32_t firstOutPortId = 2;
    static constexpr uint32_t portIdFor (Output o) noexcept { return firstOutPortId + (uint32_t) o; }

    static constexpr uint32_t ccNumberParamId = 1;
    static constexpr uint32_t lowNoteParamId = 2;
    static constexpr uint32_t highNoteParamId = 3;
    static constexpr uint32_t smoothParamId = 4;

    static constexpr int defaultCcNumber = 1;   // mod wheel
    static constexpr int defaultLowNote = 36;   // C1, 60 is C3
    static constexpr int defaultHighNote = 96;  // C6
    static constexpr float defaultSmoothMs = 5.0f;
    static constexpr float maxSmoothMs = 1000.0f;

    MidiToControlProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread, once. May be null.
    void setOutputCell (Output o, SourceValueBlock* cell) noexcept { outputCells[(size_t) o] = cell; }

    // Last block's end values, any thread.
    std::array<float, numOutputs> getDisplayValues() const noexcept;

    // Public for tests.
    static float mapPitch (int note, int lowNote, int highNote) noexcept;
    static float mapBend (int pitchWheelValue) noexcept;
    static float smoothingCoefficient (float ms, double sampleRate) noexcept;

    const juce::String getName() const override { return "MIDI to Control"; }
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
    void handleMessage (const juce::MidiMessage& msg) noexcept;
    void setPitchNote (int note) noexcept;
    void pushHeld (int note) noexcept;
    void removeHeld (int note) noexcept;

    std::atomic<int> ccNumber { defaultCcNumber };
    std::atomic<int> lowNote { defaultLowNote };
    std::atomic<int> highNote { defaultHighNote };
    std::atomic<float> smoothMs { defaultSmoothMs };

    std::array<SourceValueBlock*, numOutputs> outputCells {};   // not owned
    std::array<std::atomic<float>, numOutputs> displayValues {};

    // Audio thread only.
    std::array<float, numOutputs> targets {};
    std::array<float, numOutputs> current {};    // smoothed
    std::array<uint8_t, 128> heldStack {};       // oldest first
    int heldCount = 0;
    int pitchNote = -1;                          // -1 before any Note On
    std::array<float, 128> ccValues {};          // 0..1
    std::array<float, 128> polyPressure {};      // 0..1
    bool pressureIsPoly = false;                 // newest pressure kind
    double hostRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiToControlProcessor)
};

} // namespace loom
