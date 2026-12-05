#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>
#include <optional>

namespace loom
{

/**
    Serves the built frontend, §6.1.
    A resource provider keeps a real origin, unlike file://.

    Search order:
      1. LOOM_UI_DIST_DIR, the source tree's ui/dist.
      2. <exe-dir>/ui/dist, a manual override.
      3. The embedded zip, for single-file builds.
    LOOM_SHIP serves only the embedded copy.
*/
class WebAssetProvider
{
public:
    WebAssetProvider();
    ~WebAssetProvider();

    /** nullopt for a miss, surfaced as 404. */
    std::optional<juce::WebBrowserComponent::Resource> operator() (const juce::String& path) const;

    /// Finds a hashed asset by name prefix and suffix.
    std::optional<juce::WebBrowserComponent::Resource> findAsset (const juce::String& namePrefix,
                                                                  const juce::String& suffix) const;

    /** Empty File when serving embedded or nothing. */
    [[nodiscard]] const juce::File& getRoot() const noexcept { return root; }

    /** False when no assets: the caller should say so. */
    [[nodiscard]] bool isValid() const { return root.isDirectory() || embedded != nullptr; }

    /** True when serving the copy compiled into the executable. */
    [[nodiscard]] bool isServingEmbedded() const noexcept { return embedded != nullptr; }

    /** Extension to MIME type. Public for tests. */
    [[nodiscard]] static juce::String mimeTypeForFile (const juce::String& fileName);
    [[nodiscard]] static juce::String mimeTypeForFile (const juce::File& file) { return mimeTypeForFile (file.getFileName()); }

private:
    static juce::File locateAssetRoot();

    std::optional<juce::WebBrowserComponent::Resource> serveFromDirectory (const juce::String& relative,
                                                                            const juce::String& path) const;
    std::optional<juce::WebBrowserComponent::Resource> serveFromEmbedded (const juce::String& relative,
                                                                           const juce::String& path) const;

    juce::File root;
    std::unique_ptr<juce::ZipFile> embedded;   // only set without a directory.
};

} // namespace loom
