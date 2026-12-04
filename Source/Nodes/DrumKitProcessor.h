#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>

namespace loom
{

/**
    A 16-pad drum sampler backing NodeKind::DrumKit. One MIDI In, one stereo
    Audio Out carrying the main mix, and one stereo port per pad the user has
    switched to Output = Port (see the design spec 2026-11-25-drum-kit-design).

    Pad i answers MIDI note firstNote + i (36..51, the General MIDI kit core).
    Every other note and the MIDI channel are ignored. There is no
    keytracking: a pad always plays at its own Tune.

    Output layout: the processor always declares one wide numOutputChannels
    bus, the "wide fixed live bus" trick Mixer and Passthrough use. Channels
    0/1 are the main mix (Audio Out). Pad i on Port writes channels 2 + 2i
    and 3 + 2i instead, and never the mix. GraphModel's
    audioChannelRangeForPort derives a pad port's range from its id, so
    ports can come and go in any order without misrouting surviving edges.

    Voices: a fixed pool of numVoices, allocated in the constructor. A voice
    latches its pad, output channels, mode, Start, End, envelope times and
    velocity gain at note-on. Gain, Pan and Tune stay live per pad, smoothed
    per sample like the Sampler's. Retriggering a pad fades its sounding
    voice over stealFadeSeconds in place and starts a fresh voice beside it.
    A full pool steals the oldest voice, preferring one already fading, and
    hands its sound to that voice's own declick tail first.

    Envelope: Attack is linear 0 to 1. Decay falls from 1 to silence over
    Decay ms on the Sampler's exponentialFall curve; at decayOffMs it is Off
    and the voice holds full level to End. A short declick fades the last
    endDeclickSeconds before End. Trigger mode ignores note-off; Gate mode
    starts Release on it. CC64 is ignored. All Notes Off releases Gate
    voices; All Sound Off fades every voice over the steal tail.

    Choke: a note-on on a pad in group g > 0 fades every other sounding voice
    whose pad latched group g, over chokeFadeSeconds, starting at that
    note-on's own sample offset.

    DESIGN NOTE, sample hand-off: one TripleBuffer per pad, the
    SamplerProcessor::setSample scheme. A slot holds a shared, immutable
    decoded buffer from ProjectController's sample cache rather than an owned
    copy, so a file on several pads or nodes sits in memory once. The writer
    (message thread) only ever replaces its own slot, never the reader's, so
    dropping the old shared_ptr there never frees a buffer the audio thread
    is reading. The cache keeps every buffer alive anyway.
    Reverse is not known here at all: ProjectController hands the pad the
    forward or the reversed buffer, like AudioLoopClipDescriptor::reversed.

    DESIGN NOTE, audition: pushAudition() is message-thread only and writes
    into a juce::AbstractFifo, the PianoInputProcessor precedent. The spec
    says processBlock drains it "into the block's MIDI at offset 0". This
    class instead applies the drained events directly at offset 0, before
    the block's own MIDI: identical timing, and it never grows the graph's
    MidiBuffer on the audio thread.
*/
class DrumKitProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numPads = 16;
    static constexpr int firstNote = 36;
    static constexpr int numVoices = 32;
    static constexpr int numChokeGroups = 4;
    static constexpr int numOutputChannels = 2 + numPads * 2;

    // Ports, see the spec's section 3.
    static constexpr PortId midiInPortId = 1;
    static constexpr PortId audioOutPortId = 2;
    static constexpr PortId padPortBase = 100;
    [[nodiscard]] static constexpr PortId padPortId (int pad) noexcept { return padPortBase + (PortId) pad; }

    // Per-pad param ids are blocked 32 apart so a pad can gain params later
    // without renumbering: paramId (pad, local) = 1000 + pad * 32 + local.
    static constexpr uint32_t paramBase = 1000;
    static constexpr uint32_t paramsPerPad = 32;

    enum Local : uint32_t
    {
        gainLocal = 1,
        panLocal,
        tuneLocal,
        startLocal,
        endLocal,
        attackLocal,
        decayLocal,
        releaseLocal,
        velocityLocal,
        modeLocal,
        reverseLocal,
        chokeLocal,
        outputLocal,
    };
    static constexpr int numLocalParams = 13;

    [[nodiscard]] static constexpr uint32_t paramId (int pad, uint32_t local) noexcept
    {
        return paramBase + (uint32_t) pad * paramsPerPad + local;
    }

    struct PadParam { int pad; uint32_t local; };

    // The pad and local id `id` names, or nullopt for anything outside the
    // pad blocks or past numLocalParams.
    [[nodiscard]] static constexpr std::optional<PadParam> decodeParamId (uint32_t id) noexcept
    {
        if (id < paramBase)
            return std::nullopt;
        const auto offset = id - paramBase;
        const auto pad = (int) (offset / paramsPerPad);
        const auto local = offset % paramsPerPad;
        if (pad >= numPads || local < 1 || local > (uint32_t) numLocalParams)
            return std::nullopt;
        return PadParam { pad, local };
    }

    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr float maxTuneSemitones = 24.0f;
    static constexpr float maxAttackMs = 200.0f;
    static constexpr float minDecayMs = 5.0f;
    static constexpr float decayOffMs = 5000.0f;   // Decay's maximum, shown as Off
    static constexpr float minReleaseMs = 1.0f;
    static constexpr float maxReleaseMs = 2000.0f;
    static constexpr float defaultReleaseMs = 50.0f;

