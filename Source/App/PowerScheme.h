#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

// SCHEME_MIN, Windows' built-in High Performance plan.
constexpr const char* highPerformancePowerSchemeGuid = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";

// Active power scheme GUID, lower case; empty on failure.
juce::String getActivePowerSchemeGuid();

// No admin rights needed.
bool setActivePowerSchemeGuid (const juce::String& guid);

// Windows 11 "Power mode" overlay, separate from plans.
// This one is best performance. All zeros means Balanced.
constexpr const char* bestPerformancePowerOverlayGuid = "ded574b5-45a0-4f42-8737-46345c09c238";

// Empty if the undocumented export is missing or fails.
// All zeros is NOT empty.
juce::String getActivePowerOverlayGuid();

// Returns true if Windows accepted the switch. False if the export is missing.
bool setActivePowerOverlayGuid (const juce::String& guid);

} // namespace loom
