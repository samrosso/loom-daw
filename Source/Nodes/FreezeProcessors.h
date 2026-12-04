#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

struct SourceValueBlock;

/** One frozen-loop MIDI event, relative to loop start. */
struct FrozenMidiEvent
{
    double beat = 0.0;
    juce::MidiMessage message;
};

/** Everything a freeze render recorded for one target. */
struct FreezeLoop
{
    juce::AudioBuffer<float> audio;    // the target's audio outputs
    double sampleRate = 44100.0;       // of audio and control
    double startBeats = 0.0;
    double lengthBeats = 0.0;

    // One channel per Control Out, with its router cell.
    juce::AudioBuffer<float> control;
    std::vector<SourceValueBlock*> controlCells;

    std::vector<FrozenMidiEvent> midi; // sorted by beat, each in [0, lengthBeats)
};

/**
    Pitch-preserving WSOLA for the freeze player.
    Loop-aware and any channel count, unlike AudioLoop's.
    Audio thread only after prepare().
*/
class FreezeLoopStretcher
{
public:
    static constexpr int grainLength = 1024;
    static constexpr int hop = grainLength / 2;       // periodic Hann at 50% sums to 1
    static constexpr int searchRadius = 128;
    static constexpr int correlationLength = 128;

    void prepare (int numChannels);   // message thread, allocates
    void reset() noexcept;

    /** `idealStart` is the source position of output sample 0.
        `step` is tempo, `natural` the rate ratio. */
    void render (const juce::AudioBuffer<float>& source, double idealStart, double step, double natural,
                 juce::AudioBuffer<float>& out, int numSamples) noexcept;

private:
    void addGrain (const juce::AudioBuffer<float>& source, int64_t grainStart, double idealStart,
                   double step, double natural) noexcept;
    float mixAt (const juce::AudioBuffer<float>& source, double pos) const noexcept;

    static constexpr int ringSize = 4 * grainLength;   // power of two
    static constexpr int ringMask = ringSize - 1;

    juce::AudioBuffer<float> ring;
    std::array<float, (size_t) grainLength> window {};
    std::array<float, (size_t) (2 * searchRadius + correlationLength)> candidate {};
    std::array<float, (size_t) correlationLength> templ {};

    int64_t outPos = 0;          // next output index.
    int64_t nextGrainOut = 0;    // next grain start.
    double previousRead = 0.0;   // last grain's real read.
    bool hasPrevious = false;
};

/**
    Plays a frozen loop, phase locked to the transport.
    The loop never changes: a re-render builds a new node.

    DESIGN NOTE: other tempos stretch, preserving pitch.
    DESIGN NOTE: MIDI and Control Outs are replayed.
    Held notes release on stop or jump.

    Silent while stopped.
*/
class FreezePlayerProcessor final : public juce::AudioProcessor
{
public:
    explicit FreezePlayerProcessor (FreezeLoop loop);
    FreezePlayerProcessor (juce::AudioBuffer<float> audio, double audioSampleRate,
                           double startBeats, double lengthBeats);

    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }

    const juce::String getName() const override { return "Freeze Player"; }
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

    [[nodiscard]] int getLengthSamples() const noexcept { return loop.audio.getNumSamples(); }

    static constexpr double declickSeconds = 0.003;
    static constexpr double resyncToleranceSamples = 4.0;

    // 0.01% of tempo counts as rounding, not change.
    static constexpr double exactStepTolerance = 1.0e-4;

private:
    void renderAudio (juce::AudioBuffer<float>& buffer, bool playing, double loopBeat, double bpm);
    void renderMidi (juce::MidiBuffer& midi, bool playing, bool jumped, double loopBeat, double beatsPerSample,
                     int numSamples);
    void renderControl (bool playing, double loopBeat, double beatsPerSample, int numSamples) noexcept;
    void releaseSoundingNotes (juce::MidiBuffer& midi);

    const FreezeLoop loop;
    const double audioRate;

    double deviceRate = 44100.0;
    double readPos = 0.0;
    double lastIdeal = 0.0;
    bool haveReadPos = false;
    float gain = 0.0f;
    float gainStep = 1.0f;

    FreezeLoopStretcher stretcher;
    bool stretching = false;
    double expectedStretchIdeal = 0.0;

    // Last block end, and held notes.
    bool wasPlaying = false;
    double expectedLoopBeat = 0.0;
    std::array<uint16_t, 128> soundingChannels {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FreezePlayerProcessor)
};

/**
    Temporary sink capturing one offline freeze render.
    Skips `skipSamples`, then fills a preallocated buffer.
    MIDI carries no latency, so its window differs.
*/
class FreezeCaptureProcessor final : public juce::AudioProcessor
{
public:
    FreezeCaptureProcessor (int numChannels, int64_t skipSamples, int lengthSamples,
                            int64_t midiSkip = 0, int midiLength = 0);

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

    const juce::String getName() const override { return "Freeze Capture"; }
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

    // Read, and folded in place, once the render has finished.
    [[nodiscard]] juce::AudioBuffer<float>& getCaptured() noexcept { return captured; }
    [[nodiscard]] const juce::MidiBuffer& getCapturedMidi() const noexcept { return capturedMidi; }
    [[nodiscard]] bool isComplete() const noexcept { return written.load (std::memory_order_acquire) >= captured.getNumSamples(); }
    [[nodiscard]] int64_t getSamplesSeen() const noexcept { return seen; }

private:
    juce::AudioBuffer<float> captured;
    juce::MidiBuffer capturedMidi;
    const int64_t skip;
    const int64_t midiSkip;
    const int midiLength;
    int64_t seen = 0;
    std::atomic<int> written { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FreezeCaptureProcessor)
};

} // namespace loom
