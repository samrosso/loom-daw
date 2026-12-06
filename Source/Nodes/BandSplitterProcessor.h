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

/** Stereo in, three band outs, NodeKind::BandSplitter.

    DESIGN NOTE: Butterworth stages cascade per Slope.
    Order 2 sums flat.
    DESIGN NOTE: Low is phase-matched, avoiding dips.
    DESIGN NOTE: coefficients update in place, no allocation.
    DESIGN NOTE: Low's output aliases the input. */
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
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == lowGainParamId || paramId == midGainParamId || paramId == highGainParamId;
    }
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

    // Cascaded biquad stages for one channel.
    struct Cascade
    {
        std::array<juce::dsp::IIR::Filter<float>, (size_t) maxSlopeOrder> stages;

        // Message thread. Stages share one coefficient object.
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

        // Audio thread. Clears idle stages [first, end).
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

        // First stage reads `src`, saving a copy pass.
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
    // Mid/High crossover applied to Low for phase.
    Cascade lowCompLowPass[numChannels], lowCompHighPass[numChannels];

    // Sized in prepareToPlay, never reallocated.
    juce::AudioBuffer<float> lowScratch, midHighScratch, midScratch, highScratch, lowCompScratch;

    std::atomic<float> lowMidFreqHz { 250.0f };
    std::atomic<float> midHighFreqHz { 2500.0f };
    std::atomic<float> slopeValue { 2.0f };

    // Linear gain. Modulation ramps arrive in dB.
    ModulatableParam lowGain { 1.0f };
    ModulatableParam midGain { 1.0f };
    ModulatableParam highGain { 1.0f };
    std::vector<float> dbToGainScratch;   // sized in prepareToPlay, audio-thread only

    double currentSampleRate = 44100.0;
    float appliedLowMidFreqHz = -1.0f;    // audio only. -1 forces apply.
    float appliedMidHighFreqHz = -1.0f;
    int appliedSlopeOrder = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BandSplitterProcessor)
};

} // namespace loom
