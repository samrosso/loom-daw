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
    A granular synth backing NodeKind::Granular. MIDI In, a stereo Audio In
    (the live source), a stereo Audio Out.

    Source picks what grains read from. Sample: a loaded audio file, handed
    over with the same TripleBuffer SamplerProcessor uses (see its DESIGN
    NOTE, sample hand-off). Live: an 8 second ring the Audio In writes into
    every block in both modes, so switching to Live already has history. The
    input is never passed through; only grains reach the output.

    Position places grains. Sample mode: a fraction of the file. Live mode: a
    fraction of the ring, measured back in time, 0 being the newest audio.
    Spray adds a random offset of up to its value in ms either way. Grain
    Size is each grain's length in output time, Density how many grains per
    second each voice starts, on a regular clock. Pitch shifts every grain in
    semitones, Pitch Spread adds a random amount up to its value either way,
    Pan Spread a random balance up to its value. Reverse is the chance a grain
    plays backwards. Window shapes each grain's own fade: Hann, Triangle,
    Tukey (flat middle) or Perc (fast attack, falling tail). Pitch, pan,
    direction, window and source are drawn once when a grain starts; a grain
    keeps them for its life. Each grain's level is scaled by
    1/sqrt(Density * Grain Size), so the summed level stays near steady as the
    overlap grows.

    Playing: each MIDI note takes one of numVoices voices. A voice runs an
    ADSR (Attack/Decay/Sustain/Release, the same durations and curves as
    SamplerProcessor's Classic mode) and starts grains while it lives, pitched
    by (note - rootNote) on top of Pitch. The envelope scales its grains
    continuously, so Release fades grains already sounding. Voice stealing,
    the sustain pedal and the all-notes-off/all-sound-off panic follow
    SamplerProcessor. Drone runs one extra voice at the root pitch with no
    MIDI at all: switching it on starts that voice's Attack, off its Release.

    DESIGN NOTE, live reads: a live grain reads the ring at a fixed rate for
    its whole life, so a raised pitch would overtake the write head and a long
    grain far back would read audio being overwritten. Its start is clamped
    so neither can happen: at least its own source span behind the write
    head, and at least its own length short of the ring's far end. A grain
    too long to fit at all is shortened. At Position 0 the latency is
    therefore about one grain, the minimum a forward read can have.

    DESIGN NOTE, stolen voices: a stolen voice's grains would otherwise jump
    to the new note's envelope, from wherever it was to 0. They are detached
    instead, keeping the level they had and fading over stealFadeSeconds.
    Retriggering the same note keeps its grains and restarts Attack from the
    envelope's current level, so a repeat note never clicks.

    Display: getDisplayState() reports up to maxDisplayGrains sounding grains
    (position on the same 0..1 axis Position uses, and level), and
    getLivePeaks() a coarse peak history of the ring, newest first. Plain
    atomics, no hand-off: a reader that catches a half-updated set draws one
    stale frame, the contract ArpeggiatorProcessor::getDisplayState uses.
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

    // Source choices, in order. ui/src/nodes/granularShared.ts mirrors them.
    enum class Source { Sample = 0, Live = 1 };
    static constexpr int numSources = 2;

    // Window shapes, in order. ui/src/nodes/granularShared.ts mirrors them.
    enum class Window { Hann = 0, Triangle = 1, Tukey = 2, Perc = 3 };
    static constexpr int numWindows = 4;

    // Param ranges, shared with ProjectController::buildDescriptor.
    static constexpr float minSprayMs = 0.0f, maxSprayMs = 2000.0f;
    static constexpr float minGrainSizeMs = 5.0f, maxGrainSizeMs = 1000.0f;
    static constexpr float minDensity = 1.0f, maxDensity = 200.0f;
    static constexpr float maxPitch = 24.0f;
    static constexpr float maxPitchSpread = 24.0f;
    static constexpr float maxEnvelopeMs = 5000.0f;
    static constexpr float maxReleaseMs = 10000.0f;

    // Defaults, shared with ProjectController::buildDescriptor.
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
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only, same contract as SamplerProcessor::setSample.
    void setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate);

    // Defined in NodeDisplayTypes.h, so NodeStateSnapshot.h needs no processor.
    using GrainDisplay = GranularGrainDisplay;
    using DisplayState = GranularDisplayState;

    [[nodiscard]] DisplayState getDisplayState() const noexcept;

    // The ring's peak history, newest bucket first, each 0..1.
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
        bool live = false;          // reads the ring, not the sample
        int voice = -1;             // -1 once detached from a stolen voice
        double position = 0.0;      // source sample index (live: absolute ring time)
        double increment = 1.0;     // source samples per output sample, negative reversed
        int length = 1;             // output samples
        int age = 0;
        int window = 0;
        float amplitude = 1.0f;     // velocity * overlap normalisation
        float leftGain = 1.0f;
        float rightGain = 1.0f;
        float detachedLevel = 0.0f; // envelope level frozen at detach
        int detachedLeft = 0;       // fade samples left after detach
        float lastLevel = 0.0f;     // window * envelope, for the display
    };

    std::array<Voice, (size_t) numVoices + 1> voices;
    std::array<Grain, (size_t) maxGrains> grains;
    uint64_t nextVoiceOrder = 0;   // audio-thread only
    bool sustainPedalDown = false; // audio-thread only
    int stealFadeSamples = 1;
    juce::Random random { 0x4752414e };

    static constexpr int windowTableSize = 512;
    std::array<std::array<float, (size_t) windowTableSize + 1>, (size_t) numWindows> windowTables {};

    // Live ring, sized in prepareToPlay. liveWritten counts every sample ever
    // written, so a live grain's position is absolute time, not an index.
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
