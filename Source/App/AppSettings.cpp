#include "AppSettings.h"
#include <cmath>

namespace loom
{

namespace
{
    constexpr const char* pluginFolderTag = "PLUGIN_FOLDER";
    constexpr const char* fileFolderTag = "FILE_FOLDER";
    // Legacy tag: read, never written.
    constexpr const char* legacySampleFolderTag = "SAMPLE_FOLDER";
    constexpr const char* favoritePluginTag = "FAVORITE_PLUGIN";
    constexpr const char* favoriteSampleTag = "FAVORITE_SAMPLE";
    constexpr const char* recentProjectTag = "RECENT_PROJECT";
    constexpr const char* pathAttribute = "path";
    constexpr const char* idAttribute = "id";
    constexpr const char* meterIntensityAttribute = "meterIntensity";
    constexpr const char* audioDeviceTypeAttribute = "audioDeviceType";
    constexpr const char* audioOutputDeviceNameAttribute = "audioOutputDeviceName";
    constexpr const char* audioInputDeviceNameAttribute = "audioInputDeviceName";
    constexpr const char* audioSampleRateAttribute = "audioSampleRate";
    constexpr const char* audioBufferSizeAttribute = "audioBufferSize";
    constexpr const char* modulationBlockSizeAttribute = "modulationBlockSize";
    constexpr const char* audioThreadCountAttribute = "audioThreadCount";
    constexpr const char* defaultTempoAttribute = "defaultTempo";
    constexpr const char* autosaveEnabledAttribute = "autosaveEnabled";
    constexpr const char* defaultModulationUnipolarAttribute = "defaultModulationUnipolar";
    constexpr const char* autosaveIntervalMinutesAttribute = "autosaveIntervalMinutes";
    constexpr const char* debugLoggingEnabledAttribute = "debugLoggingEnabled";
    constexpr const char* debugInfoEnabledAttribute = "debugInfoEnabled";
    constexpr const char* controlApiEnabledAttribute = "controlApiEnabled";
    constexpr const char* legacyGraphRendererAttribute = "legacyGraphRenderer";
    constexpr const char* highPerformancePowerPlanEnabledAttribute = "highPerformancePowerPlanEnabled";
    constexpr const char* fileAssociationEnabledAttribute = "fileAssociationEnabled";
    constexpr const char* arrangementPanelHeightAttribute = "arrangementPanelHeight";
    constexpr const char* arrangementZoomAttribute = "arrangementZoom";
    constexpr const char* arrangementFullscreenAttribute = "arrangementFullscreen";
    constexpr const char* pageZoomAttribute = "pageZoom";
    constexpr const char* canvasGridVisibleAttribute = "canvasGridVisible";
    constexpr const char* minimapVisibleAttribute = "minimapVisible";
    constexpr const char* signalFieldEnabledAttribute = "signalFieldEnabled";
    constexpr const char* stillWhenZoomedOutAttribute = "stillWhenZoomedOut";
    constexpr const char* accentHueAttribute = "accentHue";
    constexpr const char* metronomeEnabledAttribute = "metronomeEnabled";
    constexpr const char* pluginFoldersSeededAttribute = "pluginFoldersSeeded";
    constexpr const char* powerSchemeToRestoreAttribute = "powerSchemeToRestore";
    constexpr const char* powerOverlayToRestoreAttribute = "powerOverlayToRestore";
    constexpr const char* midiInputDeviceIdentifierAttribute = "midiInputDeviceIdentifier";
    constexpr const char* syncSourceAttribute = "syncSource";
    constexpr const char* linkStartStopSyncAttribute = "linkStartStopSync";
    constexpr const char* midiClockInputIdentifierAttribute = "midiClockInputIdentifier";
}

AppSettings::AppSettings() : file (defaultSettingsFile())
{
    load();
}

AppSettings::AppSettings (juce::File customSettingsFile) : file (std::move (customSettingsFile))
{
    load();
}

juce::File AppSettings::defaultSettingsFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom")
        .getChildFile ("Settings.xml");
}

