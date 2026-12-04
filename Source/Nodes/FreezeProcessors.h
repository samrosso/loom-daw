#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

struct SourceValueBlock;

/** One MIDI event of a frozen loop, `beat` beats after the loop start. */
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

    // One channel per Control Out port, as long as `audio`, with the
    // router cell each one is written back into (null entries skipped).
    juce::AudioBuffer<float> control;
    std::vector<SourceValueBlock*> controlCells;

    std::vector<FrozenMidiEvent> midi; // sorted by beat, each in [0, lengthBeats)
};

/**
    Pitch-preserving time stretch of a looping buffer, for the freeze player
    at a tempo other than the render's. WSOLA, like AudioLoop's WsolaEngine,
    but built for a loop and any channel count: reads wrap around the loop
    end, so a wrap is not a discontinuity, and every grain's read position
    comes straight from the transport, so nothing drifts.

    Not shared with AudioLoop: WsolaEngine reads zeros past the buffer end
    and is stereo only, and a freeze may span many channels (a Drum Kit's
    pad outputs).

    Audio thread only after prepare().
*/
class FreezeLoopStretcher
{
public:
    static constexpr int grainLength = 1024;
    static constexpr int hop = grainLength / 2;       // periodic Hann at 50% sums to exactly 1
    static constexpr int searchRadius = 128;
    static constexpr int correlationLength = 128;

    void prepare (int numChannels);   // message thread, allocates
    void reset() noexcept;

    /** Renders `numSamples` into `out`. `idealStart` is the loop position,
        in source samples, that output sample 0 should play; `step` is how
        many source samples each output sample moves on (the tempo) and
        `natural` how many it reads per sample at the original pitch (the
        sample-rate ratio). */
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

    int64_t outPos = 0;          // output index of the next sample render() emits
    int64_t nextGrainOut = 0;    // output index where the next grain starts
    double previousRead = 0.0;   // where the last grain really read from
    bool hasPrevious = false;
};

/**
    Subgraph freeze, playback half. A hidden graph node that stands in for a
    frozen target's outputs (GraphModel::setFreezePlayer). It loops one
    rendered buffer of `lengthBeats` beats, phase locked to the transport:
    song position `startBeats` plays the buffer's first sample.

    The loop is handed over at construction and never changes, so the
    audio thread reads it with no hand-off. A new render builds a new node.

    DESIGN NOTE, stretch rather than varispeed: at the render's own tempo
    the loop is copied, resampled only if the device rate differs. At any
    other tempo FreezeLoopStretcher keeps it beat locked at its own pitch.
    Varispeed (the first version) kept it in sync too but moved its pitch
    with every tempo change, like tape. The read position re-syncs to the
    transport only when it has drifted by more than a few samples: a seek,
    a loop wrap or a start.

    DESIGN NOTE, MIDI and Control replay: the render also records the
    target's MIDI Out and Control Out ports, so freezing no longer silences
    them. MIDI events are stored in beats and replayed beat locked, so a
    tempo change moves them with the audio. Control values are written each
    block into the same router cells the frozen source wrote, so every
    route reading them keeps working unchanged. The player releases every
    note it started on a stop or a jump.

    Silent while the transport is stopped. A stop ramps out over
    declickSeconds; a start does not ramp in (see processBlock).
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

    // A step this close to 1 is the render's own tempo and rate: the loop
    // length's rounding, not a real change. 1e-4 is 0.01% of the tempo.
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

    // MIDI replay: where the last block ended, to spot a jump, and which
    // notes this player holds (one bit per channel, per pitch).
    bool wasPlaying = false;
    double expectedLoopBeat = 0.0;
    std::array<uint16_t, 128> soundingChannels {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FreezePlayerProcessor)
};

/**
    Subgraph freeze, capture half. A temporary pure sink wired to the target's
    output channels for one offline render (FreezeRenderer). It ignores the
    first `skipSamples` it is fed, then copies the next `lengthSamples` into
    a buffer allocated up front. Anything after that is ignored.

    It also records the MIDI on its MIDI pin (the target's MIDI Out) for
    `midiLength` samples from `midiSkip`, stamped with the sample offset
    into that window. MIDI carries no plugin delay in the render plan, so
    its window starts at the loop pass itself, not after the latency.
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
