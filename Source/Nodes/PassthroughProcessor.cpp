#include "PassthroughProcessor.h"

namespace loom
{

PassthroughProcessor::PassthroughProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::discreteChannels (maxChannels))
                           .withOutput ("Out", juce::AudioChannelSet::discreteChannels (maxChannels)))
{
}

} // namespace loom
