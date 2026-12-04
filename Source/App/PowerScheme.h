#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

// SCHEME_MIN, Windows' built-in High Performance plan.
constexpr const char* highPerformancePowerSchemeGuid = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";

// GUID string of the active Windows power scheme, lower case, or empty on failure.
juce::String getActivePowerSchemeGuid();

// Returns true if Windows accepted the switch. No admin rights needed.
bool setActivePowerSchemeGuid (const juce::String& guid);

// Windows 11 "Power mode" slider overlay, separate from the plan. Best
// performance. The all-zero GUID is a valid overlay (Balanced slider position).
constexpr const char* bestPerformancePowerOverlayGuid = "ded574b5-45a0-4f42-8737-46345c09c238";

// GUID string of the active power mode overlay, lower case, or empty if the
// undocumented powrprof export is missing or fails. All zeros is NOT empty.
juce::String getActivePowerOverlayGuid();

// Returns true if Windows accepted the switch. False if the export is missing.
bool setActivePowerOverlayGuid (const juce::String& guid);

} // namespace loom
