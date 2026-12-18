#pragma once

#include "ChordEngine.h"
#include "NodeDisplayTypes.h"
#include "NodeProcessorBase.h"
#include "ParameterizedNode.h"
#include "ScaleFitProcessor.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Turns each input note into a chord, NodeKind::Chord.
    Prog picks one of 8 slots by Step and Advance.

    DESIGN NOTE, stuck notes: each input keeps the pitches
    it emitted. Note Off releases those, never a rebuilt
    chord. Output pitches are ref-counted per channel.

    DESIGN NOTE, changes: a differing Settings is a change.
    While playing it waits for the next Quantize line.
    New notes wait too. On change picks the held reaction.
*/
class ChordProcessor final : public NodeProcessorBase, public ParameterizedNode
{
public:
    static constexpr uint32_t modeParamId = 1;
    static constexpr uint32_t shapeParamId = 2;
    static constexpr uint32_t rootParamId = 3;
    static constexpr uint32_t scaleParamId = 4;
    static constexpr uint32_t sizeParamId = 5;
    static constexpr uint32_t stackParamId = 6;
    static constexpr uint32_t learnMaskParamId = 7;
    static constexpr uint32_t inversionParamId = 8;
    static constexpr uint32_t voicingParamId = 9;
    static constexpr uint32_t bassParamId = 10;
    static constexpr uint32_t omitParamId = 11;
    static constexpr uint32_t smoothParamId = 12;
    static constexpr uint32_t centerParamId = 13;
    static constexpr uint32_t inputParamId = 14;
    static constexpr uint32_t strumParamId = 15;
    static constexpr uint32_t directionParamId = 16;
    static constexpr uint32_t tiltParamId = 17;
    static constexpr uint32_t humanizeParamId = 18;
    static constexpr uint32_t seedParamId = 19;
    static constexpr uint32_t progParamId = 20;
    static constexpr uint32_t lengthParamId = 21;
    static constexpr uint32_t stepParamId = 22;
    static constexpr uint32_t advanceParamId = 23;
    static constexpr uint32_t anchorParamId = 24;
    static constexpr uint32_t onChangeParamId = 25;
    static constexpr uint32_t quantizeParamId = 26;
    static constexpr uint32_t shiftParamId = 27;
    static constexpr uint32_t registerParamId = 28;
    static constexpr uint32_t offsetParamId = 29;
    static constexpr uint32_t clockFromParamId = 30;

    // Slot n field f is 40 + 8n + f. Fields append only.
    // slotBeats counts half beats.
    enum SlotField { slotDegree = 0, slotAlter, slotChord, slotInversion, slotBeats, slotMask };
    static constexpr int numSlotFields = 6;
    static constexpr uint32_t firstSlotParamId = 40;
    static constexpr uint32_t slotParamStride = 8;
    [[nodiscard]] static constexpr uint32_t slotParamId (int slot, SlotField field) noexcept
    {
        return firstSlotParamId + slotParamStride * (uint32_t) slot + (uint32_t) field;
    }
    static constexpr int numParamIds = (int) (firstSlotParamId + slotParamStride * (chord::numSlots - 1) + slotMask) + 1;

    static constexpr uint32_t midiInPortId = 1;
    static constexpr uint32_t midiOutPortId = 2;
    static constexpr uint32_t keyInPortId = ScaleFitProcessor::keyInPortId;

    static constexpr float maxStrumMs = 200.0f;

    // Learn targets: the main shape, or slot 0..7.
    static constexpr int learnOff = -2;
    static constexpr int learnMain = -1;

    [[nodiscard]] static std::vector<ParamDescriptor> makeParams();

    ChordProcessor();

    // Key In reuses Scale Fit's hidden side-input node.
    [[nodiscard]] std::shared_ptr<ScaleFitSideInputs> getSideInputs() const noexcept { return sideInputs; }
    void notifySideInputDisconnected (uint32_t portId) noexcept;

    // Message thread. Captures the next held chord.
    // A slot target moves on after each capture.
    void armLearn (int target) noexcept { learnArmed.store (target, std::memory_order_release); }
    [[nodiscard]] int learnTarget() const noexcept { return learnArmed.load (std::memory_order_acquire); }

    struct LearnResult
    {
        int target = learnOff;
        chord::Notes notes;
        int root = 0;   // with Key In applied
        int scale = 0;
        int shift = 0;
    };
    // Message thread. True once per finished capture.
    [[nodiscard]] bool takeLearnResult (LearnResult& out) noexcept;

