#include "PluginProcessor.h"

#include <cstdlib>

LoomCrashTestPluginProcessor::LoomCrashTestPluginProcessor()
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                       .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    // The entire point of this plugin, see the class comment. std::abort()
    // rather than a null-pointer write: guaranteed, portable, unambiguous
    // abnormal termination, not undefined behaviour a future compiler could
    // optimise away.
    std::abort();
}

// Required, standard JUCE plugin-client boilerplate; see
// TestFixtures/LoomTestPlugin/PluginProcessor.cpp's identical comment.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LoomCrashTestPluginProcessor();
}
