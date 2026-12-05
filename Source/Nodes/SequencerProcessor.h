#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Monophonic step sequencer, NodeKind::Sequencer.
    Pitch sums fixedPitch, Key, Octave and step.

    DESIGN NOTE, Trigger and One-Shot: triggers
    move triggerAnchorPpq. Stopped ignores them.
    Leaving One-Shot resets the anchor,
    else Loop stays phase-shifted.
*/
class SequencerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int fixedPitch = 60;   // C3 at Key = C, Octave = 0
    static constexpr uint32_t keyParamId = 1;
    static constexpr int numKeys = 12;      // C .. B, matches ScaleFitProcessor::numRoots

    static constexpr uint32_t octaveParamId = 2;
    // Range keeps every pitch within [0, 127].
    static constexpr int minOctave = -4;
    static constexpr int maxOctave = 4;

    // Shared offsets. Decay Mod is in step fractions.
    static constexpr uint32_t velocityModParamId = 3;
    static constexpr uint32_t decayModParamId = 4;

    // Step grid note value. Rate changes rescale the pattern.
    static constexpr uint32_t rateParamId = 5;
    static constexpr double beatsPerDivision[10] =
    {
        0.125, 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0
    };
    // Must match DEFAULT_STEP_LENGTH_BEATS in sequencerShared.ts.
    static constexpr int defaultRateDivisionIndex = 1;

    // Appended, so no id renumbers.
    static constexpr uint32_t oneShotParamId = 6;

    // Step offsets are stored as fixedPitch + offset.
    // Pitch is locked at note-on, so note-offs match.
    static constexpr int minStepPitchOffset = -36;
    static constexpr int maxStepPitchOffset = 36;
    static constexpr uint32_t pitchModParamId = 7;

    // DESIGN NOTE, Chance: seeded hash, so playback,
    // seeks and export repeat. A failed roll rests.
    static constexpr uint32_t chanceModParamId = 8;
    static constexpr uint32_t seedParamId = 9;
    static constexpr int maxSeed = 9999;   // NoiseModulatorProcessor::maxSeed

    // DESIGN NOTE, groove and movement: playback walks
    // time slots; Direction maps slots to steps.
    // Swing follows the slot, not the step.
    // Ratchets split the gate. Conditions count passes.
    // One voice, so one scalar end: soundingEnd.
    static constexpr uint32_t swingParamId = 10;
    static constexpr uint32_t directionParamId = 11;
    static constexpr uint32_t scaleParamId = 12;

    enum class Direction { forward = 0, reverse, pingPong, random };
    static constexpr int numDirections = 4;

    static constexpr int maxRatchet = 4;

    enum class Condition { always = 0, oneOfTwo, twoOfTwo, oneOfFour, twoOfFour, threeOfFour, fourOfFour, first, notFirst };
    static constexpr int numConditions = 9;

    // Order must match SCALE_LABELS in sequencerShared.ts.
    static constexpr int numScaleChoices = 22;
    [[nodiscard]] static int scaleMaskForChoice (int choice) noexcept;

    // Pure pieces of the walk, exposed for tests.
    [[nodiscard]] static int sourceStep (Direction direction, int slot, int64_t pass, int numSlots,
                                         uint32_t seed, double anchorPpq) noexcept;
    // `firstPass` is what First and Not first compare.
    [[nodiscard]] static bool conditionPlays (int condition, int64_t pass, int64_t firstPass = 0) noexcept;

    // DESIGN NOTE, beyond MIDI: ports 3 and 4 stay retired.
    // Tie holds into the next slot, then hands over legato.
    // The same pitch sends nothing.
    static constexpr uint32_t midiOutPortId = 1;
    static constexpr uint32_t triggerInPortId = 2;
    static constexpr uint32_t retiredGateOutPortId = 3;
    static constexpr uint32_t retiredValueOutPortId = 4;
    static constexpr int maxLink = 1;   // 0 none, 1 tie

    // Step for the UI LED, or -1 when idle.
    int getLiveStep() const noexcept { return liveStep.load (std::memory_order_relaxed); }

    // Stable per node id, so Sequencers differ.
    [[nodiscard]] static int defaultSeedForNode (uint32_t nodeId) noexcept;

    // Pure, exposed for tests.
    [[nodiscard]] static bool stepPlays (float chance, uint32_t seed, int stepIndex,
                                         int64_t passIndex, double anchorPpq) noexcept;

    SequencerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    // Message thread only. TripleBuffer hand-off.
    void setPattern (const std::vector<MidiNoteDescriptor>& notes, double lengthBeats);

    void setParamValue (uint32_t paramId, float value) override;

    // Message-thread poll of the anchor, for the playhead.
    double getLiveAnchorPpq() const noexcept { return liveAnchorPpq.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Sequencer"; }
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
        static constexpr int maxNotes = 128;
        std::array<MidiNoteDescriptor, maxNotes> notes {};
        int count = 0;
        double lengthBeats = 2.0;
    };

    TripleBuffer<PatternSnapshot> patterns;   // message thread writes, audio thread reads

    // 0 = C.
    std::atomic<int> key { 0 };
    std::atomic<int> octave { 0 };   // 0 = no shift

    // Live modulated values.
    std::atomic<float> velocityModOffset { 0.0f };
    std::atomic<float> decayModOffset { 0.0f };
    std::atomic<float> pitchModOffset { 0.0f };   // semitones, see pitchModParamId
    std::atomic<float> chanceModOffset { 0.0f };  // see chanceModParamId
    std::atomic<int> seed { 0 };
    std::atomic<float> swing { 0.0f };
    std::atomic<int> direction { 0 };
    std::atomic<int> scaleMask { 0 };     // 0 = Off. Set from the Scale choice on the message thread
    std::atomic<int> liveStep { -1 };

    // Converts decayModOffset to beats.
    std::atomic<int> rateDivisionIndex { defaultRateDivisionIndex };

    // Read once per block.
    std::atomic<int> oneShot { 0 };

    // Audio-thread only.
    bool releaseOnNextBlock = true;
    int soundingNoteIndex = -1;
    // The sounding hit is tied into the next slot.
    bool soundingTied = false;
    // slot * maxRatchet + sub-hit, so owners are unique.
    int soundingHit = -1;
    double currentSampleRate = 44100.0;

    // Audio only. Positions are measured from this.
    double triggerAnchorPpq = 0.0;

    // Message-thread mirror of triggerAnchorPpq.
    std::atomic<double> liveAnchorPpq { 0.0 };

    // Detects transport start, for the One-Shot re-arm.
    bool wasPlayingLastBlock = false;

    // Detects leaving One-Shot, to reset the anchor.
    bool wasOneShotLastBlock = false;

    // Audio only. The pass playback started in.
    int64_t firstPass = 0;

    // Seeks and loop wraps release and re-arm.
    PlayheadJumpDetector jumpDetector;

    // Audio only, sized once.
    juce::MidiBuffer scratchOutput;

    // A member, keeping the worst case off the stack.
    struct Event
    {
        int sampleOffset;
        bool noteOn;
        float velocity;
        int noteIndex;
        int hit;
        int pitch;
        double start;   // pattern-relative, ons only.
        double end;     // unwrapped, ons only.
        bool tied;      // ons only.
    };
    static constexpr int maxSlots = 128;
    std::array<Event, maxSlots * maxRatchet * 4 + 8> events {};

    // Pitch locked at note-on, so note-off matches.
    int currentPitch = fixedPitch;

    // Gate end locked at note-on. Re-sampling Decay Mod
    // could move it into the past. That strands the note.
    double soundingEnd = 0.0;
    // For the live-edit gate re-check.
    double soundingHitStart = 0.0;

    // DESIGN NOTE, live pattern edits: voices survive
    // if length is unchanged and its step remains.
    // Its new gate is re-checked.
    double soundingStartBeat = 0.0;       // the step's identity.
    double lastPatternLengthBeats = 0.0;  // scheduled against.
    bool recheckSoundingGate = false;     // for a kept voice.

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SequencerProcessor)
};

} // namespace loom
