#include "AppSettings.h"

#include <juce_core/juce_core.h>

#include <limits>

namespace loom
{

namespace
{
    // Same rationale as ProjectPersistenceTests.cpp's TempProjectFile: never
    // let a test touch the real per-machine settings file, and clean up
    // however the test returns.
    struct TempSettingsFile
    {
        juce::File file { juce::File::createTempFile (".xml") };
        ~TempSettingsFile() { file.deleteFile(); }
    };
}

/**
    §8, M10 polish: AppSettings' load/save round trip, the persistence
    backing the Settings panel's plugin-folder list.
*/
class AppSettingsTests final : public juce::UnitTest
{
public:
    AppSettingsTests() : juce::UnitTest ("AppSettings", "Loom") {}

    void runTest() override
    {
        beginTest ("setPluginFolders persists across separate AppSettings instances pointed at the same file");
        runRoundTripTest();

        beginTest ("setFileFolders persists across separate AppSettings instances, independently of plugin folders");
        runSampleFolderRoundTripTest();

        beginTest ("setMeterIntensity persists across separate AppSettings instances, clamped to [0, 2]");
        runMeterIntensityRoundTripTest();

        beginTest ("setAccentHue persists across separate AppSettings instances, wrapped to [0, 360)");
        runAccentHueRoundTripTest();

        beginTest ("setPluginFavorite toggles membership and persists across separate AppSettings instances");
        runPluginFavoriteTest();

        beginTest ("audio device settings persist across separate AppSettings instances");
        runAudioDeviceRoundTripTest();

        beginTest ("general settings persist across separate AppSettings instances, clamped to their valid ranges");
        runGeneralSettingsRoundTripTest();

        beginTest ("modulationBlockSize round-trips, accepts 0 verbatim, and otherwise clamps to [32, 4096]");
        runModulationBlockSizeRoundTripTest();

        beginTest ("a hand-edited settings file with out-of-range values loads clamped, like the setters");
        runOutOfRangeFileLoadsClampedTest();
    }

private:
    void runRoundTripTest()
    {
        TempSettingsFile temp;

        juce::StringArray folders { "C:/Program Files/Common Files/VST3", "C:/Program Files/Common Files/CLAP" };

        AppSettings writer (temp.file);
        writer.setPluginFolders (folders);

        AppSettings reader (temp.file);
        expect (reader.getPluginFolders() == folders, "a fresh AppSettings pointed at the same file should see what was saved");
    }

    void runSampleFolderRoundTripTest()
    {
        TempSettingsFile temp;

        juce::StringArray pluginFolders { "C:/Program Files/Common Files/VST3" };
        juce::StringArray fileFolders { "D:/Samples/Drums", "D:/Samples/Vocals" };

        AppSettings writer (temp.file);
        writer.setPluginFolders (pluginFolders);
        writer.setFileFolders (fileFolders);

        AppSettings reader (temp.file);
        expect (reader.getFileFolders() == fileFolders,
                "a fresh AppSettings pointed at the same file should see what was saved");
        expect (reader.getPluginFolders() == pluginFolders,
                "file and plugin folders should round-trip independently of each other");

        // A settings file from before the browser went general still loads,
        // and one save moves it to the new tag.
        temp.file.replaceWithText ("<LoomSettings><SAMPLE_FOLDER path=\"D:/Old\"/></LoomSettings>");
        AppSettings legacy (temp.file);
        expect (legacy.getFileFolders() == juce::StringArray { "D:/Old" },
                "the old SAMPLE_FOLDER tag should still load as a file folder");
        legacy.setFileFolders (legacy.getFileFolders());
        expect (! temp.file.loadFileAsString().contains ("SAMPLE_FOLDER"), "and a save writes the new tag only");
    }

    void runMeterIntensityRoundTripTest()
    {
        TempSettingsFile temp;

        AppSettings writer (temp.file);
        writer.setMeterIntensity (1.5f);

        AppSettings reader (temp.file);
        expectWithinAbsoluteError (reader.getMeterIntensity(), 1.5f, 1.0e-6f,
                                   "a fresh AppSettings pointed at the same file should see what was saved");

        // §2.3: clamp, don't reject. A caller or a hand-edited settings
        // file passing an out-of-range value shouldn't need error handling.
        writer.setMeterIntensity (5.0f);
        expectWithinAbsoluteError (writer.getMeterIntensity(), 2.0f, 1.0e-6f, "above range should clamp to the max");

        writer.setMeterIntensity (-1.0f);
        expectWithinAbsoluteError (writer.getMeterIntensity(), 0.0f, 1.0e-6f, "below range should clamp to the min");
    }

