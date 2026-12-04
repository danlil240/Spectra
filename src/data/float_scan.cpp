#include "data/float_scan.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>

#if defined(__SSE2__) || defined(_M_X64)
    #include <emmintrin.h>
    #define SPECTRA_SCAN_SSE2 1
#elif defined(__aarch64__) || defined(_M_ARM64)
    #include <arm_neon.h>
    #define SPECTRA_SCAN_NEON 1
#endif

namespace spectra::data
{

namespace
{

constexpr float Inf = std::numeric_limits<float>::infinity();

// Exponent bits of an IEEE-754 float: all set for NaN and +/-inf.
constexpr uint32_t EXP_MASK = 0x7f800000u;

bool is_finite(float v)
{
    return (std::bit_cast<uint32_t>(v) & EXP_MASK) != EXP_MASK;
}

// Four floats and a per-lane mask, with the few operations the scans need.
#if defined(SPECTRA_SCAN_SSE2)

struct F4
{
    __m128 v;
};
struct M4
{
    __m128 m;
};
constexpr bool HAS_SIMD = true;

inline F4 load(const float* p)
{
    return {_mm_loadu_ps(p)};
}
inline F4 splat(float x)
{
    return {_mm_set1_ps(x)};
}
inline F4 vmin(F4 a, F4 b)
{
    return {_mm_min_ps(a.v, b.v)};
}
inline F4 vmax(F4 a, F4 b)
{
    return {_mm_max_ps(a.v, b.v)};
}
inline M4 greater(F4 a, F4 b)
{
    return {_mm_cmpgt_ps(a.v, b.v)};
}
inline M4 equal(F4 a, F4 b)
{
    return {_mm_cmpeq_ps(a.v, b.v)};
}
inline M4 non_finite(F4 a)
{
    const __m128i mask = _mm_set1_epi32(static_cast<int>(EXP_MASK));
    return {_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(a.v), mask), mask))};
}
inline M4 either(M4 a, M4 b)
{
    return {_mm_or_ps(a.m, b.m)};
}
inline M4 no_lane()
{
    return {_mm_setzero_ps()};
}
// a where the mask is set, b elsewhere.
inline F4 select(M4 m, F4 a, F4 b)
{
    return {_mm_or_ps(_mm_and_ps(m.m, a.v), _mm_andnot_ps(m.m, b.v))};
}
// One bit per lane, lane 0 lowest.
inline unsigned bits(M4 m)
{
    return static_cast<unsigned>(_mm_movemask_ps(m.m));
}
inline void store(F4 a, float* out)
{
    _mm_storeu_ps(out, a.v);
}

#elif defined(SPECTRA_SCAN_NEON)

struct F4
{
    float32x4_t v;
};
struct M4
{
    uint32x4_t m;
};
constexpr bool HAS_SIMD = true;

inline F4 load(const float* p)
{
    return {vld1q_f32(p)};
}
inline F4 splat(float x)
{
    return {vdupq_n_f32(x)};
}
inline F4 vmin(F4 a, F4 b)
{
    return {vminq_f32(a.v, b.v)};
}
inline F4 vmax(F4 a, F4 b)
{
    return {vmaxq_f32(a.v, b.v)};
}
inline M4 greater(F4 a, F4 b)
{
    return {vcgtq_f32(a.v, b.v)};
}
inline M4 equal(F4 a, F4 b)
{
    return {vceqq_f32(a.v, b.v)};
}
inline M4 non_finite(F4 a)
{
    const uint32x4_t mask = vdupq_n_u32(EXP_MASK);
    return {vceqq_u32(vandq_u32(vreinterpretq_u32_f32(a.v), mask), mask)};
}
inline M4 either(M4 a, M4 b)
{
    return {vorrq_u32(a.m, b.m)};
}
inline M4 no_lane()
{
    return {vdupq_n_u32(0)};
}
inline F4 select(M4 m, F4 a, F4 b)
{
    return {vbslq_f32(m.m, a.v, b.v)};
}
inline unsigned bits(M4 m)
{
    static const uint32_t lane_bit[4] = {1u, 2u, 4u, 8u};
    return vaddvq_u32(vandq_u32(m.m, vld1q_u32(lane_bit)));
}
inline void store(F4 a, float* out)
{
    vst1q_f32(out, a.v);
}

