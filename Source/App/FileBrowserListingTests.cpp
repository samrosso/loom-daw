#include "FileBrowserListing.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>

namespace loom
{

namespace
{
    struct TempDirectory
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomFileBrowserListingTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempDirectory() { dir.createDirectory(); }
        ~TempDirectory() { dir.deleteRecursively(); }
    };

    // Same writeConstantWavFile precedent ProjectControllerTests.cpp
    // already established — a tiny but real, readable WAV file, not just a
    // renamed empty file.
    void writeWavFile (const juce::File& file, int lengthSamples = 100)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        const auto options = juce::AudioFormatWriterOptions{}
                                  .withSampleRate (44100.0)
                                  .withNumChannels (1)
                                  .withBitsPerSample (16);
        auto writer = format.createWriterFor (stream, options);
        jassert (writer != nullptr);

        juce::AudioBuffer<float> buffer (1, lengthSamples);
        buffer.clear();
        writer->writeFromAudioSampleBuffer (buffer, 0, lengthSamples);
    }

    bool containsNamed (const std::vector<FileBrowserEntry>& entries, const juce::String& name)
    {
        return std::any_of (entries.begin(), entries.end(),
                             [&] (const FileBrowserEntry& e) { return e.name == name; });
    }
}

/**
    On-demand directory listing backing the Files tab and the Sampler node's
    picker popover.
    One level at a time, per the user's explicit request: nothing is
    pre-scanned, a folder's contents are read only when the user navigates
    into it.
*/
class FileBrowserListingTests final : public juce::UnitTest
{
public:
    FileBrowserListingTests() : juce::UnitTest ("FileBrowserListing", "Loom") {}

    void runTest() override
    {
        beginTest ("listFolderContents lists immediate subfolders and audio files, not recursively, "
                   "ignoring files nothing can use");
        runContentsTest();

        beginTest ("AudioOnly keeps audio files and folders, the Sampler picker's listing");
        runAudioOnlyFilterTest();

        beginTest ("listFavoriteEntries lists starred files and folders alike, skipping any that no longer exist");
        runFavoriteEntriesTest();

        beginTest ("searchFolders matches every word at any depth, folders included, unusable files never");
        runSearchMatchesTest();

        beginTest ("searchFolders stops at maxResults and says so");
        runSearchTruncatesTest();

    }

private:
    void runContentsTest()
    {
        TempDirectory root;
        const auto subfolder = root.dir.getChildFile ("SubPack");
        subfolder.createDirectory();

        writeWavFile (root.dir.getChildFile ("kick.wav"));
        writeWavFile (subfolder.getChildFile ("snare.wav"));
        root.dir.getChildFile ("readme.txt").replaceWithText ("not a sample");

        const auto entries = listFolderContents (root.dir);

        expect (containsNamed (entries, "SubPack"), "the subfolder should be listed");
        expect (containsNamed (entries, "kick.wav"), "the top-level WAV should be listed");
        expect (! containsNamed (entries, "snare.wav"),
                "a file inside a subfolder must not appear one level up - this is not recursive");
        expect (! containsNamed (entries, "readme.txt"), "a non-audio extension must never be listed");

        // Directories sort before files.
        expect (! entries.empty() && entries.front().isDirectory,
                "the subfolder entry should sort ahead of any file entry");
    }

    void runAudioOnlyFilterTest()
    {
        TempDirectory root;
        root.dir.getChildFile ("SubPack").createDirectory();
        root.dir.getChildFile ("groove.mid").replaceWithText ("x");
        root.dir.getChildFile ("song.loomproj").replaceWithText ("x");
        writeWavFile (root.dir.getChildFile ("kick.wav"));

        const auto entries = listFolderContents (root.dir, FileBrowserFilter::AudioOnly);
        expectEquals ((int) entries.size(), 2);
        expect (containsNamed (entries, "SubPack"));
        expect (containsNamed (entries, "kick.wav"));
    }

    void runFavoriteEntriesTest()
    {
        TempDirectory root;
        const auto subfolder = root.dir.getChildFile ("SubPack");
        subfolder.createDirectory();
        writeWavFile (root.dir.getChildFile ("kick.wav"));

        const auto missingPath = root.dir.getChildFile ("gone.wav").getFullPathName();

        const auto entries = listFavoriteEntries ({ root.dir.getChildFile ("kick.wav").getFullPathName(),
                                                            subfolder.getFullPathName(), missingPath });

        expectEquals ((int) entries.size(), 2, "a starred path that no longer exists on disk should be skipped");
        expect (containsNamed (entries, "kick.wav"), "a starred file should be listed");
        expect (containsNamed (entries, "SubPack"), "a starred folder should be listed too, not just files");
    }

    void runSearchMatchesTest()
    {
        TempDirectory root;
        const auto deep = root.dir.getChildFile ("Drums").getChildFile ("808 Kits");
        deep.createDirectory();
        writeWavFile (deep.getChildFile ("Kick 808 Long.wav"));
        writeWavFile (deep.getChildFile ("Snare 808.wav"));
        deep.getChildFile ("kick 808 notes.txt").replaceWithText ("x");

        const auto files = searchFolders ({ root.dir.getFullPathName() }, "808 KICK", 100);
        expectEquals ((int) files.entries.size(), 1, "every word must match, in any order and any case");
        expect (containsNamed (files.entries, "Kick 808 Long.wav"));
        expect (! files.truncated);

        const auto folders = searchFolders ({ root.dir.getFullPathName() }, "kits", 100);
        expect (containsNamed (folders.entries, "808 Kits"), "a folder name matches too");
    }

    void runSearchTruncatesTest()
    {
        TempDirectory root;
        for (int i = 0; i < 5; ++i)
            root.dir.getChildFile ("take " + juce::String (i) + ".mid").replaceWithText ("x");

        const auto capped = searchFolders ({ root.dir.getFullPathName() }, "take", 3);
        expectEquals ((int) capped.entries.size(), 3);
        expect (capped.truncated);

        const auto exact = searchFolders ({ root.dir.getFullPathName() }, "take", 5);
        expectEquals ((int) exact.entries.size(), 5);
        expect (! exact.truncated, "exactly maxResults matches is not truncated");
    }

};

static FileBrowserListingTests fileBrowserListingTests;

} // namespace loom
