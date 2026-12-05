#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

// What a file becomes when dropped on the canvas.
// Decided by extension alone, never by opening it.
// Exception: presetFileIsGroup() reads the root tag.
enum class FileBrowserKind
{
    Folder,
    Audio,    // ProjectController::sampleFormatManager's extensions.
    Midi,     // a Standard MIDI File, drops as a Piano Roll.
    Project,  // a .loomproj, unfolds to its nodes.
    Preset,   // a .loompreset, drops as its node or group.
};

// Which files a listing keeps. Folders are always listed either way.
enum class FileBrowserFilter
{
    Usable,     // every FileBrowserKind, for the Files tab.
    AudioOnly,  // for the Sampler's picker.
};

// One subfolder or file. `path` is the full path.
struct FileBrowserEntry
{
    juce::String name;
    juce::String path;
    bool isDirectory = false;
    FileBrowserKind kind = FileBrowserKind::Folder;
};

// One level, no recursion. All subfolders are listed.
// Skips hidden entries. Folders first, then alphabetical.
// Empty if `dir` isn't a readable directory.
[[nodiscard]] std::vector<FileBrowserEntry> listFolderContents (const juce::File& dir,
                                                                FileBrowserFilter filter = FileBrowserFilter::Usable);

// Virtual root: configured folders that still exist.
// Missing ones are silently skipped. Sorted alphabetically.
[[nodiscard]] std::vector<FileBrowserEntry> listConfiguredRoots (const juce::StringArray& folders);

// Virtual "Favorites" folder path. Can't collide with
// any real Windows path.
constexpr const char* favoritesFolderPath = "favorites://";

// Starred paths that still exist and pass `filter`.
// Folders are browsed via their real path.
[[nodiscard]] std::vector<FileBrowserEntry> listFavoriteEntries (const juce::StringArray& favoritePaths,
                                                                 FileBrowserFilter filter = FileBrowserFilter::Usable);

struct FileSearchResult
{
    std::vector<FileBrowserEntry> entries;  // same order as a listing.
    bool truncated = false;                 // stopped at maxResults, more may exist.
    bool cancelled = false;                 // entries are partial.
};

// Recursive search, so run it off the message thread.
// Names must hold every query word, any order.
// Case-insensitive. Overlapping roots report once.
// shouldCancel is polled per entry.
[[nodiscard]] FileSearchResult searchFolders (const juce::StringArray& roots, const juce::String& query, int maxResults,
                                              const std::function<bool()>& shouldCancel = {});

} // namespace loom
