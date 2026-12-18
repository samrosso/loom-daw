#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Polyphonic MIDI sampler, NodeKind::Sampler.
    Pitch follows Root; Tune and wheel add.
    Steals oldest releasing voice, then oldest.
    Classic is ADSR; One-Shot uses fades and Gate.
    Loop Fade is equal gain: correlated seams don't swell.

    DESIGN NOTE: pitching up reads half-band mip levels.
    Two adjacent levels blend by fractional octave.
    Level reads align on source sample j * 2^level.

    DESIGN NOTE: samples cross via TripleBuffer.
    Slots and mips allocate on the message thread only.
*/
class SamplerProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    static constexpr int maxVoices = 32;
    static constexpr int defaultVoices = 8;
    static constexpr int maxMipLevels = 7;   // level 0 is the source
    static constexpr float maxGlideMs = 2000.0f;
    static constexpr int maxHeldNotes = 16;

    enum class VoiceMode { Poly = 0, Mono = 1, Legato = 2 };
    enum class GlideMode { Always = 0, Legato = 1 };

    // Root's default, "C3" here.
    static constexpr int rootNote = 60;

    static constexpr uint32_t gainParamId = 1;
    // dB, -60 is silence.
    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr uint32_t panParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t tuneParamId = 5;
    static constexpr uint32_t loopParamId = 6;
    static constexpr uint32_t oneShotParamId = 7;
    static constexpr uint32_t decayParamId = 8;
    static constexpr uint32_t sustainParamId = 9;
    static constexpr uint32_t startParamId = 10;
    static constexpr uint32_t endParamId = 11;
    // Appended, so ids never renumber.
    static constexpr uint32_t gateParamId = 12;
    // Appended, likewise.
    static constexpr uint32_t loopFadeParamId = 13;
    static constexpr uint32_t loopFadeTimeParamId = 14;
    // Appended: root, velocity, bend range, loop, reverse.
    static constexpr uint32_t rootParamId = 15;
    static constexpr uint32_t velocityParamId = 16;
    static constexpr uint32_t bendRangeParamId = 17;
    static constexpr uint32_t loopStartParamId = 18;
    static constexpr uint32_t loopEndParamId = 19;
    static constexpr uint32_t reverseParamId = 20;
    static constexpr uint32_t voicesParamId = 21;
    static constexpr uint32_t voiceModeParamId = 22;
    static constexpr uint32_t glideParamId = 23;
    static constexpr uint32_t glideModeParamId = 24;
    static constexpr uint32_t keyLowParamId = 25;
    static constexpr uint32_t keyHighParamId = 26;

    // Added params, for traits and backfill.
    static std::vector<ParamDescriptor> makeAddedParams();

    static constexpr double minReleaseSeconds = 0.001;
    static constexpr double endDeclickSeconds = 0.001;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double bendSmoothSeconds = 0.005;

    SamplerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == gainParamId || paramId == panParamId || paramId == tuneParamId;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Takes ownership.
    void setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate);

    // Message-thread poll, newest active voice.
    // In [0, 1), or -1 when silent.
    [[nodiscard]] float getCurrentPlaybackFraction() const noexcept
    {
        return currentPlaybackFraction.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return "Sampler"; }
    bool acceptsMidi() const override { return true; }

