#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

namespace loom
{

/**
    A plugin's real native GUI, in its own top-level window — §5.2.

    Ownership: takes the AudioProcessorEditor via setContentOwned(), so this
    window owns the editor's lifetime. PluginGuiManager owns *this*, keeping
    it alive-but-hidden after the user closes it from its own titlebar
    (rather than destroying it there) so a later re-show is just
    setVisible(true) on the same editor instance, and so `this` is never
    torn down from inside its own closeButtonPressed() call stack.

    DESIGN NOTE: the guide's §5.2 pseudocode for this class doesn't call
    AudioProcessor::editorBeingDeleted() before the editor is destroyed.
    juce_AudioProcessorEditor.cpp's own destructor only *asserts* that's
    already happened — `jassert (processor.getActiveEditor() != this)` — it
    doesn't do it for you. Skipping it leaves AudioProcessor::activeEditor
    dangling, so a later createEditorIfNeeded() would hand back a pointer to
    an already-destroyed Component instead of building a fresh one. Verified
    by reading juce_AudioProcessor.cpp/.h directly rather than trusting the
    pseudocode, same discipline as M4's swapWith() finding.
*/
class PluginEditorWindow final : public juce::DocumentWindow
{
public:
    PluginEditorWindow (juce::AudioProcessorEditor* editorToOwn, std::function<void()> onClosed)
        : juce::DocumentWindow (editorToOwn->getName(), juce::Colours::black, juce::DocumentWindow::closeButton)
        , onClosedCallback (std::move (onClosed))
    {
        setUsingNativeTitleBar (true);
        setContentOwned (editorToOwn, true);
        setResizable (editorToOwn->isResizable(), false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);

        // The frame size is only known once the native window exists.
        placeOnScreen (true);
        autoPlaceUntilMs = juce::Time::getMillisecondCounter() + autoPlaceWindowMs;
    }

    // Re-show of a hidden window: keep the user's spot, but on screen.
    void showOnScreen()
    {
        setVisible (true);
        placeOnScreen (false);
        toFront (true);
    }

    ~PluginEditorWindow() override
    {
        if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*> (getContentComponent()))
            editor->getAudioProcessor()->editorBeingDeleted (editor);
    }

    void closeButtonPressed() override
    {
        setVisible (false);
        if (onClosedCallback)
            onClosedCallback();
    }

    // DESIGN NOTE: some editors (Xfer OTT's VST3) first report a huge size,
    // get centred for it, then shrink right after attaching. The top-left
    // stays put, so the title bar ends up above the screen (top = -453 on a
    // 1536x912 work area). So for a short settle period after opening, any
    // resize re-centres the window, unless the user has already moved it.
    void resized() override
    {
        juce::DocumentWindow::resized();

        if (autoPlaceUntilMs != 0
            && juce::Time::getMillisecondCounter() < autoPlaceUntilMs
            && getPosition() == lastAutoPosition)
            placeOnScreen (true);
    }

private:
    static constexpr juce::uint32 autoPlaceWindowMs = 2000;

    // Keeps the whole window, native frame included, inside the work area of
    // its display. The top-left wins when the window is larger than it.
    void placeOnScreen (bool centre)
    {
        juce::BorderSize<int> frame;
        if (auto* peer = getPeer())
            if (const auto size = peer->getFrameSizeIfPresent())
                frame = *size;

        auto outer = frame.addedTo (getBounds());
        const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (outer);
        if (display == nullptr)
            return;

        const auto area = display->userBounds.getSmallestIntegerContainer();
        if (centre)
            outer.setCentre (area.getCentre());

        outer.setPosition (juce::jmax (area.getX(), juce::jmin (outer.getX(), area.getRight() - outer.getWidth())),
                           juce::jmax (area.getY(), juce::jmin (outer.getY(), area.getBottom() - outer.getHeight())));

        const auto inner = frame.subtractedFrom (outer);
        lastAutoPosition = inner.getPosition();
        if (inner.getPosition() != getPosition())
            setTopLeftPosition (inner.getPosition());
    }

    std::function<void()> onClosedCallback;
    juce::uint32 autoPlaceUntilMs = 0;
    juce::Point<int> lastAutoPosition;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginEditorWindow)
};

} // namespace loom
