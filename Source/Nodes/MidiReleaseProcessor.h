#pragma once

#include "MidiStateTracker.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace loom
{

// What one cable holds down at its receiver.
// The reader runs in a later pass than the writer.
using MidiHeldNotes = MidiStateTracker;

/**
    Releases what a removed MIDI cable left held.

    DESIGN NOTE: removing the tap would strand notes and pedals.
    This node sends releases once, then is retired.

    Separate ids: rewiring reuses the same EdgeId.
    Exact Note Offs, since CC 123 cuts other cables.
*/
class MidiReleaseProcessor final : public juce::AudioProcessor
{
public:
    explicit MidiReleaseProcessor (std::shared_ptr<const MidiHeldNotes> held);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message thread: true once released.
    [[nodiscard]] bool isFinished() const noexcept { return finished.load (std::memory_order_acquire); }

    const juce::String getName() const override { return "MIDI Release"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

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
    std::shared_ptr<const MidiHeldNotes> held;
    std::atomic<bool> finished { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiReleaseProcessor)
};

} // namespace loom
