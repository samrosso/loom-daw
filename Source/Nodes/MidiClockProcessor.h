#pragma once

#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>

namespace loom
{

/**
    Internal clock pulse generator, backing NodeKind::MidiClock. No audio
    buses. Emits one Note On/Off pair per clock pulse on its MIDI Out, to
    retrigger an LFO, an Envelope, a Sampler or anything else that takes
    notes. It never sends MIDI realtime clock bytes (0xF8): nothing in the
    graph reads them, and VST3 drops them anyway.

    DESIGN NOTE, two rate modes. Sync on: one pulse every `Rate` beats on a
    grid anchored at beat 0, read from the play head's ppq like the
    Arpeggiator, so pulses land on bars and follow seeks and loop wraps. Sync
    off: one pulse every `Rate` milliseconds, kept as a running sample
    countdown rather than a grid, so dragging or modulating the ms Rate bends
    the next interval smoothly instead of firing a burst. On Play (and after
    a jump) the ms countdown locks to the transport's own sample position, so
    two clocks at the same ms Rate stay in step, same as Lfo's free-running
    lock.

    DESIGN NOTE, transport. The clock only runs while the transport plays,
    like PianoRoll and Sequencer. Stop silences the sounding pulse at once.
    With no play head at all (offline tests) it free-runs at 120 BPM.

    DESIGN NOTE, Reset. Any Note On on the Reset input restarts the clock at
    that event's sample: a pulse fires right there and the next ones follow
    at the current Rate from it. In Sync mode this moves the grid anchor to
    the reset beat; the anchor goes back to beat 0 on the next Play or jump.
    Resets are ignored while the transport is stopped. Nothing on the Reset
    input is passed through.

    DESIGN NOTE, note lifetimes. A pulse's Off is scheduled in absolute
    samples, Gate times the pulse interval at fire time, so a tempo change,
    seek or Stop never strands a note. At most one pulse sounds at a time:
    a pulse firing while the previous one still sounds (Gate 100%, or a
    Reset) emits the old Off first, same sample, so receivers see Off then
    On. The Off reuses the pitch the On used, so moving Pitch mid-note is
    safe.

    DESIGN NOTE, LED. The node's LED reads isLedLit(), which is true for a
    short flash after each pulse (80 ms, capped at half the interval), or if
    a pulse fired since the last read. The latter makes a pulse faster than
    the 30 Hz poll still light the LED for one frame. isLedLit() consumes
    that flag, so ProjectController::pollAllNodeState must stay its only
    caller.
*/
class MidiClockProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t resetPortId = 1;
    static constexpr uint32_t midiOutPortId = 2;

    static constexpr uint32_t syncParamId = 1;
    static constexpr uint32_t rateMsParamId = 2;
    static constexpr uint32_t rateBeatsParamId = 3;
    static constexpr uint32_t gateParamId = 4;
    static constexpr uint32_t pitchParamId = 5;
    static constexpr uint32_t velocityParamId = 6;

    static constexpr float minRateMs = 10.0f;
    static constexpr float maxRateMs = 5000.0f;
    static constexpr float defaultRateMs = 500.0f;
    // Same Bars.Beat.16th range as every other synced Rate (SyncLengthRow).
    static constexpr float minRateBeats = 0.25f;
    static constexpr float maxRateBeats = 64.0f;
    static constexpr float defaultRateBeats = 1.0f;
    static constexpr float minGate = 0.01f;
    static constexpr float maxGate = 1.0f;
    static constexpr float defaultGate = 0.5f;
    static constexpr int defaultPitch = 60;
    static constexpr int minVelocity = 1;
    static constexpr int maxVelocity = 127;
    static constexpr int defaultVelocity = 100;
    static constexpr int channel = 1;
    static constexpr double ledFlashSeconds = 0.08;

    MidiClockProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // Message thread. See the LED DESIGN NOTE: consumes the pulse flag.
    [[nodiscard]] bool isLedLit() noexcept;

    const juce::String getName() const override { return "MIDI Clock"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return true; }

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
    // Per-block snapshot of the params.
    struct Settings
    {
        bool sync = true;
        double rateBeats = defaultRateBeats;
        double periodSamples = 0.0;   // pulse interval at this block's tempo
        float gate = defaultGate;
        int pitch = defaultPitch;
        float velocity = (float) defaultVelocity / 127.0f;
    };

    void relock (const Settings& s, bool playing, int64_t transportSample) noexcept;
    void renderRange (int from, int to, const Settings& s, juce::MidiBuffer& out) noexcept;
    void restartAt (int sample, const Settings& s) noexcept;
    void firePulse (int sample, const Settings& s, juce::MidiBuffer& out) noexcept;
    void flushOff (int64_t upToAbsolute, juce::MidiBuffer& out) noexcept;
    void silence (int sample, juce::MidiBuffer& out) noexcept;
    [[nodiscard]] double beatAt (int sample) const noexcept { return blockBeat0 + (double) sample * beatsPerSample; }

    std::atomic<int> sync { 1 };
    std::atomic<float> rateMs { defaultRateMs };
    std::atomic<float> rateBeats { defaultRateBeats };
    std::atomic<float> gate { defaultGate };
    std::atomic<int> pitch { defaultPitch };
    std::atomic<int> velocity { defaultVelocity };

    // --- audio thread only ------------------------------------------------
    double currentSampleRate = 44100.0;
    int64_t blockStartAbsolute = 0;   // samples rendered before this block
    double blockBeat0 = 0.0;          // beat at sample 0 of this block (Sync)
    double beatsPerSample = 0.0;
    double freeBeat = 0.0;            // no-play-head clock, beat at the next block's start
    bool running = false;
    bool lastSync = true;

    // Sync: pulse k sits at anchorBeat + k * rateBeats.
    double anchorBeat = 0.0;
    double lastRateBeats = defaultRateBeats;
    int64_t lastPulseIndex = -1;

    // ms: absolute sample of the next pulse, fractional so long runs don't drift.
    double nextPulseAbsolute = 0.0;
    double lastPeriodSamples = 0.0;

    bool noteSounding = false;
    int soundingPitch = 0;
    int64_t offAt = 0;
    int64_t ledUntilAbsolute = 0;

    PlayheadJumpDetector jumpDetector;
    juce::MidiBuffer scratchOutput;

    std::atomic<bool> ledLit { false };
    std::atomic<bool> pulsedSincePoll { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiClockProcessor)
};

} // namespace loom
