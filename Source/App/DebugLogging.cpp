#include "DebugLogging.h"

namespace loom
{

namespace
{
    std::unique_ptr<juce::FileLogger> fileLogger;

    // LOOM_LOG_FILE gives script runs their own log.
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
    // Selftest and shot scripts grep loom.log.
    // So those launches log regardless of the setting.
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

    // Match the live FileLogger's 1MB trim.
    if (file.getSize() > 1024 * 1024)
        juce::FileLogger::trimFileSize (file, 512 * 1024);

    file.appendText (juce::Time::getCurrentTime().toString (true, true) + "  " + message + juce::newLine);
}

} // namespace loom
