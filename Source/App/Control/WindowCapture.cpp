#include "WindowCapture.h"

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#endif

namespace loom
{

juce::Image captureTopLevelWindow (juce::Component& componentInWindow)
{
#if JUCE_WINDOWS
    auto* top = componentInWindow.getTopLevelComponent();
    auto* peer = top != nullptr ? top->getPeer() : nullptr;
    if (peer == nullptr)
        return {};

    auto hwnd = static_cast<HWND> (peer->getNativeHandle());
    RECT rect {};
    if (hwnd == nullptr || ! GetWindowRect (hwnd, &rect))
        return {};

    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0)
        return {};

    auto screenDc = GetDC (nullptr);
    auto memoryDc = CreateCompatibleDC (screenDc);
    auto bitmap = CreateCompatibleBitmap (screenDc, width, height);
    auto previous = SelectObject (memoryDc, bitmap);

    // PW_RENDERFULLCONTENT: without it WebView2 comes out black.
    const bool printed = PrintWindow (hwnd, memoryDc, 2) != FALSE;

    juce::Image image;
    if (printed)
    {
        BITMAPINFO info {};
        info.bmiHeader.biSize = sizeof (BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;

        juce::HeapBlock<uint8_t> raw (static_cast<size_t> (width) * static_cast<size_t> (height) * 4);
        if (GetDIBits (memoryDc, bitmap, 0, static_cast<UINT> (height), raw.get(), &info, DIB_RGB_COLORS) == height)
        {
            image = juce::Image (juce::Image::ARGB, width, height, false);
            juce::Image::BitmapData pixels (image, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < height; ++y)
            {
                const auto* src = raw.get() + static_cast<size_t> (y) * static_cast<size_t> (width) * 4;
                auto* dst = pixels.getLinePointer (y);
                for (int x = 0; x < width; ++x)
                {
                    auto* px = dst + x * pixels.pixelStride;
                    px[0] = src[x * 4];
                    px[1] = src[x * 4 + 1];
                    px[2] = src[x * 4 + 2];
                    px[3] = 0xFF;
                }
            }
        }
    }

    SelectObject (memoryDc, previous);
    DeleteObject (bitmap);
    DeleteDC (memoryDc);
    ReleaseDC (nullptr, screenDc);
    return image;
#else
    juce::ignoreUnused (componentInWindow);
    return {};
#endif
}

juce::Image captureComponentArea (juce::Component& component)
{
#if JUCE_WINDOWS
    auto window = captureTopLevelWindow (component);
    auto* peer = component.getPeer();
    RECT rect {};
    if (! window.isValid() || peer == nullptr || ! GetWindowRect (static_cast<HWND> (peer->getNativeHandle()), &rect))
        return {};

    const auto physical = juce::Desktop::getInstance().getDisplays().logicalToPhysical (component.getScreenBounds());
    const auto area = physical.translated (-rect.left, -rect.top).getIntersection (window.getBounds());
    return area.isEmpty() ? juce::Image() : window.getClippedImage (area);
#else
    juce::ignoreUnused (component);
    return {};
#endif
}

} // namespace loom
