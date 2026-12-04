#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/** Two stereo audio inputs -> one stereo output, one smoothed "Balance"
    parameter [-1, 1]. An equal-power crossfader: Balance = -1 is Audio In 1
    alone, Balance = +1 is Audio In 2 alone, Balance = 0 sums both at
    0.7071. Port/param ids match ProjectController::buildDescriptor's
    NodeKind::Fade case.

    Per sample, with k = Balance:
        p     = (k + 1) * 0.5;                       // [-1, 1] -> [0, 1]
        theta = p * MathConstants<float>::halfPi;    // 0 -> pi/2
        g1    = cos (theta);   g2 = sin (theta);
        out   = g1 * in1 + g2 * in2;

    DESIGN NOTE, equal-power vs. the linear example: the original request
    illustrated Balance with a LINEAR mix ("k = -0.5 -> In1 75% / In2
    25%"). On being asked, the user chose EQUAL-POWER instead — constant
    perceived loudness across the sweep. Equal-power gives ~0.92 / ~0.38
    amplitude at k = -0.5, which deliberately does NOT match that 75/25
    figure: same direction, different law, chosen on purpose. A linear
    crossfade sags ~3 dB in the middle of the sweep; equal-power holds level
    flat because g1^2 + g2^2 == 1 for every k.

    DESIGN NOTE, per-sample sin/cos: the gain pair is recomputed with
    std::sin / std::cos every sample rather than via a lookup table.
    AudioSwitchProcessor's own equal-power multi-rail crossfade already
    established per-sample std::sin / std::cos as accepted RT practice in
    this codebase (see AudioSwitchProcessor::processBlock) — the
    transcendental cost is negligible next to the surrounding graph work,
    and a table would add state plus interpolation error for no measurable
    gain.
*/
class FadeProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    FadeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    const juce::String getName() const override { return "Fade"; }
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
    static constexpr uint32_t balanceParamId = 1;

    ModulatableParam balance { 0.0f };

    // Independent scratch copy of both input buses (channels 0/1 = Audio In
    // 1, channels 2/3 = Audio In 2), sized once in prepareToPlay, never
    // reallocated on the audio thread — same precedent StereoMergerProcessor
    // and AudioSwitchProcessor already set. Audio Out aliases Audio In 1's
    // graph buffer channels, so both inputs must be read out before the
    // output is written.
    juce::AudioBuffer<float> inputScratch;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FadeProcessor)
};

} // namespace loom
