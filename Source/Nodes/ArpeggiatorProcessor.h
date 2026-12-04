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
    MIDI-in, MIDI-out arpeggiator, NodeKind::Arpeggiator.

    DESIGN NOTE: step k sits at k * stepBeats from beat 0.
    Playing follows ppq. Stopped free-runs at tempo.
    A new phrase while stopped sounds immediately.

    DESIGN NOTE: note Offs are scheduled in samples.
    So seeks and stops never strand notes.

    DESIGN NOTE: with Latch, releases keep notes.
    A press after all keys lifted starts fresh.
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

    // Order MUST match MODE_LABELS in arpeggiatorShared.ts.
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

    // 1/1 to 1/32. Order MUST match RATE_LABELS.
    static constexpr int numRates = 6;
    static constexpr int defaultRate = 4;   // 1/16

    // Straight, Dotted x1.5, Triplet x2/3.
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

    // 1.0 delays odd steps half a step.
    static constexpr float maxSwingStepFraction = 0.5f;

    // Step length in beats. Pure, for tests.
    [[nodiscard]] static double stepLengthBeats (int rateIndex, Feel feel) noexcept;

    // Pitch at pattern position `index`.
    // `sortedPitches` is press-ordered for AsPlayed.
    // Random and Chord fall back to Up.
    struct PatternEntry
    {
        int pitch = 0;
        int heldIndex = 0;
        int octave = 0;
    };
    [[nodiscard]] static PatternEntry patternEntry (Mode mode, const int* sortedPitches, int count,
                                                    int octaves, uint64_t index) noexcept;

    // Distinct positions in one pattern cycle.
    [[nodiscard]] static int patternLength (Mode mode, int count, int octaves) noexcept;

    ArpeggiatorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // --- UI step display, audio writes, message reads ---
    // Types in NodeDisplayTypes.h, avoiding a processor include.
    static constexpr int maxDisplayNotes = kArpeggiatorMaxDisplayNotes;
    static constexpr int displayChord = kArpeggiatorDisplayChord;
    using DisplayState = ArpeggiatorDisplayState;

    // Plain atomics: a torn read is one stale frame.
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
        int64_t offAt = 0;   // absolute sample
    };

    // Param snapshot, read once per block.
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

    // --- audio thread only ---
    double currentSampleRate = 44100.0;
    NoteSet physical;   // keys down right now.
    NoteSet playSet;    // what the arp plays, latch included.
    uint32_t pressStamp = 0;
    bool latchWasOn = false;

    // playSet ordered ascending, or by press.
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

    int64_t blockStartAbsolute = 0;   // samples before this block.
    double blockBeat0 = 0.0;          // beat at its first sample.
    double beatsPerSample = 0.0;
    double freeBeat = 0.0;            // free clock at next block start
    bool clockPlaying = false;

    juce::MidiBuffer scratchOutput;

    // --- UI display ---
    std::atomic<int> displayCount { 0 };
    std::array<std::atomic<int>, (size_t) maxDisplayNotes> displayPitches {};
    std::atomic<int> displayStep { -1 };   // heldIndex + 2 low byte, octave above; -1 idle

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ArpeggiatorProcessor)
};

} // namespace loom
