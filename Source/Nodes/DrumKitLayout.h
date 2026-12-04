#pragma once

#include "../Graph/GraphTypes.h"

#include <vector>

/*  Descriptor helpers shared by DrumKitTraits.cpp (fresh build, load) and
    ProjectController's pad edits (load, rename, Output). A pad's name lives
    in three places that must agree: the pad itself, its 13 params' names
    ("Snare Tune"), and its port's name ("Snare Out") while on Port. These
    keep them in step from one source, drumPadDisplayName. Implemented in
    DrumKitTraits.cpp. */

namespace loom
{

// The pad's user name, else its file name without extension, else "Pad N"
// (1-based).
[[nodiscard]] juce::String drumPadDisplayName (const NodeDescriptor& d, int pad);

// Every pad param, named from the pads' current names, at their defaults.
void appendDrumKitParams (NodeDescriptor& d);

// Renames every pad param and pad port from drumPadDisplayName. Values,
// exposed flags and mapped Control ports are untouched.
void applyDrumPadNames (NodeDescriptor& d);

// True when the pad's Output param is Port.
[[nodiscard]] bool drumPadOnPort (const NodeDescriptor& d, int pad);

// Rebuilds the pad ports from every pad's Output param: one stereo Audio Out
// per pad on Port, placed after Audio Out in pad order. Every other port
// (MIDI In, Audio Out, minted Control Ins) is kept as it was.
void syncDrumKitPadPorts (NodeDescriptor& d);

} // namespace loom
