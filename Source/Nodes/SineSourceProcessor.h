#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Generates a sine tone on both output channels. Not a NodeKind, not in the
    M2 palette, not reachable from the UI — a test fixture only, used by:

      - the offline deterministic render test (§2.3's CI-safe gate for the
        real-time path), as the "known input" feeding a Gain node;
      - --audio-selftest (Main.cpp), which seeds a real Sine -> Gain -> Output
        chain to prove LoomAudioEngine/AudioDeviceManager actually produce
        sound through a real device — the one thing the offline test can't
        cover, since it never touches AudioDeviceManager.

    "Sine-wave -> Gain -> Output" is M3's acceptance-test scenario, not a
    product feature — nothing in the guide's node catalogue calls for a
    user-facing oscillator, so this deliberately isn't wired into
    ProjectController::buildDescriptor.
*/
class SineSourceProcessor final : public juce::AudioProcessor
{
public:
    explicit SineSourceProcessor (float frequencyHz = 440.0f, float amplitude = 0.5f);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "SineSource (test fixture)"; }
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
    const float frequency;
    const float amplitude;
    double phase = 0.0;
    double phaseIncrement = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SineSourceProcessor)
};

} // namespace loom
