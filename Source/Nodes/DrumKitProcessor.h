#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>

namespace loom
{

/**
    16-pad drum sampler, NodeKind::DrumKit. Notes 36..51.
    Port channel ranges derive from port ids.
    Gain, Pan, Tune stay live; others latch.
    CC64 is ignored.

    DESIGN NOTE: TripleBuffer per pad.
    DESIGN NOTE: auditions never grow the MidiBuffer.
*/
class DrumKitProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numPads = 16;
    static constexpr int firstNote = 36;
    static constexpr int numVoices = 32;
    static constexpr int numChokeGroups = 4;
    static constexpr int numOutputChannels = 2 + numPads * 2;

    // Ports, see the spec's section 3.
    static constexpr PortId midiInPortId = 1;
    static constexpr PortId audioOutPortId = 2;
    static constexpr PortId padPortBase = 100;
    [[nodiscard]] static constexpr PortId padPortId (int pad) noexcept { return padPortBase + (PortId) pad; }

    // paramId = 1000 + pad * 32 + local, leaving room.
    static constexpr uint32_t paramBase = 1000;
    static constexpr uint32_t paramsPerPad = 32;

    enum Local : uint32_t
    {
        gainLocal = 1,
        panLocal,
        tuneLocal,
        startLocal,
        endLocal,
        attackLocal,
        decayLocal,
        releaseLocal,
        velocityLocal,
        modeLocal,
        reverseLocal,
        chokeLocal,
        outputLocal,
    };
    static constexpr int numLocalParams = 13;

    [[nodiscard]] static constexpr uint32_t paramId (int pad, uint32_t local) noexcept
    {
        return paramBase + (uint32_t) pad * paramsPerPad + local;
    }

    struct PadParam { int pad; uint32_t local; };

    // nullopt outside the pad blocks.
    [[nodiscard]] static constexpr std::optional<PadParam> decodeParamId (uint32_t id) noexcept
    {
        if (id < paramBase)
            return std::nullopt;
        const auto offset = id - paramBase;
        const auto pad = (int) (offset / paramsPerPad);
        const auto local = offset % paramsPerPad;
        if (pad >= numPads || local < 1 || local > (uint32_t) numLocalParams)
            return std::nullopt;
        return PadParam { pad, local };
    }

    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr float maxTuneSemitones = 24.0f;
    static constexpr float maxAttackMs = 200.0f;
    static constexpr float minDecayMs = 5.0f;
    static constexpr float decayOffMs = 5000.0f;   // Decay's maximum, shown as Off
    static constexpr float minReleaseMs = 1.0f;
    static constexpr float maxReleaseMs = 2000.0f;
    static constexpr float defaultReleaseMs = 50.0f;

    enum class Mode { Trigger = 0, Gate = 1 };
    enum class Output { Mix = 0, Port = 1 };

    static constexpr double endDeclickSeconds = 0.001;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double chokeFadeSeconds = 0.005;

    DrumKitProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        const auto decoded = decodeParamId (paramId);
        return decoded.has_value()
               && (decoded->local == gainLocal || decoded->local == panLocal || decoded->local == tuneLocal);
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. nullptr or empty clears.
    void setPadSample (int pad, std::shared_ptr<const juce::AudioBuffer<float>> buffer, double sourceSampleRate);

    // Message thread. Dropped and logged when full.
    void pushAudition (int pad, float velocity, bool noteOn);

    // Atomic readouts. A count catches two hits per tick.
    [[nodiscard]] uint32_t getPadTriggerCount (int pad) const noexcept;
    [[nodiscard]] float getPadLastVelocity (int pad) const noexcept;
    // Newest voice's buffer fraction, or -1.
    [[nodiscard]] float getPadPlaybackFraction (int pad) const noexcept;

    // Tests only: voices currently sounding, tails excluded.
    [[nodiscard]] int getActiveVoiceCount() const noexcept;

    const juce::String getName() const override { return "Drum Kit"; }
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
    struct SampleSlot
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sourceSampleRate = 44100.0;
    };

    struct PadState
    {
        TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads

        ModulatableParam gain { 1.0f };
        ModulatableParam pan { 0.0f };
        ModulatableParam tune { 0.0f };
        std::atomic<float> startFraction { 0.0f };
        std::atomic<float> endFraction { 1.0f };
        std::atomic<float> attackMs { 0.0f };
        std::atomic<float> decayMs { decayOffMs };
        std::atomic<float> releaseMs { defaultReleaseMs };
        std::atomic<float> velocityAmount { 1.0f };
        std::atomic<int> mode { 0 };
        std::atomic<int> choke { 0 };
        std::atomic<int> output { 0 };

        // Cache so pow() runs only when Tune moves.
        float lastTune = 0.0f;
        double tuneRatio = 1.0;

        std::atomic<uint32_t> triggerCount { 0 };
        std::atomic<float> lastVelocity { 0.0f };
        std::atomic<float> playbackFraction { -1.0f };
    };

    enum class Stage { Attack, Decay, Hold, Release };

    struct Voice
    {
        bool active = false;
        int pad = 0;
        int outChannel = 0;
        bool gate = false;
        int chokeGroup = 0;
        double position = 0.0;
        double endSample = 0.0;
        float velocityGain = 1.0f;
        Stage stage = Stage::Attack;
        float level = 0.0f;
        float progress = 0.0f;
        float attackInc = 1.0f;
        float decayInc = 0.0f;
        bool decayOff = true;
        float releaseInc = 1.0f;
        float releaseStartLevel = 0.0f;
        float lastGain = 0.0f;
        uint64_t order = 0;

        // Choke, retrigger or All Sound Off: a linear fade to silence.
        int fadeTotal = 0;
        int fadeLeft = 0;

        // Declick tail of a stolen voice.
        bool tailActive = false;
        int tailPad = 0;
        int tailOutChannel = 0;
        double tailPosition = 0.0;
        double tailEndSample = 0.0;
        float tailGain = 0.0f;
        int tailLeft = 0;
    };

    struct Audition { int pad; float velocity; bool noteOn; };
    static constexpr int auditionCapacity = 256;

    std::array<PadState, numPads> pads;
    std::array<Voice, numVoices> voices;
    uint64_t nextOrder = 0;   // audio thread only

    juce::AbstractFifo auditionFifo { auditionCapacity };
    std::array<Audition, auditionCapacity> auditionRing {};

    double currentSampleRate = 44100.0;
    int stealFadeSamples = 1;
    int chokeFadeSamples = 1;
    double declickSamples = 1.0;

    // Per block slot and output pointers.
    std::array<const SampleSlot*, numPads> blockSlots {};
    std::array<float*, numOutputChannels> outPointers {};
    int blockOutChannels = 0;

    void handleNoteOn (int pad, float velocity);
    void handleNoteOff (int pad);
    void startFade (Voice& v, int samples);
    void startTail (Voice& v);
    void renderSegment (int from, int to);
    void publishLiveState();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumKitProcessor)
};

} // namespace loom
