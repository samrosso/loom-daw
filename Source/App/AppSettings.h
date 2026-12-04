#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

/**
    Machine-level app settings: the folders scanned for installed VST3/CLAP
    plugins (§8, M10 polish) and, separately, the folders the sidebar's Files
    tab and the Sampler node's picker browse (FileBrowserListing.h). Separate from
    ProjectState: those settings persist per-project in a .loomproj file;
    this persists per-machine, the way any DAW's global Preferences do, so
    it lives in the user's application-data directory.

    Loaded once at MainComponent construction and written through
    immediately on every change. Editing from the Settings panel is a rare,
    user-driven action, not a hot path worth batching or an undo step worth
    wiring into ProjectState's UndoManager.
*/
class AppSettings
{
public:
    // Real per-machine location: userApplicationDataDirectory/Loom/Settings.xml.
    AppSettings();

    // For tests. Round-tripping through the real per-machine settings file
    // would read and clobber whatever this dev machine's user has
    // configured, the same hazard ProjectPersistenceTests.cpp's
    // TempProjectFile avoids for project files. Production code never calls
    // this overload.
    explicit AppSettings (juce::File customSettingsFile);

    [[nodiscard]] juce::StringArray getPluginFolders() const { return pluginFolders; }

    // Replaces the folder list and writes it to disk immediately. Does not
    // trigger a rescan: that's PluginBridge's job, since it owns the
    // PluginDirectoryScanner. Same "persist the fact, let the owner decide
    // what to do about it" split as elsewhere in this codebase.
    void setPluginFolders (const juce::StringArray& folders);

    // Same shape as pluginFolders/setPluginFolders, for the folders the
    // Files tab and the Sampler node's picker browse on demand (see
    // FileBrowserListing.h). Unlike the plugin scanner, no rescan to
    // trigger: there's no background sweep at all.
    [[nodiscard]] juce::StringArray getFileFolders() const { return fileFolders; }
    void setFileFolders (const juce::StringArray& folders);

    // The canvas wire visualizer's intensity multiplier: a pure rendering
    // scalar the frontend applies to LevelTapProcessor's level before
    // mapping it to strokeWidth/glow (LevelEdge.tsx). Never touches the
    // metering math, GraphModel, or the audio thread. Persisted here so it
    // survives a relaunch, like every other Settings-panel value. Default
    // 1.0; range [0, 2] lets the user turn it off or double it.
    [[nodiscard]] float getMeterIntensity() const noexcept { return meterIntensity; }
    void setMeterIntensity (float value);

    // Favorites: a plugin identifier the user starred in the plugin picker.
    // This is AvailablePluginInfo::identifier, the same string
    // NodeDescriptor::pluginIdentifier stores once instantiated. Purely a
    // display-ordering preference: favorited plugins sort first wherever the
    // catalogue is listed (see PluginBridge::handleGetAvailablePlugins);
    // scanning and instantiation ignore this flag.
    [[nodiscard]] bool isPluginFavorite (const juce::String& pluginId) const { return favoritePluginIds.contains (pluginId); }
    [[nodiscard]] juce::StringArray getFavoritePluginIds() const { return favoritePluginIds; }
    void setPluginFavorite (const juce::String& pluginId, bool favorite);

    // Same idea for the file browser, keyed by a file's or folder's full
    // path; either can be starred. See
    // FileBrowserListing.h's listFavoriteEntries for how this list
    // backs the picker's virtual "Favorites" folder.
    [[nodiscard]] bool isFileFavorite (const juce::String& path) const { return favoriteFilePaths.contains (path); }
    [[nodiscard]] juce::StringArray getFavoriteFilePaths() const { return favoriteFilePaths; }
    void setFileFavorite (const juce::String& path, bool favorite);

