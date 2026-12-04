#pragma once

#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>

namespace loom
{

/** Stereo in -> stereo out delay backing NodeKind::Delay, modeled on
    Ableton Live's own "Delay" device (Sync/Time, Stereo Link, per-channel
    Offset, Feedback, an in-feedback-loop band-pass Filter, Ping Pong,
    Freeze, Mix). Not to be confused with NodeKind::FeedbackDelay
    (FeedbackDelayProcessor.h) - a completely different, bare one-block-
    latency utility meant to sit inside a graph-level feedback *cycle*
    (hence its Tap/Capture split, since AudioProcessorGraph can't render a
    real cycle). This node's feedback is entirely internal to processBlock -
    no graph-level cycle, no Tap/Capture split needed - so it's a single
    ordinary juce::AudioProcessor, the same shape as FilterProcessor/
    CompressorProcessor/ReverbProcessor.

    Built on juce::dsp::DelayLine<float, Linear> - already used in this same
    role by ReverbProcessor's own pre-delay line - but as two independent
    single-channel instances (delayLine[0]/delayLine[1]) rather than one
    shared stereo instance the way ReverbProcessor's pre-delay is: a real
    DelayLine's setDelay() is a single scalar shared by every channel inside
    that instance (only its read/write positions are per-channel), so
    Link-off's independent L/R times need genuinely separate instances, not
    one instance driven with two different "channel" indices.

    Each channel's read position is a SmoothedValue-ramped target rather
    than a hard setDelay() jump - see DelayLine::setDelay's own doc comment,
    which explicitly warns it jumps instantly unless the caller smooths it
    themselves. Ramping the read position this way produces a "repitch"/
    tape-glide style pitch-bend during a time change - deliberate: this is
    the only real-time-safe option available, and the most common default a
    musical delay actually wants. Ableton's own Repitch/Fade/Jump smoothing-
    mode selector is not exposed; every time change behaves like Repitch.

    DESIGN NOTE, scope: the Modulation section Ableton's own Delay device
    has (a full LFO - multiple waveforms, a Rate-mode select, a Morph knob,
    independent modulation amounts for time and filter frequency) is
    deliberately not implemented here at all - a scope decision confirmed
    with the user before implementing, to avoid roughly doubling this node's
    param count/complexity for a section most people rarely touch. Every
    other section of the real device (Sync/Time/Link/Offset, Feedback,
    Filter, Ping Pong, Freeze, Mix) is implemented.

    DESIGN NOTE, Ping Pong: input is summed to mono and enters the Left
    delay line only; the Right line receives nothing but Left's own
    (optionally filtered) feedback, and Left's line in turn receives Right's
    feedback - the standard ping-pong topology, producing a true alternating
    L/R/L/R bounce rather than two independently cross-faded channels.
    Freeze overrides both Ping Pong and ordinary stereo feedback: each
    channel simply feeds its own (optionally filtered) read back into itself
    undamped, with no new input mixed in at all, for as long as Freeze stays
    on - "endlessly cycle the audio in the device's buffer," per Ableton's
    own manual wording.

    DESIGN NOTE, Sync divisions: the Division param reuses LfoProcessor.cpp's
    own beatsPerDivision table verbatim (same 10 values/order), plus a
    separate 3-way Straight/Dotted/Triplet Mod param that multiplies the
    resolved beat length, rather than one combined dropdown - reusing an
    already-battle-tested table rather than inventing new combined
    ordering. Whatever Sync/Division/Mod/Offset resolve to is always
    clamped to the same [1, maxDelayMs] range Free-mode Time itself uses, so
    a slow tempo + a large division + Dotted can never demand a delay time
    longer than this node actually allocates a buffer for. */
class DelayProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t syncParamId = 1;
    static constexpr uint32_t linkParamId = 2;
    static constexpr uint32_t leftTimeMsParamId = 3;
    static constexpr uint32_t leftDivisionParamId = 4;
    static constexpr uint32_t leftNoteModParamId = 5;
    static constexpr uint32_t leftOffsetParamId = 6;
    static constexpr uint32_t rightTimeMsParamId = 7;
    static constexpr uint32_t rightDivisionParamId = 8;
    static constexpr uint32_t rightNoteModParamId = 9;
    static constexpr uint32_t rightOffsetParamId = 10;
    static constexpr uint32_t feedbackParamId = 11;
    static constexpr uint32_t pingPongParamId = 12;
    static constexpr uint32_t filterOnParamId = 13;
    static constexpr uint32_t filterFreqParamId = 14;
    static constexpr uint32_t filterWidthParamId = 15;
    static constexpr uint32_t freezeParamId = 16;
    static constexpr uint32_t dryWetParamId = 17;

    // Declaration order matches ProjectController::buildDescriptor's Mod
    // param range (0..2) and ui/src/nodes/DeviceNode.tsx's
    // STEPPED_OPTION_LABELS["delay"]["L Mod"/"R Mod"] lists exactly.
    enum class NoteMod { Straight = 0, Dotted = 1, Triplet = 2 };

    static constexpr float maxDelayMs = 5000.0f;

    DelayProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    const juce::String getName() const override { return "Delay"; }
    double getTailLengthSeconds() const override { return maxDelayMs * 0.001; }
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
    // Resolves one channel's Sync/Time/Division/Mod/Offset params into a
    // final delay time in ms, clamped to [1, maxDelayMs]. A free function of
    // its inputs (no member access) purely for testability/clarity - both
    // channels call it with their own param set.
    static float resolveDelayMs (bool synced, float freeMs, int division, int noteMod, float offsetMs, double bpm) noexcept;

    void pushParameters();

    // Default-constructed (no initial capacity) - prepareToPlay's
    // setMaximumDelayInSamples() call sizes both properly before any real
    // use; MSVC rejects a `{ { 1 }, { 1 } }` array-member initializer here
    // as copy-list-initialization through DelayLine's explicit constructor.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> delayLine[2];
    juce::dsp::IIR::Filter<float> feedbackFilter[2];

    juce::SmoothedValue<float> delayTimeSamples[2];

    std::atomic<int> syncEnabled { 1 };
    std::atomic<int> linkEnabled { 1 };
    std::atomic<float> leftTimeMs { 375.0f };
    std::atomic<int> leftDivision { 3 };
    std::atomic<int> leftNoteMod { 0 };
    std::atomic<float> leftOffsetMs { 0.0f };
    std::atomic<float> rightTimeMs { 375.0f };
    std::atomic<int> rightDivision { 3 };
    std::atomic<int> rightNoteMod { 0 };
    std::atomic<float> rightOffsetMs { 0.0f };
    std::atomic<float> feedback { 30.0f };   // percent, 0..95
    std::atomic<int> pingPongEnabled { 0 };
    std::atomic<int> filterOnEnabled { 0 };
    std::atomic<float> filterFreqHz { 2000.0f };
    std::atomic<float> filterWidth { 1.0f };
    std::atomic<int> freezeEnabled { 0 };
    std::atomic<float> dryWet { 0.35f };

    double currentSampleRate = 44100.0;
    float appliedFilterFreqHz = -1.0f;   // audio-thread only - forces a (re-)apply on the first block
    float appliedFilterWidth = -1.0f;
    bool filterWasOn = false;            // audio-thread only - resets the filter state on enable

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DelayProcessor)
};

} // namespace loom
