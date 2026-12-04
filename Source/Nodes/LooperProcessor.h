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
    Looper node: one stereo loop with overdub, a classic live looper.
    Stereo Audio In, MIDI Trigger In, stereo Audio Out. Port/param ids match
    LooperTraits.cpp.

    Output = Audio In * Thru + loop * Level.

    Transport of the loop, driven by four actions:

      Record     Empty -> record (Free) or wait for the next bar (Sync).
                 Recording -> finish, then play. Playing <-> Overdubbing.
                 Stopped -> overdub from the top.
      Play/Stop  Playing/Overdubbing -> Stopped -> Playing. During the
                 first take: finish it, then stop.
      Undo       Toggles the last overdub layer off and on (undo/redo).
                 During the first take: discards it.
      Clear      Back to Empty.

    Actions arrive three ways: the node's buttons and any MIDI Learn mapping
    both write the four action params (ids 10..13) through
    ProjectController::previewParam, which releases them straight back to 0
    so every press fires; and note-ons on Trigger In, by pitch class
    (C Record, C# Play/Stop, D Undo, D# Clear, any octave).

    DESIGN NOTE, Mode is latched per take: Free loops run on their own
    sample clock and ignore the transport. Sync takes start on a bar line
    and end exactly Length beats later, on the sample, or on the bar after
    a second press when Length is Auto or the press comes first. They play
    phase-locked to the song position: the loop
    index is derived from the transport's beat every sample, so seeks and
    stops stay in phase and a tempo change repitches the loop like a
    varispeed tape. A Sync loop is silent while the transport is stopped.
    Changing Mode with a loop present only affects the next take, since a
    Free take has no beat length to lock to.

    DESIGN NOTE, Length is live on a Sync loop: it sets the window that
    plays, not just the next take's length. The window repeats from the
    take's start, and the take repeats inside it: shorter plays only the
    take's head, longer wraps back into it, Auto plays the whole take.
    Windows stay anchored on the take's first bar line, so a seek still
    lands in phase. The recording itself is never cut, so going back to
    Auto brings the full take back. A window that is not a whole number
    of takes cuts the take mid-sound at its end, so each pass's head fades
    in from where the last one was cut; a Length change mid-pass crossfades
    from the old window to the new one. Free loops ignore Length.

    DESIGN NOTE, undo without an audio-thread copy: entering overdub must
    not copy the whole loop on the audio thread (a 60 s loop is ~23 MB).
    Instead every sample remembers which overdub layer last wrote it
    (`layerOf`) and the value it held before that layer (`previous`),
    saved the first time the layer touches it. A sample reads `previous`
    when its layer is the undone current layer or one later discarded by a
    new overdub, else `loop`. Undo and redo flip one flag; discarding marks
    the layer in a 64 Ki table. Nothing ever walks the whole loop.

    DESIGN NOTE, fixed capacity: the loop and its undo shadow are sized for
    maxLoopSeconds in prepareToPlay, the one place allocation is allowed.
    A take that reaches the cap ends there. The loop is not saved with the
    project (the user chose an ephemeral looper); a re-prepare at the same
    sample rate keeps it.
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

    static constexpr uint32_t modeParamId = 1;       // stepped: 0 Free, 1 Sync
    static constexpr uint32_t lengthParamId = 2;     // beats, 0 is Auto
    static constexpr uint32_t levelParamId = 3;      // dB, -60 (silent) .. +12
    static constexpr uint32_t feedbackParamId = 4;   // 0..1, overdub decay
    static constexpr uint32_t thruParamId = 5;       // stepped: input monitoring
    static constexpr uint32_t recordActionParamId = 10;
    static constexpr uint32_t playActionParamId = 11;
    static constexpr uint32_t undoActionParamId = 12;
    static constexpr uint32_t clearActionParamId = 13;

    // A fixed Sync length snaps to sixteenths, up to 16 bars of 4/4. 0 is
    // Auto: the take ends on the bar after the stop press.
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
    // Audio thread (ModulationRouter).
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message thread. Queues an action for the next block.
    void queueAction (Action action) noexcept;

    // --- Display state, any thread, ~30Hz poll -------------------------------
    [[nodiscard]] State getState() const noexcept { return static_cast<State> (publishedState.load (std::memory_order_relaxed)); }
    // Play head as a fraction of the loop (a Sync loop's Length window), or
    // a fixed-length Sync take's progress while it records, else 0.
    [[nodiscard]] float getPositionFraction() const noexcept { return publishedPosition.load (std::memory_order_relaxed); }
    // Take length, or the take so far while recording.
    [[nodiscard]] float getLengthSeconds() const noexcept { return publishedLengthSeconds.load (std::memory_order_relaxed); }
    // Beats a Sync loop plays (its Length window), or the take so far while
    // recording; 0 for a Free loop.
    [[nodiscard]] float getLengthBeats() const noexcept { return publishedLengthBeats.load (std::memory_order_relaxed); }
    [[nodiscard]] bool canUndo() const noexcept { return publishedCanUndo.load (std::memory_order_relaxed); }
    [[nodiscard]] bool canRedo() const noexcept { return publishedCanRedo.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isSyncedLoop() const noexcept { return publishedSynced.load (std::memory_order_relaxed); }
    // A Sync take's stop is armed for the next bar line.
    [[nodiscard]] bool isStopPending() const noexcept { return publishedStopPending.load (std::memory_order_relaxed); }
    // Beats a Sync take is recording towards, 0 for Auto or when not recording.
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
    // Sample offset where a fixed-length Sync take reaches its Length, or
    // past `numSamples` when no take ends in this block.
    [[nodiscard]] int fixedEndOffset (int pos, const BlockClock& clock, int numSamples) noexcept;
    void renderSegment (int start, int end, const BlockClock& clock, float* outL, float* outR) noexcept;

    void startRecording (bool synced, double startBeat) noexcept;
    void finishRecording() noexcept;
    void beginLayer() noexcept;
    void clearLoop() noexcept;
    void requestClear() noexcept;
    [[nodiscard]] bool loopAudible (const BlockClock& clock) const noexcept;

    // Where a Sync loop reads at `beat` for a given window: sample `a` with
    // weight `weightA`, plus sample `b` with the rest during a pass's head
    // fade. `phase` is the position in the window, 0..1.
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
    // The window Length asks for: Length, or the whole take for Auto.
    [[nodiscard]] double requestedWindowBeats() const noexcept;
    // Block start: picks up a Length change, crossfading if the loop sounds.
    void updateWindow() noexcept;
    [[nodiscard]] float readSample (int channel, int index) const noexcept;
    void overdubSample (int index, float inL, float inR, float feedback) noexcept;

    void publish() noexcept;

    // --- Message-thread params ----------------------------------------------
    std::atomic<int> modeChoice { 0 };
    std::atomic<double> lengthBeats { 0.0 };
    ModulatableParam level { 1.0f };
    ModulatableParam feedback { 1.0f };
    juce::SmoothedValue<float> thruGain { 1.0f };

    // Single producer (message thread), single consumer (audio thread).
    static constexpr int actionQueueSize = 64;
    juce::AbstractFifo actionFifo { actionQueueSize };
    std::array<Action, actionQueueSize> actionSlots {};

    // --- Audio-thread state ---------------------------------------------------
    double currentSampleRate = 0.0;
    int capacity = 0;

    juce::AudioBuffer<float> loop;
    juce::AudioBuffer<float> previous;   // undo shadow, see class comment
    std::vector<uint16_t> layerOf;
    std::vector<uint8_t> discardedLayer;
    juce::AudioBuffer<float> inputScratch;

    State state = State::empty;
    int loopLength = 0;
    int recordPos = 0;
    int playPos = 0;              // Free loops
    int lastReadIndex = 0;
    int lastOverdubIndex = -1;    // Sync overdub at a slower tempo revisits an index

    bool synced = false;          // latched at record start
    double anchorBeat = 0.0;      // Sync: where the take began
    double loopBeats = 0.0;       // Sync: take length in beats
    double windowBeats = 0.0;     // Sync: the part that plays, see DESIGN NOTE
    double fadeFromWindow = 0.0;  // the window a Length change fades out of
    int windowFadePos = -1;       // -1 when no Length change is fading
    double lastPhase = 0.0;       // Sync: play head in the window, 0..1
    double recordedBeats = 0.0;
    double targetBeats = 0.0;     // 0 == Auto
    bool stopPending = false;
    State afterRecord = State::playing;

    uint16_t currentLayer = 0;    // 0 is the first take, never undoable
    bool undone = false;
    bool clearPending = false;

    // Fades the loop in and out over a few ms on play, stop and clear.
    juce::SmoothedValue<float> playGate { 0.0f };
    // Ramps overdub punch in and out, see renderSegment.
    juce::SmoothedValue<float> dubGate { 0.0f };
    // Seam crossfade after a take, see renderSegment. -1 when idle.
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
