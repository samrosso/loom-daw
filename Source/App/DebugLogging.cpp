#include "DebugLogging.h"

namespace loom
{

namespace
{
    std::unique_ptr<juce::FileLogger> fileLogger;

    // LOOM_LOG_FILE (absolute path) gives a script-launched run its own log,
    // so parallel agents don't interleave in one file (scripts/lib/LoomRun.ps1).
    // Otherwise the same file createDefaultAppLogger ("Loom", "loom.log", ...) opens.
    juce::File logFile()
    {
        const auto overridePath = juce::SystemStats::getEnvironmentVariable ("LOOM_LOG_FILE", {});
        if (juce::File::isAbsolutePath (overridePath))
            return juce::File (overridePath);

        return juce::FileLogger::getSystemLogFileFolder().getChildFile ("Loom").getChildFile ("loom.log");
    }
}

void setFileLoggingEnabled (bool enabled)
{
    // scripts/selftest.ps1 verifies by grepping loom.log for SELFTEST
    // PASS/FAIL, so a selftest launch (LOOM_SELFTEST set) always logs,
    // whatever the persisted "Debug log file" setting says. The setting
    // itself is left untouched on disk.
    // scripts/shots.ps1 (LOOM_SHOT) reads its scene cues from the log too.
    if (juce::SystemStats::getEnvironmentVariable ("LOOM_SELFTEST", {}).isNotEmpty()
        || juce::SystemStats::getEnvironmentVariable ("LOOM_SHOT", {}).isNotEmpty())
        enabled = true;

    if (enabled == (fileLogger != nullptr))
        return;

    if (enabled)
    {
        fileLogger = std::make_unique<juce::FileLogger> (logFile(), juce::String{}, 1024 * 1024);
        juce::Logger::setCurrentLogger (fileLogger.get());
    }
    else
    {
        juce::Logger::setCurrentLogger (nullptr);
        fileLogger.reset();
    }
}

void writeToLogAlways (const juce::String& message)
{
    if (juce::Logger::getCurrentLogger() != nullptr)
    {
        juce::Logger::writeToLog (message);
        return;
    }

    const auto file = logFile();
    if (! file.getParentDirectory().createDirectory())
        return;

    // The live FileLogger trims to 1MB when it opens; keep the same bound.
    if (file.getSize() > 1024 * 1024)
        juce::FileLogger::trimFileSize (file, 512 * 1024);

    file.appendText (juce::Time::getCurrentTime().toString (true, true) + "  " + message + juce::newLine);
}

} // namespace loom