    // Message thread. Fields may tear; display only.
    using DisplayState = ChordDisplayState;
    [[nodiscard]] DisplayState getDisplayState() const noexcept;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    const juce::String getName() const override { return "Chord"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

private:
    static constexpr int numChannels = 16;
    static constexpr int queueCapacity = 512;
    static constexpr double noteGroupSeconds = 0.01;
    static constexpr int maxOrdered = 256;
    // Every voice retriggered, the queue due, plus passthrough.
    // A MidiBuffer event is 6 header bytes plus 3 data.
    static constexpr int scratchBytes = (maxOrdered * chord::maxOutputNotes * 2 + queueCapacity) * 9 + 4096;

    struct Voice
    {
        bool active = false;
        bool raw = false;
        int velocity = 100;
        int noteIndex = 0;
        uint32_t generation = 0;
        int count = 0;
        std::array<int, chord::maxOutputNotes> pitches {};
        uint32_t sentMask = 0;
    };

    struct Pending
    {
        int64_t due = 0;
        int owner = 0;   // channel * 128 + input pitch
        uint32_t generation = 0;
        int index = 0;
        int velocity = 0;
    };

    // Read once per block.
    struct Feel
    {
        chord::ClockFrom clockFrom = chord::ClockFrom::Song;
        float strumMs = 0.0f;
        chord::Direction direction = chord::Direction::Up;
        float tilt = 0.0f;
        float humanize = 0.0f;
        int seed = 1;
        chord::InputMode input = chord::InputMode::Poly;
        chord::OnChange onChange = chord::OnChange::Follow;
        int quantize = 1;
    };

    struct Clock
    {
        bool playing = false;
        double beat0 = 0.0;
        double beatsPerSample = 0.0;   // 0 while stopped
        double barStart = 0.0;
        double barBeats = 4.0;
    };

    std::array<std::atomic<float>, (size_t) numParamIds> values {};
    std::array<int, (size_t) numParamIds> heldSteps {};

    std::shared_ptr<ScaleFitSideInputs> sideInputs;
    std::array<uint8_t, 128> keyHeld {};

    std::atomic<int> learnArmed { learnOff };
    int learnSeen = learnOff;
    chord::Notes capture;
    int captureHeld = 0;
    std::array<std::atomic<int>, chord::Notes::capacity> learnPitches {};
    std::atomic<int> learnCount { 0 };
    std::atomic<int> learnResultTarget { learnOff };
    std::atomic<int> learnResultRoot { 0 }, learnResultScale { 0 }, learnResultShift { 0 };
    std::atomic<uint32_t> learnSeq { 0 };
    uint32_t learnTaken = 0;

    // --- audio thread only ---
    double sampleRate = 44100.0;
    int64_t blockStart = 0;
    int blockLength = 0;
    int cursor = 0;
    Clock clock;
    Feel feel;
    bool wasPlaying = false;
    double playOrigin = 0.0;   // bar line at or before play start

    chord::Settings applied, blockTarget;
    int appliedClockSlot = -1;
    bool changePending = false;

    std::array<std::array<Voice, 128>, numChannels> voices {};
    std::array<int, maxOrdered> order {};
    int orderCount = 0;
    std::array<int, maxOrdered> heldKeys {};   // physically down, oldest first
    int heldCount = 0;
    std::array<std::array<uint8_t, 128>, numChannels> refCount {};
    std::array<Pending, queueCapacity> queue {};
    int queueCount = 0;

    chord::Notes lastChord;
    int noteCounter = -1;
    int64_t lastNoteOnAt = 0;
    uint32_t strikeCounter = 0;
    // Alternate strum flips per note group or Retrig.
    uint32_t strokeCounter = 0;

    juce::MidiBuffer scratch;

    // Last strike's velocities and delays in samples.
    std::array<int, chord::maxOutputNotes> lastVelocity {}, lastDelay {};

    // --- UI display, audio writes, message reads ---
    std::atomic<int> displayInput { -1 }, displayRoot { -1 }, displaySlot { -1 }, displayRest { 0 };
    std::atomic<int> displayHeld { 0 }, displayKeyRoot { -1 }, displayClockSlot { -1 }, displayCount { 0 };
    std::atomic<float> displayClockFraction { 0.0f };
    std::array<std::atomic<int>, chord::maxOutputNotes> displayPitches {}, displayVelocities {}, displayDelayMs {};

    void publishChord (int input, const chord::Chord& built, int slot) noexcept;
    void publishBlockEnd() noexcept;

    [[nodiscard]] chord::Settings readSettings() noexcept;
    [[nodiscard]] Feel readFeel() const noexcept;
    [[nodiscard]] int quantized (uint32_t id, int lo, int hi) noexcept;
    [[nodiscard]] int stepped (uint32_t id, int lo, int hi) const noexcept;
    void readClock (int numSamples) noexcept;
    [[nodiscard]] double beatAt (int sample) const noexcept;
    // Beats the Clock advance counts, from song or play start.
    [[nodiscard]] double slotBeatAt (int sample) const noexcept { return beatAt (sample) - slotOrigin(); }
    [[nodiscard]] double slotOrigin() const noexcept;
    [[nodiscard]] int heldKeyRoot() const noexcept;

    [[nodiscard]] int nextApplySample (int from, int to, const chord::Settings& desired) noexcept;
    void advanceTo (int sample, chord::Settings& target);
    void applyChange (int sample, const chord::Settings& desired);
    void flushQueue (int limit);

    // `returning` replays a still-held key in Mono or Legato.
    void handleNoteOn (int channel, int pitch, int velocity, int sample, bool returning = false);
    void handleNoteOff (int channel, int pitch, int sample);
    void handleLearn (bool on, int pitch);
    // Poly aftertouch on an input key reaches its chord.
    void forwardAftertouch (int channel, int pitch, int value, int sample);

    void strike (int owner, const chord::Notes& pitches, int sample, bool strummed);
    void follow (int owner, const chord::Notes& pitches, int sample);
    void release (int owner, int sample);
    void releaseAll (int sample, int channel = -1);
    void acquire (int channel, int pitch, int velocity, int sample);
    void releasePitch (int channel, int pitch, int sample);
    void computeVelocities (const Voice& voice, std::array<int, chord::maxOutputNotes>& velocity,
                            std::array<int, chord::maxOutputNotes>& delay, bool strummed) noexcept;

    void addOrdered (int owner) noexcept;
    void removeOrdered (int owner) noexcept;
    [[nodiscard]] Voice& voiceOf (int owner) noexcept { return voices[(size_t) (owner >> 7)][(size_t) (owner & 127)]; }
    [[nodiscard]] int slotFor (const chord::Settings& s, const chord::Key& key, int pitch, int noteIndex, double beats) const noexcept;
    void resetAll() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChordProcessor)
};

} // namespace loom
