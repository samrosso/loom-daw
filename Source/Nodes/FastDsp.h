#pragma once

#include <bit>
#include <cstdint>
#include <emmintrin.h>

namespace loom::fastdsp
{

// Relative error about 2e-7. Input clamps to the normal float range.
inline float fastExp2 (float x) noexcept
{
    x = x < -126.0f ? -126.0f : (x > 126.0f ? 126.0f : x);
    const int i = (int) (x + 128.0f) - 128;
    const float t = (x - (float) i - 0.5f) * 0.693147181f;
    const float p = 1.0f + t * (1.0f + t * (0.5f + t * (1.0f / 6.0f + t * (1.0f / 24.0f
                  + t * (1.0f / 120.0f + t * (1.0f / 720.0f))))));
    return 1.41421356f * p * std::bit_cast<float> ((std::uint32_t) (i + 127) << 23);
}

// fastExp2 on four lanes, same polynomial and error.
inline __m128 fastExp2x4 (__m128 x) noexcept
{
    x = _mm_min_ps (_mm_set1_ps (126.0f), _mm_max_ps (_mm_set1_ps (-126.0f), x));
    const __m128i i = _mm_sub_epi32 (_mm_cvttps_epi32 (_mm_add_ps (x, _mm_set1_ps (128.0f))), _mm_set1_epi32 (128));
    const __m128 t = _mm_mul_ps (_mm_sub_ps (_mm_sub_ps (x, _mm_cvtepi32_ps (i)), _mm_set1_ps (0.5f)),
                                 _mm_set1_ps (0.693147181f));
    const auto step = [t] (__m128 p, float c) { return _mm_add_ps (_mm_mul_ps (p, t), _mm_set1_ps (c)); };
    __m128 p = step (_mm_set1_ps (1.0f / 720.0f), 1.0f / 120.0f);
    p = step (step (step (p, 1.0f / 24.0f), 1.0f / 6.0f), 0.5f);
    p = step (step (p, 1.0f), 1.0f);
    const __m128 scale = _mm_castsi128_ps (_mm_slli_epi32 (_mm_add_epi32 (i, _mm_set1_epi32 (127)), 23));
    return _mm_mul_ps (_mm_mul_ps (_mm_set1_ps (1.41421356f), p), scale);
}

inline float fastDbToGain (float db) noexcept { return fastExp2 (db * 0.166096405f); }

} // namespace loom::fastdsp
