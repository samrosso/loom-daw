#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"
#include "SequencerProcessor.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    A 16-lane drum step pattern backing NodeKind::DrumPattern: a pure MIDI
    generator. Lane i plays MIDI note firstNote + i (36..51), one Drum Kit
    pad each. A hit is one MidiNoteDescriptor: pitch = lane note, startBeat
    on the step grid, lengthBeats = one step, velocity. ProjectController::
    setDrumPatternSteps validates that shape at the boundary.

    Rate is the Sequencer's division table and, like the Sequencer's, is
    only written through ProjectController::setDrumPatternRate, which
    rescales the stored pattern in the same undo step. Swing uses the
    Arpeggiator's meaning: 1 delays every odd step by half a step. The delay
    moves the hit's start and end together, and a swung end is clamped to
    the pattern length so it never crosses into the next pass.

    DESIGN NOTE, shared playback core: the spec allows extracting one core
    from PianoRollProcessor and SequencerProcessor. It is not clean: the
    Sequencer's single-voice ownership, mod offsets and per-step pitch and
    the PianoRoll's arrangement mode each thread through the same window
    loop differently. This class copies the parts it needs instead:
    PianoRollProcessor's multi-pitch candidate collection, chronological
    sort and ownership walk (an off before each stealing on), and
    SequencerProcessor's Trigger anchor, One-Shot windowing, transport-start
    re-arm and the stale-anchor reset when One-Shot is switched off. Read
    those two classes' DESIGN NOTEs for the reasoning; it applies here
    unchanged. Swing is the one new piece: it is read once per block and
    each hit's swung end is locked in at its own note-on (lockedNoteEnd),
    the Sequencer's Decay Mod precedent, so a moving Swing can never strand
    a note-off.

    Pattern hand-off: the PianoRoll's triple buffer, with a fixed
    maxNotes snapshot (16 lanes by 64 steps fits). The event list and the
    output scratch are sized in the constructor and prepareToPlay.
*/
class DrumPatternProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numLanes = 16;
    static constexpr int firstNote = 36;
    static constexpr int maxSteps = 64;
    static constexpr int maxNotes = numLanes * maxSteps;

    static constexpr uint32_t rateParamId = 1;
    static constexpr uint32_t swingParamId = 2;
    static constexpr uint32_t oneShotParamId = 3;

    static constexpr int defaultRateDivisionIndex = SequencerProcessor::defaultRateDivisionIndex;
    static constexpr int numRateDivisions = 10;

    [[nodiscard]] static double stepBeatsForRate (int index) noexcept
    {
        return SequencerProcessor::beatsPerDivision[(size_t) juce::jlimit (0, numRateDivisions - 1, index)];
    }

    DrumPatternProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message-thread only, see the class comment.
    void setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats);

    void setParamValue (uint32_t paramId, float value) override;

    // SequencerProcessor::getLiveAnchorPpq's contract: the step playhead
    // can't derive its position from ppq alone once a Trigger moved it.
    double getLiveAnchorPpq() const noexcept { return liveAnchorPpq.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Drum Pattern"; }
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
        double lengthBeats = 4.0;
    };

    struct Event
    {
        int sampleOffset;
        bool noteOn;
        int pitch;
        float velocity;
        int noteIndex;
    };

    TripleBuffer<PatternSnapshot> patterns;   // message thread writes, audio thread reads

    std::atomic<int> rateDivisionIndex { defaultRateDivisionIndex };
    std::atomic<float> swing { 0.0f };
    std::atomic<int> oneShot { 0 };

    // Audio thread only.
    bool releaseAllOnNextBlock = true;
    std::array<int, 128> soundingNoteIndex {};
    std::array<double, maxNotes> lockedNoteEnd {};
    std::vector<Event> events;   // sized in the constructor
    double currentSampleRate = 44100.0;
    double triggerAnchorPpq = 0.0;
    bool wasPlayingLastBlock = false;
    bool wasOneShotLastBlock = false;
    PlayheadJumpDetector jumpDetector;
    juce::MidiBuffer scratchOutput;

    std::atomic<double> liveAnchorPpq { 0.0 };

    void releaseAll (juce::MidiBuffer& out, int sampleOffset);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumPatternProcessor)
};

} // namespace loom