    // Audio output/driver settings: the AudioDeviceManager device type
    // (e.g. "Windows Audio", "DirectSound", "ASIO"), the chosen output/input
    // device name within that type, sample rate, and buffer size. Empty
    // string / 0 means "unset": MainComponent falls back to JUCE's own
    // default-device selection rather than treating these as invalid. Same
    // "persist the fact, let the owner decide" split as
    // pluginFolders/setPluginFolders; no clamping or device-existence
    // validation happens here.
    [[nodiscard]] juce::String getAudioDeviceType() const { return audioDeviceType; }
    void setAudioDeviceType (const juce::String& value);

    [[nodiscard]] juce::String getAudioOutputDeviceName() const { return audioOutputDeviceName; }
    void setAudioOutputDeviceName (const juce::String& value);

    // Empty means "no input device", the common case: only Hardware Input
    // nodes read it, so it is not a missing-value fallback.
    [[nodiscard]] juce::String getAudioInputDeviceName() const { return audioInputDeviceName; }
    void setAudioInputDeviceName (const juce::String& value);

    [[nodiscard]] double getAudioSampleRate() const noexcept { return audioSampleRate; }
    void setAudioSampleRate (double value);

    [[nodiscard]] int getAudioBufferSize() const noexcept { return audioBufferSize; }
    void setAudioBufferSize (int value);

    // The sub-block size LoomAudioEngine renders in, per device callback,
    // to bound Control-rate modulation latency independently of the audio
    // device's buffer size. 0 means "off, one render pass per callback", a
    // deliberate user choice, unlike audioSampleRate/audioBufferSize above
    // where 0 means "unset, keep the device default". Any other value is
    // clamped to [32, 4096].
    [[nodiscard]] int getModulationBlockSize() const noexcept { return modulationBlockSize; }
    void setModulationBlockSize (int value);

    // Parallel graph render: total audio render threads, the audio thread
    // included. 0 = Auto (resolveAudioThreadCount), 1 = Off (serial on the
    // audio thread), 2..N = fixed. Machine-level, never per project.
    [[nodiscard]] int getAudioThreadCount() const noexcept { return audioThreadCount; }
    void setAudioThreadCount (int value);

    // Auto resolves to physical cores minus one, capped at 8 (open question
    // 1 of the parallel render spec); fixed counts clamp to the logical
    // core count. Always at least 1.
    [[nodiscard]] static int resolveAudioThreadCount (int setting) noexcept;
    [[nodiscard]] static int maxAudioThreadCount() noexcept;

    // General settings pass: the tempo a brand new project starts at,
    // previously hardcoded 120.0 in both ProjectState::getTempo's default
    // and ProjectController's constructor path. Clamped to the same [20,
    // 300] musical range ProjectController::setTempo enforces for a live
    // tempo change, so a saved value here can't hand a new project a
    // nonsensical starting tempo.
    [[nodiscard]] double getDefaultTempo() const noexcept { return defaultTempo; }
    void setDefaultTempo (double value);

    // Autosave: while enabled, periodically re-saves the current project
    // file on this interval, but only when ProjectController::isDirty() is
    // true. An unchanged project is never rewritten just because the
    // interval elapsed. Silent no-op if nothing has been saved or opened
    // yet this session (see ProjectController::getCurrentProjectFile). Off
    // by default: silently overwriting a file the user hasn't explicitly
    // saved to is a different risk profile, so this opts in.
    [[nodiscard]] bool isAutosaveEnabled() const noexcept { return autosaveEnabled; }
    void setAutosaveEnabled (bool value);

    // Polarity a freshly connected modulation cable starts at. False is
    // bipolar (the historical default). Applied by the frontend right after
    // connectEdge, so existing cables never change.
    [[nodiscard]] bool isDefaultModulationUnipolar() const noexcept { return defaultModulationUnipolar; }
    void setDefaultModulationUnipolar (bool value);

    // Whole minutes, clamped to [1, 60]. A sub-minute interval would fight
    // a user actively editing, and there's no reason to wait longer than an
    // hour between autosaves.
    [[nodiscard]] int getAutosaveIntervalMinutes() const noexcept { return autosaveIntervalMinutes; }
    void setAutosaveIntervalMinutes (int value);

