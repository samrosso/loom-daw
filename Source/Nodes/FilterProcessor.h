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

/** Stereo in -> stereo out, multi-mode resonant filter backing
    NodeKind::Filter. Wraps juce::dsp::StateVariableTPTFilter<float>, which is
    explicitly designed for per-sample cutoff/resonance modulation (its own
    header doc calls this out) - Cutoff/Resonance ride a SmoothedValue that's
    re-applied to the filter every sample rather than once per block, unlike
    the block-rate coefficient pushes used by CompressorProcessor/
    ChorusProcessor/ReverbProcessor (whose underlying JUCE classes don't make
    that same "built for fast modulation" claim).

    Mode (Low/High/Band-pass/Low-shelf/High-shelf/Peak) is a stepped param,
    not a continuous one - same "float 0/1 toggle, no smoothing" precedent
    SamplerProcessor's Loop/One-Shot params already established - applied
    only when it actually changes (checked once per block) rather than every
    sample.

    DESIGN NOTE, Slope: a second stepped param, meaningful only for
    LowPass/HighPass/BandPass (ignored for the three shelf/peak biquad
    modes, same "always a real param, frontend hides it when it doesn't
    apply" precedent Gain already set for the opposite case). Slope0 (6dB/
    oct) on LowPass/HighPass is a genuine first-order filter - a real pole,
    not a cascade - built from juce::dsp::IIR::Coefficients::
    makeFirstOrderLowPass/HighPass, recomputed at block rate exactly like
    the shelf/peak path just above (a 1-pole filter has no Q, so Resonance
    has no effect at this tier - same "control declared but inert for this
    mode" shape Gain already has on LowPass/HighPass/BandPass). Slope1
    (12dB/oct) is this class's original, sole behaviour: one
    StateVariableTPTFilter stage. Slope2 (24dB/oct) cascades a second
    identical stage, same cutoff/resonance applied to both every sample.
    BandPass has no first-order tier (a bandpass response is never
    realizable as a single real pole), so its three Slope steps instead
    select 1/2/4 cascaded TPT bandpass stages - each stage contributes 6dB/
    oct per side (a 2-pole/1-zero bandpass section's own asymptotic
    rolloff), so N stages yield 6N dB/oct: Slope0=6, Slope1=12, Slope2=24,
    keeping the three Slope labels' literal dB/oct meaning true for every
    mode. Compatibility note: Slope's default (resetValue 1 = "12dB/oct")
    reproduces this class's exact pre-Slope behaviour for LowPass/HighPass
    (always a single TPT stage), but NOT for BandPass, whose only prior
    behaviour was a single stage (what is now Slope0/6dB) - a project saved
    before this param existed will load its BandPass nodes one cascade
    step steeper than before. Accepted deliberately: a single numeric
    default can't reproduce "1 stage" for BandPass and "1 stage" for
    LowPass/HighPass AND read as "12dB/oct" in the UI for both, and 12dB/
    oct is the more broadly useful default to land on for a first exposure
    of this control.

    DESIGN NOTE, shelf/peak modes: juce::dsp::StateVariableTPTFilterType has
    no shelf or peak variant (checked against the real JUCE 9 header - it
    only declares lowpass/bandpass/highpass), so those three modes are a
    second filter entirely, juce::dsp::IIR::Filter<float> driven by
    IIR::Coefficients<float>::makeLowShelf/makeHighShelf/makePeakFilter (the
    standard RBJ Audio EQ Cookbook biquads JUCE itself ships). Coefficients
    are recomputed at block rate (checked once per block against the last
    applied Cutoff/Resonance/Gain, like Mode already was) rather than
    per-sample like the TPT filter's own Cutoff/Resonance - IIR::Filter's
    coefficients aren't designed for fast modulation the way StateVariableTPT
    explicitly is, and a block-rate update is inaudible for a knob-driven
    control rather than an audio-rate one. The two filters are mutually
    exclusive per block (only one is ever fed the buffer), selected by
    whether the applied mode is one of the three original TPT types or one
    of the three new IIR ones - both keep their own internal state
    (StateVariableTPTFilter::reset() / IIR::Filter::reset()) across a mode
    switch so neither carries stale history into the other.

    DESIGN NOTE, per-sample modulation ramp: this is the first node to
    override ParameterizedNode::setParamValueRamp (see that method's own
    comment) - a natural fit precisely because the TPT path already
    re-applies Cutoff/Resonance every sample, per the class comment above.
    When ModulationRouter::deliverBlock() publishes a genuine per-sample
    curve (a fast LFO wired into Cutoff, say), the TPT loop uses it
    directly via SmoothedValue::setCurrentAndTargetValue() each sample -
    NOT setTargetValue() + getNextValue(), which would additionally
    low-pass the already-real curve through a second, redundant ~20ms ramp
    on top of it. setCurrentAndTargetValue() keeps the SmoothedValue's own
    internal state exactly in sync with the ramp, so if the ramp stops
    arriving next block (route removed), getNextValue() resumes from
    exactly where the ramp left off with no jump. The shelf/peak IIR path
    deliberately does NOT consume the ramp (only its block-final value, via
    the ordinary SmoothedValue target setParamValueRamp's own override
    updates) - unchanged from this class's pre-per-sample behaviour, and
    consistent with the shelf/peak DESIGN NOTE above: IIR coefficients
    aren't designed for fast modulation either way.

    DESIGN NOTE, Auto Gain: a stepped on/off param (default off, so older
    projects render unchanged). When on, the node's current response is
    rebuilt as normalised biquads and handed to AutoGainCompensation, whose
    clamped dB result drives a 50 ms output gain ramp. The TPT stages are
    described by their RBJ equivalents (an SVF under the TPT bilinear map
    has exactly the RBJ LPF/HPF/constant-skirt BPF response at Q =
    Resonance), the Slope6 path by makeFirstOrderLowPass/HighPass's own
    formula, and the shelf/peak path by the live filter's own coefficients.
    Re-evaluated at most once per block, only when Mode/Slope/Cutoff/
    Resonance/Gain moved, from the block-final Cutoff/Resonance: a fast LFO
    on Cutoff gets a block-rate compensation, smoothed by the ramp. The
    output spectrum is fed after the compensation, so it still shows what
    leaves the node. */
class FilterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t cutoffParamId = 1;
    static constexpr uint32_t resonanceParamId = 2;
    static constexpr uint32_t modeParamId = 3;
    static constexpr uint32_t gainParamId = 4;   // dB - only meaningful for LowShelf/HighShelf/Peak
    static constexpr uint32_t slopeParamId = 5;  // only meaningful for LowPass/HighPass/BandPass - see class DESIGN NOTE
    static constexpr uint32_t autoGainParamId = 6;  // 0/1 - see the Auto Gain DESIGN NOTE

    // Shared by FilterTraits' descriptor and ProjectState::migrateLegacyParams,
    // which appends it to a Filter saved before it existed. Off by default,
    // so an older project renders unchanged.
    [[nodiscard]] static ParamDescriptor makeAutoGainParam()
    {
        return { autoGainParamId, "Auto Gain", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }

    // Declaration order matches ProjectController::buildDescriptor's
    // NodeKind::Filter Mode range (0..5) and ui/src/nodes/DeviceNode.tsx's
    // STEPPED_OPTION_LABELS["filter"]["Mode"] list exactly.
    enum class Mode { LowPass = 0, HighPass = 1, BandPass = 2, LowShelf = 3, HighShelf = 4, Peak = 5 };

    // Declaration order matches ProjectController::buildDescriptor's
    // NodeKind::Filter Slope range (0..2) and ui/src/nodes/DeviceNode.tsx's
    // STEPPED_OPTION_LABELS["filter"]["Slope"] list exactly - see this
    // class's own Slope DESIGN NOTE for what each step means per mode.
    enum class Slope { Slope6 = 0, Slope12 = 1, Slope24 = 2 };

    // Number of log-spaced magnitude bands published for FilterNode.tsx's
    // spectrum-analyzer overlay - deliberately coarse (see the spectrum
    // DESIGN NOTE below). Shared with ProjectController::FilterSpectrumChange.
    static constexpr int spectrumBandCount = kFilterSpectrumBandCount;   // NodeDisplayTypes.h

    FilterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread reads of the audio thread's latest published spectra,
    // for FilterNode.tsx's analyzer overlay (post-filter drawn over pre-
    // filter). Each fills `dest` with exactly spectrumBandCount values,
    // normalised to [0, 1] (0 = at/below the -100 dBFS floor, 1 = 0 dBFS),
    // log-spaced ~20 Hz .. min(20 kHz, Nyquist), with the analyzer's own
    // fall-off ballistics already applied audio-thread-side. "Input" is the
    // raw signal reaching the node; "output" is post-filter. Same single-
    // writer/single-reader std::atomic contract LevelTapProcessor::level
    // uses project-wide - see this class's spectrum DESIGN NOTE.
    void copyInputSpectrumBands (float* dest) const noexcept;
    void copyOutputSpectrumBands (float* dest) const noexcept;

    // The dB Auto Gain is currently ramping toward; 0 while Auto Gain is
    // off. Audio-thread written, safe to read from any thread. For tests.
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

    // Shared exit of all three DSP paths: Auto Gain, then the post-filter
    // spectrum feed.
    void finishBlock (juce::AudioBuffer<float>& buffer, int mode);
    void updateAutoGainTarget (int mode);

    // Up to 4 cascaded stages - the most any Slope step needs (BandPass's
    // Slope24 = 4 stages, see class DESIGN NOTE). Only the first
    // activeTptStages of these are ever touched in a given block.
    std::array<juce::dsp::StateVariableTPTFilter<float>, 4> tptStages;
    juce::dsp::IIR::Filter<float> firstOrderFilter[2];  // one per channel - LowPass/HighPass Slope6 only, see DESIGN NOTE
    juce::dsp::IIR::Filter<float> shelfPeakFilter[2];   // one per channel - L/R, matches this node's fixed stereo buses

    ModulatableParam cutoff { 1000.0f };
    ModulatableParam resonance { 0.7071f };
    std::atomic<int> modeValue { 0 };    // Mode, stored as int for atomic<>
    std::atomic<int> slopeValue { (int) Slope::Slope12 };   // Slope, stored as int for atomic<> - default reproduces pre-Slope behaviour on LowPass/HighPass, see DESIGN NOTE
    std::atomic<float> gainDb { 0.0f };

    double currentSampleRate = 44100.0;
    int appliedMode = -1;           // audio-thread only - forces a (re-)apply on the first block
    int appliedSlope = -1;          // audio-thread only - forces a (re-)apply on the first block
    int activeTptStages = 0;        // audio-thread only - derived from mode+slope, see .cpp
    bool useFirstOrderLpHp = false; // audio-thread only - derived from mode+slope, see .cpp
    float appliedCutoff = -1.0f;    // audio-thread only - shelf/peak AND first-order coefficient cache, see .cpp (mutually exclusive paths, safe to share)
    float appliedResonance = -1.0f;
    float appliedGainDb = 0.0f;

    // --- Auto Gain (see DESIGN NOTE) ---
    std::atomic<int> autoGainValue { 0 };
    std::atomic<float> autoGainTargetDb { 0.0f };
    AutoGainCompensation autoGainCurve;
    juce::SmoothedValue<float> autoGainRamp { 1.0f };
    // Audio-thread only: the inputs the current target was computed from.
    int autoGainMode = -1, autoGainSlope = -1;
    float autoGainCutoff = -1.0f, autoGainResonance = -1.0f, autoGainGain = 0.0f;
    bool autoGainSnap = true;   // next target is applied with no ramp (first block after prepare)

    // DESIGN NOTE, low-res spectrum overlay: FilterNode.tsx draws the
    // post-filter signal's spectrum over the pre-filter signal's (darker,
    // behind), both as coarse bar graphs behind the static response curve.
    // Each measurement point is an Analysis::SpectrumAnalyzer: a fixed
    // 512-point FFT (fftOrder 9) on a mono sum of the block, gated to at
    // most one transform per fftSize accumulated samples, so the cost stays
    // bounded at ~sampleRate/fftSize (~94/s at 48k) transforms per point
    // regardless of the host block size. Only spectrumBandCount (24)
    // log-spaced magnitude bands are published per point, pre-normalised to
    // [0, 1], so the per-tick bridge payload stays tiny. The FFT/window
    // calls allocate nothing (juce::dsp::FFT builds its twiddle tables in
    // its constructor; performFrequencyOnlyForwardTransform /
    // multiplyWithWindowingTable are pure arithmetic on the shared
    // pre-sized scratch buffer) - RT-safe by the same standard this file's
    // DSP already holds to, and the pattern juce::dsp::Convolution itself
    // uses on the audio thread. All buffers are sized once in prepareToPlay
    // and never reallocated on the audio thread. The FFT engine, window,
    // and scratch buffer are shared across both points (each feedBlock()
    // call is self-contained, working only in the scratch buffer it is
    // handed) - see SpectrumAnalyzer.h's own class comment for why they
    // stay caller-owned rather than living inside the analyzer itself.
    //
    // Extracted into Source/Nodes/Analysis/SpectrumAnalyzer.h for the Meter
    // node views design's Phase 3 ("Spectrum family") so MeterProcessor can
    // reuse this exact analysis at a different resolution (order 11/96
    // bands) instead of a second, potentially-diverging implementation -
    // behaviour here is unchanged; fftOrder/spectrumBandCount are still
    // this class's own constants, just now passed as constructor arguments
    // rather than baked into a private nested struct.
    static constexpr int fftOrder = 9;
    static constexpr int fftSize = 1 << fftOrder;

    juce::dsp::FFT spectrumFft { fftOrder };
    juce::dsp::WindowingFunction<float> spectrumWindow { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::vector<float> spectrumScratch; // 2*fftSize - shared in-place FFT work buffer
    SpectrumAnalyzer inputSpectrum { fftOrder, spectrumBandCount };   // pre-filter (raw signal reaching the node)
    SpectrumAnalyzer outputSpectrum { fftOrder, spectrumBandCount };  // post-filter (what leaves the node)

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FilterProcessor)
};

} // namespace loom
