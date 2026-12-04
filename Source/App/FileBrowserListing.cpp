#include "FileBrowserListing.h"

#include <algorithm>
#include <optional>
#include <set>

namespace loom
{

namespace
{
    void sortEntries (std::vector<FileBrowserEntry>& entries)
    {
        std::sort (entries.begin(), entries.end(), [] (const FileBrowserEntry& a, const FileBrowserEntry& b)
        {
            if (a.isDirectory != b.isDirectory)
                return a.isDirectory;   // directories first

            return a.name.compareIgnoreCase (b.name) < 0;
        });
    }

    std::optional<FileBrowserKind> classifyFile (const juce::File& file)
    {
        const auto extension = file.getFileExtension().toLowerCase();

        if (extension == ".wav" || extension == ".aiff" || extension == ".aif" || extension == ".flac"
            || extension == ".ogg" || extension == ".mp3")
            return FileBrowserKind::Audio;

        if (extension == ".mid" || extension == ".midi")
            return FileBrowserKind::Midi;

        if (extension == ".loomproj")
            return FileBrowserKind::Project;

        if (extension == ".loompreset")
            return FileBrowserKind::Preset;

        return std::nullopt;
    }

    bool isKept (FileBrowserKind kind, FileBrowserFilter filter)
    {
        return filter == FileBrowserFilter::Usable || kind == FileBrowserKind::Audio;
    }

    FileBrowserEntry folderEntry (const juce::File& dir)
    {
        return { dir.getFileName(), dir.getFullPathName(), true, FileBrowserKind::Folder };
    }

    FileBrowserEntry fileEntry (const juce::File& file, FileBrowserKind kind)
    {
        return { file.getFileName(), file.getFullPathName(), false, kind };
    }

    constexpr int folderWalkFlags = juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles;
}

std::vector<FileBrowserEntry> listFolderContents (const juce::File& dir, FileBrowserFilter filter)
{
    std::vector<FileBrowserEntry> entries;
    if (! dir.isDirectory())
        return entries;

    for (const auto& child : juce::RangedDirectoryIterator (dir, false, "*", folderWalkFlags))
    {
        const auto file = child.getFile();

        if (child.isDirectory())
            entries.push_back (folderEntry (file));
        else if (const auto kind = classifyFile (file); kind.has_value() && isKept (*kind, filter))
            entries.push_back (fileEntry (file, *kind));
    }

    sortEntries (entries);
    return entries;
}

std::vector<FileBrowserEntry> listConfiguredRoots (const juce::StringArray& folders)
{
    std::vector<FileBrowserEntry> entries;

    for (const auto& folder : folders)
    {
        const juce::File dir (folder);
        if (dir.isDirectory())
            entries.push_back (folderEntry (dir));
    }

    sortEntries (entries);
    return entries;
}

std::vector<FileBrowserEntry> listFavoriteEntries (const juce::StringArray& favoritePaths, FileBrowserFilter filter)
{
    std::vector<FileBrowserEntry> entries;

    for (const auto& path : favoritePaths)
    {
        const juce::File file (path);

        if (file.isDirectory())
            entries.push_back (folderEntry (file));
        else if (const auto kind = classifyFile (file); file.existsAsFile() && kind.has_value() && isKept (*kind, filter))
            entries.push_back (fileEntry (file, *kind));
    }

    sortEntries (entries);
    return entries;
}

FileSearchResult searchFolders (const juce::StringArray& roots, const juce::String& query, int maxResults,
                                const std::function<bool()>& shouldCancel)
{
    FileSearchResult result;

    juce::StringArray words;
    words.addTokens (query, " \t", {});
    words.removeEmptyStrings();
    if (words.isEmpty())
        return result;

    const auto matches = [&words] (const juce::String& name)
    {
        return std::all_of (words.begin(), words.end(),
                            [&name] (const juce::String& word) { return name.containsIgnoreCase (word); });
    };

    std::set<juce::String> seen;

    for (const auto& root : roots)
    {
        const juce::File dir (root);
        if (! dir.isDirectory())
            continue;

        // noCycles: a junction looping back on itself must not walk forever.
        for (const auto& child : juce::RangedDirectoryIterator (dir, true, "*", folderWalkFlags,
                                                                juce::File::FollowSymlinks::noCycles))
        {
            if (shouldCancel && shouldCancel())
            {
                result.cancelled = true;
                sortEntries (result.entries);
                return result;
            }

            const auto file = child.getFile();
            if (! matches (file.getFileName()))
                continue;

            std::optional<FileBrowserEntry> entry;
            if (child.isDirectory())
                entry = folderEntry (file);
            else if (const auto kind = classifyFile (file); kind.has_value())
                entry = fileEntry (file, *kind);

            if (! entry.has_value() || ! seen.insert (entry->path).second)
                continue;

            if ((int) result.entries.size() >= maxResults)
            {
                result.truncated = true;
                sortEntries (result.entries);
                return result;
            }

            result.entries.push_back (std::move (*entry));
        }
    }

    sortEntries (result.entries);
    return result;
}

} // namespace loom
