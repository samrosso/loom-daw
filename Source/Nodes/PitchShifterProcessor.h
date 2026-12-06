#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/** Stereo pitch shifter, NodeKind::PitchShifter.

    DESIGN NOTE: custom, since stored-sample engines can't stream.
    DESIGN NOTE: Live mode crossfades two delay taps; zero latency.
    DESIGN NOTE: HQ is a phase vocoder, latency fftSize.
    DESIGN NOTE: Mode switches report latency and fade in.
    DESIGN NOTE: feedback reshifts; stable below maxFeedback. */
class PitchShifterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class Mode { Live = 0, HighQuality = 1 };

    static constexpr uint32_t modeParamId = 1;
    static constexpr uint32_t semitonesParamId = 2;
    static constexpr uint32_t fineParamId = 3;
    static constexpr uint32_t windowParamId = 4;
    static constexpr uint32_t feedbackParamId = 5;
    static constexpr uint32_t mixParamId = 6;

    static constexpr float maxSemitones = 24.0f;
    static constexpr float maxCents = 100.0f;
    static constexpr float minWindowMs = 10.0f;
    static constexpr float maxWindowMs = 150.0f;
    static constexpr float defaultWindowMs = 50.0f;
    static constexpr float maxFeedback = 0.9f;
    static constexpr float minDelaySamples = 3.0f;

    static constexpr int fftOrder = 11;
    static constexpr int fftSize = 1 << fftOrder;
    static constexpr int hop = fftSize / 4;
    static constexpr int numBins = fftSize / 2 + 1;
    static constexpr int modeFadeSamples = 256;

    PitchShifterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return const_cast<PitchShifterProcessor*> (this)->findSmoothed (paramId) != nullptr;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // 0 for Live, fftSize for HQ.
    static int latencyForMode (int mode) noexcept;

    // Message thread. True if latency moved.
    bool syncLatencyToMode();

    const juce::String getName() const override { return "Pitch Shifter"; }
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
    struct VocoderChannel
    {
        std::array<float, (size_t) fftSize> input {};        // oldest first
        std::array<float, (size_t) fftSize> accum {};        // overlap-add
        std::array<float, (size_t) hop> ready {};            // current hop's output
        std::array<float, (size_t) numBins> lastPhase {};
        std::array<float, (size_t) numBins> sumPhase {};
    };

    ModulatableParam* findSmoothed (uint32_t paramId) noexcept;
    float readDelayed (int channel, float delaySamples) const noexcept;
    void resetEngines() noexcept;
    void processVocoderFrame (VocoderChannel& ch, float ratio) noexcept;

    std::atomic<int> mode { (int) Mode::HighQuality };

    ModulatableParam semitones { 0.0f };
    ModulatableParam fineCents { 0.0f };
    ModulatableParam windowMs { defaultWindowMs };
    ModulatableParam feedback { 0.0f };
    ModulatableParam mix { 1.0f };

    // Audio only after prepareToPlay.
    double currentSampleRate = 44100.0;
    int activeMode = -1;
    int fadeRemaining = 0;

    // Live rings share index and phase, for coherence.
    std::array<std::vector<float>, 2> lines;
    int lineMask = 0;
    int writeIndex = 0;
    double livePhase = 0.0;

    // HQ state, and a dry ring fed in both modes.
    juce::dsp::FFT fft { fftOrder };
    std::array<float, (size_t) fftSize> window {};
    std::array<VocoderChannel, 2> vocoder;
    int hopPosition = 0;
    std::array<float, (size_t) (2 * fftSize)> fftScratch {};
    std::array<float, (size_t) numBins> anaMag {}, anaBin {}, synMag {}, synBin {}, synPeak {};
    std::array<std::array<float, (size_t) (2 * fftSize)>, 2> dryRing {};
    int dryWrite = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PitchShifterProcessor)
};

} // namespace loom
