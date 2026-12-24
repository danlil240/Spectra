#pragma once

#include <cstdint>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "doc/doc_state.hpp"
#include "overlay_snapshot.hpp"

namespace spectra
{

// A figure as it is now, for another thread to save while the figure goes on
// changing.  Cheap to take: see doc::SamplesCopy, also for where to destroy it.
struct FigureCopy
{
    explicit FigureCopy(const Figure& figure, const OverlaySnapshot* overlay = nullptr);

    std::vector<uint8_t>           document;   // every property
    std::vector<doc::SamplesCopy>  samples;    // of each series, in document order
    std::vector<std::string>       labels;     // of each series
    std::optional<OverlaySnapshot> overlay;
};

}   // namespace spectra
