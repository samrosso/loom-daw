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

/** Stereo in -> three independent stereo outs (Low/Mid/High), backing
    NodeKind::BandSplitter. Two crossover points (Low/Mid Freq, Mid/High
    Freq) split the input into three bands; Slope sets how many matched-Q
    Butterworth biquad stages are cascaded per crossover (steeper with more
    stages — see this class's own DESIGN NOTE); Low/Mid/High Gain are
    independent smoothed post-split output gains, one per band.

    DESIGN NOTE, crossover topology: each crossover point is realized as a
    cascade of `slopeOrder` (1..maxSlopeOrder) matched low-pass/high-pass
    juce::dsp::IIR::Filter<float> pairs, every stage of a pair sharing the
    same Butterworth Q (0.7071) and cutoff. slopeOrder == 2 is the classic
    Linkwitz-Riley-4 crossover (two cascaded 2-pole Butterworth stages per
    branch, -6dB at the crossover point, phase-matched so Low+High sums back
    to flat) — the default. Other orders trade that exact flat-sum property
    for a shallower (order 1, ~12dB/oct) or steeper (order 3/4, ~36/48dB/oct)
    transition, which is the whole point of the Slope knob — a deliberate,
    documented tradeoff for a creative/musical control, not an attempt at a
    mastering-grade crossover.

    DESIGN NOTE, Low band phase compensation: Mid and High both pass
    through the Mid/High crossover, whose summed LP + HP response is an
    allpass at the default slope, but Low never did. So the three bands
    summed with a phase mismatch near Mid/High Freq (about -2.7 dB with
    crossovers an octave apart). Low now also runs through that crossover's
    LP and HP cascades, summed, so all three bands share its response and
    Low + Mid + High equals the two crossovers' own sums in series: flat at
    slope 2. Low's magnitude is unchanged at slope 2 (an allpass); at other
    slopes it picks up the same sum response the Mid/High pair already has.

    DESIGN NOTE, block-rate coefficients: like CompressorProcessor/
    ChorusProcessor/ReverbProcessor (and unlike FilterProcessor's TPT path —
    see that class's own header comment), juce::dsp::IIR::Coefficients aren't
    designed for fast per-sample modulation, so Low/Mid Freq and Curves are
    only re-applied once per block, not per-sample. Each cascade owns one
    coefficient object built in prepareToPlay and overwritten in place, so
    a frequency change never allocates on the audio thread.

    DESIGN NOTE, multi-output buses: the first node in this codebase with
    more than one audio OUTPUT bus (Compressor's Sidechain precedent is
    multi-INPUT) — GraphModel::audioChannelRangeForPort already handles this
    generically (declaration-order cumulative sum, direction-filtered), so no
    GraphModel changes were needed; see that function's own comment. Output
    bus 0 (Low) aliases the same process-block buffer channels as the main
    input bus, same as any ordinary in-place effect — processBlock() reads
    the input into scratch buffers before writing any output, so that
    aliasing is never a hazard here. */
class BandSplitterProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t lowMidFreqParamId = 1;
    static constexpr uint32_t midHighFreqParamId = 2;
    static constexpr uint32_t slopeParamId = 3;
    static constexpr uint32_t lowGainParamId = 4;
    static constexpr uint32_t midGainParamId = 5;
    static constexpr uint32_t highGainParamId = 6;

    static constexpr int maxSlopeOrder = 4;

    BandSplitterProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Band Splitter"; }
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
    static constexpr int numChannels = 2;

    // One cascade of up to maxSlopeOrder matched Butterworth biquad stages,
    // for one channel — see this class's "crossover topology" DESIGN NOTE.
    struct Cascade
    {
        std::array<juce::dsp::IIR::Filter<float>, (size_t) maxSlopeOrder> stages;

        // Message thread (prepareToPlay). One biquad coefficient object
        // shared by every stage, at its final order, so the audio thread
        // only ever overwrites it in place.
        void prepare (double sampleRate, int samplesPerBlock)
        {
            const juce::dsp::IIR::Coefficients<float>::Ptr shared = new juce::dsp::IIR::Coefficients<float> (
                juce::dsp::IIR::ArrayCoefficients<float>::makeAllPass (sampleRate, 1000.0f));
            for (auto& s : stages)
            {
                s.coefficients = shared;
                s.prepare ({ sampleRate, (juce::uint32) samplesPerBlock, 1 });
                s.reset();
            }
        }

        // Audio thread. No allocation.
        void setCoefficients (const std::array<float, 6>& biquad) noexcept
        {
            *stages[0].coefficients = biquad;
        }

        // Audio thread. Clears stages [first, end): ones that sat idle while
        // Slope was lower and would otherwise replay stale state.
        void resetFrom (int first) noexcept
        {
            for (int s = juce::jmax (0, first); s < maxSlopeOrder; ++s)
                stages[(size_t) s].reset();
        }

        void process (float* data, int numSamples, int order)
        {
            for (int stage = 0; stage < order; ++stage)
                for (int i = 0; i < numSamples; ++i)
                    data[i] = stages[(size_t) stage].processSample (data[i]);
        }

        // Same cascade as process(), but its first stage reads from a
        // separate source buffer instead of `dst` - fuses the "copy the
        // shared starting point into this destination" step into the
        // first biquad stage's own pass, instead of paying for a separate
        // copyFrom before filtering in place.
        void processFrom (const float* src, float* dst, int numSamples, int order)
        {
            if (order <= 0)
                return;

            for (int i = 0; i < numSamples; ++i)
                dst[i] = stages[0].processSample (src[i]);

            for (int stage = 1; stage < order; ++stage)
                for (int i = 0; i < numSamples; ++i)
                    dst[i] = stages[(size_t) stage].processSample (dst[i]);
        }
    };

    Cascade lowMidLowPass[numChannels], lowMidHighPass[numChannels];
    Cascade midHighLowPass[numChannels], midHighHighPass[numChannels];
    // The Mid/High crossover again, applied to Low - see the phase
    // compensation DESIGN NOTE.
    Cascade lowCompLowPass[numChannels], lowCompHighPass[numChannels];

    // Scratch copies of the signal at each split stage — sized once in
    // prepareToPlay, never reallocated on the audio thread (same precedent
    // SaturationProcessor::dryBuffer already established).
    juce::AudioBuffer<float> lowScratch, midHighScratch, midScratch, highScratch, lowCompScratch;

    std::atomic<float> lowMidFreqHz { 250.0f };
    std::atomic<float> midHighFreqHz { 2500.0f };
    std::atomic<float> slopeValue { 2.0f };

    // Store post-decibelsToGain LINEAR gain, same as before ModulatableParam.
    // An incoming modulation ramp is in this param's descriptor dB units, so
    // setParamValueRamp() converts through dbToGainScratch before pushRamp().
    ModulatableParam lowGain { 1.0f };
    ModulatableParam midGain { 1.0f };
    ModulatableParam highGain { 1.0f };
    std::vector<float> dbToGainScratch;   // sized in prepareToPlay, audio-thread only

    double currentSampleRate = 44100.0;
    float appliedLowMidFreqHz = -1.0f;    // audio-thread only — forces a (re-)apply on the first block
    float appliedMidHighFreqHz = -1.0f;
    int appliedSlopeOrder = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BandSplitterProcessor)
};

} // namespace loom
