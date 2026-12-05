#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <thread>

namespace loom
{

/// Startup window, shown until the web UI is ready.
class LoomSplash final : public juce::Component
{
public:
    LoomSplash();
    ~LoomSplash() override;

    /// Paints at once, since the caller usually blocks next.
    /// Waits so the previous stage stays up for minStageMs.
    /// The bar then creeps from progress toward ceiling.
    void setStage (const juce::String& label, float progress, float ceiling);

    /// Fills the bar, then calls done on the message thread.
    void finish (std::function<void()> done);

    void paint (juce::Graphics&) override;
    void userTriedToCloseWindow() override {}

    [[nodiscard]] const juce::String& getStatusText() const noexcept { return status; }
    [[nodiscard]] bool hasBrandFonts() const noexcept { return sans != nullptr && sansBold != nullptr && mono != nullptr; }

    static constexpr int width = 600, height = 360;
    static constexpr int minStageMs = 200;

private:
    void applyNativeChrome();
    void animate();
    void drawBarDirect();

    std::unique_ptr<juce::Drawable> logo;
    juce::Typeface::Ptr sans, sansBold, mono;
    juce::String status, version, footer;
    bool nativeBorder = false;
    juce::uint32 stageStartMs = 0;

    std::atomic<float> stageProgress { 0.0f }, stageCeiling { 0.0f }, shownProgress { 0.0f };
    std::atomic<bool> animating { false };
    void* nativeWindow = nullptr;
    juce::Rectangle<int> barPixels;
    std::thread animator;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomSplash)
};

} // namespace loom
