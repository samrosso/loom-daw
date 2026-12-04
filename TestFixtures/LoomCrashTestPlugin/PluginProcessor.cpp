#include "PluginProcessor.h"

#include <cstdlib>

LoomCrashTestPluginProcessor::LoomCrashTestPluginProcessor()
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                       .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    // abort(), not a null write: UB could be optimised away.
    std::abort();
}

// Required: the JUCE plugin client looks up this symbol.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LoomCrashTestPluginProcessor();
}