#else

// No SIMD here: the kernels below are skipped and the scalar tails do all of
// the work.  The types only keep the code compiling.
struct F4
{
    float v[4];
};
struct M4
{
    bool m[4];
};
constexpr bool HAS_SIMD = false;

inline F4 load(const float* p)
{
    return {{p[0], p[1], p[2], p[3]}};
}
inline F4 splat(float x)
{
    return {{x, x, x, x}};
}
inline F4 vmin(F4 a, F4 b)
{
    for (int k = 0; k < 4; ++k)
        a.v[k] = b.v[k] < a.v[k] ? b.v[k] : a.v[k];
    return a;
}
inline F4 vmax(F4 a, F4 b)
{
    for (int k = 0; k < 4; ++k)
        a.v[k] = b.v[k] > a.v[k] ? b.v[k] : a.v[k];
    return a;
}
inline M4 greater(F4 a, F4 b)
{
    return {{a.v[0] > b.v[0], a.v[1] > b.v[1], a.v[2] > b.v[2], a.v[3] > b.v[3]}};
}
inline M4 equal(F4 a, F4 b)
{
    return {{a.v[0] == b.v[0], a.v[1] == b.v[1], a.v[2] == b.v[2], a.v[3] == b.v[3]}};
}
inline M4 non_finite(F4 a)
{
    return {{!is_finite(a.v[0]), !is_finite(a.v[1]), !is_finite(a.v[2]), !is_finite(a.v[3])}};
}
inline M4 either(M4 a, M4 b)
{
    return {{a.m[0] || b.m[0], a.m[1] || b.m[1], a.m[2] || b.m[2], a.m[3] || b.m[3]}};
}
inline M4 no_lane()
{
    return {{false, false, false, false}};
}
inline F4 select(M4 m, F4 a, F4 b)
{
    for (int k = 0; k < 4; ++k)
        a.v[k] = m.m[k] ? a.v[k] : b.v[k];
    return a;
}
inline unsigned bits(M4 m)
{
    return (m.m[0] ? 1u : 0u) | (m.m[1] ? 2u : 0u) | (m.m[2] ? 4u : 0u) | (m.m[3] ? 8u : 0u);
}
inline void store(F4 a, float* out)
{
    for (int k = 0; k < 4; ++k)
        out[k] = a.v[k];
}

#endif

inline float lowest_lane(F4 a)
{
    float t[4];
    store(a, t);
    return std::min(std::min(t[0], t[1]), std::min(t[2], t[3]));
}
inline float highest_lane(F4 a)
{
    float t[4];
    store(a, t);
    return std::max(std::max(t[0], t[1]), std::max(t[2], t[3]));
}

// The kernels take 16 values per step in four independent accumulators, so
// the min / max chains do not wait on each other.
constexpr size_t STEP = 16;

}   // namespace

bool finite_min_max(std::span<const float> values, float& mn, float& mx)
{
    const float* y  = values.data();
    const size_t n  = values.size();
    size_t       i  = 0;
    float        lo = Inf, hi = -Inf;
    if (HAS_SIMD && n >= STEP)
    {
        F4 lo0 = splat(Inf), lo1 = lo0, lo2 = lo0, lo3 = lo0;
        F4 hi0 = splat(-Inf), hi1 = hi0, hi2 = hi0, hi3 = hi0;
        M4 bad = no_lane();
        for (; i + STEP <= n; i += STEP)
        {
            const F4 a = load(y + i), b = load(y + i + 4), c = load(y + i + 8),
                     d = load(y + i + 12);
            lo0        = vmin(lo0, a);
            lo1        = vmin(lo1, b);
            lo2        = vmin(lo2, c);
            lo3        = vmin(lo3, d);
            hi0        = vmax(hi0, a);
            hi1        = vmax(hi1, b);
            hi2        = vmax(hi2, c);
            hi3        = vmax(hi3, d);
            bad        = either(
                bad,
                either(either(non_finite(a), non_finite(b)), either(non_finite(c), non_finite(d))));
        }
        if (bits(bad) != 0)
            return false;
        lo = lowest_lane(vmin(vmin(lo0, lo1), vmin(lo2, lo3)));
        hi = highest_lane(vmax(vmax(hi0, hi1), vmax(hi2, hi3)));
    }
    for (; i < n; ++i)
    {
        const float v = y[i];
        if (!is_finite(v))
            return false;
        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
    }
    mn = lo;
    mx = hi;
    return true;
}

