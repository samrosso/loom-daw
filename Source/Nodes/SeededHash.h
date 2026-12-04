#pragma once

#include <cstdint>

namespace loom::seededhash
{

// Chris Wellons' lowbias32 integer finalizer.
constexpr uint32_t mix32 (uint32_t x) noexcept
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// Stateless draw in [0, 1), so seeks and export agree.
constexpr double hash01 (uint32_t seed, int64_t counter, uint32_t stream) noexcept
{
    const auto c = static_cast<uint64_t> (counter);
    uint32_t h = mix32 ((seed * 0x9e3779b9u) ^ stream);
    h = mix32 (h ^ static_cast<uint32_t> (c));
    h = mix32 (h ^ static_cast<uint32_t> (c >> 32));
    return static_cast<double> (h) * (1.0 / 4294967296.0);
}

} // namespace loom::seededhash
