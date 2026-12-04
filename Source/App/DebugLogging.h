#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

// Owns the process-wide loom.log juce::FileLogger. Free functions rather
// than a LoomApplication method because LoomApplication is defined entirely
// inside Main.cpp with no header — SettingsBridge.cpp needs to flip this live
// when the Settings panel's "Debug log file" checkbox changes, not just at
// startup. Disabling calls juce::Logger::setCurrentLogger(nullptr), which
// turns every juce::Logger::writeToLog call app-wide into a pure null-check
// (see juce_Logger.cpp) instead of disk I/O — the actual performance win
// AppSettings::isDebugLoggingEnabled() exists for. A selftest launch
// (LOOM_SELFTEST set, see scripts/selftest.ps1) ignores `enabled` and always
// logs, since that script reads its verdict out of loom.log.
void setFileLoggingEnabled (bool enabled);

// Writes to loom.log even with the "Debug log file" setting off, for the
// rare event that must leave a trace anyway (a dropout, see SettingsBridge's
// dropout watch). Through the live logger when there is one; otherwise
// appended straight to the same file, trimmed so it stays bounded. Message
// thread, and only for something already rate-limited.
void writeToLogAlways (const juce::String& message);

} // namespace loom
