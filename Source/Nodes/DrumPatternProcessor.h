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
    16-lane step pattern, NodeKind::DrumPattern. Pure MIDI.
    Lane i plays note 36 + i.
    Rate is only set via setDrumPatternRate, rescaling hits.

    DESIGN NOTE: copies parts of PianoRoll and Sequencer.
    A shared core wasn't clean. See their DESIGN NOTEs.
    Swung ends lock at note-on, so offs never strand.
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

    // The step playhead needs it after a Trigger.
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
