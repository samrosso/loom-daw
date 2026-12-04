#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

// Owns the process-wide loom.log logger. Disabled means
// null logger, so writes cost nothing.
// Selftest launches always log, ignoring `enabled`.
void setFileLoggingEnabled (bool enabled);

// Logs even when file logging is off.
// Message thread, rate-limited callers only.
void writeToLogAlways (const juce::String& message);

} // namespace loom