void AppSettings::load()
{
    if (! file.existsAsFile())
        return;

    auto xml = juce::parseXML (file);
    if (xml == nullptr)
        return;

    for (auto* child : xml->getChildWithTagNameIterator (pluginFolderTag))
        pluginFolders.add (child->getStringAttribute (pathAttribute));

    for (auto* child : xml->getChildWithTagNameIterator (fileFolderTag))
        fileFolders.add (child->getStringAttribute (pathAttribute));

    for (auto* child : xml->getChildWithTagNameIterator (legacySampleFolderTag))
        fileFolders.addIfNotAlreadyThere (child->getStringAttribute (pathAttribute));

    for (auto* child : xml->getChildWithTagNameIterator (favoritePluginTag))
        favoritePluginIds.add (child->getStringAttribute (idAttribute));

    for (auto* child : xml->getChildWithTagNameIterator (favoriteSampleTag))
        favoriteFilePaths.add (child->getStringAttribute (pathAttribute));

    for (auto* child : xml->getChildWithTagNameIterator (recentProjectTag))
        if (recentProjectPaths.size() < maxRecentProjects)
            recentProjectPaths.add (child->getStringAttribute (pathAttribute));

    // Missing attributes take the in-class default.
    // Clamp like the setters; files may be hand-edited.
    meterIntensity = juce::jlimit (0.0f, 2.0f, static_cast<float> (xml->getDoubleAttribute (meterIntensityAttribute, 1.0)));

    audioDeviceType = xml->getStringAttribute (audioDeviceTypeAttribute);
    audioOutputDeviceName = xml->getStringAttribute (audioOutputDeviceNameAttribute);
    audioInputDeviceName = xml->getStringAttribute (audioInputDeviceNameAttribute);
    audioSampleRate = xml->getDoubleAttribute (audioSampleRateAttribute, 0.0);
    audioBufferSize = xml->getIntAttribute (audioBufferSizeAttribute, 0);

    // Missing means 128, not 0, i.e. off.
    modulationBlockSize = xml->getIntAttribute (modulationBlockSizeAttribute, 128);
    modulationBlockSize = modulationBlockSize <= 0 ? 0 : juce::jlimit (32, 4096, modulationBlockSize);
    audioThreadCount = juce::jlimit (0, maxAudioThreadCount(), xml->getIntAttribute (audioThreadCountAttribute, 0));

    defaultTempo = juce::jlimit (20.0, 300.0, xml->getDoubleAttribute (defaultTempoAttribute, 120.0));
    autosaveEnabled = xml->getBoolAttribute (autosaveEnabledAttribute, false);
    defaultModulationUnipolar = xml->getBoolAttribute (defaultModulationUnipolarAttribute, false);
    autosaveIntervalMinutes = juce::jlimit (1, 60, xml->getIntAttribute (autosaveIntervalMinutesAttribute, 5));
    debugLoggingEnabled = xml->getBoolAttribute (debugLoggingEnabledAttribute, true);
    debugInfoEnabled = xml->getBoolAttribute (debugInfoEnabledAttribute, false);
    controlApiEnabled = xml->getBoolAttribute (controlApiEnabledAttribute, false);
    legacyGraphRenderer = xml->getBoolAttribute (legacyGraphRendererAttribute, false);
    highPerformancePowerPlanEnabled = xml->getBoolAttribute (highPerformancePowerPlanEnabledAttribute, true);
    fileAssociationEnabled = xml->getBoolAttribute (fileAssociationEnabledAttribute, true);
    powerSchemeToRestore = xml->getStringAttribute (powerSchemeToRestoreAttribute);
    powerOverlayToRestore = xml->getStringAttribute (powerOverlayToRestoreAttribute);

    midiInputDeviceIdentifier = xml->getStringAttribute (midiInputDeviceIdentifierAttribute);
    syncSource = xml->getStringAttribute (syncSourceAttribute, "internal");
    linkStartStopSync = xml->getBoolAttribute (linkStartStopSyncAttribute, true);
    midiClockInputIdentifier = xml->getStringAttribute (midiClockInputIdentifierAttribute);

    arrangementPanelHeight = juce::jlimit (120, 4000, xml->getIntAttribute (arrangementPanelHeightAttribute, 240));
    arrangementZoom = juce::jlimit (1.0 / 32.0, 64.0, xml->getDoubleAttribute (arrangementZoomAttribute, 1.0));
    arrangementFullscreen = xml->getBoolAttribute (arrangementFullscreenAttribute, false);

    pageZoom = juce::jlimit (minPageZoom, maxPageZoom, xml->getDoubleAttribute (pageZoomAttribute, 1.0));
    canvasGridVisible = xml->getBoolAttribute (canvasGridVisibleAttribute, true);
    minimapVisible = xml->getBoolAttribute (minimapVisibleAttribute, true);
    signalFieldEnabled = xml->getBoolAttribute (signalFieldEnabledAttribute, true);
    stillWhenZoomedOut = xml->getBoolAttribute (stillWhenZoomedOutAttribute, true);
    accentHue = wrapAccentHue (xml->getDoubleAttribute (accentHueAttribute, defaultAccentHue));
    metronomeEnabled = xml->getBoolAttribute (metronomeEnabledAttribute, false);
    pluginFoldersSeeded = xml->getBoolAttribute (pluginFoldersSeededAttribute, false);
}

