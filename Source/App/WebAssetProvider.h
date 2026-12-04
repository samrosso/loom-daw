#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>
#include <optional>

namespace loom
{

/**
    Serves the Vite-built frontend to the WebBrowserComponent.

    Requests arrive as paths rooted at WebBrowserComponent::getResourceProviderRoot(),
    e.g. "/" or "/assets/index-abc123.js". Each is resolved against the Vite
    output, either a directory on disk or the copy compiled into Loom.exe.

    This is the §6.1 `withResourceProvider` path. It replaces the alternative of
    copying assets somewhere and loading them over `file://`, which costs a real
    origin — and with it the JUCE native-integration script that
    `getNativeFunction` depends on.

    Search order:
      1. LOOM_UI_DIST_DIR — the source tree's ui/dist, baked in at configure
         time, so a UI change needs only `npm run build`.
      2. <exe-dir>/ui/dist — a manual override beside the executable.
      3. The embedded copy (LoomUiData::LoomUi_zip, CMakeLists.txt) — what
         every other machine uses, so Loom.exe runs as a single file.
    A LOOM_SHIP build skips 1 and 2 and serves only the embedded copy.
*/
class WebAssetProvider
{
public:
    WebAssetProvider();
    ~WebAssetProvider();

    /** Resolves one request. Returns nullopt for a miss, which the WebView
        surfaces as a 404. */
    std::optional<juce::WebBrowserComponent::Resource> operator() (const juce::String& path) const;

    /// Finds a hashed asset by name prefix and suffix.
    std::optional<juce::WebBrowserComponent::Resource> findAsset (const juce::String& namePrefix,
                                                                  const juce::String& suffix) const;

    /** The directory being served, or a non-existent File when serving the
        embedded copy (or nothing). */
    [[nodiscard]] const juce::File& getRoot() const noexcept { return root; }

    /** False when no assets were located — the caller should say so loudly
        rather than let the user stare at a blank window. */
    [[nodiscard]] bool isValid() const { return root.isDirectory() || embedded != nullptr; }

    /** True when serving the copy compiled into the executable. */
    [[nodiscard]] bool isServingEmbedded() const noexcept { return embedded != nullptr; }

    /** Maps a file name or path's extension to a MIME type. Public so tests
        can reach it. */
    [[nodiscard]] static juce::String mimeTypeForFile (const juce::String& fileName);
    [[nodiscard]] static juce::String mimeTypeForFile (const juce::File& file) { return mimeTypeForFile (file.getFileName()); }

private:
    static juce::File locateAssetRoot();

    std::optional<juce::WebBrowserComponent::Resource> serveFromDirectory (const juce::String& relative,
                                                                            const juce::String& path) const;
    std::optional<juce::WebBrowserComponent::Resource> serveFromEmbedded (const juce::String& relative,
                                                                           const juce::String& path) const;

    juce::File root;
    std::unique_ptr<juce::ZipFile> embedded;   // only set when no directory was found
};

} // namespace loom
