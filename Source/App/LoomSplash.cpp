#include "LoomSplash.h"

#include "WebAssetProvider.h"
#include "WoffDecoder.h"

#include <LoomBrand.h>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <dwmapi.h>
 #pragma comment (lib, "dwmapi")
#endif

#ifndef LOOM_COPYRIGHT
 #define LOOM_COPYRIGHT ""
#endif

namespace loom
{

namespace
{
    const juce::Colour background  { 0xff1d1e27 };
    const juce::Colour border      { 0xff2c2e3a };
    const juce::Colour textPrimary { 0xffe6e7ec };
    const juce::Colour textMuted   { 0xff9da0ae };
    const juce::Colour textFaint   { 0xff8a8d9b };

    juce::Typeface::Ptr loadFont (const WebAssetProvider& assets, const juce::String& namePrefix)
    {
        const auto woffFile = assets.findAsset (namePrefix, ".woff");

        if (! woffFile.has_value())
            return nullptr;

        const auto sfnt = woff::toSfnt (woffFile->data.data(), woffFile->data.size());

        if (sfnt.isEmpty())
            return nullptr;

        return juce::Typeface::createSystemTypefaceFor (sfnt.getData(), sfnt.getSize());
    }

    juce::Font makeFont (const juce::Typeface::Ptr& typeface, float px, float trackingPx, bool bold)
    {
        auto options = typeface != nullptr ? juce::FontOptions (typeface)
                                           : juce::FontOptions ("Segoe UI", px, bold ? juce::Font::bold : juce::Font::plain);
        return juce::Font (options.withPointHeight (px).withKerningFactor (trackingPx / px));
    }

    juce::Rectangle<float> trackBounds (int componentWidth)
    {
        return { ((float) componentWidth - 160.0f) / 2.0f, 248.0f, 160.0f, 2.0f };
    }

