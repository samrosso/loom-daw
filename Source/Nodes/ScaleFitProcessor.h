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
    ScaleFit's Key and Chord inputs: state shared between the node's main
    ScaleFitProcessor and its two hidden ScaleFitSideInputProcessors.

    DESIGN NOTE, why hidden graph nodes: AudioProcessorGraph gives each node
    ONE MIDI pin, and every Midi-In port of a node merges into it
    (GraphModel::wireLiveConnection). Key and Chord must stay apart from the
    notes being fitted, so each sits on its own hidden graph node
    (GraphModel::toScaleFitSideInputGraphNodeId), the same split MidiSwitch
    already uses for its inputs. Each side node copies its block's notes into
    its exchange below; an eventless ordering connection from it into the
    main node makes it render first, so the main node sees this block's
    Key/Chord events with their real sample offsets.

    The payload and exchange are MidiSwitch's own MidiSwitchInputSlot and
    MidiSwitchInputExchange, reused as-is: one audio-rate publisher, one
    reader in a different node's callback, the same hazard. Only Note On,
    Note Off, All Notes Off and All Sound Off are captured, as raw events.
*/
struct ScaleFitSideInputs
{
    enum Input { Key = 0, Chord = 1 };
    static constexpr int numInputs = 2;

    std::array<MidiSwitchInputExchange, numInputs> exchanges;

    // Message thread sets, audio thread consumes: forget every held note of
    // that input. GraphModel::unwireLiveConnection raises it when a cable
    // into Key/Chord goes away, since that source can no longer send the
    // Note Offs that would release them.
    std::array<std::atomic<bool>, numInputs> resetRequested {};
};

// One hidden node per Key/Chord port. No audio buses. Captures its block's
// notes into ScaleFitSideInputs and clears its own MIDI, so the ordering
// connection into the main node carries no events.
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
    MIDI-in, MIDI-out: quantizes/snaps every incoming note's pitch to a
    musical scale before passing it through, backing NodeKind::ScaleFit.
    Root (C through B) and Scale (Major, Minor, etc.) are both ordinary
    stepped ParamDescriptors (ProjectController::buildDescriptor's
    NodeKind::ScaleFit case), matching LfoProcessor::waveformParamId's own
    "plain scalar choice, generic setParam/ParamKnob machinery" precedent -
    no bespoke bridge call or NodeDescriptor field needed, unlike MidiSwitch's
    structured Rotation/Weights state.

    One ordinary juce::AudioProcessor at the node's graph id, no audio
    buses, acceptsMidi()/producesMidi() both true, built by the ordinary
    NodeKindTraits::createProcessor path. Its Key and Chord inputs must stay
    distinguishable from MIDI In, so GraphModel::addLiveNode adds one hidden
    ScaleFitSideInputProcessor per port next to it (see ScaleFitSideInputs).

    DESIGN NOTE, stuck-note safety: quantization is a function of (Root,
    Scale, incoming pitch) that CAN change mid-note if the user edits Root/
    Scale while a note is still held - if a Note Off were re-quantized
    independently of its matching Note On, it could emit a different
    output pitch than the Note On did, leaving the original output note
    stuck on forever (its real Off never arrives) while a phantom Off hits
    an unrelated pitch. Solved with an activeOutputPitch[128] table (keyed
    by INCOMING pitch, valued with the OUTGOING pitch that incoming pitch's
    Note On actually produced) - a Note Off looks up and reuses that same
    mapping rather than re-quantizing fresh, guaranteeing every Off matches
    its On's own output pitch regardless of any Root/Scale edit in between.
    Same "own a sounding-note ownership table so nothing gets stuck"
    principle MidiSwitchProcessor.h's soundingPitchOwner/PianoRollProcessor's
    soundingNoteIndex both already establish, simplified here to a direct
    pitch->pitch map since there's no rotation/pattern-index concept to also
    track. A repeated Note On for an incoming note that is still held first
    releases its previous mapping, so a Root/Scale edit between the two Ons
    cannot strand the old output pitch.

    Fitting a note is three steps (fitPitch): snap it per Snap (nearest,
    up, down, or drop out-of-scale notes), then move it Degrees steps along
    the scale, then drop it if it left 0..127. The scale itself comes from,
    in priority order:
      1. Chord input: while any note is held there, the held pitch classes
         ARE the scale (absolute, root C). Releasing them all reverts.
      2. Key input: while any note is held there, the lowest held note's
         pitch class replaces Root. Scale/Custom Notes still apply.
      3. Root/Scale/Custom Notes params.
    Key/Chord events apply at their own sample offset, ahead of a main-input
    note at the same offset, so a key change and the first note in the new
    key can land on the same step. See ScaleFitSideInputs for the plumbing.
