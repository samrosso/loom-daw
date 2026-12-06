#pragma once

#include "DrumSynthLayout.h"
#include "DrumSynthVoice.h"
#include "MidiSwitchProcessor.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

// Choke In's notes, handed from its hidden node.
struct DrumSynthChokeInput
{
    MidiSwitchInputExchange exchange;
};

/**
    Hidden graph node behind Choke In.
    DESIGN NOTE: a graph node has one MIDI pin, see
    ScaleFitSideInputs. The eventless connection makes
    this node render before the synth.
*/
class DrumSynthChokeProcessor final : public juce::AudioProcessor
{
public:
    explicit DrumSynthChokeProcessor (std::shared_ptr<DrumSynthChokeInput> sharedInput);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "Drum Synth (choke)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    // Only so GraphModel can wire the ordering connection.
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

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
    std::shared_ptr<DrumSynthChokeInput> input;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumSynthChokeProcessor)
};

/**
    One synthesized drum, NodeKind::DrumSynth.
    Type picks the algorithm; each Type keeps its knobs.
    Played like Sampler: Root, Key Track, Tune, bend.
    Listen Root fires on Root only. Note Offs are ignored.
    Live knobs follow modulation per control tick.
    Envelope knobs latch at each hit.

    DESIGN NOTE: the pool holds Voices plus fading tails.
    Steals, chokes and Type changes fade in place.
    So no voice state is ever copied.
*/
class DrumSynthProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int poolSize = drumsynth::maxVoices * 2;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double chokeFadeSeconds = 0.005;
    static constexpr double bendSmoothSeconds = 0.005;
    static constexpr DecibelRange levelRange { drumsynth::minLevelDb, drumsynth::maxLevelDb, true };

    DrumSynthProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Plays even when stopped. Dropped when full.
    void pushAudition (int note, float velocity);

    [[nodiscard]] std::shared_ptr<DrumSynthChokeInput> getChokeInput() const { return chokeInput; }

    const juce::String getName() const override { return "Drum Synth"; }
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
    static constexpr int numSoundSlots = drumsynth::numTypes * (int) drumsynth::idsPerType;

    struct Voice
    {
        drumsynth::DrumVoice dsp;
        float velocityGain = 1.0f;
        float keySemis = 0.0f;
        uint64_t order = 0;
        bool fading = false;
        int fadeLeft = 0;
        int fadeTotal = 1;
    };

    struct Audition { int note; float velocity; };
    static constexpr int auditionCapacity = 64;

    std::array<Voice, poolSize> voices;
    uint64_t nextOrder = 0;   // audio thread only
    uint32_t nextSeed = 1;    // audio thread only

    // Every Type's knobs. Live ones also smooth below.
    std::array<std::atomic<float>, numSoundSlots> knobValues;
    std::array<ModulatableParam, numSoundSlots> liveKnobs;

    std::atomic<int> typeValue { 0 };
    std::atomic<float> velocityAmount { 1.0f };
    std::atomic<int> rootNote { 36 };
    std::atomic<bool> rootOnly { true };
    std::atomic<float> keyTrack { 1.0f };
    std::atomic<int> voiceLimit { 1 };
    std::atomic<float> bendRange { 2.0f };
    ModulatableParam level { 1.0f };
    ModulatableParam pan { 0.0f };
    ModulatableParam tune { 0.0f };

    // Audio thread only.
    int appliedType = 0;
    float pitchWheel = 0.0f;
    juce::SmoothedValue<float> bendSemitones;
    float blockTune = 0.0f;
    drumsynth::Knobs currentKnobs {};

    juce::AbstractFifo auditionFifo { auditionCapacity };
    std::array<Audition, auditionCapacity> auditionRing {};
    std::shared_ptr<DrumSynthChokeInput> chokeInput;

    std::vector<float> mixScratch;
    double currentSampleRate = 44100.0;
    int stealFadeSamples = 1;
    int chokeFadeSamples = 1;

    [[nodiscard]] static int slotOf (int type, int local) noexcept { return type * (int) drumsynth::idsPerType + local; }
    [[nodiscard]] bool isLiveSlot (int slot) const noexcept;
    void readKnobs (int type, drumsynth::Knobs& out) const noexcept;
    void advanceLiveKnobs (int numSamples) noexcept;
    [[nodiscard]] float pitchRatioFor (const Voice& v) const noexcept;

    void handleNoteOn (int note, float velocity, bool ignoreListen);
    void fadeVoice (Voice& v, int samples) noexcept;
    void fadeAll (int samples) noexcept;
    void renderSegment (int from, int to) noexcept;
    void renderBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi, int offset, int numSamples,
                      const MidiSwitchInputSlot& choke, int& chokeNext);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumSynthProcessor)
};

} // namespace loom
