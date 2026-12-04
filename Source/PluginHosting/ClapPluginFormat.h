#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    Hosts CLAP plugins as a juce::AudioPluginFormat, alongside the built-in
    VST3PluginFormat PluginHost already registers — M7, §2.2/§7.

    DESIGN NOTE (§2.2 decision, resolved before writing any of this): the
    guide names two options — the unofficial `juce_clap_hosting` module, or a
    hand-rolled AudioPluginFormat against clap-headers. Checked the module
    before choosing: github.com/jatinchowdhury18/juce_clap_hosting is the
    project the guide's description matches ("openly alpha-quality"), but its
    own README calls it "super-alpha", its last commit is from 2022 (6 commits
    total, single day), and its TODO list explicitly includes parameter
    handling and GUI implementation as unimplemented — the two things M7's
    acceptance criteria requires ("same macro strip, same Edit button
    behavior"). It cannot meet this milestone's acceptance criteria as it
    stands, so this hand-rolls a wrapper against free-audio/clap
    (ThirdParty/clap, MIT, actively released) instead, exactly as §2.2
    anticipated as the fallback.

    Modelled on JUCE's own LADSPAPluginFormatHeadless (juce_audio_processors_
    headless/format_types) — the closest built-in precedent for "one plugin
    (or a small indexed set of them) per shared-library file, no bundle
    structure" that CLAP also has. ClapPluginInstance, ClapParameter and
    ClapPluginEditor are private to ClapPluginFormat.cpp, the same way
    LADSPAPluginInstance is private to its .cpp — nothing outside this format
    needs to know a plugin came from CLAP rather than VST3: PluginGuiManager
    and PluginEditorWindow already only need a juce::AudioProcessor* /
    AudioProcessorEditor*, and ProjectController::buildPluginDescriptor
    already builds its ports/params from the generic AudioPluginInstance
    interface. That's the actual mechanism behind M7's "no format-specific
    special-casing visible in the UI" acceptance criterion — it was already
    true by construction once VST3 hosting was built format-generically in
    M5, CLAP just needs to be a second AudioPluginFormat that plays by the
    same rules.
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
    bool isTrivialToScan() const override { return false; }   // loads a DSO to scan - not free

    juce::StringArray searchPathsForPlugins (const juce::FileSearchPath& directoriesToSearch,
                                             bool recursive, bool allowAsync = false) override;
    juce::FileSearchPath getDefaultLocationsToSearch() override;

    bool requiresUnblockedMessageThreadDuringCreation (const juce::PluginDescription&) const override { return false; }

protected:
    void createPluginInstance (const juce::PluginDescription&, double initialSampleRate,
                               int initialBufferSize, PluginCreationCallback) override;

private:
    // Not static: calls the non-static fileMightContainThisPluginType()
    // override below (a plain virtual, since it overrides JUCE's base class
    // method of the same name).
    void recursiveFileSearch (juce::StringArray& results, const juce::File& dir, bool recursive);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ClapPluginFormat)
};

} // namespace loom
