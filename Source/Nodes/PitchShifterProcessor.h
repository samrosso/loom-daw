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

/** Stereo in -> stereo out pitch shifter backing NodeKind::PitchShifter.
    Shifts by Semitones plus Fine cents without changing timing, in one of
    two engines picked by the stepped Mode param.

    DESIGN NOTE, custom: JUCE has no pitch shifter, and AudioLoopStretch's
    WsolaEngine/PhaseVocoderEngine read a stored sample at random positions.
    A live input needs a streaming engine, so both are written here.

    DESIGN NOTE, Live mode: a delay line read by two taps whose delays ramp
    across Window at (1 - ratio) samples per sample, half a period apart.
    Each tap fades in and out with sin^2 / cos^2, so the gains always sum
    to 1 and each tap's jump back to the other end of the window happens at
    gain 0. Its delay sweeps 0..Window instead of sitting at one value, so
    no latency is reported: there is nothing fixed to compensate. Short
    windows warble less on transients, long ones less on low notes.

    DESIGN NOTE, HQ mode: a streaming phase vocoder (fftSize 2048, hop 512,
    periodic Hann analysis and synthesis windows). Each bin's true frequency
    comes from its phase drift over one hop, its magnitude moves to bin
    round(k * ratio) at frequency * ratio (the strongest source decides the
    frequency where several land on one bin), and the synthesis phase
    accumulates that frequency. Latency is exactly fftSize, reported to the
    graph, and the dry path is delayed by the same amount so Mix stays
    aligned. The ratio is read once per hop.

    DESIGN NOTE, mode switch: Mode is stepped, so only GraphModel::setParam
    writes it, and syncLatencyToMode() re-reports the latency there (the
    Limiter's Lookahead precedent). The audio thread resets both engines on
    a switch and fades the output in over modeFadeSamples.

    DESIGN NOTE, feedback: the shifted output is summed back into the
    engine's input, so each pass shifts again (rising or falling cascades).
    The loop delay is the engine's own delay, at least minDelaySamples in
    Live and fftSize in HQ. Both engines are unity gain at ratio 1, so the
    loop is stable below maxFeedback.

    Semitones, Fine, Window, Feedback and Mix are ModulatableParams. */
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
    void setParamModulated (uint32_t paramId, int mode) override;

    // The latency Mode `mode` reports: 0 for Live, fftSize for HQ.
    static int latencyForMode (int mode) noexcept;

    // Re-reports the latency for the current Mode. True when it moved.
    // Message thread only (NodeKindTraits::syncLatency).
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
        std::array<float, (size_t) fftSize> input {};        // the last fftSize engine inputs, oldest first
        std::array<float, (size_t) fftSize> accum {};        // overlap-add of synthesized frames
        std::array<float, (size_t) hop> ready {};            // finished output for the current hop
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

    // Audio thread only after prepareToPlay.
    double currentSampleRate = 44100.0;
    int activeMode = -1;
    int fadeRemaining = 0;

    // Live: power-of-two ring per channel, one shared write index and
    // window phase so both channels stay coherent.
    std::array<std::vector<float>, 2> lines;
    int lineMask = 0;
    int writeIndex = 0;
    double livePhase = 0.0;

    // HQ: per-channel vocoder state, shared FFT plan and bin scratch, and
    // a dry ring that delays Mix's dry side by fftSize. The ring is fed in
    // both modes, so a switch to HQ has the right dry history at once.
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