void first_index_of(std::span<const float> values, float a, float b, size_t& at_a, size_t& at_b)
{
    const float* y       = values.data();
    const size_t n       = values.size();
    size_t       i       = 0;
    bool         found_a = false, found_b = false;
    if (HAS_SIMD)
    {
        const F4 va = splat(a), vb = splat(b);
        for (; i + STEP <= n && !(found_a && found_b); i += STEP)
        {
            const F4 p = load(y + i), q = load(y + i + 4), r = load(y + i + 8),
                     s = load(y + i + 12);
            if (!found_a)
            {
                const unsigned m = bits(equal(p, va)) | bits(equal(q, va)) << 4
                                   | bits(equal(r, va)) << 8 | bits(equal(s, va)) << 12;
                if (m != 0)
                {
                    at_a    = i + static_cast<size_t>(std::countr_zero(m));
                    found_a = true;
                }
            }
            if (!found_b)
            {
                const unsigned m = bits(equal(p, vb)) | bits(equal(q, vb)) << 4
                                   | bits(equal(r, vb)) << 8 | bits(equal(s, vb)) << 12;
                if (m != 0)
                {
                    at_b    = i + static_cast<size_t>(std::countr_zero(m));
                    found_b = true;
                }
            }
        }
    }
    for (; i < n && !(found_a && found_b); ++i)
    {
        if (!found_a && y[i] == a)
        {
            at_a    = i;
            found_a = true;
        }
        if (!found_b && y[i] == b)
        {
            at_b    = i;
            found_b = true;
        }
    }
}

FiniteRange finite_range(std::span<const float> values, float above)
{
    const float* y = values.data();
    const size_t n = values.size();
    FiniteRange  r;
    size_t       i  = 0;
    float        lo = Inf, hi = -Inf, up = Inf;
    if (HAS_SIMD && n >= STEP)
    {
        const F4 vabove = splat(above), none = splat(Inf);
        F4       lo0 = none, lo1 = none, lo2 = none, lo3 = none;
        F4       hi0 = splat(-Inf), hi1 = hi0, hi2 = hi0, hi3 = hi0;
        F4       up0 = none, up1 = none, up2 = none, up3 = none;
        M4       bad = no_lane();
        for (; i + STEP <= n; i += STEP)
        {
            const F4 a = load(y + i), b = load(y + i + 4), c = load(y + i + 8),
                     d = load(y + i + 12);
            lo0        = vmin(lo0, a);
            lo1        = vmin(lo1, b);
            lo2        = vmin(lo2, c);
            lo3        = vmin(lo3, d);
            hi0        = vmax(hi0, a);
            hi1        = vmax(hi1, b);
            hi2        = vmax(hi2, c);
            hi3        = vmax(hi3, d);
            up0        = vmin(up0, select(greater(a, vabove), a, none));
            up1        = vmin(up1, select(greater(b, vabove), b, none));
            up2        = vmin(up2, select(greater(c, vabove), c, none));
            up3        = vmin(up3, select(greater(d, vabove), d, none));
            bad        = either(
                bad,
                either(either(non_finite(a), non_finite(b)), either(non_finite(c), non_finite(d))));
        }
        if (bits(bad) != 0)
        {
            r.finite = false;
            return r;
        }
        lo = lowest_lane(vmin(vmin(lo0, lo1), vmin(lo2, lo3)));
        hi = highest_lane(vmax(vmax(hi0, hi1), vmax(hi2, hi3)));
        up = lowest_lane(vmin(vmin(up0, up1), vmin(up2, up3)));
    }
    for (; i < n; ++i)
    {
        const float v = y[i];
        if (!is_finite(v))
        {
            r.finite = false;
            return r;
        }
        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
        if (v > above)
            up = v < up ? v : up;
    }
    r.min       = lo;
    r.max       = hi;
    r.has_above = up != Inf;   // every value is finite here
    r.min_above = up;
    return r;
}

}   // namespace spectra::data
