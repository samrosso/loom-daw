#include "PluginEditor.h"

LoomTestPluginEditor::LoomTestPluginEditor (LoomTestPluginProcessor& p)
    : juce::AudioProcessorEditor (p),
      attachment (p.getLevelParameter(), slider)
{
    label.attachToComponent (&slider, true);
    addAndMakeVisible (label);
    addAndMakeVisible (slider);

    attachment.sendInitialUpdate();

    setSize (260, 60);
}

void LoomTestPluginEditor::resized()
{
    slider.setBounds (70, 18, getWidth() - 80, 24);
}