    // Whether loom.log gets written at all. On by default, matching the
    // app's behavior before this setting existed. Off skips creating the
    // juce::FileLogger entirely (see DebugLogging.h), turning every
    // juce::Logger::writeToLog call app-wide into a null-check no-op. That
    // is the performance win this exists for: some hot paths, e.g. the 30Hz
    // canvas push loop, log per-tick timing.
    [[nodiscard]] bool isDebugLoggingEnabled() const noexcept { return debugLoggingEnabled; }
    void setDebugLoggingEnabled (bool value);

    // Whether the canvas shows the debug-info overlay (ui/src/DebugOverlay.tsx,
    // pinned above the minimap). Off by default: a developer/support
    // readout, not something a first launch should show. Unlike
    // debugLoggingEnabled above, it costs nothing when off: the overlay
    // doesn't mount, so nothing polls getDebugStats.
    [[nodiscard]] bool isDebugInfoEnabled() const noexcept { return debugInfoEnabled; }
    void setDebugInfoEnabled (bool value);

    // Parallel graph render's hidden fallback (open question 2: kept): true
    // renders through juce::AudioProcessorGraph's own processBlock instead
    // of the Loom renderer, single-threaded. Off by default; only offered
    // in Settings while Debug info is on.
    [[nodiscard]] bool isLegacyGraphRendererEnabled() const noexcept { return legacyGraphRenderer; }
    void setLegacyGraphRendererEnabled (bool value);

    // Whether Loom switches Windows to the High Performance power plan while
    // it is open (Balanced parks cores near 50% and causes audio dropouts).
    // On by default.
    [[nodiscard]] bool isHighPerformancePowerPlanEnabled() const noexcept { return highPerformancePowerPlanEnabled; }
    void setHighPerformancePowerPlanEnabled (bool value);

    // Whether Loom registers itself (per-user, HKCU) as the handler for
    // .loomproj files, so a double-click in Explorer opens the project. On
    // by default. Re-checked at every launch, so a moved Loom.exe re-points
    // the association. Off removes it. See FileAssociation.h.
    [[nodiscard]] bool isFileAssociationEnabled() const noexcept { return fileAssociationEnabled; }
    void setFileAssociationEnabled (bool value);

    // GUID of the power scheme to restore on exit. Empty means Loom has not
    // changed the plan. Saved to disk the moment it is set, so a crashed
    // session can be recovered on the next launch.
    [[nodiscard]] juce::String getPowerSchemeToRestore() const { return powerSchemeToRestore; }
    void setPowerSchemeToRestore (const juce::String& value);

    // Same, for the Windows 11 Power mode overlay. The all-zero GUID is a
    // valid value (Balanced), so only the empty string means "unchanged".
    [[nodiscard]] juce::String getPowerOverlayToRestore() const { return powerOverlayToRestore; }
    void setPowerOverlayToRestore (const juce::String& value);

    // M-MIDI.2: the juce::MidiDeviceInfo::identifier of the MIDI input
    // device MidiControllerHub should open at launch. Same "empty means
    // unset, no clamping or existence validation, the owner decides" split
    // as audioOutputDeviceName/audioInputDeviceName above. Single active
    // device only, per this milestone's scope.
    [[nodiscard]] juce::String getMidiInputDeviceIdentifier() const { return midiInputDeviceIdentifier; }
    void setMidiInputDeviceIdentifier (const juce::String& value);

    // Settings > Sync (Source/Sync/ExternalSync.h). What leads the tempo and
    // transport: "internal" (default), "link" or "midiClock"; anything else
    // reads as internal. Link Start/Stop sync defaults on. The MIDI clock
    // input is a juce::MidiDeviceInfo::identifier, empty for none, kept
    // separate from the controller input above.
    [[nodiscard]] juce::String getSyncSource() const { return syncSource; }
    void setSyncSource (const juce::String& value);
    [[nodiscard]] bool isLinkStartStopSync() const noexcept { return linkStartStopSync; }
    void setLinkStartStopSync (bool value);
    [[nodiscard]] juce::String getMidiClockInputIdentifier() const { return midiClockInputIdentifier; }
    void setMidiClockInputIdentifier (const juce::String& value);

