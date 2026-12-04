#pragma once

#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    MIDI-in, MIDI-out arpeggiator, backing NodeKind::Arpeggiator. Held notes
    in, one note (or the whole chord, in Chord mode) per step out. Same
    "single ordinary AudioProcessor, no audio buses" shape as ScaleFit and
    MidiTranspose; every setting is an ordinary param (ProjectController::
    buildDescriptor's NodeKind::Arpeggiator case), no bespoke bridge call.

    DESIGN NOTE, the clock: steps sit on a grid anchored at beat 0, step k
    starting at k * stepBeats, plus a swing delay on odd k. While the
    transport plays, the beat comes straight from the play head's ppq, so the
    arp locks to bars and follows seeks and loop wraps with no state to
    resync. While stopped it free-runs at the play head's tempo (120 BPM
    with no play head) from its own beat counter, which carries on from the
    last played beat so stopping mid-phrase does not stutter. A key press
    that starts a new phrase (the play set going from empty to non-empty)
    restarts that free counter at the press's own sample, so the first note
    sounds immediately; while playing it waits for the next grid step
    instead, the way a synced arp should. Each block renders a half-open
    beat window, so consecutive blocks never fire the same step twice and a
    jump never causes a catch-up burst.

    DESIGN NOTE, note lifetimes in samples: a fired note's Off is scheduled
    as an absolute sample count (gate * the gap to the next step, converted
    at the current tempo), not as a beat. A seek or a transport stop
    therefore never strands a note, and every Off this node emits matches an
    On it emitted. Re-firing a pitch that is still sounding (Gate 100%, one
    held note) emits its Off first at the same sample, so the receiver sees
    Off then On, never two Ons.

    DESIGN NOTE, Latch: with Latch on, releasing keys does not remove notes
    from the play set. A press after every key was released starts a fresh
    set; a press while some key is still down adds to it. Turning Latch off
    drops the play set back to the keys physically held right now.

    Pattern positions are computed on demand from the sorted held list
    (patternEntry), never built into a sequence buffer, so nothing here
    allocates or grows with the octave range.