void AppSettings::save() const
{
    juce::XmlElement root ("LoomSettings");

    for (const auto& folder : pluginFolders)
    {
        auto* child = root.createNewChildElement (pluginFolderTag);
        child->setAttribute (pathAttribute, folder);
    }

    for (const auto& folder : fileFolders)
    {
        auto* child = root.createNewChildElement (fileFolderTag);
        child->setAttribute (pathAttribute, folder);
    }

    for (const auto& id : favoritePluginIds)
    {
        auto* child = root.createNewChildElement (favoritePluginTag);
        child->setAttribute (idAttribute, id);
    }

    for (const auto& path : favoriteFilePaths)
    {
        auto* child = root.createNewChildElement (favoriteSampleTag);
        child->setAttribute (pathAttribute, path);
    }

    for (const auto& path : recentProjectPaths)
    {
        auto* child = root.createNewChildElement (recentProjectTag);
        child->setAttribute (pathAttribute, path);
    }

    root.setAttribute (meterIntensityAttribute, static_cast<double> (meterIntensity));

    root.setAttribute (audioDeviceTypeAttribute, audioDeviceType);
    root.setAttribute (audioOutputDeviceNameAttribute, audioOutputDeviceName);
    root.setAttribute (audioInputDeviceNameAttribute, audioInputDeviceName);
    root.setAttribute (audioSampleRateAttribute, audioSampleRate);
    root.setAttribute (audioBufferSizeAttribute, audioBufferSize);
    root.setAttribute (modulationBlockSizeAttribute, modulationBlockSize);
    root.setAttribute (audioThreadCountAttribute, audioThreadCount);

    root.setAttribute (defaultTempoAttribute, defaultTempo);
    root.setAttribute (autosaveEnabledAttribute, autosaveEnabled);
    root.setAttribute (defaultModulationUnipolarAttribute, defaultModulationUnipolar);
    root.setAttribute (autosaveIntervalMinutesAttribute, autosaveIntervalMinutes);
    root.setAttribute (debugLoggingEnabledAttribute, debugLoggingEnabled);
    root.setAttribute (debugInfoEnabledAttribute, debugInfoEnabled);
    root.setAttribute (controlApiEnabledAttribute, controlApiEnabled);
    root.setAttribute (legacyGraphRendererAttribute, legacyGraphRenderer);
    root.setAttribute (highPerformancePowerPlanEnabledAttribute, highPerformancePowerPlanEnabled);
    root.setAttribute (fileAssociationEnabledAttribute, fileAssociationEnabled);
    root.setAttribute (powerSchemeToRestoreAttribute, powerSchemeToRestore);
    root.setAttribute (powerOverlayToRestoreAttribute, powerOverlayToRestore);

    root.setAttribute (midiInputDeviceIdentifierAttribute, midiInputDeviceIdentifier);
    root.setAttribute (syncSourceAttribute, syncSource);
    root.setAttribute (linkStartStopSyncAttribute, linkStartStopSync);
    root.setAttribute (midiClockInputIdentifierAttribute, midiClockInputIdentifier);

    root.setAttribute (arrangementPanelHeightAttribute, arrangementPanelHeight);
    root.setAttribute (arrangementZoomAttribute, arrangementZoom);
    root.setAttribute (arrangementFullscreenAttribute, arrangementFullscreen);

    root.setAttribute (pageZoomAttribute, pageZoom);
    root.setAttribute (canvasGridVisibleAttribute, canvasGridVisible);
    root.setAttribute (minimapVisibleAttribute, minimapVisible);
    root.setAttribute (signalFieldEnabledAttribute, signalFieldEnabled);
    root.setAttribute (stillWhenZoomedOutAttribute, stillWhenZoomedOut);
    root.setAttribute (accentHueAttribute, accentHue);
    root.setAttribute (metronomeEnabledAttribute, metronomeEnabled);
    root.setAttribute (pluginFoldersSeededAttribute, pluginFoldersSeeded);

    file.getParentDirectory().createDirectory();
    root.writeTo (file);
}

