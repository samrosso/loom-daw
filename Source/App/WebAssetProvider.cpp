#include "WebAssetProvider.h"

#include <LoomUiData.h>

#include <cstring>

namespace loom
{

namespace
{
    std::vector<std::byte> toBytes (const juce::MemoryBlock& contents)
    {
        std::vector<std::byte> data (contents.getSize());

        if (contents.getSize() > 0)
            std::memcpy (data.data(), contents.getData(), contents.getSize());

        return data;
    }
}

WebAssetProvider::WebAssetProvider()
    : root (locateAssetRoot())
{
    if (root.isDirectory())
    {
        juce::Logger::writeToLog ("WebAssetProvider: serving " + root.getFullPathName());
        return;
    }

    // No ui/dist on disk: this is someone else's PC. Serve the copy compiled
    // into the executable. The MemoryInputStream doesn't copy, it reads the
    // static array in place; the ZipFile owns and deletes the stream.
    auto zip = std::make_unique<juce::ZipFile> (new juce::MemoryInputStream (LoomUiData::LoomUi_zip,
                                                                             (size_t) LoomUiData::LoomUi_zipSize,
                                                                             false),
                                                true);

    if (zip->getIndexOfFileName ("index.html") >= 0)
    {
        embedded = std::move (zip);
        juce::Logger::writeToLog ("WebAssetProvider: serving embedded UI ("
                                  + juce::String (embedded->getNumEntries()) + " entries)");
    }
    else
    {
        juce::Logger::writeToLog ("WebAssetProvider: ERROR - no ui/dist found and the embedded UI is "
                                  "unreadable. Run scripts/build.ps1 to rebuild.");
    }
}

WebAssetProvider::~WebAssetProvider() = default;

juce::File WebAssetProvider::locateAssetRoot()
{
   #if defined (LOOM_UI_DIST_DIR)
    // Baked in by CMake for a development build. A LOOM_SHIP build defines
    // neither override: the UI can call native functions, so a distributed
    // exe must not load one from a folder that happens to sit beside it.
    const juce::File fromSourceTree { juce::CharPointer_UTF8 (LOOM_UI_DIST_DIR) };

    if (fromSourceTree.isDirectory())
        return fromSourceTree;

    // A manual override next to the executable.
    const auto besideExe = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                               .getParentDirectory()
                               .getChildFile ("ui")
                               .getChildFile ("dist");

    if (besideExe.isDirectory())
        return besideExe;
   #endif

    return {};
}

juce::String WebAssetProvider::mimeTypeForFile (const juce::String& fileName)
{
    static const std::unordered_map<std::string, const char*> types
    {
        { "html",  "text/html"               },
        { "js",    "text/javascript"         },
        { "mjs",   "text/javascript"         },
        { "css",   "text/css"                },
        { "json",  "application/json"        },
        { "svg",   "image/svg+xml"           },
        { "png",   "image/png"               },
        { "jpg",   "image/jpeg"              },
        { "jpeg",  "image/jpeg"              },
        { "gif",   "image/gif"               },
        { "webp",  "image/webp"              },
        { "ico",   "image/vnd.microsoft.icon"},
        { "woff",  "font/woff"               },
        { "woff2", "font/woff2"              },
        { "ttf",   "font/ttf"                },
        { "otf",   "font/otf"                },
        { "wasm",  "application/wasm"        },
        { "map",   "application/json"        },
        { "txt",   "text/plain"              },
    };

    const auto name = fileName.fromLastOccurrenceOf ("/", false, false)
                              .fromLastOccurrenceOf ("\\", false, false);
    const auto extension = name.containsChar ('.') ? name.fromLastOccurrenceOf (".", false, false).toLowerCase()
                                                   : juce::String();

    if (const auto it = types.find (extension.toStdString()); it != types.end())
        return it->second;

    // DESIGN NOTE: an unknown type is served as an opaque download rather than
    // guessed at. Guessing risks the WebView refusing a script or stylesheet
    // for a MIME mismatch, which surfaces as a blank page with no obvious
    // cause — much harder to diagnose than a missing asset.
    return "application/octet-stream";
}

std::optional<juce::WebBrowserComponent::Resource>
WebAssetProvider::operator() (const juce::String& path) const
{
    if (! isValid())
        return std::nullopt;

    // Requests arrive as "/", "/assets/index-abc.js", possibly with a query
    // string or fragment attached. Keep only the path portion.
    auto relative = path.upToFirstOccurrenceOf ("?", false, false)
                        .upToFirstOccurrenceOf ("#", false, false);

    relative = juce::URL::removeEscapeChars (relative);

    while (relative.startsWithChar ('/'))
        relative = relative.substring (1);

    // "/" means the app entry point.
    if (relative.isEmpty())
        relative = "index.html";

    return embedded != nullptr ? serveFromEmbedded (relative, path)
                               : serveFromDirectory (relative, path);
}

std::optional<juce::WebBrowserComponent::Resource>
WebAssetProvider::findAsset (const juce::String& namePrefix, const juce::String& suffix) const
{
    const auto matches = [&] (const juce::String& name) { return name.startsWith (namePrefix) && name.endsWith (suffix); };

    if (root.isDirectory())
    {
        for (const auto& file : root.getChildFile ("assets").findChildFiles (juce::File::findFiles, false))
            if (matches (file.getFileName()))
                return (*this) ("/assets/" + file.getFileName());
    }
    else if (embedded != nullptr)
    {
        for (int i = 0; i < embedded->getNumEntries(); ++i)
        {
            const auto& entryName = embedded->getEntry (i)->filename;

            if (entryName.startsWith ("assets/") && matches (entryName.substring (7)))
                return (*this) ("/" + entryName);
        }
    }

    return std::nullopt;
}

std::optional<juce::WebBrowserComponent::Resource>
WebAssetProvider::serveFromDirectory (const juce::String& relative, const juce::String& path) const
{
    const auto requested = root.getChildFile (relative);

    // Reject anything that escapes the asset root — a request for
    // "/../../secrets.txt" resolves outside `root` and must not be served.
    if (! requested.isAChildOf (root))
    {
        juce::Logger::writeToLog ("WebAssetProvider: rejected out-of-root request: " + path);
        return std::nullopt;
    }

    if (! requested.existsAsFile())
    {
        // DESIGN NOTE: no SPA fallback to index.html. Loom's UI is a single
        // canvas with no client-side router, so a miss is a genuine bug (a
        // stale ui/dist, a bad asset path) and a 404 says so. Rewriting misses
        // to index.html would hide that behind a page that half-works.
        juce::Logger::writeToLog ("WebAssetProvider: 404 " + path);
        return std::nullopt;
    }

    juce::MemoryBlock contents;

    if (! requested.loadFileAsData (contents))
    {
        juce::Logger::writeToLog ("WebAssetProvider: failed to read " + requested.getFullPathName());
        return std::nullopt;
    }

    return juce::WebBrowserComponent::Resource { toBytes (contents), mimeTypeForFile (requested) };
}

std::optional<juce::WebBrowserComponent::Resource>
WebAssetProvider::serveFromEmbedded (const juce::String& relative, const juce::String& path) const
{
    // Entry names are exact archive paths ("assets/index-abc.js"), so a
    // "../" request simply matches nothing; there is no root to escape.
    const auto name  = relative.replaceCharacter ('\\', '/');
    const auto index = name.endsWithChar ('/') ? -1 : embedded->getIndexOfFileName (name);

    if (index < 0)
    {
        juce::Logger::writeToLog ("WebAssetProvider: 404 " + path);   // see serveFromDirectory's DESIGN NOTE
        return std::nullopt;
    }

    // ZipFile serialises access to its shared source stream internally.
    const std::unique_ptr<juce::InputStream> stream (embedded->createStreamForEntry (index));
    juce::MemoryBlock contents;

    const auto expected = (size_t) embedded->getEntry (index)->uncompressedSize;

    if (stream == nullptr || stream->readIntoMemoryBlock (contents) != expected)
    {
        juce::Logger::writeToLog ("WebAssetProvider: failed to inflate embedded " + name);
        return std::nullopt;
    }

    return juce::WebBrowserComponent::Resource { toBytes (contents), mimeTypeForFile (name) };
}

} // namespace loom
