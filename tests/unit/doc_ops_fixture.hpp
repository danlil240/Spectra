#pragma once

// Documents for the phase 2a prototype tests (src/doc/ops): a figure with
// @p axes 2D axes in one row and @p per_axes line series of @p points points
// on each, imported with IDs from a server IdSource (client 0).

#include <cstdint>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "doc/doc_state.hpp"
#include "doc/ops/document_ops.hpp"

namespace spectra::test
{

inline doc::ops::Document make_ops_document(int axes = 2, int per_axes = 2, size_t points = 16)
{
    Figure             fig;
    std::vector<float> x(points), y(points);
    for (size_t i = 0; i < points; ++i)
    {
        x[i] = static_cast<float>(i);
        y[i] = static_cast<float>(i) * 0.5f;
    }
    for (int a = 0; a < axes; ++a)
    {
        Axes& ax = fig.subplot(1, axes, a + 1);
        for (int s = 0; s < per_axes; ++s)
            ax.line(x, y).label("s" + std::to_string(a) + "." + std::to_string(s));
    }
    std::vector<std::vector<std::vector<uint8_t>>> samples;
    for (const Series* s : doc::document_series(fig))
        samples.push_back(doc::encode_samples(*s));
    doc::ops::IdSource ids(0);
    auto d = doc::ops::import_document(doc::encode(doc::capture_document(fig)), samples, ids);
    return d ? std::move(*d) : doc::ops::Document{};
}

// The entry and samples of series @p i of @p d, for making a new series like
// it (it is given a new ID by the caller).
inline doc::ops::Op create_like(const doc::ops::Document& d,
                                size_t                    i,
                                doc::ops::NodeId          id,
                                doc::ops::NodeId          axes,
                                uint32_t                  index)
{
    return doc::ops::create_series(id, axes, index, d.series[i].entry, d.series[i].samples);
}

}   // namespace spectra::test
