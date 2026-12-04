#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    M10 polish: a MIDI-triggered, polyphonic sample-playback instrument
    backing NodeKind::Sampler. No audio input bus (an instrument, like a
    hosted synth plugin, not an effect); one MIDI In, one stereo Audio Out.

    Pitch tracks the incoming MIDI note relative to the Root param, default
    MIDI note 60 — "C3" in this app's own note-naming (pitchName(), ui/src/nodes/
    pianoRollShared.tsx) and universally "middle C" in pitch terms regardless
    of naming convention — playing a note other than the root resamples the
    loaded audio, so one sample plays across the whole keyboard, the way a
    real sampler instrument does. `Tune` adds a further, continuous semitone
    offset on top (smoothed, like Gain/Pan) for detuning without touching
    MIDI input, and the pitch wheel bends everything by up to Bend Range
    semitones, smoothed over bendSmoothSeconds so a coarse wheel never steps.

    DESIGN NOTE, interpolation: reads are 4-point cubic Hermite (Catmull-
    Rom), not linear. Linear dulls a pitched-down note and its imaging is
    loud on a pitched-up one; Hermite costs four taps instead of two and
    fixes most of both. It still doesn't band-limit a pitched-up read, so a
    note well above Root can alias. A windowed-sinc mode would fix that and
    is the next step if it's ever heard.

    Reverse plays the sample backwards. Every position, the Start/End and
    Loop Start/Loop End fractions, and the playhead readout live in the
    reversed sample's own coordinates: index k reads source sample
    length-1-k. So the knobs mean the same thing on the reversed audio the
    UI draws, and toggling Reverse mid-note mirrors each ringing voice's
    position so it carries on from the same spot, now heading the other way.

    Loop Start/Loop End pick the sustain loop inside Start..End. A voice
    starts at Start, plays to Loop End and wraps back to Loop Start, which
    gives a sample its attack once and loops only the body. At the
    defaults (0 and 1) the loop is the whole Start..End window, which is
    what Loop did before the two params existed.

    Up to numVoices notes at once; a note-on past that steals the oldest
    voice already in Release, else the oldest voice overall (matches a real
    sampler's usual behavior far better than dropping the new note).

    Classic mode (One-Shot off) runs a full four-stage ADSR, modeled on
    Ableton Simpler's Classic mode. Every stage time is a DURATION, not a
    rate: Attack ramps 0->1 linearly over attackMs, Decay falls from 1 to
    Sustain's level over decayMs, Sustain holds that level while the key is
    down (a level, 0..1, not a duration), and Release falls from whatever
    level the envelope was at on note-off to 0 over releaseMs, whatever that
    level was. Decay and Release follow the same exponential-shaped curve
    (exponentialFall() in the .cpp, normalized to land exactly on its target
    at the stage's end), which reads far more natural than a straight line.
    Decay and Sustain both track the live Sustain knob, so dragging it is
    heard at once without a jump. Release is floored at minReleaseSeconds so
    a 0ms Release still declicks instead of cutting dead. With Loop off the
    voice also fades over endDeclickSeconds right before the End point.

    One-Shot mode mirrors Simpler's One-Shot mode: no ADSR at all. Attack
    becomes Fade In, Release becomes Fade Out — a linear fade that ENDS at
    the End point, so the sample fades out before its own end rather than on
    note-off. Decay, Sustain and Loop are ignored. Gate picks Simpler's
    Trigger/Gate switch: Gate off (Trigger) ignores note-off entirely and
    plays through to End; Gate on starts the Fade Out on note-off instead.
    One-Shot and Gate are latched per voice at note-on, so toggling them
    while a note rings never strands it waiting for a note-off that was
    already ignored. A MIDI "all notes off" panic message still forces every
    voice into Release regardless of mode: that's an emergency stop, not
    per-note musical phrasing. "All sound off" goes further and kills every
    voice through the same short declick a steal uses.

    Loop Fade (Classic mode with Loop on): an equal-power crossfade over
    the last `Fade Time` of the loop, between the audio heading into Loop
    End and the audio leading into the point playback wraps back to, so the
    seam never jumps. The fade-in material comes from just before Loop
    Start when the sample has any there; whatever Loop Start can't supply
    is taken from inside the loop instead, which moves the wrap point that
    far past Loop Start (the loop's first pass still plays it). Fade Time
    is measured in the sample's own time, not pitched playback time, and
    capped at half the loop so the fade can never overlap its own source.

    The sustain pedal (CC64) holds every note-off that would start a Release
    until the pedal lifts, as Ableton's instruments do. A Trigger-mode
    one-shot voice ignores it, since it ignores note-off anyway.

    Declick on steal/retrigger: a voice that gets reused while still
    sounding hands its current sound to its own short `tail` (a linear fade
    over stealFadeSeconds) before restarting, instead of jumping straight to
    silence at the new note's start. Retriggering the same pitch still
    reuses the same voice, so there's no doubled transient, only a few
    milliseconds of crossfade.

    DESIGN NOTE, sample hand-off: a TripleBuffer (exchange scheme, see its
    class comment), message-thread writer via setSample(), audio-thread
    reader via processBlock() claiming the latest slot once per block. It
    replaced a round-robin of three slots and one published index, which a
    fast burst of loads could lap mid-read. Unlike PianoRollProcessor, each
    slot is NOT a fixed-size stack array: setSample() reallocates the
    writer's slot's juce::AudioBuffer to the newly loaded file's size. That
    is message-thread-only and the writer's slot is never the reader's, so
    it is not a real-time-safety risk, only an intentional deviation from
    PianoRoll's zero-allocation property: peak memory is up to 3x the
    largest single loaded sample.
*/
class SamplerProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numVoices = 8;

    // "C3" in this app's own note-naming (pitchName(), ui/src/nodes/
    // pianoRollShared.tsx: MIDI note / 12 - 2, so 60 -> "C3") and
    // universally "middle C" regardless of naming convention — see this
    // class's own doc comment above.
    // The Root param's default. Root itself is now a param (rootParamId).
    static constexpr int rootNote = 60;

    static constexpr uint32_t gainParamId = 1;
    // Gain is dB, -60 dB is silence - see DecibelRange.
    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr uint32_t panParamId = 2;
    static constexpr uint32_t attackParamId = 3;
    static constexpr uint32_t releaseParamId = 4;
    static constexpr uint32_t tuneParamId = 5;
    static constexpr uint32_t loopParamId = 6;
    static constexpr uint32_t oneShotParamId = 7;
    static constexpr uint32_t decayParamId = 8;
    static constexpr uint32_t sustainParamId = 9;
    static constexpr uint32_t startParamId = 10;
    static constexpr uint32_t endParamId = 11;
    // One-Shot's Trigger/Gate switch — see this class's doc comment.
    // Appended rather than interleaved, so no existing id renumbers.
    static constexpr uint32_t gateParamId = 12;
    // Loop crossfade, see this class's doc comment. A checkbox plus its
    // length in ms, appended for the same no-renumbering reason.
    static constexpr uint32_t loopFadeParamId = 13;
    static constexpr uint32_t loopFadeTimeParamId = 14;
    // Playability and loop-point pass, appended for the same reason.
    // Root: the MIDI note that plays the sample at its own pitch. Velocity:
    // how much note velocity scales level, 0 = ignored, 1 = fully. Bend
    // Range: semitones a full pitch-wheel throw bends, both ways. Loop
    // Start/Loop End: the sustain loop, as fractions of the sample, clamped
    // inside the Start..End window. Reverse: plays the sample backwards.
    static constexpr uint32_t rootParamId = 15;
    static constexpr uint32_t velocityParamId = 16;
    static constexpr uint32_t bendRangeParamId = 17;
    static constexpr uint32_t loopStartParamId = 18;
    static constexpr uint32_t loopEndParamId = 19;
    static constexpr uint32_t reverseParamId = 20;

    // Every param added after the first eleven, in descriptor order.
    // SamplerTraits builds the descriptor from it, and ProjectState
    // backfills any of them an older project is missing.
    static std::vector<ParamDescriptor> makeAddedParams();

    static constexpr double minReleaseSeconds = 0.001;
    static constexpr double endDeclickSeconds = 0.001;
    static constexpr double stealFadeSeconds = 0.003;
    static constexpr double bendSmoothSeconds = 0.005;

    SamplerProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only — see this class's own DESIGN NOTE above. Takes
    // ownership of `buffer` (moved into the next triple-buffer slot).
    void setSample (juce::AudioBuffer<float> buffer, double sourceSampleRate);

    // Message-thread-safe poll of the newest-triggered still-active voice's
    // position, normalized to [0, 1) of the loaded sample's length, or -1
    // when nothing is currently audible (no active voice, or nothing
    // loaded) — same "plain audio-thread-written, message-thread-read
    // atomic" readout contract LfoProcessor::currentPhase established for
    // its own waveform visualizer (see that class's "phase readout" DESIGN
    // NOTE). A polyphonic voice count can have several voices ringing at
    // once; this reports only the most recently triggered one, since the UI
    // draws a single playhead, not one per voice.
    [[nodiscard]] float getCurrentPlaybackFraction() const noexcept
    {
        return currentPlaybackFraction.load (std::memory_order_relaxed);
    }

    const juce::String getName() const override { return "Sampler"; }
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
        juce::AudioBuffer<float> buffer;   // 0 samples = "nothing loaded"
        double sourceSampleRate = 44100.0;
    };

    TripleBuffer<SampleSlot> samples;   // message thread writes, audio thread reads

    enum class EnvelopePhase { Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int note = 60;
        double position = 0.0;         // fractional sample index into the loaded buffer
        float velocityGain = 1.0f;
        EnvelopePhase phase = EnvelopePhase::Attack;
        float envelopeLevel = 0.0f;
        float stageProgress = 0.0f;     // 0..1 through the current timed stage (Attack/Decay/Release)
        float releaseStartLevel = 0.0f; // envelopeLevel at the moment Release began
        float lastGain = 0.0f;          // last rendered velocity*envelope*end-fade, handed to `tail` on a steal
        uint64_t voiceOrder = 0;        // for oldest-voice-steal

        // Latched at note-on — see this class's doc comment.
        bool oneShot = false;
        bool gate = false;

        // Note-off arrived while the sustain pedal was down.
        bool heldByPedal = false;

        // Root-relative keytracking ratio. Only `note` and the Root param
        // feed it, so it's cached here instead of being re-derived via
        // std::pow every sample, and recomputed only when Root moves.
        double noteRatio = 1.0;

        // Declick tail: the sound this voice was making when it got
        // stolen/retriggered, faded out over stealFadeSamples.
        bool tailActive = false;
        bool tailOneShot = false;       // the stolen sound's own mode, so its loop wrap stays right
        double tailPosition = 0.0;
        double tailNoteRatio = 1.0;
        float tailGain = 0.0f;
        int tailSamplesLeft = 0;
    };

    std::array<Voice, numVoices> voices;
    uint64_t nextVoiceOrder = 0;   // audio-thread only
    bool sustainPedalDown = false; // audio-thread only
    int stealFadeSamples = 1;      // set in prepareToPlay

    // Audio-thread only. The wheel's last position in -1..1, the bend it
    // makes in semitones (smoothed toward wheel * Bend Range), and the
    // Root and Reverse this block's voices were set up against.
    float pitchWheel = 0.0f;
    juce::SmoothedValue<float> bendSemitones;
    int appliedRoot = rootNote;
    bool appliedReverse = false;

    ModulatableParam gain { 0.794f };   // -2 dB, the descriptor default
    ModulatableParam pan { 0.0f };
    ModulatableParam tune { 0.0f };
    std::atomic<float> attackMs { 10.0f };
    std::atomic<float> decayMs { 100.0f };
    std::atomic<float> sustainLevel { 1.0f };
    std::atomic<float> releaseMs { 50.0f };
    std::atomic<bool> loopEnabled { false };
    std::atomic<bool> oneShotEnabled { false };
    std::atomic<bool> gateEnabled { false };
    std::atomic<bool> loopFadeEnabled { false };
    std::atomic<float> loopFadeMs { 20.0f };

    // Start knob (0..1): where a freshly triggered voice begins, as a
    // fraction of the loaded sample's length, and the floor Loop Start is
    // clamped to. Read once per block, never per-sample, so a plain atomic
    // like the ADSR times, not a ModulatableParam.
    std::atomic<float> startFraction { 0.0f };

    // End knob (0..1): where a non-looping voice stops, as a fraction of the
    // loaded sample's length, and the ceiling Loop End is clamped to. Same
    // once-per-block read and plain-atomic treatment as startFraction.
    std::atomic<float> endFraction { 1.0f };

    // The sustain loop, clamped inside Start..End once per block. See this
    // class's doc comment.
    std::atomic<float> loopStartFraction { 0.0f };
    std::atomic<float> loopEndFraction { 1.0f };

    std::atomic<int> rootNoteValue { rootNote };
    std::atomic<float> velocityAmount { 1.0f };
    std::atomic<float> bendRange { 2.0f };
    std::atomic<bool> reverseEnabled { false };

    // UI playhead readout — see getCurrentPlaybackFraction()'s doc comment.
    std::atomic<float> currentPlaybackFraction { -1.0f };

    double currentSampleRate = 44100.0;

    void handleNoteOn (int note, float velocityGain, double startSample, bool oneShot, bool gate);
    void handleNoteOff (int note);
    void handleSustainPedal (bool down);
    [[nodiscard]] double noteRatioFor (int note) const noexcept;
    void startRelease (Voice& v);
    void startTail (Voice& v);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SamplerProcessor)
};

} // namespace loom
