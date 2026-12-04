#pragma once

#include "MidiStateTracker.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace loom
{

// What one MIDI cable currently holds down at its receiver. Written by the
// cable's LevelTapProcessor as messages pass through, read by a
// MidiReleaseProcessor once the cable is gone. The reader always runs in a
// later render pass than the writer's last one: the tap is removed from the
// graph in the same message-thread call that adds the release node, and a
// pass never mixes two plans. MidiStateTracker's atomics keep the hand-off
// well defined across the worker threads that may render either node.
using MidiHeldNotes = MidiStateTracker;

/**
    A short-lived graph node that releases what a removed MIDI cable left
    held at its receiver.

    DESIGN NOTE: every MIDI cable runs through a LevelTapProcessor, and
    removing the cable removes the tap, so whatever the source was holding
    (a key down, the sustain pedal) never gets its release: a hosted synth
    or Sampler keeps sounding. GraphModel::unwireLiveConnection, removeNode
    and clear add one of these, connected straight to the receiver, before
    the tap goes. On its first block it sends a Note Off for every held note,
    Sustain/Sostenuto Off where those pedals were down and a centred bend
    where the cable left the pitch bent, at sample 0, then
    stays silent. GraphModel::retireFinishedMidiReleases removes it once
    isFinished(), from the ~30 Hz tick.

    Why a new node rather than keeping the tap alive: the tap's graph id is
    derived from its EdgeId, and undo, a renumbering removal or a project
    reload rewires the same EdgeId at once. A separate id space keeps the
    two apart.

    Why exact Note Offs rather than CC 123: All Notes Off would also cut
    notes the receiver gets from its other cables.
*/
class MidiReleaseProcessor final : public juce::AudioProcessor
{
public:
    explicit MidiReleaseProcessor (std::shared_ptr<const MidiHeldNotes> held);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message thread: true once the release went out.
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