private:
    struct SampleSlot
    {
        juce::AudioBuffer<float> buffer;   // 0 samples = "nothing loaded"
        double sourceSampleRate = 44100.0;

        // mips[k] is level k + 1, each half the last.
        std::array<juce::AudioBuffer<float>, maxMipLevels - 1> mips;
        int numLevels = 1;
    };

    TripleBuffer<SampleSlot> samples;   // message writes, audio reads

    enum class EnvelopePhase { Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int note = 60;
        double position = 0.0;         // fractional sample index
        float velocityGain = 1.0f;
        EnvelopePhase phase = EnvelopePhase::Attack;
        float envelopeLevel = 0.0f;
        float stageProgress = 0.0f;     // timed stage, 0..1.
        float releaseStartLevel = 0.0f; // level at Release.
        float lastGain = 0.0f;          // for a steal.
        uint64_t voiceOrder = 0;        // for stealing.

        // Latched at note-on.
        bool oneShot = false;
        bool gate = false;

        // Note-off arrived while the sustain pedal was down.
        bool heldByPedal = false;

        // MIDI note units; differs from `note` mid-glide.
        double pitch = 60.0;
        double glideStep = 0.0;
        int glideSamplesLeft = 0;

        // Octaves above Root, and its ratio.
        // Cached to avoid per-sample pow.
        double noteOctaves = 0.0;
        double noteRatio = 1.0;

        // Fades a stolen voice's sound over stealFadeSamples.
        bool tailActive = false;
        bool tailOneShot = false;       // keeps the stolen loop wrap right
        double tailPosition = 0.0;
        double tailNoteOctaves = 0.0;
        double tailNoteRatio = 1.0;
        float tailGain = 0.0f;
        int tailSamplesLeft = 0;
    };

    std::array<Voice, maxVoices> voices;
    uint64_t nextVoiceOrder = 0;   // audio-thread only

    // Audio-thread only. Mono and Legato key stack.
    std::array<int, (size_t) maxHeldNotes> heldNotes {};
    int numHeldNotes = 0;
    int lastNoteOn = -1;
    const Voice* newestVoice = nullptr;
    bool sustainPedalDown = false; // audio-thread only
    int stealFadeSamples = 1;      // set in prepareToPlay

    // Audio-thread only. Wheel, bend, and this block's Root and Reverse.
    float pitchWheel = 0.0f;
    juce::SmoothedValue<float> bendSemitones;
    int appliedRoot = rootNote;
    bool appliedReverse = false;

    // Tune plus bend as a rate, redone when it moves.
    float lastTuneSemitones = 0.0f;
    double tuneRatio = 1.0;

    // Mono-source pan gains, redone when Pan moves.
    float lastMonoPan = 2.0f;
    float monoPanLeft = 1.0f;
    float monoPanRight = 1.0f;

    ModulatableParam gain { 0.794f };   // -2 dB, the descriptor default
    ModulatableParam pan { 0.0f };
    ModulatableParam tune { 0.0f };
    std::atomic<float> attackMs { 10.0f };
    std::atomic<float> decayMs { 100.0f };
    std::atomic<float> sustainLevel { 1.0f };
    std::atomic<float> releaseMs { 50.0f };
    std::atomic<bool> loopEnabled { false };
    std::atomic<bool> oneShotEnabled { false };
    std::atomic<bool> gateEnabled { false };
    std::atomic<bool> loopFadeEnabled { false };
    std::atomic<float> loopFadeMs { 20.0f };

    // Read once per block, so a plain atomic.
    std::atomic<float> startFraction { 0.0f };

    // Same treatment as startFraction.
    std::atomic<float> endFraction { 1.0f };

    // Clamped inside Start..End once per block.
    std::atomic<float> loopStartFraction { 0.0f };
    std::atomic<float> loopEndFraction { 1.0f };

    std::atomic<int> rootNoteValue { rootNote };
    std::atomic<float> velocityAmount { 1.0f };
    std::atomic<float> bendRange { 2.0f };
    std::atomic<bool> reverseEnabled { false };
    std::atomic<int> voiceLimit { defaultVoices };
    std::atomic<int> voiceMode { 0 };
    std::atomic<int> glideMode { 0 };
    std::atomic<float> glideMs { 0.0f };
    std::atomic<int> keyLow { 0 };
    std::atomic<int> keyHigh { 127 };

    // UI playhead readout.
    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    void handleNoteOn (int note, float velocityGain, double startSample, bool oneShot, bool gate);
    bool handleMonoNoteOn (int note, float velocityGain, double startSample);
    void handleNoteOff (int note, double startSample);
    void handleSustainPedal (bool down);
    void setVoicePitch (Voice& v, double pitch) const noexcept;
    void glideVoiceTo (Voice& v, int note, double fromPitch) noexcept;
    void restartVoice (Voice& v, double startSample) noexcept;
    void pushHeldNote (int note) noexcept;
    void removeHeldNote (int note) noexcept;
    void startRelease (Voice& v);
    void startTail (Voice& v);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SamplerProcessor)
};

} // namespace loom