*/
class ScaleFitProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t rootParamId = 1;
    static constexpr uint32_t scaleParamId = 2;
    // Custom scale note set: a 12-bit mask, bit i = "semitone i above the
    // root is in the scale." Only meaningful while Scale == Custom.
    // An ordinary non-exposed stepped ParamDescriptor (see
    // ProjectController::buildDescriptor's NodeKind::ScaleFit case) - the
    // same "non-exposed stepped param the bespoke node renders itself,
    // generic setParam persistence/undo/no-modulation for free" shape
    // MixerProcessor's mute params already use, no NodeDescriptor field.
    static constexpr uint32_t customMaskParamId = 3;
    static constexpr int customMaskAllNotes = 0xFFF;

    // Stepped, index into SnapMode.
    static constexpr uint32_t snapModeParamId = 4;
    // Stepped, scale degrees to shift every fitted note by. Not semitones:
    // +2 in C major moves C to E, in C minor pentatonic C to F.
    static constexpr uint32_t degreeShiftParamId = 5;
    static constexpr int maxDegreeShift = 14;   // two octaves of a 7-note scale

    // Port ids. Key/Chord sit on hidden graph nodes, see ScaleFitSideInputs.
    static constexpr uint32_t midiInPortId = 1;
    static constexpr uint32_t midiOutPortId = 2;
    static constexpr uint32_t keyInPortId = 3;
    static constexpr uint32_t chordInPortId = 4;

    // Which side input a port id feeds, or -1 for any other port.
    [[nodiscard]] static constexpr int sideInputForPort (uint32_t portId) noexcept
    {
        return portId == keyInPortId   ? (int) ScaleFitSideInputs::Key
             : portId == chordInPortId ? (int) ScaleFitSideInputs::Chord
                                       : -1;
    }

    // Order matches ui/src/nodes/scaleFitShared.ts's SNAP_LABELS.
    enum class SnapMode
    {
        Nearest = 0,   // a tie goes to the lower neighbour
        Up = 1,
        Down = 2,
        Filter = 3     // out-of-scale notes are dropped, not moved
    };
    static constexpr int numSnapModes = 4;

    // The Snap and Degrees params and the Key and Chord ports. Shared by
    // ScaleFitTraits' buildDescriptor and ProjectState::addMissingScaleFitParts,
    // which adds them to a node saved before they existed.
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
            { keyInPortId, "Key", PortKind::Midi, PortDirection::In, 0 },
            { chordInPortId, "Chord", PortKind::Midi, PortDirection::In, 0 },
        };
    }

    // Root: C = 0 .. B = 11, matching standard pitch-class numbering
    // (MIDI pitch 60 == C5/middle C == pitch class 0).
    static constexpr int numRoots = 12;

    // Scale interval patterns, each a set of semitone offsets from the
    // root within one octave - order here MUST match
    // ui/src/nodes/DeviceNode.tsx's STEPPED_OPTION_LABELS["scaleFit"]["Scale"]
    // exactly, same convention every other stepped param in this codebase
    // follows (see LfoProcessor.cpp's beatsPerDivision comment for the
    // precedent).
    // Grouped by theory rather than added at the end: the 7 diatonic modes
    // (Major/Ionian through Locrian) sit together first, since that's how a
    // musician thinks of them, then Harmonic Minor/the pentatonics/Chromatic
    // keep their prior relative order. NOTE: this means indices for every
    // scale after Major changed when the 5 new modes were added - any
    // project file saved before that change with a non-Major Scale value
    // now loads pointing at a different scale (no migration; see git log
    // for the change that introduced this reordering).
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
        // User-defined note set - intervals come from customScaleIntervals()
        // (driven by the customMaskParamId param) instead of the fixed
        // scaleIntervals() table. Appended at the end so indices 0..10 keep
        // their meaning; see the reordering NOTE above for why that matters.
        Custom = 11,
        // Appended after Custom, never inserted, so saved indices keep
        // their meaning.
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

    // Returns the semitone offsets (from the root, within one octave, in
    // ascending order) making up `scale` - a small fixed-size view, no
    // allocation, safe to call from the audio thread. Exposed as a static
    // pure function (not just used internally) so NodeProcessorTests.cpp
    // can assert against the exact interval sets independently of
    // quantizePitch's own snapping logic.
    [[nodiscard]] static juce::Array<int> scaleIntervals (Scale scale);

    // The semitone offsets (from the root, within one octave, ascending)
    // for a Custom scale whose note set is `mask` (bit i set = offset i is
    // in the scale). Same small-fixed-set, audio-thread-safe contract as
    // scaleIntervals above; exposed statically for the same testability
    // reason. A zero mask yields an empty set, which quantizePitch treats
    // as a pass-through (no note is "in scale", so nothing to snap to).
    [[nodiscard]] static juce::Array<int> customScaleIntervals (int mask);

    // Snaps `pitch` to the nearest note in `scale` rooted at `root`
    // (0 = C .. 11 = B), preferring the lower neighbor on an exact tie
    // (equidistant between two scale tones) - deterministic, no randomness,
    // safe to call from the audio thread (no allocation: scaleIntervals()
    // returns a small fixed set, bounded loop over it). Exposed statically
    // for the same testability reason as scaleIntervals above.
    [[nodiscard]] static int quantizePitch (int pitch, int root, Scale scale,
                                            int customMask = customMaskAllNotes) noexcept;

    // The 12-bit note mask (bit i = i semitones above the root) of a preset
    // scale, or `customMask` for Scale::Custom.
    [[nodiscard]] static int scaleMask (Scale scale, int customMask = customMaskAllNotes) noexcept;

    // The full fit: snap `pitch` into the scale `mask` rooted at `root` per
    // `snap`, then shift it `degreeShift` scale steps. Returns -1 when the
    // note is dropped (Filter mode, out-of-scale note). May return a pitch
    // outside 0..127, which processBlock drops. An empty mask passes every
    // pitch through unchanged. Audio-thread safe, no allocation.
    [[nodiscard]] static int fitPitch (int pitch, int root, int mask, SnapMode snap, int degreeShift) noexcept;

    ScaleFitProcessor();

    // The Key/Chord state its hidden side-input processors publish into.
    [[nodiscard]] std::shared_ptr<ScaleFitSideInputs> getSideInputs() const noexcept { return sideInputs; }

    // Message thread. Forget every note held on that side input (a cable
    // into it was removed). `portId` other than Key/Chord is ignored.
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
    std::atomic<int> root { 0 };     // 0 = C
    std::atomic<int> scale { 0 };    // Scale::Major
    std::atomic<int> customMask { customMaskAllNotes };   // all 12 notes on until the UI seeds it
    std::atomic<int> snapMode { (int) SnapMode::Nearest };
    std::atomic<int> degreeShift { 0 };

    std::shared_ptr<ScaleFitSideInputs> sideInputs;

    // Audio-thread only. How many Note Ons are held per pitch on each side
    // input, all channels merged. A count, not a flag, so a pitch held from
    // two channels survives one release.
    std::array<std::array<uint8_t, 128>, ScaleFitSideInputs::numInputs> sideHeld {};

    void resetSideInput (int input) noexcept;
    void applySideEvent (int input, const MidiSwitchInputSlot::Event& event) noexcept;

    // The lowest held Key pitch class, or -1 when no Key note is held.
    [[nodiscard]] int heldKeyRoot() const noexcept;
    // The held Chord pitch classes as an absolute (root C) mask, 0 if none.
    [[nodiscard]] int heldChordMask() const noexcept;

    static constexpr int numChannels = 16;

    // Audio-thread only - see this class's own DESIGN NOTE. Indexed by
    // [channel - 1][INCOMING pitch]; -1 means "no note currently active at
    // this incoming pitch on this channel." Value is the OUTGOING
    // (quantized) pitch that incoming note's still-unmatched Note On
    // produced. Keyed per channel so the same pitch held on two channels
    // (MPE, split keyboards) keeps two independent mappings.
    std::array<std::array<int, 128>, numChannels> activeOutputPitch;

    // DESIGN NOTE, output collisions: several incoming notes can quantize
    // onto one output pitch (C4 and C#4 both land on C4 in C major). Each
    // slot counts how many held incoming notes currently map to that
    // [channel - 1][OUTGOING pitch]. Only the 0->1 transition emits a Note
    // On and only the 1->0 transition emits a Note Off, so releasing one
    // source never cuts a note another source still holds.
    std::array<std::array<uint8_t, 128>, numChannels> outputRefCount;

    void resetNoteState() noexcept;
    void resetChannel (int channelIndex) noexcept;
    void acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);
    void releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);

    // Audio-thread only - same precedent as MidiTransposeProcessor::
    // scratchOutput.
    juce::MidiBuffer scratchOutput;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScaleFitProcessor)
};

} // namespace loom
