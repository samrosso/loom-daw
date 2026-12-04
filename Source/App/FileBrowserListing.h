#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// What a browsed file can become when dropped on the canvas. Decided from
// its extension alone: the browser lists on demand and never opens a file
// just to classify it. See presetFileIsGroup() (PresetListing.h) for the one
// exception, a preset's own root tag.
enum class FileBrowserKind
{
    Folder,
    Audio,    // the extensions ProjectController::sampleFormatManager registers
    Midi,     // a Standard MIDI File, drops as a Piano Roll
    Project,  // a .loomproj, unfolds to its own nodes (ProjectFileContents.h)
    Preset,   // a .loompreset, drops as the node or group it captured
};

// Which files a listing keeps. Folders are always listed either way.
enum class FileBrowserFilter
{
    Usable,     // everything FileBrowserKind names: the sidebar's Files tab
    AudioOnly,  // audio alone: the Sampler node's picker
};

// One entry in a directory listing: either a subfolder to browse into or a
// file to preview/drop. `path` is the full filesystem path.
struct FileBrowserEntry
{
    juce::String name;
    juce::String path;
    bool isDirectory = false;
    FileBrowserKind kind = FileBrowserKind::Folder;
};

// Lists the immediate contents of `dir`, one level deep, no recursion.
// Every subfolder is listed whether or not it holds a usable file: the
// browser reads on demand as the user unfolds it, so there is no upfront
// sweep to know that. Hidden entries are skipped. Sorted folders first, then
// files, each alphabetically case-insensitive. Returns empty for a path that
// isn't a real, readable directory.
[[nodiscard]] std::vector<FileBrowserEntry> listFolderContents (const juce::File& dir,
                                                                FileBrowserFilter filter = FileBrowserFilter::Usable);

// The browser's virtual "root" listing: one folder entry per configured
// folder from Settings' "Files" tab that still exists on disk. A folder the
// user removed or renamed since configuring it is silently skipped, not
// shown as an error, per this codebase's reject-silently convention. Sorted
// alphabetically.
[[nodiscard]] std::vector<FileBrowserEntry> listConfiguredRoots (const juce::StringArray& folders);

// The path FilesBridge::handleListFileFolder recognizes as a request for
// the browser's virtual "Favorites" folder rather than a real directory.
// See listFavoriteEntries below. No Windows drive letter or UNC prefix can
// produce this string, so it can never collide with a real folder or file
// the user configured or starred.
constexpr const char* favoritesFolderPath = "favorites://";

// Builds the browser's virtual "Favorites" folder contents: one entry per
// starred path from AppSettings::getFavoriteFilePaths() that still exists on
// disk, file or folder alike, and that `filter` keeps. A starred item since
// moved or deleted is silently dropped, per the reject-silently convention.
// A folder entry found here is browsed via its own real path through
// listFolderContents; this function only decides membership, not how a
// folder is browsed. Sorted alphabetically, folders first.
[[nodiscard]] std::vector<FileBrowserEntry> listFavoriteEntries (const juce::StringArray& favoritePaths,
                                                                 FileBrowserFilter filter = FileBrowserFilter::Usable);

struct FileSearchResult
{
    std::vector<FileBrowserEntry> entries;  // same order as a listing
    bool truncated = false;                 // stopped at maxResults, more may exist
    bool cancelled = false;                 // shouldCancel stopped it, entries are partial
};

// Recursive name search under `roots`: unlike every listing above this one
// does walk the disk, so it is the only function here that must run off the
// message thread (FilesBridge's fileBrowserPool). An entry matches when its
// name holds every whitespace-separated word of `query`, in any order,
// case-insensitively, the way a search of a sample library is usually typed
// ("kick 808"). Folders match too, usable files only. A path reached through
// two overlapping roots is reported once. shouldCancel is polled per entry.
[[nodiscard]] FileSearchResult searchFolders (const juce::StringArray& roots, const juce::String& query, int maxResults,
                                              const std::function<bool()>& shouldCancel = {});

} // namespace loom
