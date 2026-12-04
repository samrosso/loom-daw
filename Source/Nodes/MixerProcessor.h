#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "StereoTakeWriter.h"

#include <array>
#include <atomic>
#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

namespace loom
{

/**
    Up to 16 stereo inputs -> one stereo output, one smoothed level per
    input. Port/param ids match ProjectController::buildDescriptor's
    NodeKind::Mixer case: input port 1 (id=1) -> channels 0/1, input port 2
    (id=3) -> channels 2/3, every further input appended by
    GraphModel::addMixerInput -> channels 4/5, 6/7, ... in port-array
    order; output port (id=2) -> channels 0/1 of the result. Explicit +/-
    input buttons pass: input ids are dense/positional (no gaps ever, see
    minInputs below) — GraphModel::removeMixerInput fully renumbers every
    input after a removed one, since this port-array-position-derived
    channel/id scheme has no room for a stable-but-sparse id the way
    MidiSwitch's own inputs can have.

    M10 polish: the live bus is always fixed at *maximum* capacity (16
    pairs = 32 channels), even though a freshly-added Mixer node's
    NodeDescriptor only lists 2 input ports. This is deliberate — JUCE's
    AudioProcessorGraph clears any input channel with no incoming connection
    to silence before processBlock() runs (confirmed against
    ThirdParty/JUCE's RenderSequenceBuilder::createRenderingOpsForNode), so
    a wide mostly-unused bus costs nothing, and it means "another input
    becomes available" (GraphModel::addMixerInput) never has to
    renegotiate the live bus layout after prepareToPlay — just reveal one
    more of the 16 pairs that were always there.

    DESIGN NOTE: declared as a single 32-channel discrete input bus rather
    than 16 separate stereo buses — see the original 4-channel version of
    this same note for why (single flat channel space matches Loom's port
    model directly, no per-bus JUCE machinery needed).
*/
class MixerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int maxInputs = 16;

    // Explicit +/- input buttons pass: the floor GraphModel::
    // removeMixerInput refuses to go below, matching the two input pairs
    // ProjectController::buildDescriptor always creates for a fresh Mixer
    // node - the same "minInputs equals the initial count" precedent
    // MidiSwitchState::minInputs already established for that node.
    static constexpr int minInputs = 2;

    // Mute param ids are muteParamBase+1..muteParamBase+maxInputs, matching
    // input-port declaration order the same way Level's 1..maxInputs already
    // do (mute N pairs with level N) — offset well clear of the level range
    // so the two never collide. See ProjectController::buildDescriptor's
    // NodeKind::Mixer case and GraphModel::addMixerInput, which both mint a
    // "Mute N" ParamDescriptor at this same id alongside "Level N".
    static constexpr uint32_t muteParamBase = 100;

    // Record-arm param ids ("Rec N"), recordArmParamBase+1..+maxInputs,
    // same pairing/offset scheme as Mute above. Like RecorderProcessor's
    // own Arm, setParamValue only flips a flag: opening and closing the
    // take files is ProjectController's job (prepareChannelTake/
    // finalizeChannelTake below), so a project load or undo that restores
    // an armed channel never starts writing a file by itself.
    static constexpr uint32_t recordArmParamBase = 200;

    // Bit depth of every channel take. Fixed rather than a param: 24-bit is
    // the usual multitrack default, and a per-channel choice would crowd
    // the strip for little gain.
    static constexpr int recordBitsPerSample = 24;

    // dB fader pass: a Level param's VALUE is dB, not a raw 0..1 linear
    // gain — setParamValue converts via juce::Decibels::decibelsToGain
    // before storing into storedLevel/levels below, which stay linear gain
    // internally (processBlock never changes). +3dB ceiling gives a little
    // real headroom above unity, matching a real mixer channel strip;
    // -60dB floor matches this app's own meter floor convention
    // (nodes/meterShared.tsx's METER_FLOOR_DB) rather than true -inf, since
    // Mute (a separate param) is already the real "silence this input"
    // control. See ProjectController::buildDescriptor's NodeKind::Mixer
    // case and GraphModel::addMixerInput, which both declare the Level
    // ParamDescriptor's range as exactly this pair.
    static constexpr float minLevelDb = -60.0f;
    static constexpr float maxLevelDb = 3.0f;

    MixerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Per-channel recording, message-thread only. `pairIndex` is 0-based
    // (input N is pairIndex N-1). The take records input pair `pairIndex`
    // PRE-fader (before Level and Mute), for as long as that channel is
    // armed and transport is playing. prepareChannelTake opens `file`
    // ahead of time so every channel armed before Play starts on the same
    // sample; finalizeChannelTake closes it. See StereoTakeWriter.
    bool prepareChannelTake (int pairIndex, const juce::File& file);
    void finalizeChannelTake (int pairIndex);
    void finalizeAllChannelTakes();
    [[nodiscard]] bool hasChannelTakeInFlight (int pairIndex) const noexcept;

