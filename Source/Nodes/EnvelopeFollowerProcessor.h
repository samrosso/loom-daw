#pragma once

#include "NodeDisplayTypes.h"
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
    Audio in, [0, 1] Control out.

    DESIGN NOTE: RMS smooths mean square.
    DESIGN NOTE: maps Floor..0 dBFS after Gain.
    DESIGN NOTE: delivery follows the graph pass,
    so upstream targets are acyclic.
    DESIGN NOTE: display ring of atomics. Tearing is harmless.
*/
class EnvelopeFollowerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t audioInPortId = 1;
    static constexpr uint32_t modOutPortId = 2;

    static constexpr uint32_t rmsParamId = 1;   // the "RMS" toggle, a Mode: 0 Peak, 1 RMS
    static constexpr uint32_t gainParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t floorParamId = 5;

    enum class Mode { Peak = 0, Rms = 1 };

    static constexpr float minGainDb = -24.0f;
    static constexpr float maxGainDb = 24.0f;
    static constexpr float maxAttackMs = 1000.0f;
    static constexpr float defaultAttackMs = 10.0f;
    static constexpr float minReleaseMs = 1.0f;
    static constexpr float maxReleaseMs = 5000.0f;
    static constexpr float defaultReleaseMs = 150.0f;
    static constexpr float minFloorDb = -96.0f;
    static constexpr float maxFloorDb = -6.0f;
    static constexpr float defaultFloorDb = -60.0f;

    // One-pole coefficient for a time constant. 0 for a time of 0.
    [[nodiscard]] static float coefficientFor (float ms, double sampleRate) noexcept;

    // The output mapping: envelope amplitude to [0, 1].
    [[nodiscard]] static float mapToOutput (float envelope, float gainDb, float floorDb) noexcept;

    EnvelopeFollowerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread only, called once by GraphModel::addLiveNode. May be
    // null, guarded in processBlock().
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    // --- UI display, audio writes, message reads ---
    // Types live in NodeDisplayTypes.h.
    static constexpr double displayHopSeconds = 0.005;
    static constexpr int displayFrames = kEnvelopeFollowerDisplayFrames;
    using DisplayState = EnvelopeFollowerDisplayState;

    // Message thread, single reader. New hops only.
    [[nodiscard]] DisplayState readDisplayState() noexcept;

    const juce::String getName() const override { return "Envelope Follower"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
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
    std::atomic<int> mode { (int) Mode::Peak };
    std::atomic<float> gainDb { 0.0f };
    std::atomic<float> attackMs { defaultAttackMs };
    std::atomic<float> releaseMs { defaultReleaseMs };
    std::atomic<float> floorDb { defaultFloorDb };

    SourceValueBlock* outputCell = nullptr;   // never owned, see LfoProcessor.h

    // Audio thread. RMS mode holds mean square.
    double hostRate = 44100.0;
    float detector = 0.0f;
    bool detectorIsPower = false;

    // --- UI display ---
    void publishFrame (float input, float output) noexcept;

    // Hop maxima, in the detector's domain.
    int displayHopSize = 1;
    int displayHopPhase = 0;
    float hopInputMax = 0.0f;
    float hopEnvelopeMax = 0.0f;

    std::atomic<float> displayFps { 0.0f };
    std::array<std::atomic<float>, (size_t) displayFrames> frameInputRing {};
    std::array<std::atomic<float>, (size_t) displayFrames> frameOutputRing {};
    std::atomic<uint64_t> framesWritten { 0 };
    uint64_t framesRead = 0;   // message thread only

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EnvelopeFollowerProcessor)
};

} // namespace loom
