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
    Clock pulses as notes, NodeKind::MidiClock.

    DESIGN NOTE: Sync uses a ppq grid.
    DESIGN NOTE: runs only while playing.
    DESIGN NOTE: a Reset note restarts the clock.
    DESIGN NOTE: Offs are sample-scheduled.
    DESIGN NOTE: isLedLit() consumes a flag.
    Only pollAllNodeState may call it.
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
    // Same range as other synced Rates.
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

    // Message thread. Consumes the pulse flag.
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
    // Per-block param snapshot.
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

    // --- audio thread only ---
    double currentSampleRate = 44100.0;
    int64_t blockStartAbsolute = 0;   // samples before this block.
    double blockBeat0 = 0.0;          // beat at its start.
    double beatsPerSample = 0.0;
    double freeBeat = 0.0;            // no-play-head clock, beat at the next block's start
    bool running = false;
    bool lastSync = true;

    // Sync: pulse k sits at anchorBeat + k * rateBeats.
    double anchorBeat = 0.0;
    double lastRateBeats = defaultRateBeats;
    int64_t lastPulseIndex = -1;

    // Next pulse sample, fractional against drift.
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
