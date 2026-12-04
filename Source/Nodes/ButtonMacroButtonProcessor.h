#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

struct SourceValueBlock;

/**
    One user-pressable momentary button, backing one entry of
    NodeKind::ButtonMacro's buttonMacroButtons list.

    See the removed spec 2026-08-18-button-macro-node-design (git history)'s "Why
    each button needs its own live graph node" for the full reasoning: this
    is one small, fully self-contained AudioProcessor PER BUTTON (not one
    processor for the whole node the way MacroProcessor is), because
    AudioProcessorGraph gives every node exactly one MIDI *output* pin, so N
    independently-wireable Midi Out ports on one node isn't buildable the
    way MacroProcessor's N virtual Control Out cells are (a Control port
    never touches a real graph pin at all - ModulationRouter reads a cell
    directly). Unlike MidiSwitch's own multi-node shape (MidiSwitchProcessor.h),
    there is no shared state and no arbiter here: every button's Control Out
    and Midi Out are independent of every other button's, always, so there
    is nothing to coordinate between instances.

    Two live outputs, both owned by this one instance and both flipping
    together on the exact same press/release edge:
      - Control Out: a flat 0/1 gate for the whole block - same "static
        source, flat block" pattern MacroProcessor::processBlock already
        uses, so ModulationRouter::deliverBlock's flatness gate still takes
        its cheap single-setParamValue path rather than the per-sample one.
      - Midi Out: a fixed Note On (channel 1, note 60/C3, velocity 1.0) on
        press, a matching Note Off on release - SequencerProcessor's own
        fixed-pitch convention, not user-configurable (see the design
        spec's "MIDI Out content" decision). This button's own dedicated
        Midi Out port already disambiguates which button fired downstream,
        so a per-button note number would add nothing.

    `down` is a plain atomic<bool>, written from the message thread
    (setDown(), called by GraphModel::pressButtonMacroButton) and read once
    per block on the audio thread - the same cross-thread shape
    MacroProcessor::values uses for a knob's own live value, just one bool
    instead of an array of floats, since this processor only ever
    represents one button.

    No ParameterizedNode: a button carries no ParamDescriptor at all (its
    identity is id + name on NodeDescriptor::buttonMacroButtons, not a
    param - see the design spec's "Why button press bypasses the param
    system"), so there is nothing for GraphModel::setParam's generic
    dispatch to ever reach here - same "no params, no ParameterizedNode"
    shape MidiSwitchInputProcessor already establishes.
*/
class ButtonMacroButtonProcessor final : public juce::AudioProcessor
{
public:
    // The cap the user asked for, mirroring MacroProcessor::maxKnobs.
    // GraphModel::addButtonMacroButton refuses to grow past it.
    static constexpr int maxButtons = 16;

    // Port ids are derived from the button's own id so both sides
    // (GraphModel, ProjectController::buildDescriptor) can compute one from
    // the other without a lookup table - same rationale as
    // MacroProcessor::paramIdForKnob/portIdForKnob. See the design spec's
    // "Ports" section.
    static constexpr PortId controlOutPortId (uint32_t buttonId) noexcept
    {
        return (PortId) (2 * buttonId - 1);
    }

    static constexpr PortId midiOutPortId (uint32_t buttonId) noexcept
    {
        return (PortId) (2 * buttonId);
    }

    // The inverse of controlOutPortId/midiOutPortId above - either one of a
    // button's two port ids maps back to the same button id, since one is
    // always odd and the other even and they're adjacent (2n-1, 2n). Used
    // by GraphModel::resolveLiveEndpoint (either port redirects to the same
    // button's own live node) and MidiBridge's mappingTriggered callback (a
    // buttonMacro MIDI mapping's targetPortId is always the Control Out
    // port id - see MidiMappingTargetKind's own comment).
    static constexpr uint32_t buttonIdForPort (PortId portId) noexcept
    {
        return (uint32_t) ((portId + 1) / 2);
    }

    ButtonMacroButtonProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    // Message-thread only, called by GraphModel::pressButtonMacroButton
    // (itself called from the pressButtonMacroButton bridge path, or from
    // MidiBridge's mappingTriggered callback's buttonMacro branch for a mapped MIDI
    // pad). No ParamDescriptor/undo involvement at all - see this class's
    // own comment.
    void setDown (bool isDown) noexcept { down.store (isDown, std::memory_order_relaxed); }

    // Message-thread only, called once by GraphModel::addLiveButtonMacroNode
    // right after construction, or by GraphModel::addButtonMacroButton for a
    // freshly-added button - same externally-owned-cell lifetime rationale
    // as MacroProcessor::setOutputCell (a route holding a raw pointer into a
    // cell this processor owns would dangle the instant
    // GraphModel::removeNode/removeButtonMacroButton destroyed it).
    void setOutputCell (SourceValueBlock* cell) noexcept { outputCell = cell; }

    const juce::String getName() const override { return "Button Macro (button)"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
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
    std::atomic<bool> down { false };

    // Never owned - see setOutputCell's own comment. Null until wired.
    SourceValueBlock* outputCell = nullptr;

    // Audio-thread only, edge-detection state - one processor represents
    // exactly one button, so (unlike MacroProcessor's per-knob array) a
    // single plain member is enough.
    bool lastBlockDown = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ButtonMacroButtonProcessor)
};

} // namespace loom
