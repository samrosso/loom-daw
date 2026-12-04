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

/** Stereo in -> stereo out, 8-band parametric EQ backing NodeKind::ParametricEq.

    Every band is the same shape: On, Type, Freq, Gain, Q and Slope, all
    ordinary ParamDescriptors (ProjectController::buildDescriptor's
    NodeKind::ParametricEq case), so MIDI Learn, modulation, automation,
    group exposure and presets work on every band with no bespoke state.
    A band's param id is bandParamId (band, field) - see BandField. Output
    Gain is the one node-level param.

    Type (Bell / Low Shelf / High Shelf / Low Cut / High Cut / Notch) and
    Slope (12 / 24 / 48 dB/oct, Low Cut / High Cut only) are stepped. The
    filters are the RBJ Audio EQ Cookbook biquads, computed here into plain
    doubles rather than through juce::dsp::IIR::Coefficients (whose factory
    functions return a heap-allocated, reference-counted object, which this
    node must not do on the audio thread). ui/src/nodes/ParametricEqNode.tsx
    evaluates the exact same formulas for its response curve.

    DESIGN NOTE, cut slopes: 12 dB/oct is one biquad at the band's own Q.
    24 and 48 dB/oct cascade 2 and 4 biquads at the Butterworth section Qs
    for order 4 and 8, so the default Q (0.7071) gives a flat, maximally
    flat passband. The band's Q then scales the LAST (highest-Q) section by
    Q / 0.7071, so raising Q still adds a resonant peak at the corner the
    way it does on the 12 dB/oct slope. ParametricEqNode.tsx mirrors this.

    DESIGN NOTE, coefficient rate: coefficients are recomputed every
    coefficientInterval (32) samples, not once per block, and only while a
    band's Freq/Gain/Q actually moved. A modulated or knob-dragged band
    therefore sweeps smoothly regardless of the host block size, at a cost
    that is zero for a settled band. The Freq/Gain/Q ModulatableParams are
    advanced once per sample (getNextValue for the chunk's first sample,
    skip for the rest), so a router per-sample ramp lands at the chunk's
    resolution rather than being low-passed a second time.

    DESIGN NOTE, flat bands cost nothing: a Bell or Shelf at 0 dB is an
    exact identity, so it is skipped outright. Its filter state is cleared
    when it becomes non-flat again, as it is when a band is switched on or
    its Type or Slope changes. A Type/Slope/On change is a hard switch, no
    crossfade - the same contract FilterProcessor's Mode already has.

    DESIGN NOTE, analyzer: one post-EQ Analysis::SpectrumAnalyzer at
    order 11 (2048-point) and spectrumBandCount (64) log-spaced bands - finer
    than FilterProcessor's 512/24, the resolution the user asked for, and
    the same order MeterProcessor already runs. Owned buffers, sized once in
    prepareToPlay, never reallocated on the audio thread.

    DESIGN NOTE, Auto Gain: a stepped on/off node-level param (default off,
    so older projects render unchanged). When on, every active band's live
    sections are handed to AutoGainCompensation, and its clamped dB result
    drives a 50 ms ramp multiplied into Output Gain. Re-evaluated only when
    a band's coefficients or On/Type/Slope changed, and at most once per
    autoGainInterval (512) samples, since a full 8-band, 48 dB/oct curve is
    ~8k probe evaluations. Output Gain itself is never compensated: it is
    the user's deliberate level, applied on top. The analyzer sees the
    compensated signal, i.e. what leaves the node. */
class ParametricEqProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numBands = 8;
    static constexpr int spectrumBandCount = kParametricEqSpectrumBandCount;   // NodeDisplayTypes.h

    // Declaration order matches ui/src/nodes/DeviceNode.tsx's
    // STEPPED_OPTION_LABELS["parametricEq"]["Type"] and
    // ParametricEqNode.tsx's own TYPE_* constants exactly.
    enum class BandType { Bell = 0, LowShelf = 1, HighShelf = 2, LowCut = 3, HighCut = 4, Notch = 5 };
    static constexpr int numBandTypes = 6;

    // 12 / 24 / 48 dB/oct - see the cut slopes DESIGN NOTE.
    enum class Slope { Slope12 = 0, Slope24 = 1, Slope48 = 2 };

    enum class BandField : uint32_t { On = 0, Type = 1, Freq = 2, Gain = 3, Q = 4, Slope = 5 };

    static constexpr uint32_t outputGainParamId = 1;
    static constexpr uint32_t autoGainParamId = 2;   // 0/1 - see the Auto Gain DESIGN NOTE

    // Shared by ParametricEqTraits' descriptor and ProjectState::
    // migrateLegacyParams, which appends it to an EQ saved before it existed.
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

    // Shared with ProjectController::buildDescriptor so the descriptor and a
    // freshly-constructed processor agree from the start. Every band starts
    // flat (0 dB); the two cut bands start switched off.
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
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Fills `dest` with exactly spectrumBandCount post-EQ
    // values, normalised to [0, 1] - see SpectrumAnalyzer::copyBands.
    void copySpectrumBands (float* dest) const noexcept;

    // The dB Auto Gain is currently ramping toward; 0 while Auto Gain is
    // off. Audio-thread written, safe to read from any thread. For tests.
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

    // Exposed for ParametricEqProcessorTests: the normalised biquad sections
    // (a0 == 1) a band of this type/slope/freq/gain/q resolves to at
    // `sampleRate`. Returns the section count (1, 2 or 4).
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
        bool identity = false;   // a flat Bell/Shelf, skipped - see DESIGN NOTE

        void clearState() noexcept;
    };

    std::array<Band, numBands> bands;
    ModulatableParam outputGain { 1.0f };

    // --- Auto Gain (see DESIGN NOTE) ---
    static constexpr int autoGainInterval = 512;
    void updateAutoGainTarget() noexcept;
    std::atomic<int> autoGainValue { 0 };
    std::atomic<float> autoGainTargetDb { 0.0f };
    AutoGainCompensation autoGainCurve;
    juce::SmoothedValue<float> autoGainRamp { 1.0f };
    // Audio thread only.
    int appliedAutoGain = 0;
    bool autoGainDirty = true;        // a band's response changed since the last evaluation
    bool autoGainSnap = true;         // the first evaluation after prepare jumps, no ramp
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
