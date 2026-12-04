#pragma once

#include "MidiNoteActivity.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    MIDI-in, MIDI-out: shifts every incoming note's pitch by a fixed number
    of semitones before passing it through, backing NodeKind::MidiTranspose.
    Semitones is a single ordinary (continuous, not stepped) ParamDescriptor
    - MidiTransposeTraits.cpp's descriptor - rendered by
    ui/src/nodes/MidiTransposeNode.tsx: one knob plus a keyboard display
    of the shift and the live Note Ons (readNoteActivity). Deliberately replaces the earlier NodeKind::MidiPitch (a
    Control-rate last-note pitch/gate tracker meant to drive modulation) -
    that node solved a different problem than the one actually wanted here,
    a simple MIDI transpose utility, and was removed outright rather than
    repurposed.

    Structurally the simplest possible MIDI-effect shape in this codebase:
    a single ordinary juce::AudioProcessor, no audio buses, acceptsMidi()/
    producesMidi() both true - directly modeled on ScaleFitProcessor.h,
    down to reusing its exact stuck-note-safety mechanism (see below), since
    both nodes share the same "remap an incoming note pitch to some other
    outgoing pitch" shape.

    DESIGN NOTE, stuck-note safety: the transpose amount can change live
    while a note is still held (the Semitones knob is draggable mid-note,
    just like any other exposed param). If a Note Off were re-shifted
    independently of its matching Note On, it could land on a different
    output pitch than the Note On did, leaving the original output note
    stuck on forever while a phantom Off hits an unrelated pitch. Solved
    exactly like ScaleFitProcessor's own activeOutputPitch table: an
    array<int, 128> keyed by INCOMING pitch, valued with the OUTGOING pitch
    that incoming pitch's Note On actually produced - a Note Off looks up
    and reuses that same mapping rather than re-shifting fresh.

    The shifted pitch is clamped to [0, 127] (juce::jlimit), not wrapped -
    a note shifted out of MIDI's valid range simply pins at the boundary
    rather than folding back into a musically nonsensical octave.

    DESIGN NOTE, MIDI debug pass: the table is per channel, a repeated Note
    On releases its previous mapping first, and output pitches are
    reference counted, all exactly as ScaleFitProcessor does. Before, the
    table ignored the channel, so the same pitch on two channels shared one
    slot. A repeated Note On after a Semitones change overwrote the slot,
    so the first output pitch never got its Off. Two notes clamped onto
    the same edge pitch were cut by whichever Off came first.
*/
class MidiTransposeProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t semitonesParamId = 1;

    // The knob's declared range - see ProjectController::buildDescriptor's
    // NodeKind::MidiTranspose case, which must match these exactly.
    static constexpr int minSemitones = -48;
    static constexpr int maxSemitones = 48;

    MidiTransposeProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread only: the Note Ons since the previous call, each with
    // the pitch it left as, for the node's keyboard (MidiNoteActivity.h).
    [[nodiscard]] MidiNoteActivityState readNoteActivity() noexcept { return noteActivity.read(); }

    const juce::String getName() const override { return "MIDI Transpose"; }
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
    static constexpr int numChannels = 16;

    void resetChannel (int channelIndex) noexcept;
    void acquireOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);
    void releaseOutput (int channelIndex, int outputPitch, float velocity, int samplePosition);

    std::atomic<int> semitones { 0 };

    // Audio-thread only - see this class's own DESIGN NOTEs. Indexed by
    // channel, then INCOMING pitch; -1 means "no note currently active at
    // this incoming pitch." Value is the OUTGOING (shifted) pitch that
    // incoming pitch's still-unmatched Note On produced.
    std::array<std::array<int, 128>, numChannels> activeOutputPitch;

    // Audio-thread only. How many held incoming notes map onto each output
    // pitch, per channel. The Note On goes out at 0 -> 1, the Off at 1 -> 0.
    std::array<std::array<uint8_t, 128>, numChannels> outputRefCount;

    // Audio-thread only - same "member buffer sized once, never
    // reallocated" precedent as SaturationProcessor::dryBuffer/
    // PianoRollProcessor::scratchOutput/SequencerProcessor::scratchOutput.
    // Copied into `midi` via addEvents(), not swapped - a swap would hand
    // this member the CALLER's buffer storage in exchange for its own,
    // losing the 4096 bytes reserved in prepareToPlay after the very first
    // block and making the "never allocates" guarantee depend on the
    // caller's buffer capacity instead of anything this class controls.
    juce::MidiBuffer scratchOutput;

    MidiNoteActivityRing noteActivity;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiTransposeProcessor)
};

} // namespace loom
