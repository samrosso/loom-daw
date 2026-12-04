#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace loom
{

/**
    §4.2's FeedbackDelayProcessor, minus one thing the guide's pseudocode gets
    wrong and one thing it glosses over — both found by reading the vendored
    JUCE source directly rather than trusting the snippet:

    1. `juce::AudioBuffer::swapWith()` (the guide's `buffer.swapWith
       (previousBlock)`) does not exist anywhere in JUCE 9's real API.

    2. Even with a working swap, wiring ONE processor into a literal
       AudioProcessorGraph-level cycle doesn't produce "one block of delay" —
       it can't. AudioProcessorGraph::RenderSequenceBuilder computes a single
       fixed node order per topology and never revisits it per-block; for any
       edge whose source hasn't been rendered yet at that point in the fixed
       order, it substitutes a permanent, always-silent buffer (see
       findBufferForInputAudioChannel's "probably a feedback loop" branch in
       juce_AudioProcessorGraph.cpp) — not a rolling one-block-old value.
       Every possible ordering of a real cycle puts that permanent silence on
       *some* edge in the loop, which permanently breaks circulation
       regardless of where a delay-aware processor sits in it.

    The fix: split the one logical FeedbackDelay node into two real
    AudioProcessorGraph nodes that share a buffer but have NO graph-level
    connection to each other's audio in the cyclic direction —
    FeedbackDelayTapProcessor (a pure source: no audio inputs, emits
    whatever was captured last block) and FeedbackDelayCaptureProcessor (a
    pure sink: no audio outputs, stores this block's input for the tap to
    emit next time). Neither one's audio output depends on the other's audio
    input even transitively, so the graph GraphModel hands to JUCE stays
    genuinely acyclic — findBufferForInputAudioChannel's fallback is never
    triggered, and JUCE's ordinary topological sort produces a correct,
    deterministic order every time.

    GraphModel additionally wires a real (but eventless) MIDI connection from
    tap to capture — see GraphModel::addLiveFeedbackDelayNode — purely so
    JUCE's scheduler always runs the tap before the capture within one
    processBlock() call, even in a topology where FeedbackDelay's output
    doesn't happen to loop back around to its own input (e.g. used as a
    plain one-block-of-latency utility in a straight-through chain). Without
    that, the relative order of two nodes with no real dependency between
    them is unspecified, and "at least one block of buffering" would only
    hold by accident.

    DESIGN NOTE, a fixed delay, not "whatever the last pass held": the
    shared buffer is a ring exactly loopDelaySamples long. LoomAudioEngine
    renders passes of varying length (modulation sub-blocks, a pass cut
    short at loop end, song end or a tempo point). A plain "store the pass,
    replay it next pass" buffer replayed stale samples whenever a pass was
    longer than the one before it, and dropped samples whenever it was
    shorter. The ring keeps the loop delay exact whatever each pass's
    length. Each pass, the tap reads the slots at writePos and the capture
    then overwrites those same slots and advances writePos; the tap never
    moves it.

    DESIGN NOTE, 128 samples whatever the device: the ring used to be one
    prepared (device) block long, so the comb pitch of a loop moved with
    the buffer size setting and a project sounded different on another
    machine. A pass longer than the loop cannot be rendered causally, so
    while any FeedbackDelay exists GraphModel caps every pass at this
    length (TransportState::setMaxPassLength). Fixed in samples, not time:
    the loop pitch follows the sample rate, as every one-sample feedback
    path does.
*/
struct FeedbackDelayState
{
    static constexpr int loopDelaySamples = 128;

    juce::AudioBuffer<float> storedBlock;   // the ring, loopDelaySamples long
    int writePos = 0;                       // audio thread; advanced by the capture only

    void prepare (int numChannels, int /*samplesPerBlock*/)
    {
        storedBlock.setSize (numChannels, loopDelaySamples);
        storedBlock.clear();
        writePos = 0;
    }
};

class FeedbackDelayTapProcessor final : public juce::AudioProcessor
{
public:
    explicit FeedbackDelayTapProcessor (std::shared_ptr<FeedbackDelayState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    // Declares MIDI output (never actually sent) solely so GraphModel can
    // connect tap -> capture on the MIDI channel for ordering purposes — see
    // the class comment above.
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }

    const juce::String getName() const override { return "FeedbackDelay (tap)"; }
    double getTailLengthSeconds() const override { return 0.0; }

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
    std::shared_ptr<FeedbackDelayState> state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackDelayTapProcessor)
};

class FeedbackDelayCaptureProcessor final : public juce::AudioProcessor
{
public:
    explicit FeedbackDelayCaptureProcessor (std::shared_ptr<FeedbackDelayState> sharedState);

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    // Declares MIDI input (never actually read) solely so GraphModel can
    // connect tap -> capture on the MIDI channel for ordering purposes — see
    // the class comment above.
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

    const juce::String getName() const override { return "FeedbackDelay (capture)"; }
    double getTailLengthSeconds() const override { return 0.0; }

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
    std::shared_ptr<FeedbackDelayState> state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FeedbackDelayCaptureProcessor)
};

} // namespace loom
