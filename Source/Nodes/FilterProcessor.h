#pragma once

#include "Analysis/AutoGainCompensation.h"
#include "Analysis/SpectrumAnalyzer.h"
#include "ModulatableParam.h"
#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/** Stereo resonant filter, NodeKind::Filter.

    DESIGN NOTE: Slope0 LP/HP is first order, no Resonance.
    Old BandPass saves load steeper. Accepted.
    DESIGN NOTE: shelf and peak use block-rate IIR.
    DESIGN NOTE: TPT ramps are set directly,
    avoiding double smoothing.
    DESIGN NOTE: Auto Gain, off by default, is block-rate. */
class FilterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t cutoffParamId = 1;
    static constexpr uint32_t resonanceParamId = 2;
    static constexpr uint32_t modeParamId = 3;
    static constexpr uint32_t gainParamId = 4;   // dB, shelf and peak only
    static constexpr uint32_t slopeParamId = 5;  // LowPass, HighPass, BandPass only
    static constexpr uint32_t autoGainParamId = 6;  // 0/1

    // Shared with migrateLegacyParams. Off by default.
    [[nodiscard]] static ParamDescriptor makeAutoGainParam()
    {
        return { autoGainParamId, "Auto Gain", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }

    // Order matches buildDescriptor and DeviceNode.tsx labels.
    enum class Mode { LowPass = 0, HighPass = 1, BandPass = 2, LowShelf = 3, HighShelf = 4, Peak = 5 };

    // Order matches buildDescriptor and DeviceNode.tsx labels.
    enum class Slope { Slope6 = 0, Slope12 = 1, Slope24 = 2 };

    // Log-spaced spectrum bands for FilterNode.tsx.
    static constexpr int spectrumBandCount = kFilterSpectrumBandCount;   // NodeDisplayTypes.h

    FilterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == cutoffParamId || paramId == resonanceParamId;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Fills spectrumBandCount values in [0, 1], log-spaced.
    // Atomic single-writer, single-reader.
    void copyInputSpectrumBands (float* dest) const noexcept;
    void copyOutputSpectrumBands (float* dest) const noexcept;

    // Auto Gain target dB, 0 when off. For tests.
    float getAutoGainDb() const noexcept { return autoGainTargetDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Filter"; }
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
    static bool isShelfOrPeakMode (int mode) noexcept { return mode >= (int) Mode::LowShelf; }

    // Shared exit: Auto Gain, then output spectrum.
    void finishBlock (juce::AudioBuffer<float>& buffer, int mode);
    void updateAutoGainTarget (int mode);

    // Four stages: BandPass Slope24's maximum.
    std::array<juce::dsp::StateVariableTPTFilter<float>, 4> tptStages;
    juce::dsp::IIR::Filter<float> firstOrderFilter[2];  // L/R, Slope6 only
    juce::dsp::IIR::Filter<float> shelfPeakFilter[2];   // L/R

    ModulatableParam cutoff { 1000.0f };
    ModulatableParam resonance { 0.7071f };
    std::atomic<int> modeValue { 0 };    // a Mode
    std::atomic<int> slopeValue { (int) Slope::Slope12 };   // default matches legacy LP/HP
    std::atomic<float> gainDb { 0.0f };

    double currentSampleRate = 44100.0;
    int appliedMode = -1;           // -1 forces apply.
    int appliedSlope = -1;          // -1 forces apply.
    int activeTptStages = 0;        // audio only.
    bool useFirstOrderLpHp = false; // audio only.
    float appliedCutoff = -1.0f;    // audio cache.
    float appliedResonance = -1.0f;
    float appliedGainDb = 0.0f;

    // --- Auto Gain ---
    std::atomic<int> autoGainValue { 0 };
    std::atomic<float> autoGainTargetDb { 0.0f };
    AutoGainCompensation autoGainCurve;
    juce::SmoothedValue<float> autoGainRamp { 1.0f };
    // Audio thread: inputs of the current target.
    int autoGainMode = -1, autoGainSlope = -1;
    float autoGainCutoff = -1.0f, autoGainResonance = -1.0f, autoGainGain = 0.0f;
    bool autoGainSnap = true;   // first target applies without ramp

    // DESIGN NOTE: coarse spectra, 512-point, 24 bands.
    // At most one FFT per fftSize samples.
    // No allocation after prepareToPlay, so RT-safe.
    // See SpectrumAnalyzer.h.
    static constexpr int fftOrder = 9;
    static constexpr int fftSize = 1 << fftOrder;

    juce::dsp::FFT spectrumFft { fftOrder };
    juce::dsp::WindowingFunction<float> spectrumWindow { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratch; // shared 2*fftSize FFT buffer
    SpectrumAnalyzer inputSpectrum { fftOrder, spectrumBandCount };   // pre-filter
    SpectrumAnalyzer outputSpectrum { fftOrder, spectrumBandCount };  // post-filter

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FilterProcessor)
};

} // namespace loom
