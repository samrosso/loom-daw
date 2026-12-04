#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "PlayheadJumpDetector.h"
#include "ParameterizedNode.h"
#include "../Graph/AutomationCurve.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

struct SourceValueBlock;   // ModulationRouter.h

/**
    Looping MIDI source, NodeKind::PianoRoll.

    DESIGN NOTE: patterns cross via TripleBuffer.
    Round-robin could be lapped mid-read.
    DESIGN NOTE: the MIDI buffer grows once.
*/
/*
    DESIGN NOTE, hear and play:

    Audition uses an SPSC ring.
    MIDI In passes through; Arm captures.
    Captures become one undo step.
    Step input uses a second ring.
*/
class PianoRollProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t armParamId = 1;
    static constexpr PortId midiOutPortId = 1;
    static constexpr PortId midiInPortId = 2;

    [[nodiscard]] static ParamDescriptor makeArmParam()
    {
        return { armParamId, "Arm", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }
    [[nodiscard]] static PortDescriptor makeMidiInPort()
    {
        return { midiInPortId, "MIDI In", PortKind::Midi, PortDirection::In, 0 };
    }

    PianoRollProcessor();

    void setParamValue (uint32_t paramId, float value) override;
    [[nodiscard]] bool isArmed() const noexcept { return armed.load (std::memory_order_relaxed); }

    // Message thread. Pitch 0..127, velocity 0..1.
    void queuePreview (int pitch, float velocity, bool on) noexcept;
    void releasePreviews() noexcept;

    // Message thread. Pairs captures, absolute beats.
    // `closeOpen` closes held notes at `endBeat`.
    [[nodiscard]] std::vector<MidiNoteDescriptor> takeCapturedNotes (double endBeat, bool closeOpen);

    // Message thread. See the lanes DESIGN NOTE.
    void setLanes (const std::vector<PianoRollLane>& lanes);
    // Null stops publishing. Lane id 1..max.
    void setLaneOutputCell (int laneId, SourceValueBlock* cell) noexcept;

    // Step input, message thread only.
    struct InputNote { int pitch; float velocity; };
    [[nodiscard]] std::vector<InputNote> takeInputNotes();
    [[nodiscard]] int heldInputNotes() const noexcept { return heldInputCount.load (std::memory_order_relaxed); }

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    // Message thread only.
    void setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats);

    // Arrangement mode: no loop, beats are song position.
    // Switching releases notes. Never saved. Any thread.
    void setArrangementMode (bool on) noexcept { arrangementModeValue.store (on, std::memory_order_relaxed); }
    [[nodiscard]] bool isArrangementMode() const noexcept { return arrangementModeValue.load (std::memory_order_relaxed); }

    // setPattern drops the rest.
    static constexpr int maxNotes = 4096;

    const juce::String getName() const override { return "Piano Roll"; }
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
    struct PatternSnapshot
    {
        std::array<MidiNoteDescriptor, maxNotes> notes {};
        int count = 0;
        double lengthBeats = 16.0;
    };

    TripleBuffer<PatternSnapshot> patterns;   // message thread writes, audio thread reads

    // Audio only. Per pitch, the owning note index or -1.
    bool releaseAllOnNextBlock = true;
    std::array<int, 128> soundingNoteIndex;

    // Seeks and wraps release every note.
    PlayheadJumpDetector jumpDetector;

    std::atomic<bool> arrangementModeValue { false };
    bool lastArrangementMode = false;   // audio-thread only

    // Audio only. A member: too big for the stack.
    struct Event { int sampleOffset; bool noteOn; int pitch; float velocity; int noteIndex; };
    std::array<Event, maxNotes * 2> events;

    // Audio only. Sized once, never reallocated.
    juce::MidiBuffer scratchOutput;

    double currentSampleRate = 44100.0;

    // ---- audition and recording state ----

    std::atomic<bool> armed { false };

    struct PreviewEvent { int pitch; float velocity; bool on; };
    static constexpr int previewCapacity = 256;   // power of two
    std::array<PreviewEvent, previewCapacity> previewRing {};
    std::atomic<uint32_t> previewWrite { 0 }, previewRead { 0 };
    std::atomic<bool> releasePreviewsRequested { false };
    std::array<bool, 128> previewSounding {};   // audio-thread only

    struct CapturedEvent { double beat; int pitch; float velocity; bool on; };
    static constexpr int maxCapturedEvents = 32768;
    std::vector<CapturedEvent> captured;   // sized once in the constructor
    std::atomic<int> capturedCount { 0 };
    std::atomic<bool> captureResetRequested { false };
    // Message thread. Read cursor and open notes.
    int capturedDrained = 0;
    std::array<MidiNoteDescriptor, 128> captureOpen {};
    std::array<bool, 128> captureIsOpen {};

    static constexpr int inputCapacity = 128;   // power of two
    std::array<InputNote, inputCapacity> inputRing {};
    std::atomic<uint32_t> inputWrite { 0 }, inputRead { 0 };
    std::atomic<int> heldInputCount { 0 };
    std::array<bool, 128> inputHeld {};   // audio-thread only

    // Audio only. Input copied before clearing.
    juce::MidiBuffer inputScratch;

    void handleInput (const juce::MidiBuffer& input, bool capture, double blockStartPpq, double beatsPerSample);

    /*
        DESIGN NOTE, lanes and chance:

        Lanes cross via a second TripleBuffer, no allocation.
        CC and bend send changes while playing.
        A bend left off centre is recentred.
        Mod lanes write their cells, even while stopped.
        A lost Chance roll skips the whole note.
    */
    static constexpr int laneStepSamples = 32;

    struct LaneSnapshot
    {
        struct Lane
        {
            int id = 0;
            PianoRollLaneKind kind = PianoRollLaneKind::Cc;
            int cc = 1;
            int numPoints = 0;
            std::array<AutomationCurvePoint, maxPianoRollLanePoints> points {};
        };
        std::array<Lane, maxPianoRollLanes> lanes {};
        int count = 0;
    };
    // Heap: ~200KB, and tests stack-allocate this class.
    std::unique_ptr<TripleBuffer<LaneSnapshot>> laneBuffers = std::make_unique<TripleBuffer<LaneSnapshot>>();
    std::array<std::atomic<SourceValueBlock*>, maxPianoRollLanes + 1> laneCells {};   // by lane id
    std::array<int, maxPianoRollLanes> lastLaneValue {};   // audio-only, -1 = resend
    bool bendOffCentre = false;   // audio-only: last bend wasn't 8192
    juce::Random chanceRandom;   // audio-thread only

    void renderLanes (const LaneSnapshot& lanes, juce::MidiBuffer& out, int numSamples, double startBeat,
                      double beatsPerSample, double loopBeats, bool playing);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoRollProcessor)
};

} // namespace loom
