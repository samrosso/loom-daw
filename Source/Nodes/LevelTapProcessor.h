#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "Analysis/TruePeakDetector.h"
#include "MidiReleaseProcessor.h"

#include <atomic>
#include <memory>
#include <optional>

namespace loom
{

/**
    A pure pass-through node inserted transparently between two graph nodes
    on every live edge (see GraphModel::wireLiveConnection) purely to observe
    what's flowing through that connection — never to transform it. Same
    "extra graph node as a spy, not a transform" precedent
    FeedbackDelayProcessor.h's tap/capture pair already established for a
    different reason (breaking a literal cycle); here it's one tap per edge,
    always inline, audio in equals audio out (or MIDI in equals MIDI out)
    bit-for-bit.

    Two modes, chosen at construction, backing the canvas's per-wire level
    visualizer:

    - Audio: `processBlock` measures this block's peak magnitude across every
      channel and publishes it to `level`, holding on rises and decaying
      exponentially on the way down (~300ms release) so a UI polling at 30Hz
      sees a smooth VU-style pulse rather than a stepped, flickering one.
      Alongside it, `rmsLevel` tracks the same block's RMS (the loudest of
      any one channel's own juce::AudioBuffer::getRMSLevel(), same
      "worst/hottest channel wins" precedent `level`'s cross-channel
      getMagnitude() already uses), smoothed with a symmetric one-pole EMA
      (~300ms time constant, both rising and falling) rather than `level`'s
      asymmetric instant-attack/slow-release shape — an RMS reading is
      meant to track average loudness, not flash on every transient the way
      a peak meter deliberately does. `rmsLeft`/`rmsRight` are the same EMA
      applied per-channel instead of collapsed to a single worst-channel
      figure (channel 0 and channel 1, mirroring channel 0 into `rmsRight`
      for a mono/single-channel bus) — feeds the Signal Field background's
      stereo-aware rendering, which wants each channel's own loudness rather
      than one merged figure.
    - MIDI: watches for note-on messages; each one jumps `level` to that
      note's velocity (already 0..1 via getFloatVelocity()), then decays the
      same way (~250ms release) — a short, bright flash-and-fade per note
      hit rather than a sustained level. `rmsLevel` just mirrors `level`
      here (there's no continuous waveform to average) so getRmsLevel() is
      always meaningful to read regardless of mode, even though nothing
      today actually consumes it for a Midi-mode tap. `lastNoteNumber`
      records the MIDI note number (0-127) of whichever note-on last won the
      `triggered` race in processBlock() (the same highest-velocity note
      that drove `level`), left untouched between note-ons rather than
      decaying — a consumer reads it alongside `level` and treats it as
      stale once `level` has decayed near zero. Defaults to -1 (no note
      seen yet) so a consumer can tell "genuinely silent" apart from note 0.

    `level`/`rmsLevel`/`rmsLeft`/`rmsRight` are plain std::atomic<float>
    (`lastNoteNumber` is std::atomic<int>), written only by the audio thread
    inside processBlock() and read only by the message thread via
    getLevel()/getRmsLevel()/etc — the same single-writer/single-reader
    atomic contract TransportState already establishes project-wide (§2.3:
    no locks, no allocation, no syscalls reachable from processBlock).
*/
class LevelTapProcessor final : public juce::AudioProcessor
{
public:
    enum class Mode { Audio, Midi };

    // `numChannels` is ignored (and may be 0) in Midi mode. `truePeakEnabled`
    // (Audio mode only) opts this tap into running its own TruePeakDetector
    // every block - see that class's own doc comment for why this is a
    // constructor argument, not a setter: the tap's target node kind (which
    // decides the flag) is already known at GraphModel::wireLiveConnection's
    // construction time. Defaulted so every existing 2-arg call site (every
    // edge NOT feeding an Output node, and every existing test)
    // compiles unchanged. GraphModel sets it for edges into Output only.
    LevelTapProcessor (Mode mode, int numChannels, bool truePeakEnabled = false);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message-thread read of the audio thread's latest published level —
    // see this class's own doc comment for the atomic contract. Always in
    // [0, 1] (audio: a clean signal rarely exceeds unity; MIDI velocity is
    // already normalized).
    [[nodiscard]] float getLevel() const noexcept { return level.load (std::memory_order_relaxed); }

    // See this class's own doc comment for how this differs from getLevel()
    // above (RMS/average-loudness ballistics vs. peak/hold-and-decay).
    [[nodiscard]] float getRmsLevel() const noexcept { return rmsLevel.load (std::memory_order_relaxed); }

