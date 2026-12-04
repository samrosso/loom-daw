#include "MidiReleaseProcessor.h"

namespace loom
{

MidiReleaseProcessor::MidiReleaseProcessor (std::shared_ptr<const MidiHeldNotes> heldIn)
    : juce::AudioProcessor (BusesProperties()),
      held (std::move (heldIn))
{
}

void MidiReleaseProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();
    midi.clear();

    if (finished.load (std::memory_order_relaxed) || held == nullptr)
    {
        finished.store (true, std::memory_order_release);
        return;
    }

    held->appendReleases (midi, 0);

    finished.store (true, std::memory_order_release);
}

} // namespace loom
