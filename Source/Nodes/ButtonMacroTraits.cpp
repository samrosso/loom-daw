#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "ButtonMacroButtonProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// 1..16 named momentary buttons, starting with one.
// Each mints Control Out and Midi Out ports.
// Ids and names live in buttonMacroButtons, not params.
void buildButtonMacro (NodeDescriptor& d)
{
    d.name = "Button Macro";
    d.buttonMacroButtons.push_back ({ 1, "Button 1" });

    const auto controlRange = controlSourceRange (NodeKind::ButtonMacro);
    // false = sumsWiderSources, as for Envelope.
    d.ports.push_back ({ ButtonMacroButtonProcessor::controlOutPortId (1), "Button 1",
                          PortKind::Control, PortDirection::Out, 0,
                          false, controlRange.getStart(), controlRange.getEnd() });
    // "(MIDI)" suffix tells the two ports apart.
    d.ports.push_back ({ ButtonMacroButtonProcessor::midiOutPortId (1), "Button 1 (MIDI)",
                          PortKind::Midi, PortDirection::Out, 0 });
}

// Ports round-trip generically; only id and name here.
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
