#pragma once

// Node-by-node comparison of two documents for the document-state tests.

#include <gtest/gtest.h>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <string>
#include <vector>

#include "doc/doc_state.hpp"

namespace spectra::test
{

using namespace spectra::doc;

template <class S>
inline void expect_same_node(const S& got, const S& want, const std::string& where)
{
    const auto d = diff(want, got);
    EXPECT_TRUE(d.empty()) << where << " changed: " << prop_names<S>(d);
}

// Compares two documents node by node, naming what differs.
inline void expect_same_doc(const fb::FigureDocT& got, const fb::FigureDocT& want)
{
    ASSERT_TRUE(got.figure && want.figure);
    expect_same_node(*got.figure, *want.figure, std::string("figure"));
    EXPECT_EQ(got.grid_rows, want.grid_rows);
    EXPECT_EQ(got.grid_cols, want.grid_cols);
    ASSERT_EQ(got.axes.size(), want.axes.size());
    for (size_t i = 0; i < want.axes.size(); ++i)
    {
        const auto&       g     = *got.axes[i];
        const auto&       w     = *want.axes[i];
        const std::string where = "axes " + std::to_string(i);
        EXPECT_EQ(g.cell, w.cell) << where;
        EXPECT_EQ(g.twin_of, w.twin_of) << where;
        ASSERT_EQ(g.axes.type, w.axes.type) << where;
#define SPECTRA_CMP_AXES(State, Class)       \
    if (const auto* ws = w.axes.As##State()) \
        expect_same_node(*g.axes.As##State(), *ws, where);
        SPECTRA_DOC_AXES_KIND(SPECTRA_CMP_AXES)
#undef SPECTRA_CMP_AXES
        ASSERT_EQ(g.annotations.size(), w.annotations.size()) << where;
        for (size_t k = 0; k < w.annotations.size(); ++k)
            expect_same_node(*g.annotations[k], *w.annotations[k], where + " annotation");
    }
    ASSERT_EQ(got.series.size(), want.series.size());
    for (size_t i = 0; i < want.series.size(); ++i)
    {
        const auto&       g     = *got.series[i];
        const auto&       w     = *want.series[i];
        const std::string where = "series " + std::to_string(i) + " (" + w.series->label + ")";
        EXPECT_EQ(g.axes, w.axes) << where;
        EXPECT_EQ(g.plugin_type, w.plugin_type) << where;
        expect_same_node(*g.series, *w.series, where);
        ASSERT_EQ(g.kind.type, w.kind.type) << where;
#define SPECTRA_CMP_KIND(State, Class)       \
    if (const auto* ws = w.kind.As##State()) \
        expect_same_node(*g.kind.As##State(), *ws, where);
        SPECTRA_DOC_SERIES_KIND(SPECTRA_CMP_KIND)
#undef SPECTRA_CMP_KIND
    }
}

// Samples of every series of @p figure, in document order: one list of
// decoded buffers per series.
inline std::vector<std::vector<fb::SeriesDataT>> samples_of(const Figure& figure,
                                                            size_t        block_points)
{
    std::vector<std::vector<fb::SeriesDataT>> out;
    for (const Series* s : document_series(figure))
    {
        auto& bufs = out.emplace_back();
        for (const auto& bytes : encode_samples(*s, block_points))
        {
            auto d = decode<fb::SeriesDataT>(bytes);
            EXPECT_TRUE(d.has_value());
            bufs.push_back(d ? std::move(*d) : fb::SeriesDataT{});
        }
    }
    return out;
}

// A fill for apply_document() from encode_samples() buffers per series.
inline SeriesFill fill_from(const std::vector<std::vector<std::vector<uint8_t>>>& samples)
{
    return [&samples](size_t index, Series& s)
    {
        if (index >= samples.size())
            return false;
        for (const auto& bytes : samples[index])
            if (!apply_samples(bytes, s))
                return false;
        return true;
    };
}

inline void expect_same_samples(const std::vector<std::vector<fb::SeriesDataT>>& got,
                                const std::vector<std::vector<fb::SeriesDataT>>& want)
{
    ASSERT_EQ(got.size(), want.size());
    for (size_t i = 0; i < want.size(); ++i)
    {
        ASSERT_EQ(got[i].size(), want[i].size()) << "series " << i << ": buffers";
        for (size_t k = 0; k < want[i].size(); ++k)
            EXPECT_TRUE(got[i][k] == want[i][k])
                << "series " << i << ", buffer " << k << ": samples differ (type "
                << static_cast<int>(want[i][k].samples.type) << ")";
    }
}

}   // namespace spectra::test