    constexpr int fillMs = 350;
}

LoomSplash::LoomSplash()
{
    setName ("Loom");
    setOpaque (true);

    logo = juce::Drawable::createFromSVGString (juce::String::createStringFromData (LoomBrand::logo_svg,
                                                                                      LoomBrand::logo_svgSize));

    const WebAssetProvider assets;
    sans     = loadFont (assets, "dm-sans-latin-400-normal-");
    sansBold = loadFont (assets, "dm-sans-latin-600-normal-");
    mono     = loadFont (assets, "jetbrains-mono-latin-400-normal-");

    if (! hasBrandFonts())
        juce::Logger::writeToLog ("LoomSplash: brand fonts not found, using Segoe UI");

    version = JUCE_APPLICATION_VERSION_STRING;
    const juce::String copyrightSign (juce::CharPointer_UTF8 ("\xc2\xa9")), dot (juce::CharPointer_UTF8 (" \xc2\xb7 "));
    footer = juce::String (LOOM_COPYRIGHT).replace ("Copyright (C)", copyrightSign) + dot + "AGPL-3.0-or-later";

    centreWithSize (width, height);
    setAlwaysOnTop (true);
    addToDesktop (juce::ComponentPeer::windowAppearsOnTaskbar);
    applyNativeChrome();
    setVisible (true);
    toFront (false);

    // Startup blocks the message thread; animate here.
    animating = true;
    animator = std::thread ([this] { animate(); });
}

LoomSplash::~LoomSplash()
{
    animating = false;

    if (animator.joinable())
        animator.join();
}

void LoomSplash::applyNativeChrome()
{
   #if JUCE_WINDOWS
    auto* peer = getPeer();

    if (peer == nullptr)
        return;

    // Direct2D's performAnyPendingRepaintsNow is a no-op; GDI's paints synchronously.
    peer->setCurrentRenderingEngine (0);

    const auto hwnd = (HWND) peer->getNativeHandle();
    constexpr DWORD cornerPreferenceAttribute = 33, borderColourAttribute = 34;
    const int roundCorners = 2;
    const COLORREF borderColour = RGB (border.getRed(), border.getGreen(), border.getBlue());

    DwmSetWindowAttribute (hwnd, cornerPreferenceAttribute, &roundCorners, sizeof (roundCorners));
    nativeBorder = SUCCEEDED (DwmSetWindowAttribute (hwnd, borderColourAttribute, &borderColour, sizeof (borderColour)));

    nativeWindow = hwnd;
    barPixels = (trackBounds (getWidth()) * (float) peer->getPlatformScaleFactor()).getSmallestIntegerContainer();
   #endif
}

void LoomSplash::setStage (const juce::String& label, float progress, float ceiling)
{
    const auto elapsed = (int) (juce::Time::getMillisecondCounter() - stageStartMs);

    if (stageStartMs != 0 && elapsed < minStageMs)
        juce::Thread::sleep (minStageMs - elapsed);

    status = label;
    stageProgress = juce::jmax (stageProgress.load(), progress);
    stageCeiling = juce::jmax (stageProgress.load(), ceiling);
    stageStartMs = juce::Time::getMillisecondCounter();
    repaint();

    if (auto* peer = getPeer())
        peer->performAnyPendingRepaintsNow();
}

void LoomSplash::finish (std::function<void()> done)
{
    const auto elapsed = (int) (juce::Time::getMillisecondCounter() - stageStartMs);
    stageProgress = 1.0f;
    stageCeiling = 1.0f;

    juce::Timer::callAfterDelay (juce::jmax (minStageMs - elapsed, fillMs),
                                 [safe = juce::Component::SafePointer<LoomSplash> (this), done = std::move (done)]
                                 {
                                     if (safe != nullptr)
                                         done();
                                 });
}

void LoomSplash::animate()
{
    auto creep = 0.0f, drawn = -1.0f;

    while (animating)
    {
        // Creeps toward the stage ceiling so long stages keep moving.
        creep = juce::jmax (creep, stageProgress.load());
        creep += (stageCeiling.load() - creep) * 0.012f;

        auto shown = shownProgress.load();
        shown += (creep - shown) * 0.18f;
        shownProgress = shown;

        if (std::abs (shown - drawn) > 0.0005f)
        {
            drawBarDirect();
            drawn = shown;
        }

        std::this_thread::sleep_for (std::chrono::milliseconds (16));
    }
}

void LoomSplash::drawBarDirect()
{
   #if JUCE_WINDOWS
    // GDI on a window DC is safe from any thread.
    const auto hwnd = (HWND) nativeWindow;
    if (hwnd == nullptr || barPixels.isEmpty())
        return;

    const auto dc = GetDC (hwnd);
    if (dc == nullptr)
        return;

    const auto fillRect = [&] (int x0, int x1, juce::Colour c)
    {
        if (x1 <= x0)
            return;

        SetDCBrushColor (dc, RGB (c.getRed(), c.getGreen(), c.getBlue()));
        const RECT r { barPixels.getX() + x0, barPixels.getY(), barPixels.getX() + x1, barPixels.getBottom() };
        FillRect (dc, &r, (HBRUSH) GetStockObject (DC_BRUSH));
    };

    const auto w = barPixels.getWidth();
    const auto fill = juce::jlimit (0.0f, 1.0f, shownProgress.load()) * (float) w;
    const auto full = (int) fill;

    fillRect (0, full, textPrimary);
    fillRect (full, juce::jmin (full + 1, w), border.interpolatedWith (textPrimary, fill - (float) full));
    fillRect (full + 1, w, border);
    ReleaseDC (hwnd, dc);
   #endif
}

void LoomSplash::paint (juce::Graphics& g)
{
    g.fillAll (background);

    if (! nativeBorder)
    {
        g.setColour (border);
        g.drawRect (getLocalBounds());
    }

    const auto w = (float) getWidth();
    const auto centred = [w] (float y, float h) { return juce::Rectangle<float> (0.0f, y, w, h); };

    if (logo != nullptr)
        logo->drawWithin (g, { (w - 72.0f) / 2.0f, 74.0f, 72.0f, 72.0f }, juce::RectanglePlacement::centred, 1.0f);

    g.setColour (textPrimary);
    g.setFont (makeFont (sansBold, 36.0f, -0.8f, true));
    g.drawText ("Loom", centred (164.0f, 36.0f), juce::Justification::centred, false);

    g.setColour (textMuted);
    g.setFont (makeFont (mono, 11.0f, 0.5f, false));
    g.drawText (version, centred (206.0f, 14.0f), juce::Justification::centred, false);

    const auto track = trackBounds (getWidth());
    g.setColour (border);
    g.fillRect (track);
    g.setColour (textPrimary);
    g.fillRect (track.withWidth (track.getWidth() * juce::jlimit (0.0f, 1.0f, shownProgress.load())));

    g.setColour (textMuted);
    g.setFont (makeFont (sans, 12.0f, 0.0f, false));
    g.drawText (status, centred (260.0f, 16.0f), juce::Justification::centred, true);

    g.setColour (textFaint);
    g.setFont (makeFont (sans, 11.0f, 0.0f, false));
    g.drawText (footer, centred ((float) getHeight() - 34.0f, 14.0f), juce::Justification::centred, true);
}

} // namespace loom
