#pragma once

#include "../Graph/GraphTypes.h"

#include <vector>

/*  Pad names appear on pads, params and ports.
    These keep them in step. See DrumKitTraits.cpp. */

namespace loom
{

// User name, else file stem, else "Pad N".
[[nodiscard]] juce::String drumPadDisplayName (const NodeDescriptor& d, int pad);

// All pad params at defaults, named from pads.
void appendDrumKitParams (NodeDescriptor& d);

// Renames pad params and ports only.
void applyDrumPadNames (NodeDescriptor& d);

// True when the pad's Output param is Port.
[[nodiscard]] bool drumPadOnPort (const NodeDescriptor& d, int pad);

// Rebuilds pad output ports from Output params.
// Other ports are kept.
void syncDrumKitPadPorts (NodeDescriptor& d);

} // namespace loom
