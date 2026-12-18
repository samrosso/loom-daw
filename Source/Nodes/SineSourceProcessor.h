#pragma once

#include "NodeProcessorBase.h"

namespace loom
{

/**
    Sine test fixture, not a NodeKind.
    Used by render tests and --audio-selftest.
*/
class SineSourceProcessor final : public NodeProcessorBase
{
public:
    explicit SineSourceProcessor (float frequencyHz = 440.0f, float amplitude = 0.5f);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "SineSource (test fixture)"; }
private:
    const float frequency;
    const float amplitude;
    double phase = 0.0;
    double phaseIncrement = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SineSourceProcessor)
};

} // namespace loom
