#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"

namespace loom
{

namespace
{
// Canvas annotation: nothing to build.

// All fields written, even for empty notes.
void saveNote (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::noteText, d.noteText, nullptr);
    vt.setProperty (VT::noteFontSize, d.noteFontSize, nullptr);
    vt.setProperty (VT::noteColor, d.noteColor, nullptr);
    vt.setProperty (VT::noteWidth, static_cast<double> (d.noteWidth), nullptr);
    vt.setProperty (VT::noteHeight, static_cast<double> (d.noteHeight), nullptr);
}

// Guarded reads keep defaults for old saves.
void loadNote (NodeDescriptor& d, const juce::ValueTree& vt)
{
    if (vt.hasProperty (VT::noteText))
        d.noteText = vt.getProperty (VT::noteText).toString();
    if (vt.hasProperty (VT::noteFontSize))
        d.noteFontSize = static_cast<int> (vt.getProperty (VT::noteFontSize));
    if (vt.hasProperty (VT::noteColor))
        d.noteColor = vt.getProperty (VT::noteColor).toString();
    if (vt.hasProperty (VT::noteWidth))
        d.noteWidth = static_cast<float> (static_cast<double> (vt.getProperty (VT::noteWidth)));
    if (vt.hasProperty (VT::noteHeight))
        d.noteHeight = static_cast<float> (static_cast<double> (vt.getProperty (VT::noteHeight)));
}

// noteColor is a key, not a color.
void writeNoteBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("noteText", d.noteText);
    obj.setProperty ("noteFontSize", d.noteFontSize);
    obj.setProperty ("noteColor", d.noteColor);
    obj.setProperty ("noteWidth", static_cast<double> (d.noteWidth));
    obj.setProperty ("noteHeight", static_cast<double> (d.noteHeight));
}
} // namespace

const NodeKindTraits& noteTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Note,
        .wireName = "note",
        .saveState = &saveNote,
        .loadState = &loadNote,
        .writeBridgeState = &writeNoteBridge,
    };
    return traits;
}

} // namespace loom
