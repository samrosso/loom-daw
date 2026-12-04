#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Hosts CLAP plugins as a juce::AudioPluginFormat.

    DESIGN NOTE: hand-rolled against clap-headers.
    juce_clap_hosting was alpha and lacked parameters and GUI.

    Modelled on JUCE's LADSPAPluginFormatHeadless.
    Instance, parameter and editor classes stay private.
*/
class ClapPluginFormat final : public juce::AudioPluginFormat
{
public:
    ClapPluginFormat() = default;

    juce::String getName() const override { return "CLAP"; }

    void findAllTypesForFile (juce::OwnedArray<juce::PluginDescription>& results,
                              const juce::String& fileOrIdentifier) override;

    bool fileMightContainThisPluginType (const juce::String& fileOrIdentifier) override;
    juce::String getNameOfPluginFromIdentifier (const juce::String& fileOrIdentifier) override;
    bool pluginNeedsRescanning (const juce::PluginDescription&) override;
    bool doesPluginStillExist (const juce::PluginDescription&) override;
    bool canScanForPlugins() const override { return true; }
    bool isTrivialToScan() const override { return false; }   // scanning loads a DSO

    juce::StringArray searchPathsForPlugins (const juce::FileSearchPath& directoriesToSearch,
                                             bool recursive, bool allowAsync = false) override;
    juce::FileSearchPath getDefaultLocationsToSearch() override;

    bool requiresUnblockedMessageThreadDuringCreation (const juce::PluginDescription&) const override { return false; }

protected:
    void createPluginInstance (const juce::PluginDescription&, double initialSampleRate,
                               int initialBufferSize, PluginCreationCallback) override;

private:
    // Not static: calls the virtual fileMightContainThisPluginType().
    void recursiveFileSearch (juce::StringArray& results, const juce::File& dir, bool recursive);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginFormat)
};

} // namespace loom
