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
    addToDesktop (juce::ComponentPeer::windowAppearsOnTaskbar);
    applyNativeChrome();
    setVisible (true);
    toFront (false);
    startTimerHz (60);
}

LoomSplash::~LoomSplash()
{
    stopTimer();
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
   #endif
}

void LoomSplash::setStage (const juce::String& label, float progress)
{
    status = label;
    targetProgress = juce::jmax (targetProgress, progress);
    shownProgress = targetProgress;
    repaint();

    if (auto* peer = getPeer())
        peer->performAnyPendingRepaintsNow();
}

void LoomSplash::timerCallback()
{
    // Creeps toward 90% so slow loads never look frozen.
    targetProgress += (0.9f - targetProgress) * 0.004f;
    const auto next = shownProgress + (targetProgress - shownProgress) * 0.2f;

    if (std::abs (next - shownProgress) > 0.0005f)
    {
        shownProgress = next;
        repaint (getLocalBounds().withTrimmedTop (240).withHeight (16));
    }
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

    const juce::Rectangle<float> track ((w - 160.0f) / 2.0f, 248.0f, 160.0f, 2.0f);
    g.setColour (border);
    g.fillRoundedRectangle (track, 1.0f);
    g.setColour (textPrimary);
    g.fillRoundedRectangle (track.withWidth (track.getWidth() * juce::jlimit (0.0f, 1.0f, shownProgress)), 1.0f);

    g.setColour (textMuted);
    g.setFont (makeFont (sans, 12.0f, 0.0f, false));
    g.drawText (status, centred (260.0f, 16.0f), juce::Justification::centred, true);

    g.setColour (textFaint);
    g.setFont (makeFont (sans, 11.0f, 0.0f, false));
    g.drawText (footer, centred ((float) getHeight() - 34.0f, 14.0f), juce::Justification::centred, true);
}

} // namespace loom
