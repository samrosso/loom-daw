#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

struct SourceValueBlock;

/**
    MIDI to Control, backing NodeKind::MidiToControl. One MIDI In, five
    Control outs: Pitch, Velocity, CC, Aftertouch and Bend. Turns a MIDI
    stream into modulation, the way a CV keyboard interface does. No audio,
    no MIDI out.

    DESIGN NOTE, mapping:
    - Pitch: the sounding note mapped linearly from Low Note (0) to High
      Note (1), clamped. High below Low inverts the mapping. Low equal to
      High is a step: 1 at or above it, else 0.
    - Velocity: note-on velocity / 127.
    - CC: the value of controller number "CC" / 127. 7-bit only. Every
      controller's last value is kept, so changing CC Number shows the new
      controller's value at once instead of the old one's.
    - Aftertouch: channel pressure / 127, or polyphonic pressure for the
      note Pitch currently shows. Poly pressure is kept per note, so when
      Pitch falls back to an older held note, Aftertouch follows that
      note's pressure. Whichever kind arrived last is the one in use.
    - Bend: bipolar, centre 0, full down -1, full up exactly +1 (the up
      half divides by 8191, the down half by 8192).
    Omni: every channel feeds the same outputs.

    DESIGN NOTE, note priority and Note Off: last-note priority over a held
    stack, like a monosynth. A Note Off for the newest held note returns
    Pitch to the newest note still held. Once nothing is held, Pitch and
    Velocity hold their last values (user choice: "hold last value", like a
    CV keyboard), so a release tail on whatever this modulates does not
    jump. A Note On for an already-held pitch moves it to the top rather
    than stacking it twice, so one Note Off always clears it. All Notes Off
    clears the stack and nothing else. Velocity does not change on a Note
    Off: it is the velocity of the newest Note On, not of the note Pitch
    fell back to.

    DESIGN NOTE, output ranges: Pitch, Velocity, CC and Aftertouch publish
    unipolar [0, 1] (rest is 0, the same reasoning as Envelope's own
    unipolar Mod Out). Bend publishes bipolar [-1, 1] so its rest is 0 too.
    Two ranges on one node is why NodeKindTraits grew portControlRange;
    controlSourceRange (kind, port) resolves it on both build and load.

    DESIGN NOTE, Smooth: one shared one-pole slew per output, time constant
    Smooth ms, the same exp(-1 / (ms * sr / 1000)) coefficient
    EnvelopeFollower uses. 0 ms jumps on the event's own sample. A 7-bit
    CC or velocity step otherwise lands as an audible zipper on a filter
    cutoff. Events are applied at their sample offset in the block.

    DESIGN NOTE, router delivery: every block this node clears its cells'
    SourceValueBlock::extrapolate. The router otherwise delivers a one-block-
    ahead guess, 2*current - previous, which suits a periodic LFO but not
    MIDI: a velocity step to 0.5 arrived at the target as 1.0 for a block,
    and a Smooth glide overshot where it settles. MIDI events are not
    predictable, so the honest delivery is the block as rendered.

    DESIGN NOTE, live readout: the five smoothed values at the end of each
    block are copied into plain atomics, read at ~30Hz by the traits'
    pollState for the node's value bars. A torn read across the five is
    harmless, each is independently meaningful.

    DESIGN NOTE, output cell ownership: identical to LfoProcessor.h's.
*/
class MidiToControlProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum Output { pitch = 0, velocity, cc, aftertouch, bend, numOutputs };

    static constexpr uint32_t midiInPortId = 1;
    // Output N's port id is firstOutPortId + N, in Output order.
    static constexpr uint32_t firstOutPortId = 2;
    static constexpr uint32_t portIdFor (Output o) noexcept { return firstOutPortId + (uint32_t) o; }

    static constexpr uint32_t ccNumberParamId = 1;
    static constexpr uint32_t lowNoteParamId = 2;
    static constexpr uint32_t highNoteParamId = 3;
    static constexpr uint32_t smoothParamId = 4;

    static constexpr int defaultCcNumber = 1;   // mod wheel
    static constexpr int defaultLowNote = 36;   // C1 (Loom names 60 as C3)
    static constexpr int defaultHighNote = 96;  // C6
    static constexpr float defaultSmoothMs = 5.0f;
    static constexpr float maxSmoothMs = 1000.0f;

    MidiToControlProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread, once, from the traits' restoreLiveState. Either may be null.
    void setOutputCell (Output o, SourceValueBlock* cell) noexcept { outputCells[(size_t) o] = cell; }

    // Message-thread-safe readout of each output's value at the end of the
    // last block, for the node's value bars.
    std::array<float, numOutputs> getDisplayValues() const noexcept;

    // Pure mappings, exposed for tests.
    static float mapPitch (int note, int lowNote, int highNote) noexcept;
    static float mapBend (int pitchWheelValue) noexcept;
    static float smoothingCoefficient (float ms, double sampleRate) noexcept;

    const juce::String getName() const override { return "MIDI to Control"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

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
    void handleMessage (const juce::MidiMessage& msg) noexcept;
    void setPitchNote (int note) noexcept;
    void pushHeld (int note) noexcept;
    void removeHeld (int note) noexcept;

    std::atomic<int> ccNumber { defaultCcNumber };
    std::atomic<int> lowNote { defaultLowNote };
    std::atomic<int> highNote { defaultHighNote };
    std::atomic<float> smoothMs { defaultSmoothMs };

    std::array<SourceValueBlock*, numOutputs> outputCells {};   // never owned
    std::array<std::atomic<float>, numOutputs> displayValues {};

    // Audio thread only.
    std::array<float, numOutputs> targets {};    // where each output is heading
    std::array<float, numOutputs> current {};    // smoothed value
    std::array<uint8_t, 128> heldStack {};       // held notes, oldest first
    int heldCount = 0;
    int pitchNote = -1;                          // note Pitch shows; -1 before any Note On
    std::array<float, 128> ccValues {};          // last value of every controller, 0..1
    std::array<float, 128> polyPressure {};      // last poly pressure per note, 0..1
    bool pressureIsPoly = false;                 // the newest pressure message was poly, not channel
    double hostRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiToControlProcessor)
};

} // namespace loom
