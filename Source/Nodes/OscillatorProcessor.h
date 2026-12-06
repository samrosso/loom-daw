#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Polyphonic synth, NodeKind::Oscillator.
    Unison sums scale by 1/sqrt(N).

    DESIGN NOTE: PolyBLEP and BLAMP antialias.
    DESIGN NOTE: bend is unsmoothed.
    DESIGN NOTE: pedal and panic are honoured.
    DESIGN NOTE: latency reports 0 despite FM lag.
    DESIGN NOTE: FM In is phase modulation, 4x.
    DESIGN NOTE: additions default to old sound.
*/
struct SourceValueBlock;

class OscillatorProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numVoices = 16;
    static constexpr int defaultPolyphony = 8;
    static constexpr int maxUnisonVoices = 7;

    static constexpr uint32_t gainParamId = 1;
    // dB, -60 is silence.
    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr uint32_t waveformParamId = 2;
    static constexpr uint32_t coarseTuneParamId = 3;
    static constexpr uint32_t fineTuneParamId = 4;
    static constexpr uint32_t pulseWidthParamId = 5;
    static constexpr uint32_t unisonVoicesParamId = 6;
    static constexpr uint32_t unisonDetuneParamId = 7;
    static constexpr uint32_t attackParamId = 8;
    static constexpr uint32_t decayParamId = 9;
    static constexpr uint32_t sustainParamId = 10;
    static constexpr uint32_t releaseParamId = 11;
    static constexpr uint32_t panParamId = 12;
    static constexpr uint32_t fmAmountParamId = 13;
    static constexpr uint32_t phaseParamId = 14;
    static constexpr uint32_t resetPhaseParamId = 15;
    static constexpr uint32_t alwaysOnParamId = 16;

    // Overhaul params, appended.
    static constexpr uint32_t voiceModeParamId = 17;
    static constexpr uint32_t glideParamId = 18;
    static constexpr uint32_t glideModeParamId = 19;
    static constexpr uint32_t polyphonyParamId = 20;
    static constexpr uint32_t velocityAmountParamId = 21;
    static constexpr uint32_t bendRangeParamId = 22;
    static constexpr uint32_t unisonSpreadParamId = 23;
    static constexpr uint32_t unisonBlendParamId = 24;
    static constexpr uint32_t detuneCurveParamId = 25;
    static constexpr uint32_t driftParamId = 26;
    static constexpr uint32_t bWaveformParamId = 27;
    static constexpr uint32_t bCoarseParamId = 28;
    static constexpr uint32_t bFineParamId = 29;
    static constexpr uint32_t abMixParamId = 30;
    static constexpr uint32_t ringParamId = 31;
    static constexpr uint32_t subLevelParamId = 32;
    static constexpr uint32_t subShapeParamId = 33;
    static constexpr uint32_t subOctaveParamId = 34;

    // Bottom stop is silence, the default.
    static constexpr DecibelRange subLevelRange { -60.0f, 0.0f, true };
    static constexpr float maxGlideMs = 2000.0f;
    static constexpr float maxBendRange = 24.0f;
    static constexpr double maxDriftCents = 8.0;

    // Control outs.
    static constexpr uint32_t envOutPortId = 4;
    static constexpr uint32_t gateOutPortId = 5;

    enum class Waveform { Sine = 0, Triangle = 1, Square = 2, Saw = 3, Noise = 4, Custom = 5 };
    enum class VoiceMode { Poly = 0, Mono = 1, Legato = 2 };
    enum class GlideMode { Always = 0, Legato = 1 };
    enum class DetuneCurve { Linear = 0, Super = 1 };
    enum class SubShape { Sine = 0, Square = 1 };

    // Custom wavetable length, a power of two for masking.
    static constexpr int kWavetableSize = 2048;

    // DESIGN NOTE: one FFT-cut mip per octave,
    // built on the message thread. Levels switch uncrossfaded.
    static constexpr int kMipLevels = 11;

    // Shared with buildDescriptor, so they agree.
    [[nodiscard]] static std::vector<CurveLfoPoint> defaultWaveformCurve();

    OscillatorProcessor();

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
            case panParamId:
            case coarseTuneParamId:
            case fineTuneParamId:
            case pulseWidthParamId:
            case unisonDetuneParamId:
            case fmAmountParamId:
            case unisonSpreadParamId:
            case unisonBlendParamId:
            case bCoarseParamId:
            case bFineParamId:
            case abMixParamId:
            case ringParamId:
            case subLevelParamId: return true;
            default:              return false;
        }
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Publishes via TripleBuffer.
    // Empty `points` keeps the current table.
    void setWaveformCurve (const std::vector<CurveLfoPoint>& points);

    // Newest voice's envelope level, -1 silent.
    [[nodiscard]] float getCurrentEnvelopeLevel() const noexcept
    {
        return currentEnvelopeLevel.load (std::memory_order_relaxed);
    }

    // Message thread, before going live. May be null.
    void setOutputCells (SourceValueBlock* env, SourceValueBlock* gate) noexcept
    {
        envCell = env;
        gateCell = gate;
    }

    // Test-only. MIDI note units, -1 silent.
    [[nodiscard]] double newestVoicePitchForTests() const noexcept
    {
        const Voice* newest = nullptr;
        for (const auto& v : voices)
            if (v.active && (newest == nullptr || v.voiceOrder > newest->voiceOrder))
                newest = &v;
        return newest != nullptr ? newest->pitch : -1.0;
    }

    // Test-only.
    [[nodiscard]] int activeVoiceCountForTests() const noexcept
    {
        int n = 0;
        for (const auto& v : voices)
            n += v.active ? 1 : 0;
        return n;
    }

    // Test-only, set before processing.
    void setForceGeneralRenderPathForTests (bool shouldForce) noexcept { forceGeneralRenderPath = shouldForce; }

    // Test-only.
    [[nodiscard]] bool isNoteActiveForTests (int note) const noexcept
    {
        for (const auto& v : voices)
            if (v.active && v.note == note)
                return true;
        return false;
    }

    const juce::String getName() const override { return "Oscillator"; }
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
    enum class EnvelopePhase { Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int note = 60;
        // Glides, so retriggers don't click.
        float velocityGain = 1.0f;
        float velocityTarget = 1.0f;
        EnvelopePhase phase = EnvelopePhase::Attack;
        float envelopeLevel = 0.0f;
        uint64_t voiceOrder = 0;   // for oldest-voice stealing

        // Released while the pedal was down.
        bool heldByPedal = false;

        // MIDI note units; differs from `note` mid-glide.
        double pitch = 60.0;
        double glideStep = 0.0;
        int glideSamplesLeft = 0;

        // Audio only, per unison sub.
        std::array<double, (size_t) maxUnisonVoices> unisonPhase {};

        // Osc B per sub, and Sub.
        std::array<double, (size_t) maxUnisonVoices> bPhase {};
        double subPhase = 0.0;

        // Per-sub wander in [-1, 1].
        std::array<float, (size_t) maxUnisonVoices> drift {};
        std::array<float, (size_t) maxUnisonVoices> driftTarget {};
        int driftCountdown = 0;

        // Decimator holds this voice's own history.
        // Cold ones warm for a block first.
        bool fmOversamplerWarm = false;

        // Samples left in a plain/FM crossfade, 0 none.
        int fmCrossfadeSamplesRemaining = 0;

        // Crossfade direction, if any.
        bool fmCrossfadeIsFadeIn = false;
    };

    std::array<Voice, numVoices> voices;
    uint64_t nextVoiceOrder = 0;   // audio-thread only

    // 4x FM oversampling. FM In upsamples once per block.
    // Each voice keeps its own persistent decimator.
    static constexpr int fmOversampleFactorExponent = 2;   // 2^2 = 4x

    // Longer than the decimator's group delay.
    static constexpr int fmCrossfadeSamples = 64;

    std::unique_ptr<juce::dsp::Oversampling<float>> fmInUpsampler;

    // Right stays fed, so Spread never meets a cold filter.
    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, numVoices> voiceOversamplers;

    // Sized in prepareToPlay, never in processBlock.
    juce::AudioBuffer<float> fmInBusScratch;        // maxBlockSize, mono
    juce::AudioBuffer<float> silentUpsampleFeed;    // maxBlockSize, stereo, always zero
    int maxBlockSizeSeen = 0;

    // See the Row enum in the .cpp.
    juce::AudioBuffer<float> blockScratch;

    // FM phase offset in cycles, oversampled.
    juce::AudioBuffer<float> pmScratch;

    // Previous block's last offset, for PolyBLEP width.
    float lastPmOffset = 0.0f;

    // Test-only, for render path parity.
    bool forceGeneralRenderPath = false;

    // Catches Always On switching off.
    bool alwaysOnLastBlock = false;

    // Catches FM engaging and disengaging.
    bool fmEngagedLastBlock = false;

    ModulatableParam gain { 0.794f };   // -2 dB, the descriptor default
    ModulatableParam pan { 0.0f };
    ModulatableParam coarseTune { 0.0f };
    ModulatableParam fineTune { 0.0f };
    ModulatableParam pulseWidth { 0.5f };
    ModulatableParam unisonDetuneCents { 0.0f };
    ModulatableParam fmAmount { 0.0f };
    ModulatableParam unisonSpread { 0.0f };
    ModulatableParam unisonBlend { 0.5f };
    ModulatableParam bCoarseTune { 0.0f };
    ModulatableParam bFineTune { 0.0f };
    ModulatableParam abMix { 0.0f };
    ModulatableParam ringAmount { 0.0f };
    ModulatableParam subGain { 0.0f };   // linear

    std::atomic<int> voiceMode { 0 };
    std::atomic<int> glideMode { 0 };
    std::atomic<int> polyphony { defaultPolyphony };
    std::atomic<int> detuneCurve { 0 };
    std::atomic<int> bWaveform { 3 };   // Saw
    std::atomic<int> subShape { 0 };
    std::atomic<int> subOctave { 0 };   // 0 = one octave down, 1 = two
    std::atomic<float> glideMs { 0.0f };
    std::atomic<float> velocityAmount { 1.0f };
    std::atomic<float> bendRange { 2.0f };
    std::atomic<float> driftAmount { 0.0f };

    std::atomic<int> waveform { 0 };          // Waveform
    std::atomic<int> unisonVoices { 1 };
    std::atomic<int> resetPhaseEnabled { 0 };

    // Always On bypasses ADSR and note-off.
    // droning at note 60 while transport runs.
    // Monophonic, last note wins.
    std::atomic<int> alwaysOnEnabled { 0 };

    // Custom table. Audio claims the latest per block.
    // Round-robin could be lapped mid-read.
    struct WaveformSnapshot
    {
        // All mips, heap: inline would bust the test stack.
        std::vector<float> table = std::vector<float> ((size_t) (kWavetableSize * kMipLevels), 0.0f);
    };
    TripleBuffer<WaveformSnapshot> waveformTables;   // message thread writes, audio thread reads

    // Message thread only.
    std::unique_ptr<juce::dsp::FFT> mipFft;
    std::vector<float> mipSpectrum, mipWork;

    std::atomic<float> attackMs { 5.0f };
    std::atomic<float> decayMs { 100.0f };
    std::atomic<float> sustainLevel { 1.0f };
    std::atomic<float> releaseMs { 80.0f };

    // Turns. Read only on phase reset.
    std::atomic<float> phaseOffset { 0.0f };

    // See getCurrentEnvelopeLevel().
    std::atomic<float> currentEnvelopeLevel { -1.0f };

    double currentSampleRate = 44100.0;
    juce::Random noiseRandom;

    // Audio only. Wheel normalised to [-1, 1].
    bool sustainPedalDown = false;
    double pitchWheelNormalised = 0.0;
    double pitchBendSemitones = 0.0;

    // Held keys, oldest first. Audio only.
    static constexpr int maxHeldNotes = 16;
    std::array<int, (size_t) maxHeldNotes> heldNotes {};
    int numHeldNotes = 0;

    // Newest started voice, -1 none.
    int newestVoice = -1;
    int lastNoteOn = -1;

    juce::Random driftRandom { 0x5eed };

    SourceValueBlock* envCell = nullptr;
    SourceValueBlock* gateCell = nullptr;

    void handleNoteOn (int note, float velocity);
    void handleMonoNoteOn (int note, float velocity);
    void handleNoteOff (int note);
    void handleSustainPedal (bool down);
    void pushHeldNote (int note) noexcept;
    void removeHeldNote (int note) noexcept;
    void glideVoiceTo (Voice& v, int note, double fromPitch) noexcept;
    void seedDrift (Voice& v) noexcept;
    void updateDrift (int numSamples, int unisonCount) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OscillatorProcessor)
};

} // namespace loom