    void runAccentHueRoundTripTest()
    {
        TempSettingsFile temp;

        AppSettings fresh (temp.file);
        expectWithinAbsoluteError (fresh.getAccentHue(), AppSettings::defaultAccentHue, 1.0e-9,
                                   "a new settings file should start on the default emerald hue");

        AppSettings writer (temp.file);
        writer.setAccentHue (237.5);

        AppSettings reader (temp.file);
        expectWithinAbsoluteError (reader.getAccentHue(), 237.5, 1.0e-9,
                                   "a fresh AppSettings pointed at the same file should see what was saved");

        writer.setAccentHue (400.0);
        expectWithinAbsoluteError (writer.getAccentHue(), 40.0, 1.0e-9, "a hue past 360 should wrap around");

        writer.setAccentHue (-30.0);
        expectWithinAbsoluteError (writer.getAccentHue(), 330.0, 1.0e-9, "a negative hue should wrap around");

        writer.setAccentHue (std::numeric_limits<double>::quiet_NaN());
        expectWithinAbsoluteError (writer.getAccentHue(), AppSettings::defaultAccentHue, 1.0e-9,
                                   "a non-finite hue should fall back to the default");
    }

    void runPluginFavoriteTest()
    {
        TempSettingsFile temp;

        AppSettings settings (temp.file);
        expect (! settings.isPluginFavorite ("C:/VST3/Synth.vst3"), "nothing is favorited on a fresh settings file");

        settings.setPluginFavorite ("C:/VST3/Synth.vst3", true);
        expect (settings.isPluginFavorite ("C:/VST3/Synth.vst3"));
        expect (! settings.isPluginFavorite ("C:/VST3/Other.vst3"), "favoriting one plugin must not favorite another");

        AppSettings reader (temp.file);
        expect (reader.isPluginFavorite ("C:/VST3/Synth.vst3"), "the favorite should persist across separate instances");

        // Re-favoriting an already-favorited id must not duplicate it.
        settings.setPluginFavorite ("C:/VST3/Synth.vst3", true);
        expectEquals (settings.getFavoritePluginIds().size(), 1);

        settings.setPluginFavorite ("C:/VST3/Synth.vst3", false);
        expect (! settings.isPluginFavorite ("C:/VST3/Synth.vst3"), "unfavoriting should remove it");

        AppSettings rereader (temp.file);
        expect (! rereader.isPluginFavorite ("C:/VST3/Synth.vst3"), "the removal should persist too");
    }

    void runAudioDeviceRoundTripTest()
    {
        TempSettingsFile temp;

        AppSettings writer (temp.file);
        writer.setAudioDeviceType ("Windows Audio");
        writer.setAudioOutputDeviceName ("Speakers (Realtek Audio)");
        writer.setAudioInputDeviceName ("Microphone (Realtek Audio)");
        writer.setAudioSampleRate (48000.0);
        writer.setAudioBufferSize (256);

        AppSettings reader (temp.file);
        expectEquals (reader.getAudioDeviceType(), juce::String ("Windows Audio"));
        expectEquals (reader.getAudioOutputDeviceName(), juce::String ("Speakers (Realtek Audio)"));
        expectEquals (reader.getAudioInputDeviceName(), juce::String ("Microphone (Realtek Audio)"));
        expectEquals (reader.getAudioSampleRate(), 48000.0);
        expectEquals (reader.getAudioBufferSize(), 256);

        // Clearing the input device (the "no input" case) should round-trip
        // as an empty string too, not fall back to some other default.
        writer.setAudioInputDeviceName ({});
        AppSettings rereader (temp.file);
        expect (rereader.getAudioInputDeviceName().isEmpty());
    }

