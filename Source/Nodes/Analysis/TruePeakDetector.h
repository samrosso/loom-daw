#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <memory>

namespace loom
{

/**
    4x-oversampled true-peak metering, shared by LevelTapProcessor (opt-in,
    see its own truePeakEnabled) and the Phase-2 MeterProcessor — extracted
    to one implementation specifically so the Meter node and the Output node
    can never disagree by a fraction of a dB about the same signal (see
    the removed spec 2026-08-30-meter-node-views-design (git history)'s own
    "TruePeakDetector" section).

    Wraps juce::dsp::Oversampling<float> at a fixed 4x (factor exponent 2),
    FIR half-band equiripple — the same class SaturationProcessor.h/
    OscillatorProcessor.h already use elsewhere in this codebase, not a
    hand-rolled polyphase FIR — so an inter-sample peak a plain sample peak
    would miss (e.g. a signal whose true continuous peak falls between two
    sample points) is measured on the actual 4x-upsampled waveform. Every
    buffer Oversampling needs is allocated once in initProcessing() (called
    from prepare()), so process() below never allocates — RT-safe once
    prepared, same contract every other audio-thread class in this codebase
    follows.

    Publishes a fixed Left/Right pair (mono mirrors into Right, the same
    "collapse to L/R, never a dynamic per-channel array" convention
    LevelTapProcessor::rmsLeft/rmsRight already establish), with the exact
    same instant-attack/~300ms-release ballistics LevelTapProcessor::level
    uses, so a true-peak readout sits next to an ordinary peak readout
    without visibly behaving differently.

    Message-thread-write-none/audio-thread-write / message-thread-read
    atomic contract: process() runs on the audio thread inside a processBlock
    (LevelTapProcessor's own), getTruePeakLeft/Right() are read from the
    message thread (ProjectController::pollEdgeMeters) — same
    single-writer/single-reader shape every other level readout in this
    codebase already uses (see LevelTapProcessor.h's own doc comment).
*/
class TruePeakDetector
{
public:
    explicit TruePeakDetector (int numChannels);

    // Message-thread only, like every other node's prepareToPlay. Allocates
    // the Oversampling instance's internal buffers (initProcessing) - never
    // called again off the message thread, so this is the one place this
    // class is allowed to allocate.
    void prepare (double sampleRate, int maxBlockSize);

    // Audio-thread only, no allocation. A no-op if buffer's channel count
    // doesn't match what prepare() sized this instance for, or if
    // buffer.getNumSamples() exceeds the maxBlockSize prepare() saw (both
    // defensive only - LevelTapProcessor's own numChannels is fixed for its
    // whole lifetime and every sub-block it ever sees is <= the full device
    // buffer prepareToPlay was called with, so neither guard should trip in
    // practice).
    void process (const juce::AudioBuffer<float>& buffer);

    [[nodiscard]] float getTruePeakLeft() const noexcept
    { return truePeakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getTruePeakRight() const noexcept
    { return truePeakRight.load (std::memory_order_relaxed); }

    // Audio-thread only: the louder channel's true peak in the last block
    // process() measured, with no release (0 for a silent block). For a
    // caller that latches a maximum: the readouts above still hold a
    // decaying older peak, which a latch cleared mid-release must not re-take.
    [[nodiscard]] float getLastBlockPeak() const noexcept { return lastBlockPeak; }

private:
    const int numChannelsAtConstruction;
    int preparedChannels = 0;
    int preparedBlockSize = 0;

    // Same "wall-clock, not block-count" per-sample decay exponent shape
    // LevelTapProcessor.cpp's own decayExponentFor establishes - duplicated
    // here rather than exported from that file's anonymous namespace, since
    // the two ballistics constants (both 0.3s) must stay independently
    // correct even if one file's release time ever changes for an unrelated
    // reason.
    float peakDecayExponent = 0.0f;

    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler;
    bool filterIsClear = true;   // oversampler reset since the last non-silent block

    std::atomic<float> truePeakLeft { 0.0f };
    std::atomic<float> truePeakRight { 0.0f };
    float lastBlockPeak = 0.0f;   // audio thread only

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TruePeakDetector)
};

} // namespace loom