*/
class ArpeggiatorProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t modeParamId = 1;
    static constexpr uint32_t rateParamId = 2;
    static constexpr uint32_t feelParamId = 3;
    static constexpr uint32_t octavesParamId = 4;
    static constexpr uint32_t gateParamId = 5;
    static constexpr uint32_t swingParamId = 6;
    static constexpr uint32_t latchParamId = 7;

    // Order MUST match ui/src/nodes/arpeggiatorShared.ts's MODE_LABELS.
    enum class Mode
    {
        Up = 0,
        Down = 1,
        UpDown = 2,
        DownUp = 3,
        Random = 4,
        AsPlayed = 5,
        Chord = 6
    };
    static constexpr int numModes = 7;

    // Rate index -> note value: 1/1, 1/2, 1/4, 1/8, 1/16, 1/32. Order MUST
    // match arpeggiatorShared.ts's RATE_LABELS.
    static constexpr int numRates = 6;
    static constexpr int defaultRate = 4;   // 1/16

    // Feel multiplies the rate's length: Straight, Dotted (x1.5), Triplet (x2/3).
    enum class Feel
    {
        Straight = 0,
        Dotted = 1,
        Triplet = 2
    };
    static constexpr int numFeels = 3;

    static constexpr int minOctaves = 1;
    static constexpr int maxOctaves = 4;
    static constexpr float minGate = 0.05f;
    static constexpr float maxGate = 1.0f;
    static constexpr float defaultGate = 0.5f;

    // Swing 1.0 delays every odd step by half a step; ~0.67 is a triplet shuffle.
    static constexpr float maxSwingStepFraction = 0.5f;

    // Length of one step in beats for a Rate index and Feel. Static and pure
    // so the tests can assert the table independently of the clock.
    [[nodiscard]] static double stepLengthBeats (int rateIndex, Feel feel) noexcept;

    // The pitch at pattern position `index` for `mode`, given `count` held
    // pitches `sortedPitches` (ascending, or in press order for AsPlayed)
    // spread over `octaves`. Random and Chord are not positional and fall
    // back to Up here. Also reports which held note and which octave the
    // entry came from, for the UI's step display.
    struct PatternEntry
    {
        int pitch = 0;
        int heldIndex = 0;
        int octave = 0;
    };
    [[nodiscard]] static PatternEntry patternEntry (Mode mode, const int* sortedPitches, int count,
                                                    int octaves, uint64_t index) noexcept;

    // Number of distinct positions in one cycle of `mode`'s pattern.
    [[nodiscard]] static int patternLength (Mode mode, int count, int octaves) noexcept;

    ArpeggiatorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // --- UI step display (message thread reads, audio thread writes) ------
    // Defined in NodeDisplayTypes.h, so NodeStateSnapshot.h needs no processor.
    static constexpr int maxDisplayNotes = kArpeggiatorMaxDisplayNotes;
    static constexpr int displayChord = kArpeggiatorDisplayChord;
    using DisplayState = ArpeggiatorDisplayState;

    // Plain atomics, no hand-off: a reader that catches a half-updated set
    // draws one stale frame, the same contract the spectrum readouts use.
    [[nodiscard]] DisplayState getDisplayState() const noexcept;

    const juce::String getName() const override { return "Arpeggiator"; }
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
    struct NoteSet
    {
        std::array<uint32_t, 128> order {};   // 0 = not in the set, else press order
        std::array<float, 128> velocity {};
        std::array<uint8_t, 128> channel {};
        int count = 0;

        void add (int pitch, float vel, int ch, uint32_t stamp) noexcept;
        void remove (int pitch) noexcept;
        void clear() noexcept;
    };

    struct ActiveNote
    {
        int pitch = 0;
        int channel = 1;
        int64_t offAt = 0;   // absolute sample, see the lifetimes DESIGN NOTE
    };

    // Per-block snapshot of the params, read once at the top of processBlock.
    struct Settings
    {
        Mode mode = Mode::Up;
        double stepBeats = 0.25;
        int octaves = 1;
        float gate = defaultGate;
        float swing = 0.0f;
    };

    void renderRange (int from, int to, const Settings& s, juce::MidiBuffer& out) noexcept;
    void fireStep (int sample, int64_t k, const Settings& s, juce::MidiBuffer& out) noexcept;
    void flushOffs (int64_t upToAbsolute, juce::MidiBuffer& out) noexcept;
    void allActiveOff (int sample, juce::MidiBuffer& out) noexcept;
    void handleNoteOn (int pitch, float vel, int ch, int sample) noexcept;
    void handleNoteOff (int pitch) noexcept;
    void rebuildHeldList() noexcept;
    void publishHeld() noexcept;
    void publishStep (int heldIndex, int octave) noexcept;
    [[nodiscard]] double stepStartBeat (int64_t k, const Settings& s) const noexcept;

    std::atomic<int> mode { 0 };
    std::atomic<int> rate { defaultRate };
    std::atomic<int> feel { 0 };
    std::atomic<int> octaves { minOctaves };
    std::atomic<float> gate { defaultGate };
    std::atomic<float> swing { 0.0f };
    std::atomic<int> latch { 0 };

    // --- audio thread only ------------------------------------------------
    double currentSampleRate = 44100.0;
    NoteSet physical;   // keys down right now
    NoteSet playSet;    // what the arp plays (== physical unless latched)
    uint32_t pressStamp = 0;
    bool latchWasOn = false;

    // playSet as an ordered list (ascending, or press order for AsPlayed).
    std::array<int, 128> heldPitches {};
    std::array<float, 128> heldVelocity {};
    std::array<int, 128> heldChannel {};
    int heldCount = 0;
    bool heldListAsPlayed = false;

    std::array<ActiveNote, 128> active {};
    int activeCount = 0;

    uint64_t stepCursor = 0;
    int64_t firstStepAbsolute = 0;   // absolute sample of the phrase's step 0
    static constexpr double chordPickupSeconds = 0.04;
    int lastRandomIndex = -1;
    juce::Random random { 0x41525050 };

    int64_t blockStartAbsolute = 0;   // samples rendered before this block
    double blockBeat0 = 0.0;          // beat at sample 0 of this block
    double beatsPerSample = 0.0;
    double freeBeat = 0.0;            // free-running clock, beat at the next block's start
    bool clockPlaying = false;

    juce::MidiBuffer scratchOutput;

    // --- UI display -------------------------------------------------------
    std::atomic<int> displayCount { 0 };
    std::array<std::atomic<int>, (size_t) maxDisplayNotes> displayPitches {};
    std::atomic<int> displayStep { -1 };   // heldIndex + 2 in the low byte, octave above; -1 idle

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ArpeggiatorProcessor)
};

} // namespace loom