    // Per-channel RMS (Audio mode only — mirrors getRmsLevel() in Midi
    // mode, see this class's own doc comment). Feeds stereo-aware rendering
    // rather than the single worst-channel figure getRmsLevel() reports.
    [[nodiscard]] float getRmsLeft() const noexcept { return rmsLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getRmsRight() const noexcept { return rmsRight.load (std::memory_order_relaxed); }

    // Per-channel peak (Audio mode only), alongside the existing
    // rmsLeft/rmsRight - same instant-attack/~300ms-release ballistics as
    // getLevel(), just not collapsed to one worst-channel figure. Feeds the
    // Level view's L/R split gauges (see meterShared.tsx's AdvancedDbMeter).
    [[nodiscard]] float getPeakLeft() const noexcept { return peakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getPeakRight() const noexcept { return peakRight.load (std::memory_order_relaxed); }

    // 0 unless this tap was constructed with truePeakEnabled=true - see
    // that constructor argument's own comment. Same L/R-collapse,
    // mono-mirrors-into-Right convention as getRmsLeft/getRmsRight.
    [[nodiscard]] float getTruePeakLeft() const noexcept
    { return truePeakDetector.has_value() ? truePeakDetector->getTruePeakLeft() : 0.0f; }
    [[nodiscard]] float getTruePeakRight() const noexcept
    { return truePeakDetector.has_value() ? truePeakDetector->getTruePeakRight() : 0.0f; }

    // Monotonically increasing count of blocks (Audio mode only) in which
    // any channel reached or exceeded 0dBFS. Never reset by this class -
    // the frontend latches its own baseline and displays the difference
    // (ui/src/nodes/meterShared.tsx), so two different meters watching the
    // same edge can hold independent counts with no bridge call needed for
    // a reset.
    [[nodiscard]] uint32_t getClipCount() const noexcept { return clipCount.load (std::memory_order_relaxed); }

    // Normalized dominant-frequency estimate (spectral tilt), [0, 1]:
    // 0 == ~60 Hz or below / no estimate yet, 1 == ~12 kHz or above, log
    // scale between. Audio mode only; always 0 in Midi mode. Frozen (not
    // decayed) while the edge is near-silent - a consumer gates its own
    // visibility on level/RMS, so a stale value never shows.
    [[nodiscard]] float getDominantTone() const noexcept
    { return dominantTone.load (std::memory_order_relaxed); }

    // Midi mode only: the note number (0-127) behind the most recent
    // getLevel() flash, or -1 if no note has fired yet. See this class's
    // own doc comment for staleness handling.
    [[nodiscard]] int getLastNoteNumber() const noexcept { return lastNoteNumber.load (std::memory_order_relaxed); }

    // Midi mode only (nullptr in Audio mode): the notes and pedals this
    // edge currently holds down at its receiver, kept up to date every
    // block. GraphModel hands it to a MidiReleaseProcessor when the edge is
    // torn down, so the receiver is released rather than left hanging.
    [[nodiscard]] std::shared_ptr<const MidiHeldNotes> getHeldNotes() const noexcept { return heldNotes; }
    [[nodiscard]] bool isMidi() const noexcept { return mode == Mode::Midi; }

    const juce::String getName() const override { return "LevelTap"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return mode == Mode::Midi; }
    bool producesMidi() const override { return mode == Mode::Midi; }
    bool isMidiEffect() const override { return mode == Mode::Midi; }

    // AudioProcessor's remaining pure virtuals — same "no plugin-style
    // editor/program/state surface" no-ops every other native node here uses
    // (see GainProcessor.h).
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
    // AudioProcessor::BusesProperties is protected — only nameable from
    // within a derived class's own scope (as GainProcessor.cpp's constructor
    // does inline), not a free function. A private static member sidesteps
    // that: fully defined here, in-class, so the constructor's mem-
    // initializer list (LevelTapProcessor.cpp) can call it without ever
    // having to name the protected type itself outside this class.
    static BusesProperties busesFor (Mode mode, int numChannels)
    {
        if (mode == Mode::Midi)
            return BusesProperties();   // no audio buses - pure MIDI pass-through

        return BusesProperties()
            .withInput ("In", juce::AudioChannelSet::discreteChannels (numChannels))
            .withOutput ("Out", juce::AudioChannelSet::discreteChannels (numChannels));
    }

    Mode mode;
    std::atomic<float> level { 0.0f };
    std::atomic<float> rmsLevel { 0.0f };
    std::atomic<float> rmsLeft { 0.0f };
    std::atomic<float> rmsRight { 0.0f };
    std::atomic<int> lastNoteNumber { -1 };

    std::atomic<float> peakLeft { 0.0f };
    std::atomic<float> peakRight { 0.0f };
    std::atomic<uint32_t> clipCount { 0 };

    const bool truePeakEnabled;
    // Constructed only in Audio mode (see the constructor) - a Midi tap has
    // no audio buffer to measure. Always constructed and prepared regardless
    // of truePeakEnabled (see that argument's own comment) - the flag only
    // gates whether processBlock spends CPU calling process() on it.
    std::optional<TruePeakDetector> truePeakDetector;

    // Normalized dominant-frequency estimate (spectral tilt / brightness),
    // published in [0, 1]. 0 == "no estimate yet". See getDominantTone().
    std::atomic<float> dominantTone { 0.0f };

    // Per-sample decay/smoothing exponents, computed once in prepareToPlay
    // from the sample rate alone. processBlock resolves a real per-block
    // multiplier from these against each block's actual length, so any
    // block size - a full device buffer, a sub-block, or the short
    // remainder pass - decays over the same wall-clock time. See
    // prepareToPlay / processBlock.
    float peakDecayExponent = 0.0f;
    float rmsSmoothingExponent = 0.0f;

    // The two std::exp results processBlock derives from the exponents above,
    // cached against the block length they were computed for - that length
    // is the same every block, so this turns two exp calls per block into
    // none. -1 means "nothing cached" (reset by prepareToPlay, which also
    // rewrites the exponents). Audio-thread-only.
    int cachedBallisticsSamples = -1;
    float cachedDecayCoeff = 0.0f;
    float cachedRmsSmoothingCoeff = 0.0f;

    // Audio-thread-only. Carries channel 0's final sample across block
    // boundaries so the first-difference at the block seam stays continuous.
    // Reset in prepareToPlay alongside the atomics.
    float lastSampleForTilt = 0.0f;

    // Sample rate captured from prepareToPlay's own argument (authoritative
    // here, unlike getSampleRate() which stays 0 until a host calls
    // setRateAndBufferSizeDetails). Feeds the tilt frequency mapping.
    float tiltSampleRate = 0.0f;

    // Midi mode only, see getHeldNotes(). Shared so it outlives this tap.
    std::shared_ptr<MidiHeldNotes> heldNotes;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LevelTapProcessor)
};

} // namespace loom