void AppSettings::setPluginFolders (const juce::StringArray& folders)
{
    pluginFolders = folders;
    save();
}

void AppSettings::markPluginFoldersSeeded()
{
    pluginFoldersSeeded = true;
    save();
}

void AppSettings::setFileFolders (const juce::StringArray& folders)
{
    fileFolders = folders;
    save();
}

void AppSettings::setMeterIntensity (float value)
{
    meterIntensity = juce::jlimit (0.0f, 2.0f, value);
    save();
}

void AppSettings::setArrangementView (int panelHeight, double zoom, bool fullscreen)
{
    arrangementPanelHeight = juce::jlimit (120, 4000, panelHeight);
    arrangementZoom = juce::jlimit (1.0 / 32.0, 64.0, zoom);
    arrangementFullscreen = fullscreen;
    save();
}

void AppSettings::setPageZoom (double value)
{
    pageZoom = juce::jlimit (minPageZoom, maxPageZoom, value);
    save();
}

void AppSettings::setCanvasGridVisible (bool value)
{
    canvasGridVisible = value;
    save();
}

void AppSettings::setMinimapVisible (bool value)
{
    minimapVisible = value;
    save();
}

void AppSettings::setSignalFieldEnabled (bool value)
{
    signalFieldEnabled = value;
    save();
}

void AppSettings::setStillWhenZoomedOut (bool value)
{
    stillWhenZoomedOut = value;
    save();
}

double AppSettings::wrapAccentHue (double value) noexcept
{
    if (! std::isfinite (value))
        return defaultAccentHue;
    const auto wrapped = std::fmod (value, 360.0);
    return wrapped < 0.0 ? wrapped + 360.0 : wrapped;
}

void AppSettings::setAccentHue (double value)
{
    accentHue = wrapAccentHue (value);
    save();
}

void AppSettings::setMetronomeEnabled (bool value)
{
    metronomeEnabled = value;
    save();
}

void AppSettings::setPluginFavorite (const juce::String& pluginId, bool favorite)
{
    if (favorite)
        favoritePluginIds.addIfNotAlreadyThere (pluginId);
    else
        favoritePluginIds.removeString (pluginId);

    save();
}

void AppSettings::setFileFavorite (const juce::String& path, bool favorite)
{
    if (favorite)
        favoriteFilePaths.addIfNotAlreadyThere (path);
    else
        favoriteFilePaths.removeString (path);

    save();
}

