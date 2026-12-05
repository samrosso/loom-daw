#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

namespace loom
{

/**
    A plugin's native GUI in its own top-level window.

    Owns the editor via setContentOwned().
    PluginGuiManager keeps this window alive but hidden after close.
    So it never dies inside closeButtonPressed().

    DESIGN NOTE: call editorBeingDeleted() before destroying the editor.
    JUCE only asserts it. Skipping leaves activeEditor dangling.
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

        // Frame size needs the native window.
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

    // DESIGN NOTE: some editors report huge, then shrink.
    // That strands the title bar off screen.
    // So re-center on resize while settling, unless moved.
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

    // Keeps the framed window inside the work area.
    // Top-left wins when it doesn't fit.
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