    // Ctrl+click arm: the channel's next take starts on the next bar line
    // (BarQuantizedStart). Call before arming. Disarming cancels it.
    void requestChannelStartAtNextBar (int pairIndex);

    // Ctrl+click Mute, message thread: the next "Mute N" write for this
    // pair switches on the next bar line instead of at once. Call right
    // before that setParamValue, which consumes it. Any later plain write
    // (a click, undo, a MIDI mapping) supersedes a switch still waiting.
    // While stopped, or with no tempo to read, the switch is immediate.
    void quantizeNextMute (int pairIndex, bool atNextBar = true);

    // Any thread.
    [[nodiscard]] bool isChannelRecordArmed (int pairIndex) const noexcept;
    [[nodiscard]] bool isChannelRecording (int pairIndex) const noexcept;
    [[nodiscard]] bool isChannelWaitingForBar (int pairIndex) const noexcept;
    // The pair's Mute param differs from what is audible, waiting for the
    // bar line (quantizeNextMute).
    [[nodiscard]] bool isChannelMuteWaitingForBar (int pairIndex) const noexcept;

    const juce::String getName() const override { return "Mixer"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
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
    // Level param ids are 1..maxInputs, matching input-port declaration
    // order (level N controls input pair N) — see
    // ProjectController::buildDescriptor's NodeKind::Mixer case and
    // GraphModel::addMixerInput. This is the *effective* per-pair
    // gain actually applied in processBlock — muting a pair ramps its
    // target to 0 here without touching appliedLevel below, so unmuting
    // restores exactly what the Level knob was last set to.
    //
    // DESIGN NOTE, Ctrl+click Mute: a bar-quantized mute switches on the
    // audio thread, mid-block, so the audio thread became the only writer
    // of these targets. The message thread publishes the knob value and
    // the mute command through atomics (levelGain, muteCommand) and
    // processBlock applies them before beginBlock(). That is the same
    // point the old message-thread setTargetValue() took effect, so an
    // unquantized change is still sample-identical (NodeBenchTests'
    // Mixer parity test). Mute stays on the level smoother rather than a
    // separate gain stage for the same reason.
    std::array<ModulatableParam, maxInputs> levels;

    // dB -> linear conversion scratch for an incoming Level modulation ramp
    // (a Level param's value is dB; `levels` stays linear gain). Sized once
    // in prepareToPlay, audio-thread only afterwards.
    std::vector<float> dbToGainScratch;

    // processBlock scratch (audio-thread only, sized once in prepareToPlay):
    // the running per-sample L/R sums, and one moving pair's per-sample gain
    // curve. See processBlock's DESIGN NOTE.
    std::vector<float> mixScratchL;
    std::vector<float> mixScratchR;
    std::vector<float> gainScratch;

    // The Level knob's linear gain, independent of mute state. Written by
    // setParamValue (message thread), read by processBlock.
    std::array<std::atomic<float>, maxInputs> levelGain;

    // The "Mute N" params (muteParamBase+N): bit 0 = muted, bit 1 = switch
    // on the next bar line. One atomic so the audio thread never sees the
    // new state without its quantize bit. Written by setParamValue only.
    static constexpr uint8_t muteBit = 1;
    static constexpr uint8_t atNextBarBit = 2;
    std::array<std::atomic<uint8_t>, maxInputs> muteCommand {};

    // quantizeNextMute's flag, consumed by the next Mute write. Message
    // thread only.
    std::array<bool, maxInputs> nextMuteAtBar {};

    // What processBlock last applied to `levels`: the knob gain, and
    // whether the pair is audibly muted. Audio thread, except prepareToPlay
    // (which syncs them) and the cross-thread read of muteApplied by
    // isChannelMuteWaitingForBar.
    std::array<float, maxInputs> appliedLevel;
    std::array<std::atomic<bool>, maxInputs> muteApplied {};

    // processBlock scratch: the sample a waiting mute switches on this
    // block, -1 for none. Audio thread only.
    std::array<int, maxInputs> muteSwitchAt;

    // Per-channel recording. Record-arm flags are written by setParamValue
    // (message thread) and read by processBlock, hence atomic, like
    // muteCommand above. One background writer thread serves every channel's
    // take; it is started lazily by the first take so a Mixer that never
    // records never spawns it. Declared before `channelTakes` so it
    // outlives every ThreadedWriter that references it.
    std::array<std::atomic<bool>, maxInputs> recordArmed {};
    juce::TimeSliceThread takeWriterThread { "Mixer recorder" };
    std::array<StereoTakeWriter, maxInputs> channelTakes;
    double currentSampleRate = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerProcessor)
};

} // namespace loom
