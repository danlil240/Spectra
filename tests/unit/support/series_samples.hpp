#pragma once

// Samples helpers for the set_samples tests: build a SeriesData buffer for a
// series type, and read a figure's samples and document back.

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "daemon/figure_model.hpp"
#include "doc/doc_state.hpp"
#include "ipc/figure_document.hpp"

namespace spectra::test
{

// The SeriesData buffer of a series of type S, filled by fill().
template <class S, class Fill>
std::vector<uint8_t> samples_of(Fill&& fill)
{
    S           s;
    fill(s);
    auto buffers = doc::encode_samples(s);
    EXPECT_EQ(buffers.size(), 1u);
    return buffers.empty() ? std::vector<uint8_t>{} : std::move(buffers.front());
}

// One SeriesData value as a buffer.
inline std::vector<uint8_t> series_data(const doc::fb::SeriesDataT& sd)
{
    return doc::encode(sd);
}

// The SeriesData of series i of the figure's document: its last whole buffer.
inline std::optional<doc::fb::SeriesDataT> samples_in(const daemon::FigureModel& model,
                                                      uint64_t                   figure_id,
                                                      uint32_t                   series_index)
{
    auto d = model.document(figure_id, true);
    if (!d)
        return std::nullopt;
    const ipc::FigureSamples* found = nullptr;
    for (const auto&          s : d->samples)
        if (!s.append && s.series_index == series_index)
            found = &s;
    if (!found)
        return std::nullopt;
    return doc::decode<doc::fb::SeriesDataT>(found->data);
}

// The figure's FigureDoc, decoded.
inline std::optional<doc::fb::FigureDocT> doc_of(const daemon::FigureModel& model,
                                                 uint64_t                   figure_id)
{
    auto d = model.document(figure_id, false);
    if (!d)
        return std::nullopt;
    return doc::decode<doc::fb::FigureDocT>(d->doc);
}

}   // namespace spectra::test