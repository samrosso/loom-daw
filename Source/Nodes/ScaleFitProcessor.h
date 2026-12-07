#pragma once

#include "MidiSwitchProcessor.h"   // MidiSwitchInputSlot/MidiSwitchInputExchange, reused for Key/Chord
#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    Key and Chord state shared by ScaleFit's graph nodes.

    DESIGN NOTE, why hidden graph nodes: a graph node
    has one MIDI pin. Key and Chord must stay separate.
    An eventless connection makes side nodes render first.
*/
struct ScaleFitSideInputs
{
    enum Input { Key = 0, Chord = 1 };
    static constexpr int numInputs = 2;

    std::array<MidiSwitchInputExchange, numInputs> exchanges;

    // Message sets, audio consumes: forget held notes.
    // A removed cable can't send Note Offs.
    std::array<std::atomic<bool>, numInputs> resetRequested {};
};

// Captures one Key or Chord input's notes.
class ScaleFitSideInputProcessor final : public juce::AudioProcessor
{
public:
    ScaleFitSideInputProcessor (std::shared_ptr<ScaleFitSideInputs> sharedState, ScaleFitSideInputs::Input input);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    const juce::String getName() const override { return "Scale Fit (side input)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    // Only so GraphModel can wire the ordering connection; always empty.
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
    std::shared_ptr<ScaleFitSideInputs> state;
    ScaleFitSideInputs::Input input;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScaleFitSideInputProcessor)
};

