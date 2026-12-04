#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "ButtonMacroButtonProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// A bank of 1..16 user-named momentary buttons, see
// ButtonMacroButtonProcessor.h and the button-macro design spec
// (the removed spec 2026-08-18-button-macro-node-design (git history)).
// Starts with exactly ONE button; the user adds more (up to
// ButtonMacroButtonProcessor::maxButtons) explicitly via
// addButtonMacroButton, mirroring Macro's "start at one, grow
// explicitly" precedent above. Each button mints its own Control Out
// + Midi Out port pair (ids derived from the button's id, see
// ButtonMacroButtonProcessor::controlOutPortId/midiOutPortId),
// tracked separately in d.buttonMacroButtons since a button's
// identity (id + name) doesn't fit a ParamDescriptor the way a Macro
// knob's value does, see GraphTypes.h's NodeKind::ButtonMacro
// comment.
void buildButtonMacro (NodeDescriptor& d)
{
    d.name = "Button Macro";
    d.buttonMacroButtons.push_back ({ 1, "Button 1" });

    const auto controlRange = controlSourceRange (NodeKind::ButtonMacro);
    // false = sumsWiderSources - see the matching comment on
    // NodeKind::Envelope's own Control port above.
    d.ports.push_back ({ ButtonMacroButtonProcessor::controlOutPortId (1), "Button 1",
                          PortKind::Control, PortDirection::Out, 0,
                          false, controlRange.getStart(), controlRange.getEnd() });
    // "(MIDI)"-suffixed so a generic port list can tell this
    // button's two ports apart at a glance - see GraphModel::
    // addButtonMacroButton's own matching comment.
    d.ports.push_back ({ ButtonMacroButtonProcessor::midiOutPortId (1), "Button 1 (MIDI)",
                          PortKind::Midi, PortDirection::Out, 0 });
}

// Ports (each button's Control Out/Midi Out pair) already round-trip through
// the generic Port children; this only carries each button's id + name.
void saveButtonMacro (const NodeDescriptor& d, juce::ValueTree& vt)
{
    for (const auto& button : d.buttonMacroButtons)
    {
        juce::ValueTree bvt { VT::ButtonMacroButtonVT };
        bvt.setProperty (VT::buttonMacroButtonId, static_cast<int> (button.id), nullptr);
        bvt.setProperty (VT::buttonMacroButtonName, button.name, nullptr);
        vt.appendChild (bvt, nullptr);
    }
}

void loadButtonMacro (NodeDescriptor& d, const juce::ValueTree& vt)
{
    for (const auto& child : vt)
    {
        if (child.getType() != VT::ButtonMacroButtonVT)
            continue;

        ButtonMacroButton button;
        button.id = static_cast<uint32_t> (static_cast<int> (child.getProperty (VT::buttonMacroButtonId, 0)));
        button.name = child.getProperty (VT::buttonMacroButtonName).toString();
        d.buttonMacroButtons.push_back (button);
    }
}

void writeButtonMacroBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    juce::Array<juce::var> buttons;
    for (const auto& button : d.buttonMacroButtons)
    {
        auto* buttonObj = new juce::DynamicObject();
        buttonObj->setProperty ("id", static_cast<int> (button.id));
        buttonObj->setProperty ("name", button.name);
        buttons.add (juce::var (buttonObj));
    }
    obj.setProperty ("buttonMacroButtons", buttons);
}
} // namespace

const NodeKindTraits& buttonMacroTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::ButtonMacro,
        .wireName = "buttonMacro",
        .buildDescriptor = &buildButtonMacro,
        .saveState = &saveButtonMacro,
        .loadState = &loadButtonMacro,
        .writeBridgeState = &writeButtonMacroBridge,
        .controlRange = juce::Range<float> { 0.0f, 1.0f },
    };
    return traits;
}

} // namespace loom
