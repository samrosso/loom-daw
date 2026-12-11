#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

/**
    Per-machine app settings, unlike the per-project .loomproj.
    Lives in the user's application-data directory.
    Written through on every change, with no undo.
*/
class AppSettings
{
public:
    // userApplicationDataDirectory/Loom/Settings.xml.
    AppSettings();

    // For tests, which must never touch real user settings.
    explicit AppSettings (juce::File customSettingsFile);

    [[nodiscard]] juce::StringArray getPluginFolders() const { return pluginFolders; }

    // Writes to disk. PluginBridge triggers the rescan.
    void setPluginFolders (const juce::StringArray& folders);

    // Set once the standard plugin folders were added.
    // Later removals by the user then stick.
    [[nodiscard]] bool arePluginFoldersSeeded() const noexcept { return pluginFoldersSeeded; }
    void markPluginFoldersSeeded();

    // Folders for the Files tab and Sampler picker.
    [[nodiscard]] juce::StringArray getFileFolders() const { return fileFolders; }
    void setFileFolders (const juce::StringArray& folders);

    // Wire visualizer intensity, rendering only. Range [0, 2].
    [[nodiscard]] float getMeterIntensity() const noexcept { return meterIntensity; }
    void setMeterIntensity (float value);

    // Keyed by AvailablePluginInfo::identifier. Affects sort order only.
    [[nodiscard]] bool isPluginFavorite (const juce::String& pluginId) const { return favoritePluginIds.contains (pluginId); }
    [[nodiscard]] juce::StringArray getFavoritePluginIds() const { return favoritePluginIds; }
    void setPluginFavorite (const juce::String& pluginId, bool favorite);

    // Keyed by full path, files or folders.
    [[nodiscard]] bool isFileFavorite (const juce::String& path) const { return favoriteFilePaths.contains (path); }
    [[nodiscard]] juce::StringArray getFavoriteFilePaths() const { return favoriteFilePaths; }
    void setFileFavorite (const juce::String& path, bool favorite);

    // Full project paths, newest first.
    static constexpr int maxRecentProjects = 10;
    [[nodiscard]] juce::StringArray getRecentProjects() const { return recentProjectPaths; }
    void addRecentProject (const juce::String& path);
    void clearRecentProjects();

    // Audio output settings. Empty or 0 means unset:
    // keep JUCE's default. No validation here.
    [[nodiscard]] juce::String getAudioDeviceType() const { return audioDeviceType; }
    void setAudioDeviceType (const juce::String& value);

    [[nodiscard]] juce::String getAudioOutputDeviceName() const { return audioOutputDeviceName; }
    void setAudioOutputDeviceName (const juce::String& value);

    // Empty means no input device, the common case.
    [[nodiscard]] juce::String getAudioInputDeviceName() const { return audioInputDeviceName; }
    void setAudioInputDeviceName (const juce::String& value);

    [[nodiscard]] double getAudioSampleRate() const noexcept { return audioSampleRate; }
    void setAudioSampleRate (double value);

    [[nodiscard]] int getAudioBufferSize() const noexcept { return audioBufferSize; }
    void setAudioBufferSize (int value);

    // Render sub-block size, bounding modulation latency.
    // 0 is a deliberate off, not unset.
    // Other values clamp to [32, 4096].
    [[nodiscard]] int getModulationBlockSize() const noexcept { return modulationBlockSize; }
    void setModulationBlockSize (int value);

    // Total render threads, audio thread included.
    // 0 = Auto, 1 = Off, 2..N = fixed.
    [[nodiscard]] int getAudioThreadCount() const noexcept { return audioThreadCount; }
    void setAudioThreadCount (int value);

    // Auto is physical cores minus one, capped at 8.
    // Fixed counts clamp to logical cores. Always >= 1.
    [[nodiscard]] static int resolveAudioThreadCount (int setting) noexcept;
    [[nodiscard]] static int maxAudioThreadCount() noexcept;

    // Tempo for new projects, clamped like setTempo.
    [[nodiscard]] double getDefaultTempo() const noexcept { return defaultTempo; }
    void setDefaultTempo (double value);

    // Saves only when dirty and a project file exists.
    // Off by default, since it silently overwrites files.
    [[nodiscard]] bool isAutosaveEnabled() const noexcept { return autosaveEnabled; }
    void setAutosaveEnabled (bool value);

    // Polarity of new modulation cables. False is bipolar.
    [[nodiscard]] bool isDefaultModulationUnipolar() const noexcept { return defaultModulationUnipolar; }
    void setDefaultModulationUnipolar (bool value);

    // Whole minutes, clamped to [1, 60].
    [[nodiscard]] int getAutosaveIntervalMinutes() const noexcept { return autosaveIntervalMinutes; }
    void setAutosaveIntervalMinutes (int value);

    // Off skips creating the logger, for performance.
    // Some hot paths log every tick.
    [[nodiscard]] bool isDebugLoggingEnabled() const noexcept { return debugLoggingEnabled; }
    void setDebugLoggingEnabled (bool value);

    // Canvas debug overlay. Unmounted when off, so free.
    [[nodiscard]] bool isDebugInfoEnabled() const noexcept { return debugInfoEnabled; }
    void setDebugInfoEnabled (bool value);

    // Local Control API server. Off unless the user opts in.
    [[nodiscard]] bool isControlApiEnabled() const noexcept { return controlApiEnabled; }
    void setControlApiEnabled (bool value);

    // Fallback: render through juce::AudioProcessorGraph, single-threaded.
    [[nodiscard]] bool isLegacyGraphRendererEnabled() const noexcept { return legacyGraphRenderer; }
    void setLegacyGraphRendererEnabled (bool value);