    // How the arrangement panel last looked, restored by the next launch. A
    // view preference, so it stays with the machine, not the project.
    // Height and zoom clamp to the same ranges store.ts enforces. One setter
    // for all three: the UI always sends the whole view, so a change writes
    // the file once.
    [[nodiscard]] int getArrangementPanelHeight() const noexcept { return arrangementPanelHeight; }
    [[nodiscard]] double getArrangementZoom() const noexcept { return arrangementZoom; }
    [[nodiscard]] bool isArrangementFullscreen() const noexcept { return arrangementFullscreen; }
    void setArrangementView (int panelHeight, double zoom, bool fullscreen);

    // Settings > Visual. pageZoom scales the whole UI, the way a browser's
    // Ctrl+plus/minus does: MainComponent hands it to the WebView2
    // controller (WebBrowserComponent::setZoomFactor, a local JUCE patch), so
    // layout, hit-testing and canvas pixel ratios all stay consistent.
    // 1.0 = 100%, clamped to [0.5, 2.0]. canvasGridVisible draws the dot grid
    // behind the main canvas and the Overview. minimapVisible is the canvas
    // minimap toggle, remembered across launches. signalFieldEnabled turns
    // the canvas Signal Field background on or off. All on / 100% by default.
    [[nodiscard]] double getPageZoom() const noexcept { return pageZoom; }
    void setPageZoom (double value);
    [[nodiscard]] bool isCanvasGridVisible() const noexcept { return canvasGridVisible; }
    void setCanvasGridVisible (bool value);
    [[nodiscard]] bool isMinimapVisible() const noexcept { return minimapVisible; }
    void setMinimapVisible (bool value);
    [[nodiscard]] bool isSignalFieldEnabled() const noexcept { return signalFieldEnabled; }
    void setSignalFieldEnabled (bool value);
    // Stops the canvas's live node visuals below a zoom-out threshold, for
    // frame rate on big projects (ui LiveOverlay.ts). On by default.
    [[nodiscard]] bool isStillWhenZoomedOut() const noexcept { return stillWhenZoomedOut; }
    void setStillWhenZoomedOut (bool value);

    // Settings > Visual's accent color, as an OKLCH hue in degrees [0, 360).
    // The UI builds its whole accent scale (selection, focus, the "on" state
    // of every toggle) from this one number at fixed lightness and chroma,
    // so any hue stays as readable as the default. 163 is emerald.
    static constexpr double defaultAccentHue = 163.0;
    [[nodiscard]] double getAccentHue() const noexcept { return accentHue; }
    void setAccentHue (double value);
    [[nodiscard]] static double wrapAccentHue (double value) noexcept;

    // The toolbar's metronome toggle (see Metronome.h). Per machine, like the
    // minimap toggle: whether you want a click is a working preference, not
    // part of the song. Off by default.
    [[nodiscard]] bool isMetronomeEnabled() const noexcept { return metronomeEnabled; }
    void setMetronomeEnabled (bool value);

    static constexpr double minPageZoom = 0.5;
    static constexpr double maxPageZoom = 2.0;

private:
    const juce::File file;
    juce::StringArray pluginFolders;
    juce::StringArray fileFolders;
    float meterIntensity = 1.0f;
    juce::StringArray favoritePluginIds;
    juce::StringArray favoriteFilePaths;
    juce::String audioDeviceType;
    juce::String audioOutputDeviceName;
    juce::String audioInputDeviceName;
    double audioSampleRate = 0.0;
    int audioBufferSize = 0;
    int modulationBlockSize = 128;   // 0 = off; see getModulationBlockSize
    int audioThreadCount = 0;        // 0 = Auto; see getAudioThreadCount
    double defaultTempo = 120.0;
    bool autosaveEnabled = false;
    bool defaultModulationUnipolar = false;
    int autosaveIntervalMinutes = 5;
    bool debugLoggingEnabled = true;
    bool debugInfoEnabled = false;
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
