#include "PassthroughProcessor.h"

namespace loom
{

PassthroughProcessor::PassthroughProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::discreteChannels (maxChannels))
                              .withOutput ("Out", juce::AudioChannelSet::discreteChannels (maxChannels)))
{
}

} // namespace loom