/**
    Snaps MIDI notes to a scale, NodeKind::ScaleFit.
    Chord input beats Key input, which beats params.
    Side events apply before same-offset main notes.

    DESIGN NOTE, stuck-note safety: Root or Scale can
    change mid-note. Note Off reuses Note On's output
    pitch, stored in activeOutputPitch.
*/
class ScaleFitProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t rootParamId = 1;
    static constexpr uint32_t scaleParamId = 2;
    // Bit i is semitone i above root. Custom only.
    static constexpr uint32_t customMaskParamId = 3;
    static constexpr int customMaskAllNotes = 0xFFF;

    // Stepped, index into SnapMode.
    static constexpr uint32_t snapModeParamId = 4;
    // Shift in scale degrees, not semitones.
    static constexpr uint32_t degreeShiftParamId = 5;
    static constexpr int maxDegreeShift = 14;   // two octaves of a 7-note scale

    // Key and Chord sit on hidden graph nodes.
    static constexpr uint32_t midiInPortId = 1;
    static constexpr uint32_t midiOutPortId = 2;
    static constexpr uint32_t keyInPortId = 3;
    static constexpr uint32_t chordInPortId = 4;

    // Side input for a port id, else -1.
    [[nodiscard]] static constexpr int sideInputForPort (uint32_t portId) noexcept
    {
        return portId == keyInPortId   ? (int) ScaleFitSideInputs::Key
             : portId == chordInPortId ? (int) ScaleFitSideInputs::Chord
                                       : -1;
    }

    // Order matches scaleFitShared.ts SNAP_LABELS.
    enum class SnapMode
    {
        Nearest = 0,   // a tie goes to the lower neighbour
        Up = 1,
        Down = 2,
        Filter = 3     // out-of-scale notes are dropped, not moved
    };
    static constexpr int numSnapModes = 4;

    // Also used by ProjectState to backfill old nodes.
    [[nodiscard]] static std::vector<ParamDescriptor> makeSnapAndDegreeParams()
    {
        return {
            { snapModeParamId, "Snap", 0.0f, { 0.0f, (float) numSnapModes - 1.0f }, true, std::nullopt, true },
            { degreeShiftParamId, "Degrees", 0.0f, { (float) -maxDegreeShift, (float) maxDegreeShift }, true, std::nullopt, true },
        };
    }

    [[nodiscard]] static std::vector<PortDescriptor> makeSideInputPorts()
    {
        return {
            { keyInPortId, "Key In", PortKind::Midi, PortDirection::In, 0 },
            { chordInPortId, "Chord In", PortKind::Midi, PortDirection::In, 0 },
        };
    }

    // Root: C = 0 .. B = 11.
    static constexpr int numRoots = 12;

    // Order must match DeviceNode.tsx's Scale labels.
    // Indices are saved: append new scales only.
    enum class Scale
    {
        Major = 0,          // Ionian
        Dorian = 1,
        Phrygian = 2,
        Lydian = 3,
        Mixolydian = 4,
        NaturalMinor = 5,   // Aeolian
        Locrian = 6,
        HarmonicMinor = 7,
        MajorPentatonic = 8,
        MinorPentatonic = 9,
        Chromatic = 10,
        // Uses the customMaskParamId notes.
        Custom = 11,
        // Append only, so saved indices keep meaning.
        MelodicMinor = 12,
        HarmonicMajor = 13,
        Blues = 14,           // minor blues hexatonic
        WholeTone = 15,
        Diminished = 16,      // whole-half octatonic
        Hirajoshi = 17,
        In = 18,              // Miyako-bushi
        Yo = 19,
        Iwato = 20,
        Kumoi = 21
    };
    static constexpr int numScales = 22;

    // Ascending offsets from root. Audio-thread safe.
    [[nodiscard]] static juce::Array<int> scaleIntervals (Scale scale);

    // Offsets for a mask. Audio-thread safe.
    // Zero mask is empty: notes pass through.
    [[nodiscard]] static juce::Array<int> customScaleIntervals (int mask);

    // Nearest scale note, ties go lower.
    // Audio-thread safe.
    [[nodiscard]] static int quantizePitch (int pitch, int root, Scale scale,
                                            int customMask = customMaskAllNotes) noexcept;

    // 12-bit note mask, `customMask` for Custom.
    [[nodiscard]] static int scaleMask (Scale scale, int customMask = customMaskAllNotes) noexcept;

    // Snap, then shift. Returns -1 when dropped.
    // May leave 0..127. Audio-thread safe.
    [[nodiscard]] static int fitPitch (int pitch, int root, int mask, SnapMode snap, int degreeShift) noexcept;

    ScaleFitProcessor();

    // The Key/Chord state side processors publish into.
    [[nodiscard]] std::shared_ptr<ScaleFitSideInputs> getSideInputs() const noexcept { return sideInputs; }

    // Message thread. A cable was removed.
    void notifySideInputDisconnected (uint32_t portId) noexcept;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    const juce::String getName() const override { return "Scale Fit"; }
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
    std::atomic<int> root { 0 };     // 0 = C.
    std::atomic<int> scale { 0 };    // Scale::Major.
    std::atomic<int> customMask { customMaskAllNotes };   // all on until seeded.
    std::atomic<int> snapMode { (int) SnapMode::Nearest };
    std::atomic<int> degreeShift { 0 };

    std::shared_ptr<ScaleFitSideInputs> sideInputs;

    // Audio only. Counts, so two channels survive one release.
    std::array<std::array<uint8_t, 128>, ScaleFitSideInputs::numInputs> sideHeld {};

    void resetSideInput (int input) noexcept;
    void applySideEvent (int input, const MidiSwitchInputSlot::Event& event) noexcept;

    // The lowest held Key pitch class, else -1.
    [[nodiscard]] int heldKeyRoot() const noexcept;
    // Held Chord pitch classes as mask, 0 if none.
    [[nodiscard]] int heldChordMask() const noexcept;

    static constexpr int numChannels = 16;

    // Audio only. [channel][input pitch] to output pitch.
    // -1 means inactive.
    std::array<std::array<int, 128>, numChannels> activeOutputPitch;

    // DESIGN NOTE, output collisions: inputs can share
    // one output pitch. Ref-count, so one release
    // never cuts another held source.
    std::array<std::array<uint8_t, 128>, numChannels> outputRefCount;

    void resetNoteState() noexcept;
    void resetChannel (int channelIndex) noexcept;
    void acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);
    void releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);

    // Audio-thread only.
    juce::MidiBuffer scratchOutput;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScaleFitProcessor)
};

} // namespace loom
