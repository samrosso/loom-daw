#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/**
    A minimal, real VST3 plugin used only to exercise Loom's plugin hosting
    (Source/PluginHosting, ProjectController's loadPlugin/showPluginGui/
    syncPluginParams) end to end. §8 M5's acceptance criteria need an actual
    plugin to load, and §2.3 forbids committing one to the repo. Building our
    own tiny fixture from JUCE's `juce_add_plugin` (see ../CMakeLists.txt)
    satisfies that without depending on a third-party download mid-build.

    One parameter (`level`), applied as a real (if trivial) gain so the
    plugin is functionally genuine rather than a no-op stub, plus a real
    editor (see PluginEditor.h) so M5's "adjusting a mapped parameter in the
    plugin's own GUI updates the corresponding macro knob" criterion is
    exercised through the actual mechanism a real plugin's editor would use
    (RangedAudioParameter::setValueNotifyingHost), not a shortcut.

    M11: also declares a second input bus ("Sidechain", disabled by default)
    so PluginHostingTests.cpp can exercise
    ProjectController::buildPluginAudioPorts/setPluginBusEnabled against a
    real multi-bus plugin instance.
*/
class LoomTestPluginProcessor final : public juce::AudioProcessor
{
public:
    LoomTestPluginProcessor();
    ~LoomTestPluginProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Loom Test Plugin"; }
    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // M8 (§7): a real (if minimal) implementation, not a stub, so
    // ProjectPersistenceTests.cpp's round trip proves VST3PluginInstance's
    // (JUCE's own code, not this project's) getStateInformation/
    // setStateInformation relay actually reaches a real plugin's state
    // rather than only being exercised against a no-op. `level`'s range is
    // 0..1 (see the .cpp), so its plain value doubles as its normalised one;
    // no conversion needed for setValueNotifyingHost().
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioParameterFloat& getLevelParameter() noexcept { return *level; }

private:
    juce::AudioParameterFloat* level = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomTestPluginProcessor)
};
