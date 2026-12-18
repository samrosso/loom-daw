#pragma once

namespace loom
{

// Rate limits shared by LFO-style modulators and mod FX.
// SyncLengthRow reads the max from the param range.
inline constexpr float minModRateHz = 0.001f;
inline constexpr float maxModLengthBeats = 256.0f;

} // namespace loom
