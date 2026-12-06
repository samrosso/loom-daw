#pragma once

#include "ModulatableParam.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace loom
{

/**
    Stereo live looper with overdub.

    DESIGN NOTE: Mode latches per take.
    Sync loops are silent while stopped.
    DESIGN NOTE: Sync Length is a live window.
    DESIGN NOTE: undo uses per-sample layer tags.
    DESIGN NOTE: fixed buffers. The loop is
    never saved, per the user.
*/
class LooperProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    enum class State : int
    {
        empty = 0,
        waitingToRecord = 1,
        recording = 2,
        playing = 3,
        overdubbing = 4,
        stopped = 5
    };

    enum class Action : uint8_t
    {
        record = 0,
        playStop = 1,
        undo = 2,
        clear = 3
    };

    static constexpr uint32_t modeParamId = 1;       // 0 Free, 1 Sync.
    static constexpr uint32_t lengthParamId = 2;     // beats, 0 Auto.
    static constexpr uint32_t levelParamId = 3;      // dB.
    static constexpr uint32_t feedbackParamId = 4;   // overdub decay.
    static constexpr uint32_t thruParamId = 5;       // input monitoring.
    static constexpr uint32_t recordActionParamId = 10;
    static constexpr uint32_t playActionParamId = 11;
    static constexpr uint32_t undoActionParamId = 12;
    static constexpr uint32_t clearActionParamId = 13;

    // Sixteenth snapping. 0 is Auto.
    static constexpr double lengthStepBeats = 0.25;
    static constexpr double maxLengthBeats = 64.0;

    static constexpr double maxLoopSeconds = 60.0;
    static constexpr DecibelRange levelRange { -60.0f, 12.0f, true };

    [[nodiscard]] static constexpr bool isActionParam (uint32_t paramId) noexcept
    {
        return paramId >= recordActionParamId && paramId <= clearActionParamId;
    }

    LooperProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message thread.
    void setParamValue (uint32_t paramId, float value) override;
    // Audio thread, via ModulationRouter.
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    [[nodiscard]] bool wantsRamp (uint32_t paramId) const override
    {
        return paramId == levelParamId || paramId == feedbackParamId;
    }
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Queues an action for the next block.
    void queueAction (Action action) noexcept;

    // --- display state, any thread, ~30Hz ---
    [[nodiscard]] State getState() const noexcept { return static_cast<State> (publishedState.load (std::memory_order_relaxed)); }
    // Loop fraction, or fixed take progress, else 0.
    [[nodiscard]] float getPositionFraction() const noexcept { return publishedPosition.load (std::memory_order_relaxed); }
    // Take length, or the take so far while recording.
    [[nodiscard]] float getLengthSeconds() const noexcept { return publishedLengthSeconds.load (std::memory_order_relaxed); }
    // Window beats, or take so far. Free: 0.
    [[nodiscard]] float getLengthBeats() const noexcept { return publishedLengthBeats.load (std::memory_order_relaxed); }
    [[nodiscard]] bool canUndo() const noexcept { return publishedCanUndo.load (std::memory_order_relaxed); }
    [[nodiscard]] bool canRedo() const noexcept { return publishedCanRedo.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isSyncedLoop() const noexcept { return publishedSynced.load (std::memory_order_relaxed); }
    // A Sync take's stop waits for the next bar.
    [[nodiscard]] bool isStopPending() const noexcept { return publishedStopPending.load (std::memory_order_relaxed); }
    // Target beats of a Sync take, else 0.
    [[nodiscard]] float getTargetBeats() const noexcept { return publishedTargetBeats.load (std::memory_order_relaxed); }

    const juce::String getName() const override { return "Looper"; }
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
    // The transport as one block sees it.
    struct BlockClock
    {
        bool playing = false;
        double startBeat = 0.0;
        double beatsPerSample = 0.0;
    };

    void applyAction (Action action, const BlockClock& clock, int offset) noexcept;
    void onBarLine (double beat) noexcept;
    // Where a fixed take ends, or past the block.
    [[nodiscard]] int fixedEndOffset (int pos, const BlockClock& clock, int numSamples) noexcept;
    void renderSegment (int start, int end, const BlockClock& clock, float* outL, float* outR) noexcept;

    void startRecording (bool synced, double startBeat) noexcept;
    void finishRecording() noexcept;
    void beginLayer() noexcept;
    void clearLoop() noexcept;
    void requestClear() noexcept;
    [[nodiscard]] bool loopAudible (const BlockClock& clock) const noexcept;

    // Sync read positions, with a head-fade weight.
    struct SyncTap
    {
        int a = 0;
        int b = 0;
        float weightA = 1.0f;
        double phase = 0.0;
    };
    [[nodiscard]] SyncTap syncTapAt (double beat, double window, double fadeBeats) const noexcept;
    [[nodiscard]] int takeIndexAtBeat (double beatsIntoTake) const noexcept;
    [[nodiscard]] float readTap (int channel, const SyncTap& tap) const noexcept;
    // Length, or the whole take for Auto.
    [[nodiscard]] double requestedWindowBeats() const noexcept;
    // Block start: picks up a Length change, crossfading if the loop sounds.
    void updateWindow() noexcept;
    [[nodiscard]] float readSample (int channel, int index) const noexcept;
    void overdubSample (int index, float inL, float inR, float feedback) noexcept;

    void publish() noexcept;

    // --- message-thread params ---
    std::atomic<int> modeChoice { 0 };
    std::atomic<double> lengthBeats { 0.0 };
    ModulatableParam level { 1.0f };
    ModulatableParam feedback { 1.0f };
    juce::SmoothedValue<float> thruGain { 1.0f };

    // Message thread produces, audio consumes.
    static constexpr int actionQueueSize = 64;
    juce::AbstractFifo actionFifo { actionQueueSize };
    std::array<Action, actionQueueSize> actionSlots {};

    // --- audio-thread state ---
    double currentSampleRate = 0.0;
    int capacity = 0;

    juce::AudioBuffer<float> loop;
    juce::AudioBuffer<float> previous;   // undo shadow
    std::vector<uint16_t> layerOf;
    std::vector<uint8_t> discardedLayer;
    juce::AudioBuffer<float> inputScratch;

    State state = State::empty;
    int loopLength = 0;
    int recordPos = 0;
    int playPos = 0;              // Free loops
    int lastReadIndex = 0;
    int lastOverdubIndex = -1;    // Sync overdub at a slower tempo revisits an index

    bool synced = false;          // latched.
    double anchorBeat = 0.0;      // take start.
    double loopBeats = 0.0;       // take length.
    double windowBeats = 0.0;     // playing part.
    double fadeFromWindow = 0.0;  // fading-out window.
    int windowFadePos = -1;       // -1 when idle.
    double lastPhase = 0.0;       // head, 0..1.
    double recordedBeats = 0.0;
    double targetBeats = 0.0;     // 0 == Auto
    bool stopPending = false;
    State afterRecord = State::playing;

    uint16_t currentLayer = 0;    // 0 is the first take, never undoable
    bool undone = false;
    bool clearPending = false;

    // Play, stop and clear fades.
    juce::SmoothedValue<float> playGate { 0.0f };
    // Overdub punch ramps.
    juce::SmoothedValue<float> dubGate { 0.0f };
    // Post-take seam crossfade, -1 idle.
    int seamPos = -1;
    int seamLength = 0;

    bool wasPlaying = false;
    PlayheadJumpDetector jumpDetector;

    std::atomic<int> publishedState { 0 };
    std::atomic<float> publishedPosition { 0.0f };
    std::atomic<float> publishedLengthSeconds { 0.0f };
    std::atomic<float> publishedLengthBeats { 0.0f };
    std::atomic<bool> publishedCanUndo { false };
    std::atomic<bool> publishedCanRedo { false };
    std::atomic<bool> publishedSynced { false };
    std::atomic<bool> publishedStopPending { false };
    std::atomic<float> publishedTargetBeats { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LooperProcessor)
};

} // namespace loom
