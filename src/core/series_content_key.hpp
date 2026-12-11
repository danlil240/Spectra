#pragma once

// Key for values derived from the content of an axes' series (extents, limits):
// equal keys mean no series was added, removed, replaced, changed, or moved in
// or out of autoscale since the key was taken.

#include <cstdint>
#include <memory>
#include <spectra/series.hpp>
#include <vector>

namespace spectra::detail
{

constexpr std::size_t SERIES_KEY_STRIDE = 3;

/// True when @p key (from make_series_content_key()) still describes
/// @p series.  Does not allocate: cached limits are read many times per frame.
inline bool series_content_key_matches(const std::vector<std::uint64_t>&           key,
                                       const std::vector<std::unique_ptr<Series>>& series)
{
    if (key.size() != series.size() * SERIES_KEY_STRIDE)
        return false;
    std::size_t i = 0;
    for (const auto& s : series)
    {
        const std::uint64_t flags =
            s ? ((s->excluded_from_autoscale() ? 1u : 0u) | (s->visible() ? 2u : 0u)) : 0u;
        if (key[i] != reinterpret_cast<std::uintptr_t>(s.get())
            || key[i + 1] != (s ? s->change_generation() : 0) || key[i + 2] != flags)
            return false;
        i += SERIES_KEY_STRIDE;
    }
    return true;
}

inline std::vector<std::uint64_t> make_series_content_key(
    const std::vector<std::unique_ptr<Series>>& series)
{
    std::vector<std::uint64_t> key;
    key.reserve(series.size() * SERIES_KEY_STRIDE);
    for (const auto& s : series)
    {
        const std::uint64_t flags =
            s ? ((s->excluded_from_autoscale() ? 1u : 0u) | (s->visible() ? 2u : 0u)) : 0u;
        key.push_back(reinterpret_cast<std::uintptr_t>(s.get()));
        key.push_back(s ? s->change_generation() : 0);
        key.push_back(flags);
    }
    return key;
}

}   // namespace spectra::detail