    void runGeneralSettingsRoundTripTest()
    {
        TempSettingsFile temp;

        AppSettings writer (temp.file);
        writer.setDefaultTempo (140.0);
        writer.setAutosaveEnabled (true);
        writer.setAutosaveIntervalMinutes (10);
        writer.setDebugLoggingEnabled (false);
        writer.setDebugInfoEnabled (true);
        writer.setHighPerformancePowerPlanEnabled (false);
        writer.setPowerSchemeToRestore ("381b4222-f694-41f0-9685-ff5bb260df2e");
        writer.setPowerOverlayToRestore ("00000000-0000-0000-0000-000000000000");

        AppSettings reader (temp.file);
        expectEquals (reader.getPowerOverlayToRestore(), juce::String ("00000000-0000-0000-0000-000000000000"));
        expect (! reader.isHighPerformancePowerPlanEnabled());
        expectEquals (reader.getPowerSchemeToRestore(), juce::String ("381b4222-f694-41f0-9685-ff5bb260df2e"));
        expectEquals (reader.getDefaultTempo(), 140.0);
        expect (reader.isAutosaveEnabled());
        expectEquals (reader.getAutosaveIntervalMinutes(), 10);
        expect (! reader.isDebugLoggingEnabled());
        expect (reader.isDebugInfoEnabled());

        // The arrangement panel reopens as it was left.
        writer.setArrangementView (512, 0.25, true);
        AppSettings arrangementReader (temp.file);
        expectEquals (arrangementReader.getArrangementPanelHeight(), 512);
        expectEquals (arrangementReader.getArrangementZoom(), 0.25);
        expect (arrangementReader.isArrangementFullscreen());

        writer.setArrangementView (1, 1000.0, false);
        expectEquals (writer.getArrangementPanelHeight(), 120, "below range should clamp to the min");
        expectEquals (writer.getArrangementZoom(), 64.0, "above range should clamp to the max");

        // §2.3: clamp, don't reject.
        writer.setDefaultTempo (1000.0);
        expectEquals (writer.getDefaultTempo(), 300.0, "above range should clamp to the max");
        writer.setDefaultTempo (1.0);
        expectEquals (writer.getDefaultTempo(), 20.0, "below range should clamp to the min");

        writer.setAutosaveIntervalMinutes (999);
        expectEquals (writer.getAutosaveIntervalMinutes(), 60, "above range should clamp to the max");
        writer.setAutosaveIntervalMinutes (0);
        expectEquals (writer.getAutosaveIntervalMinutes(), 1, "below range should clamp to the min");
    }

    void runModulationBlockSizeRoundTripTest()
    {
        TempSettingsFile temp;

        AppSettings writer (temp.file);
        writer.setModulationBlockSize (256);

        AppSettings reader (temp.file);
        expectEquals (reader.getModulationBlockSize(), 256,
                      "a fresh AppSettings pointed at the same file should see what was saved");

        // 0 is a deliberate user choice ("off"), not an unset sentinel, so
        // it must survive verbatim, unlike the neighbouring audio fields.
        writer.setModulationBlockSize (0);
        expectEquals (writer.getModulationBlockSize(), 0, "0 (off) must be stored as-is, not clamped up to 32");
        AppSettings rereader (temp.file);
        expectEquals (rereader.getModulationBlockSize(), 0, "and 0 must persist");

        // §2.3: clamp, don't reject.
        writer.setModulationBlockSize (16);
        expectEquals (writer.getModulationBlockSize(), 32, "below the 32-sample floor clamps up");
        writer.setModulationBlockSize (999999);
        expectEquals (writer.getModulationBlockSize(), 4096, "above 4096 clamps down");
    }

    void runOutOfRangeFileLoadsClampedTest()
    {
        TempSettingsFile temp;

        juce::XmlElement root ("LoomSettings");
        root.setAttribute ("autosaveIntervalMinutes", 0);
        root.setAttribute ("defaultTempo", -5.0);
        root.setAttribute ("modulationBlockSize", 8);
        root.setAttribute ("meterIntensity", 9.0);
        expect (root.writeTo (temp.file));

        AppSettings settings (temp.file);
        expectEquals (settings.getAutosaveIntervalMinutes(), 1, "an interval of 0 would autosave every tick");
        expectEquals (settings.getDefaultTempo(), 20.0);
        expectEquals (settings.getModulationBlockSize(), 32);
        expectEquals (settings.getMeterIntensity(), 2.0f);
    }
};

static AppSettingsTests appSettingsTests;

} // namespace loom