    enum class Mode { Trigger = 0, Gate = 1 };
    enum class Output { Mix = 0, Port = 1 };

    static constexpr double endDeclickSeconds = 0.001;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double chokeFadeSeconds = 0.005;

    DrumKitProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only, see this class's sample hand-off DESIGN NOTE.
    // nullptr or an empty buffer clears the pad.
    void setPadSample (int pad, std::shared_ptr<const juce::AudioBuffer<float>> buffer, double sourceSampleRate);

    // Message-thread only, see this class's audition DESIGN NOTE. velocity
    // is 0..1. Dropped (and logged) when the queue is full.
    void pushAudition (int pad, float velocity, bool noteOn);

    // Live readouts, written by the audio thread as relaxed atomics (the
    // getCurrentPlaybackFraction contract), read at the 30Hz tick.
    // The trigger count rises by one per note-on, so the UI can flash two
    // hits that land inside one tick.
    [[nodiscard]] uint32_t getPadTriggerCount (int pad) const noexcept;
    [[nodiscard]] float getPadLastVelocity (int pad) const noexcept;
    // The pad's newest sounding voice, as a fraction of its buffer, or -1.
    [[nodiscard]] float getPadPlaybackFraction (int pad) const noexcept;

    // Tests only: voices currently sounding, tails excluded.
    [[nodiscard]] int getActiveVoiceCount() const noexcept;

    const juce::String getName() const override { return "Drum Kit"; }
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
    struct SampleSlot
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sourceSampleRate = 44100.0;
    };

    struct PadState
    {
        TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads

        ModulatableParam gain { 1.0f };
        ModulatableParam pan { 0.0f };
        ModulatableParam tune { 0.0f };
        std::atomic<float> startFraction { 0.0f };
        std::atomic<float> endFraction { 1.0f };
        std::atomic<float> attackMs { 0.0f };
        std::atomic<float> decayMs { decayOffMs };
        std::atomic<float> releaseMs { defaultReleaseMs };
        std::atomic<float> velocityAmount { 1.0f };
        std::atomic<int> mode { 0 };
        std::atomic<int> choke { 0 };
        std::atomic<int> output { 0 };

        // Audio thread only: Tune's last value and its rate ratio, so pow()
        // runs only when Tune moves.
        float lastTune = 0.0f;
        double tuneRatio = 1.0;

        std::atomic<uint32_t> triggerCount { 0 };
        std::atomic<float> lastVelocity { 0.0f };
        std::atomic<float> playbackFraction { -1.0f };
    };

    enum class Stage { Attack, Decay, Hold, Release };

    struct Voice
    {
        bool active = false;
        int pad = 0;
        int outChannel = 0;
        bool gate = false;
        int chokeGroup = 0;
        double position = 0.0;
        double endSample = 0.0;
        float velocityGain = 1.0f;
        Stage stage = Stage::Attack;
        float level = 0.0f;
        float progress = 0.0f;
        float attackInc = 1.0f;
        float decayInc = 0.0f;
        bool decayOff = true;
        float releaseInc = 1.0f;
        float releaseStartLevel = 0.0f;
        float lastGain = 0.0f;
        uint64_t order = 0;

        // Choke, retrigger or All Sound Off: a linear fade to silence.
        int fadeTotal = 0;
        int fadeLeft = 0;

        // Declick tail for a voice stolen while sounding, see the class
        // comment. Reads its own pad's buffer at its own position.
        bool tailActive = false;
        int tailPad = 0;
        int tailOutChannel = 0;
        double tailPosition = 0.0;
        double tailEndSample = 0.0;
        float tailGain = 0.0f;
        int tailLeft = 0;
    };

    struct Audition { int pad; float velocity; bool noteOn; };
    static constexpr int auditionCapacity = 256;

    std::array<PadState, numPads> pads;
    std::array<Voice, numVoices> voices;
    uint64_t nextOrder = 0;   // audio thread only

    juce::AbstractFifo auditionFifo { auditionCapacity };
    std::array<Audition, auditionCapacity> auditionRing {};

    double currentSampleRate = 44100.0;
    int stealFadeSamples = 1;
    int chokeFadeSamples = 1;
    double declickSamples = 1.0;

    // Per block: the slot each pad plays from and the output write pointers.
    std::array<const SampleSlot*, numPads> blockSlots {};
    std::array<float*, numOutputChannels> outPointers {};
    int blockOutChannels = 0;

    void handleNoteOn (int pad, float velocity);
    void handleNoteOff (int pad);
    void startFade (Voice& v, int samples);
    void startTail (Voice& v);
    void renderSegment (int from, int to);
    void publishLiveState();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumKitProcessor)
};

} // namespace loom
