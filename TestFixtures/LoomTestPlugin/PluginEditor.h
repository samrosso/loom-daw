#pragma once

#include "PluginProcessor.h"

class LoomTestPluginEditor final : public juce::AudioProcessorEditor
{
public:
    explicit LoomTestPluginEditor (LoomTestPluginProcessor& p);

    void resized() override;

private:
    juce::Label label { {}, "Level" };
    juce::Slider slider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::SliderParameterAttachment attachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomTestPluginEditor)
};