    // Balanced power plan parks cores, causing dropouts.
    [[nodiscard]] bool isHighPerformancePowerPlanEnabled() const noexcept { return highPerformancePowerPlanEnabled; }
    void setHighPerformancePowerPlanEnabled (bool value);

    // Per-user .loomproj handler in HKCU.
    // Re-checked each launch, so moved exes re-point.
    [[nodiscard]] bool isFileAssociationEnabled() const noexcept { return fileAssociationEnabled; }
    void setFileAssociationEnabled (bool value);

    // Power scheme GUID to restore. Empty means unchanged.
    // Saved immediately, for recovery after a crash.
    [[nodiscard]] juce::String getPowerSchemeToRestore() const { return powerSchemeToRestore; }
    void setPowerSchemeToRestore (const juce::String& value);

    // The all-zero GUID is valid, meaning Balanced.
    [[nodiscard]] juce::String getPowerOverlayToRestore() const { return powerOverlayToRestore; }
    void setPowerOverlayToRestore (const juce::String& value);

    // Identifier of the single MIDI input to open.
    // Empty means unset. No existence check here.
    [[nodiscard]] juce::String getMidiInputDeviceIdentifier() const { return midiInputDeviceIdentifier; }
    void setMidiInputDeviceIdentifier (const juce::String& value);

    // "internal", "link" or "midiClock"; else internal.
    // The clock input is separate from controller input.
    [[nodiscard]] juce::String getSyncSource() const { return syncSource; }
    void setSyncSource (const juce::String& value);
    [[nodiscard]] bool isLinkStartStopSync() const noexcept { return linkStartStopSync; }
    void setLinkStartStopSync (bool value);
    [[nodiscard]] juce::String getMidiClockInputIdentifier() const { return midiClockInputIdentifier; }
    void setMidiClockInputIdentifier (const juce::String& value);

    // Arrangement view, kept per machine. One setter
    // so a change writes the file once.
    // Clamps match store.ts.
    [[nodiscard]] int getArrangementPanelHeight() const noexcept { return arrangementPanelHeight; }
    [[nodiscard]] double getArrangementZoom() const noexcept { return arrangementZoom; }
    [[nodiscard]] bool isArrangementFullscreen() const noexcept { return arrangementFullscreen; }
    void setArrangementView (int panelHeight, double zoom, bool fullscreen);

    // Settings > Visual. pageZoom zooms the whole WebView2,
    // via a local JUCE patch. Clamped to [0.5, 2.0].
    [[nodiscard]] double getPageZoom() const noexcept { return pageZoom; }
    void setPageZoom (double value);
    [[nodiscard]] bool isCanvasGridVisible() const noexcept { return canvasGridVisible; }
    void setCanvasGridVisible (bool value);
    [[nodiscard]] bool isMinimapVisible() const noexcept { return minimapVisible; }
    void setMinimapVisible (bool value);
    [[nodiscard]] bool isSignalFieldEnabled() const noexcept { return signalFieldEnabled; }
    void setSignalFieldEnabled (bool value);
    // Freezes live node visuals when zoomed out.
    [[nodiscard]] bool isStillWhenZoomedOut() const noexcept { return stillWhenZoomedOut; }
    void setStillWhenZoomedOut (bool value);

    // Accent OKLCH hue, degrees [0, 360). 163 is emerald.
    // Lightness and chroma stay fixed in the UI.
    static constexpr double defaultAccentHue = 163.0;
    [[nodiscard]] double getAccentHue() const noexcept { return accentHue; }
    void setAccentHue (double value);
    [[nodiscard]] static double wrapAccentHue (double value) noexcept;

    // Metronome toggle. A working preference, so per machine.
    [[nodiscard]] bool isMetronomeEnabled() const noexcept { return metronomeEnabled; }
    void setMetronomeEnabled (bool value);

    static constexpr double minPageZoom = 0.5;
    static constexpr double maxPageZoom = 2.0;

private:
    const juce::File file;
    juce::StringArray pluginFolders;
    bool pluginFoldersSeeded = false;
    juce::StringArray fileFolders;
    float meterIntensity = 1.0f;
    juce::StringArray favoritePluginIds;
    juce::StringArray favoriteFilePaths;
    juce::StringArray recentProjectPaths;
    juce::String audioDeviceType;
    juce::String audioOutputDeviceName;
    juce::String audioInputDeviceName;
    double audioSampleRate = 0.0;
    int audioBufferSize = 0;
    int modulationBlockSize = 128;   // 0 = off, see getModulationBlockSize.
    int audioThreadCount = 0;        // 0 = Auto, see getAudioThreadCount.
    double defaultTempo = 120.0;
    bool autosaveEnabled = false;
    bool defaultModulationUnipolar = false;
    int autosaveIntervalMinutes = 5;
    bool debugLoggingEnabled = true;
    bool debugInfoEnabled = false;
    bool controlApiEnabled = false;
    bool legacyGraphRenderer = false;
    bool highPerformancePowerPlanEnabled = true;
    bool fileAssociationEnabled = true;
    juce::String powerSchemeToRestore;
    juce::String powerOverlayToRestore;
    juce::String midiInputDeviceIdentifier;
    juce::String syncSource { "internal" };
    bool linkStartStopSync = true;
    juce::String midiClockInputIdentifier;
    int arrangementPanelHeight = 240;
    double arrangementZoom = 1.0;
    bool arrangementFullscreen = false;
    double pageZoom = 1.0;
    bool canvasGridVisible = true;
    bool minimapVisible = true;
    bool signalFieldEnabled = true;
    bool stillWhenZoomedOut = true;
    double accentHue = defaultAccentHue;
    bool metronomeEnabled = false;

    [[nodiscard]] static juce::File defaultSettingsFile();
    void load();
    void save() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AppSettings)
};

} // namespace loom
