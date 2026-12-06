#pragma once

#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Granular synth, NodeKind::Granular.
    Reads a sample or an 8 s live ring.

    DESIGN NOTE: live grains never cross the write head.
    DESIGN NOTE: stolen voices' grains detach and fade.

    Display atomics may tear for one frame.
*/
class GranularProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numVoices = 8;
    static constexpr int droneVoice = numVoices;   // index of the extra Drone voice
    static constexpr int maxGrains = 128;
    static constexpr int maxDisplayGrains = kGranularMaxDisplayGrains;   // NodeDisplayTypes.h
    static constexpr int livePeakBuckets = kGranularLivePeakBuckets;
    static constexpr int rootNote = 60;            // "C3", SamplerProcessor::rootNote
    static constexpr double liveBufferSeconds = 8.0;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double minReleaseSeconds = 0.001;

    static constexpr uint32_t gainParamId = 1;
    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr uint32_t sourceParamId = 2;
    static constexpr uint32_t positionParamId = 3;
    static constexpr uint32_t sprayParamId = 4;
    static constexpr uint32_t grainSizeParamId = 5;
    static constexpr uint32_t densityParamId = 6;
    static constexpr uint32_t pitchParamId = 7;
    static constexpr uint32_t pitchSpreadParamId = 8;
    static constexpr uint32_t panSpreadParamId = 9;
    static constexpr uint32_t reverseParamId = 10;
    static constexpr uint32_t windowParamId = 11;
    static constexpr uint32_t attackParamId = 12;
    static constexpr uint32_t decayParamId = 13;
    static constexpr uint32_t sustainParamId = 14;
    static constexpr uint32_t releaseParamId = 15;
    static constexpr uint32_t droneParamId = 16;

    // Mirrored in granularShared.ts.
    enum class Source { Sample = 0, Live = 1 };
    static constexpr int numSources = 2;

    // Mirrored in granularShared.ts.
    enum class Window { Hann = 0, Triangle = 1, Tukey = 2, Perc = 3 };
    static constexpr int numWindows = 4;

    // Shared with buildDescriptor.
    static constexpr float minSprayMs = 0.0f, maxSprayMs = 2000.0f;
    static constexpr float minGrainSizeMs = 5.0f, maxGrainSizeMs = 1000.0f;
    static constexpr float minDensity = 1.0f, maxDensity = 200.0f;
    static constexpr float maxPitch = 24.0f;
    static constexpr float maxPitchSpread = 24.0f;
    static constexpr float maxEnvelopeMs = 5000.0f;
    static constexpr float maxReleaseMs = 10000.0f;

    // Shared with buildDescriptor.
    static constexpr float defaultGainDb = -6.0f;
    static constexpr float defaultPosition = 0.25f;
    static constexpr float defaultSprayMs = 30.0f;
    static constexpr float defaultGrainSizeMs = 100.0f;
    static constexpr float defaultDensity = 20.0f;
    static constexpr float defaultPanSpread = 0.25f;
    static constexpr float defaultAttackMs = 20.0f;
    static constexpr float defaultDecayMs = 300.0f;
    static constexpr float defaultReleaseMs = 500.0f;

    GranularProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        switch (paramId)
        {
            case gainParamId:
            case positionParamId:
            case sprayParamId:
            case grainSizeParamId:
            case densityParamId:
            case pitchParamId:
            case pitchSpreadParamId:
            case panSpreadParamId:
            case reverseParamId: return true;
            default:             return false;
        }
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread, like SamplerProcessor::setSample.
    void setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate);

    // From NodeDisplayTypes.h, avoiding a processor include.
    using GrainDisplay = GranularGrainDisplay;
    using DisplayState = GranularDisplayState;

    [[nodiscard]] DisplayState getDisplayState() const noexcept;

    // Ring peak history, newest first, 0..1.
    void getLivePeaks (std::array<float, (size_t) livePeakBuckets>& out) const noexcept;

    const juce::String getName() const override { return "Granular"; }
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
        juce::AudioBuffer<float> buffer;   // 0 samples = nothing loaded
        double sourceSampleRate = 44100.0;
    };

    TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads

    enum class EnvelopePhase { Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int note = rootNote;
        float velocity = 1.0f;
        EnvelopePhase phase = EnvelopePhase::Attack;
        float envelopeLevel = 0.0f;
        float stageProgress = 0.0f;
        float releaseStartLevel = 0.0f;
        bool heldByPedal = false;
        uint64_t voiceOrder = 0;
        double spawnPhase = 0.0;   // 0..1 toward the next grain
    };

    struct Grain
    {
        bool active = false;
        bool live = false;          // reads the ring.
        int voice = -1;             // -1 once detached.
        double position = 0.0;      // source index or ring time.
        double increment = 1.0;     // negative when reversed.
        int length = 1;             // output samples.
        int age = 0;
        int window = 0;
        float amplitude = 1.0f;     // velocity * overlap normalisation
        float leftGain = 1.0f;
        float rightGain = 1.0f;
        float detachedLevel = 0.0f; // envelope at detach.
        int detachedLeft = 0;       // fade samples left.
        float lastLevel = 0.0f;     // for the display.
    };

    std::array<Voice, (size_t) numVoices + 1> voices;
    std::array<Grain, (size_t) maxGrains> grains;
    uint64_t nextVoiceOrder = 0;   // audio-thread only
    bool sustainPedalDown = false; // audio-thread only
    int stealFadeSamples = 1;
    juce::Random random { 0x4752414e };

    static constexpr int windowTableSize = 512;
    std::array<std::array<float, (size_t) windowTableSize + 1>, (size_t) numWindows> windowTables {};

    // liveWritten counts all samples: grain positions are absolute.
    juce::AudioBuffer<float> liveRing;
    int liveRingLength = 0;
    int64_t liveWritten = 0;
    int livePeakBucketSize = 1;
    int livePeakFill = 0;
    float livePeakRunning = 0.0f;
    int livePeakHeadAudio = 0;   // audio-thread only
    std::array<std::atomic<float>, (size_t) livePeakBuckets> livePeaks {};
    std::atomic<int> livePeakHead { 0 };

    ModulatableParam gain { 0.501f };   // -6 dB, the descriptor default
    ModulatableParam position { defaultPosition };
    ModulatableParam sprayMs { defaultSprayMs };
    ModulatableParam grainSizeMs { defaultGrainSizeMs };
    ModulatableParam density { defaultDensity };
    ModulatableParam pitch { 0.0f };
    ModulatableParam pitchSpread { 0.0f };
    ModulatableParam panSpread { defaultPanSpread };
    ModulatableParam reverse { 0.0f };
    std::atomic<int> source { 0 };
    std::atomic<int> window { 0 };
    std::atomic<float> attackMs { defaultAttackMs };
    std::atomic<float> decayMs { defaultDecayMs };
    std::atomic<float> sustainLevel { 1.0f };
    std::atomic<float> releaseMs { defaultReleaseMs };
    std::atomic<bool> droneEnabled { false };

    std::array<std::atomic<float>, (size_t) maxDisplayGrains> displayPositions {};
    std::array<std::atomic<float>, (size_t) maxDisplayGrains> displayLevels {};
    std::atomic<int> displayCount { 0 };
    std::atomic<bool> displayLive { false };

    double currentSampleRate = 44100.0;

    void handleNoteOn (int note, float velocity);
    void handleNoteOff (int note);
    void handleSustainPedal (bool down);
    void startVoice (int index, int note, float velocity, bool keepLevel);
    void startRelease (Voice& v);
    void detachGrainsOf (int voiceIndex);
    void killGrainsOf (int voiceIndex);

    struct SpawnParams
    {
        float position, sprayMs, grainSizeMs, density, pitch, pitchSpread, panSpread, reverse;
        bool live;
        int window;
    };
    void spawnGrain (int voiceIndex, const SpawnParams& p, const SampleSlot& slot);

    float windowAt (int shape, float x) const noexcept;
    void readSample (const Grain& g, const SampleSlot& slot, float& outL, float& outR) const noexcept;
    void writeLiveInput (float left, float right) noexcept;
    void publishDisplay() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GranularProcessor)
};

} // namespace loom
