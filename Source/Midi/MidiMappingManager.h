#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// 14 bit CC pairs are not supported yet.
enum class MidiMappingMessageType
{
    controllerChange,
    noteOn,
    noteOff,
    pitchBend
};

// How stepped targets follow an absolute hardware control.
// Ignored for continuous targets and relative encoders.
//   jump:   target snaps to each value. The default.
//   pickup: ignored until hardware reaches the target value.
//   scale:  rescales remaining travel so both ends meet.
// Outside value changes re-arm pickup and scale.
enum class MidiTakeoverMode
{
    jump,
    pickup,
    scale
};

// What a mapping drives.
//   param:       targetNodeId plus targetParamId.
//   switchInput: queues the switch input at targetPortId.
//   buttonMacro: presses a button. Always momentary.
//   drumPad:     targetPortId is the pad index. Always momentary.
// Persisted as ints, so only append.
enum class MidiMappingTargetKind
{
    param,
    switchInput,
    buttonMacro,
    drumPad
};

// Never recycled. 0 means invalid.
using MidiMappingId = uint32_t;
constexpr MidiMappingId invalidMidiMappingId = 0;

// One captured mapping. `invert` is not implemented yet.
struct MidiMapping
{
    MidiMappingId id = invalidMidiMappingId;
    juce::String deviceIdentifier;   // open device at capture time
    int channel = 0;                 // 1-16
    MidiMappingMessageType messageType = MidiMappingMessageType::controllerChange;
    int number = 0;                  // CC or note, 0 for pitchBend
    NodeId targetNodeId = invalidNodeId;
    uint32_t targetParamId = 0;

    MidiMappingTargetKind targetKind = MidiMappingTargetKind::param;

    // 0 when targetKind is param.
    PortId targetPortId = 0;

    // Bipolar depth, continuous targets only.
    // Starts at 0 so new mappings swing nothing.
    float amount = 0.0f;

    // Continuous targets only.
    bool unipolar = false;

    // Stepped targets only. Unused when relative or momentary.
    MidiTakeoverMode takeoverMode = MidiTakeoverMode::jump;

    // Endless encoder sending two's complement CC deltas.
    // Set manually, since messages cannot reveal this.
    bool relative = false;

    // Relative position in [0, 1]. Never persisted.
    // Starts centered, not at the target's value.
    float relativeAccumulated = 0.5f;

    // Note mappings only. Press routes 1.0, release 0.0.
    bool momentary = false;
};

/**
    Captures MIDI Learn mappings and routes matching messages.
    Message thread only, so nothing needs synchronization.

    Continuous targets are modulated through ModulationRouter.
    Stepped targets jump, since modulating them is unstable.
    ProjectController decides which applies, and handles persistence.
    This keeps Graph dependencies out of here.

    Capture is blocked when another mapping owns the source.
    The user chose blocking over warning.
*/
class MidiMappingManager final
{
public:
    // Timeout is injectable for tests.
    explicit MidiMappingManager (uint32_t learnTimeoutMsIn = defaultLearnTimeoutMs) : learnTimeoutMs (learnTimeoutMsIn) {}

    // Called per matching mapping, with a [0, 1] value.
    // The callback scales it to the target's range.
    using MappingTriggeredCallback =
        std::function<void (MidiMappingId mappingId, NodeId targetNodeId, uint32_t targetParamId, float normalizedValue)>;
    void setMappingTriggeredCallback (MappingTriggeredCallback callback) { mappingTriggered = std::move (callback); }

    // Fired on captures and edits, not cancelled learns.
    using MappingsChangedCallback = std::function<void()>;
    void setMappingsChangedCallback (MappingsChangedCallback callback) { mappingsChanged = std::move (callback); }

    // Clamped to [-1, 1].
    void setMappingAmount (MidiMappingId mappingId, float amount);

    void setMappingUnipolar (MidiMappingId mappingId, bool unipolar);

    // Skips mappingsChanged to avoid an undo step per tick.
    // The caller must resync ModulationRouter itself.
    void previewMappingAmount (MidiMappingId mappingId, float amount);

    void setMappingTakeoverMode (MidiMappingId mappingId, MidiTakeoverMode mode);

    // Also recenters, so stale positions never apply.
    void setMappingRelative (MidiMappingId mappingId, bool relative);

    void setMappingMomentary (MidiMappingId mappingId, bool momentary);

    // Reset whenever a new learn starts.
    [[nodiscard]] MidiMappingId getLastCaptureConflictMappingId() const noexcept { return lastCaptureConflictMappingId; }

    // For load, undo and redo. Cancels any learn.
    // Skips mappingsChanged, so callers must resync.
    void restoreMappings (std::vector<MidiMapping> restoredMappings);

    // Abandons any learn already in progress.
    void beginLearn (NodeId targetNodeId, uint32_t targetParamId);

    // For MidiSwitch and AudioSwitch input buttons.
    void beginLearnForSwitchInput (NodeId targetNodeId, PortId targetPortId);

    // For Button Macro buttons. Captures are forced momentary.
    void beginLearnForButtonMacro (NodeId targetNodeId, PortId targetPortId);

    // For Drum Kit pads. Note presses keep their velocity.
    void beginLearnForDrumPad (NodeId targetNodeId, int pad);

    // Rebinds the source only. Target and depth stay.
    // A relative position recenters.
    void beginRelearn (MidiMappingId mappingId);

    // invalidMidiMappingId unless re-learning.
    [[nodiscard]] MidiMappingId getRelearnMappingId() const noexcept { return relearnTargetMappingId; }

    // Also cancels any re-learn of this mapping.
    void removeMapping (MidiMappingId mappingId);

    void cancelLearn();

    // Routes existing mappings first, even while learning.
    // The capturing message never routes its new mapping.
    // Capture is blocked if the source is already claimed.
    // A momentary mapping claims both note on and off.
    void handleMessage (const juce::MidiMessage& message, const juce::String& deviceIdentifier);

    // Call every tick.
    void checkLearnTimeout();

    [[nodiscard]] bool isLearning() const noexcept { return learning; }
    [[nodiscard]] NodeId getLearnTargetNodeId() const noexcept { return learnTargetNodeId; }
    [[nodiscard]] uint32_t getLearnTargetParamId() const noexcept { return learnTargetParamId; }

    // Port applies to switch, button and pad targets.
    [[nodiscard]] MidiMappingTargetKind getLearnTargetKind() const noexcept { return learnTargetKind; }
    [[nodiscard]] PortId getLearnTargetPortId() const noexcept { return learnTargetPortId; }

    [[nodiscard]] const std::vector<MidiMapping>& getMappings() const noexcept { return mappings; }

private:
    // Long enough to reach for a knob.
    static constexpr uint32_t defaultLearnTimeoutMs = 8000;

    const uint32_t learnTimeoutMs;

    bool learning = false;
    NodeId learnTargetNodeId = invalidNodeId;
    uint32_t learnTargetParamId = 0;
    MidiMappingTargetKind learnTargetKind = MidiMappingTargetKind::param;
    PortId learnTargetPortId = 0;
    uint32_t learnDeadlineMs = 0;

    // Set only while re-learning.
    MidiMappingId relearnTargetMappingId = invalidMidiMappingId;

    // Removing that mapping does not clear this.
    MidiMappingId lastCaptureConflictMappingId = invalidMidiMappingId;

    std::vector<MidiMapping> mappings;

    // Never recycled, since ids are external keys.
    MidiMappingId nextMappingId = 1;

    MappingTriggeredCallback mappingTriggered;
    MappingsChangedCallback mappingsChanged;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiMappingManager)
};

} // namespace loom
