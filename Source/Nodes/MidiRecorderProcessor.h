#pragma once

#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Passthrough MIDI capture, NodeKind::MidiRecorder.
    processBlock only reads MIDI.

    DESIGN NOTE: setParamValue stays side-effect free.
    ProjectController arms and finalizes.
    DESIGN NOTE: audio appends and publishes a count.
    DESIGN NOTE: notes pair on the message thread.
    Beats are stored absolute, normalized at pairing.
    DESIGN NOTE: take history is session-only.
*/
class MidiRecorderProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;

    MidiRecorderProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. Idempotent with a take in flight.
    bool armAndPrepare();

    struct FinalizeResult
    {
        bool committed = false;
        std::vector<MidiNoteDescriptor> notes;
        double lengthBeats = 0.0;
    };

    // Message thread. Waits up to 250ms for the falling edge.
    // Pairs events, records the take, returns the notes.
    // No-op without a take.
    FinalizeResult finalizeActiveTake();

    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isRecording() const noexcept { return recording.load (std::memory_order_relaxed); }
    [[nodiscard]] double getElapsedRecordSeconds() const noexcept;
    [[nodiscard]] int getCapturedEventCount() const noexcept { return capturedEventCount.load (std::memory_order_acquire); }
    [[nodiscard]] bool didOverflow() const noexcept { return captureOverflowed.load (std::memory_order_relaxed); }

    // Take history, see this class's own "take history" DESIGN NOTE.
    struct TakeRecord
    {
        std::vector<MidiNoteDescriptor> notes;
        double lengthBeats = 0.0;
        juce::Time recordedAt;
    };

    // Message thread. Oldest first, returned by copy.
    [[nodiscard]] std::vector<TakeRecord> getTakeHistory() const { return takeHistory; }

    const juce::String getName() const override { return "MIDI Recorder"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    struct CapturedMidiEvent
    {
        double beatPosition = 0.0;   // absolute transport ppq
        int pitch = 0;
        float velocity = 0.0f;
        bool noteOn = false;
    };

    // Hours of dense playing. Overflow drops events.
    static constexpr int maxCapturedEvents = 65536;

    // Message thread. Called once by finalizeActiveTake().
    [[nodiscard]] std::vector<CapturedMidiEvent> drainCapturedEvents() const;

    // Message thread. Pairs chronological events,
    // relative to `takeStartBeat`.
    // `takeEndBeat` closes open notes.
    [[nodiscard]] static std::vector<MidiNoteDescriptor> pairEvents (
        const std::vector<CapturedMidiEvent>& events, double takeStartBeat, double takeEndBeat);

    // Heap: 1.5MB would blow test stacks.
    // Sized once in the constructor, so RT-safe.
    std::vector<CapturedMidiEvent> capturedEvents;
    std::atomic<int> capturedEventCount { 0 };    // publish-by-count, audio-thread-written
    std::atomic<int> captureGeneration { 0 };      // bumped each take
    std::atomic<bool> captureOverflowed { false };
    // Finalize clears it. Unset, the buffer holds an old take.
    std::atomic<bool> captureStarted { false };
    std::atomic<double> captureStartBeatPosition { 0.0 };
    // Updated each capturing block: Stop resets ppq.
    std::atomic<double> captureEndBeatPosition { 0.0 };

    std::atomic<bool> armed { false };
    std::atomic<bool> recording { false };   // true only while armed && transport is playing
    std::atomic<int64_t> recordedSamples { 0 };   // audio-thread-written, for getElapsedRecordSeconds()
    double currentSampleRate = 44100.0;

    bool wasCapturing = false;   // audio-thread-only edge detector

    // Audio thread. Keeps beats continuous across jumps.
    PlayheadJumpDetector jumpDetector;
    double jumpBeatOffset = 0.0;
    double lastCaptureEndPpq = 0.0;
    bool takeInFlight = false;   // message thread only.

    // Message thread only.
    std::vector<TakeRecord> takeHistory;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiRecorderProcessor)
};

} // namespace loom