void AppSettings::addRecentProject (const juce::String& path)
{
    // Windows paths are case-insensitive.
    recentProjectPaths.removeString (path, true);
    recentProjectPaths.insert (0, path);
    recentProjectPaths.removeRange (maxRecentProjects, recentProjectPaths.size());
    save();
}

void AppSettings::clearRecentProjects()
{
    recentProjectPaths.clear();
    save();
}

void AppSettings::setAudioDeviceType (const juce::String& value)
{
    audioDeviceType = value;
    save();
}

void AppSettings::setAudioOutputDeviceName (const juce::String& value)
{
    audioOutputDeviceName = value;
    save();
}

void AppSettings::setAudioInputDeviceName (const juce::String& value)
{
    audioInputDeviceName = value;
    save();
}

void AppSettings::setAudioSampleRate (double value)
{
    audioSampleRate = value;
    save();
}

void AppSettings::setAudioBufferSize (int value)
{
    audioBufferSize = value;
    save();
}

void AppSettings::setAudioThreadCount (int value)
{
    audioThreadCount = juce::jlimit (0, maxAudioThreadCount(), value);
    save();
}

int AppSettings::maxAudioThreadCount() noexcept
{
    return juce::jlimit (1, 64, juce::SystemStats::getNumCpus());
}

int AppSettings::resolveAudioThreadCount (int setting) noexcept
{
    if (setting <= 0)
        return juce::jlimit (1, 8, juce::SystemStats::getNumPhysicalCpus() - 1);
    return juce::jlimit (1, maxAudioThreadCount(), setting);
}

void AppSettings::setModulationBlockSize (int value)
{
    // 0 means off; other values are clamped.
    modulationBlockSize = value <= 0 ? 0 : juce::jlimit (32, 4096, value);
    save();
}

void AppSettings::setDefaultTempo (double value)
{
    defaultTempo = juce::jlimit (20.0, 300.0, value);
    save();
}

void AppSettings::setAutosaveEnabled (bool value)
{
    autosaveEnabled = value;
    save();
}

void AppSettings::setDefaultModulationUnipolar (bool value)
{
    defaultModulationUnipolar = value;
    save();
}

void AppSettings::setAutosaveIntervalMinutes (int value)
{
    autosaveIntervalMinutes = juce::jlimit (1, 60, value);
    save();
}

void AppSettings::setDebugLoggingEnabled (bool value)
{
    debugLoggingEnabled = value;
    save();
}

void AppSettings::setDebugInfoEnabled (bool value)
{
    debugInfoEnabled = value;
    save();
}

void AppSettings::setControlApiEnabled (bool value)
{
    controlApiEnabled = value;
    save();
}

void AppSettings::setLegacyGraphRendererEnabled (bool value)
{
    legacyGraphRenderer = value;
    save();
}

void AppSettings::setHighPerformancePowerPlanEnabled (bool value)
{
    highPerformancePowerPlanEnabled = value;
    save();
}

void AppSettings::setFileAssociationEnabled (bool value)
{
    fileAssociationEnabled = value;
    save();
}

void AppSettings::setPowerSchemeToRestore (const juce::String& value)
{
    powerSchemeToRestore = value;
    save();
}

void AppSettings::setPowerOverlayToRestore (const juce::String& value)
{
    powerOverlayToRestore = value;
    save();
}

void AppSettings::setMidiInputDeviceIdentifier (const juce::String& value)
{
    midiInputDeviceIdentifier = value;
    save();
}

void AppSettings::setSyncSource (const juce::String& value)
{
    syncSource = value;
    save();
}

void AppSettings::setLinkStartStopSync (bool value)
{
    linkStartStopSync = value;
    save();
}

void AppSettings::setMidiClockInputIdentifier (const juce::String& value)
{
    midiClockInputIdentifier = value;
    save();
}

} // namespace loom
