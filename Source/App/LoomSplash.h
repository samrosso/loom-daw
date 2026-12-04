#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace loom
{

/// Startup window, shown until the web UI is ready.
class LoomSplash final : public juce::Component,
                         private juce::Timer
{
public:
    LoomSplash();
    ~LoomSplash() override;

    /// Paints at once, since the caller usually blocks next.
    void setStage (const juce::String& label, float progress);

    void paint (juce::Graphics&) override;
    void userTriedToCloseWindow() override {}

    [[nodiscard]] const juce::String& getStatusText() const noexcept { return status; }
    [[nodiscard]] bool hasBrandFonts() const noexcept { return sans != nullptr && sansBold != nullptr && mono != nullptr; }

    static constexpr int width = 600, height = 360;

private:
    void timerCallback() override;
    void applyNativeChrome();

    std::unique_ptr<juce::Drawable> logo;
    juce::Typeface::Ptr sans, sansBold, mono;
    juce::String status, version, footer;
    float shownProgress = 0.0f, targetProgress = 0.0f;
    bool nativeBorder = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomSplash)
};

} // namespace loom
