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

/** 8-band EQ, NodeKind::ParametricEq.
    Inline biquads, since JUCE's factories allocate.
    ParametricEqNode.tsx mirrors the formulas.

    DESIGN NOTE: cuts cascade Butterworth sections.
    DESIGN NOTE: coefficients update every 32 samples.
    DESIGN NOTE: flat bands skip. Changes switch hard.
    DESIGN NOTE: post-EQ analyzer, preallocated.
    DESIGN NOTE: Auto Gain is throttled, off by default.
    It never compensates Output Gain. */
class ParametricEqProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numBands = 8;
    static constexpr int spectrumBandCount = kParametricEqSpectrumBandCount;   // NodeDisplayTypes.h

    // Order matches DeviceNode.tsx and ParametricEqNode.tsx.
    enum class BandType { Bell = 0, LowShelf = 1, HighShelf = 2, LowCut = 3, HighCut = 4, Notch = 5 };
    static constexpr int numBandTypes = 6;

    // 12 / 24 / 48 dB/oct, see the cut slopes DESIGN NOTE.
    enum class Slope { Slope12 = 0, Slope24 = 1, Slope48 = 2 };

    enum class BandField : uint32_t { On = 0, Type = 1, Freq = 2, Gain = 3, Q = 4, Slope = 5 };

    static constexpr uint32_t outputGainParamId = 1;
    static constexpr uint32_t autoGainParamId = 2;   // 0/1

    // Shared with migrateLegacyParams.
    [[nodiscard]] static ParamDescriptor makeAutoGainParam()
    {
        return { autoGainParamId, "Auto Gain", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }
    static constexpr uint32_t firstBandParamId = 100;
    static constexpr uint32_t bandParamStride = 10;

    static constexpr uint32_t bandParamId (int band, BandField field) noexcept
    {
        return firstBandParamId + (uint32_t) band * bandParamStride + (uint32_t) field;
    }

    static constexpr float minFreq = 20.0f, maxFreq = 20000.0f;
    static constexpr float minGainDb = -24.0f, maxGainDb = 24.0f;
    static constexpr float minQ = 0.1f, maxQ = 18.0f;
    static constexpr DecibelRange outputGainRange { -24.0f, 24.0f, false };

    struct BandDefault
    {
        BandType type;
        float freq;
        float q;
        Slope slope;
        bool on;
    };

    // Shared with buildDescriptor. Cuts start off.
    static constexpr std::array<BandDefault, numBands> bandDefaults { {
        { BandType::LowCut,    30.0f,    0.7071f, Slope::Slope24, false },
        { BandType::LowShelf,  100.0f,   0.7071f, Slope::Slope12, true },
        { BandType::Bell,      250.0f,   1.0f,    Slope::Slope12, true },
        { BandType::Bell,      600.0f,   1.0f,    Slope::Slope12, true },
        { BandType::Bell,      1500.0f,  1.0f,    Slope::Slope12, true },
        { BandType::Bell,      4000.0f,  1.0f,    Slope::Slope12, true },
        { BandType::HighShelf, 8000.0f,  0.7071f, Slope::Slope12, true },
        { BandType::HighCut,   18000.0f, 0.7071f, Slope::Slope24, false },
    } };

    ParametricEqProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        if (paramId == outputGainParamId)
            return true;
        if (paramId < firstBandParamId)
            return false;

        const auto rel = paramId - firstBandParamId;
        if ((int) (rel / bandParamStride) >= numBands)
            return false;

        const auto field = (BandField) (rel % bandParamStride);
        return field == BandField::Freq || field == BandField::Gain || field == BandField::Q;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. spectrumBandCount values in [0, 1].
    void copySpectrumBands (float* dest) const noexcept;

    // Auto Gain target dB, 0 when off. For tests.
    float getAutoGainDb() const noexcept { return autoGainTargetDb.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Parametric EQ"; }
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

    // For tests. Normalised sections; returns their count.
    struct Section { double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; };
    static constexpr int maxSections = 4;
    static int designBand (int type, int slope, double freq, double gainDb, double q,
                           double sampleRate, std::array<Section, maxSections>& out) noexcept;

private:
    static constexpr int coefficientInterval = 32;
    static constexpr int maxChannels = 2;

    struct Band
    {
        std::atomic<int> on { 0 };
        std::atomic<int> type { 0 };
        std::atomic<int> slope { 0 };
        ModulatableParam freq { 1000.0f };
        ModulatableParam gain { 0.0f };
        ModulatableParam q { 1.0f };

        // Audio thread only.
        std::array<Section, maxSections> sections {};
        double state[maxSections][maxChannels][2] {};
        int sectionCount = 0;
        int appliedOn = -1, appliedType = -1, appliedSlope = -1;
        float appliedFreq = -1.0f, appliedGain = 0.0f, appliedQ = -1.0f;
        bool identity = false;   // flat Bell or Shelf, skipped

        void clearState() noexcept;
    };

    std::array<Band, numBands> bands;
    ModulatableParam outputGain { 1.0f };

    // --- Auto Gain ---
    static constexpr int autoGainInterval = 512;
    void updateAutoGainTarget() noexcept;
    std::atomic<int> autoGainValue { 0 };
    std::atomic<float> autoGainTargetDb { 0.0f };
    AutoGainCompensation autoGainCurve;
    juce::SmoothedValue<float> autoGainRamp { 1.0f };
    // Audio thread only.
    int appliedAutoGain = 0;
    bool autoGainDirty = true;        // response changed since evaluation
    bool autoGainSnap = true;         // first evaluation jumps, no ramp
    int samplesSinceAutoGain = 0;

    double currentSampleRate = 44100.0;

    static constexpr int fftOrder = 11;
    static constexpr int fftSize = 1 << fftOrder;
    juce::dsp::FFT spectrumFft { fftOrder };
    juce::dsp::WindowingFunction<float> spectrumWindow { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratch;   // 2*fftSize, sized in prepareToPlay
    SpectrumAnalyzer outputSpectrum { fftOrder, spectrumBandCount };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ParametricEqProcessor)
};

} // namespace loom
