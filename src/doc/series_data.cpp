// Samples of a series as fb::SeriesData buffers (see doc_state.hpp).  Built
// and read with the FlatBuffers builder and accessors, not the object API, so
// large arrays are copied once each way.

#include <algorithm>
#include <limits>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"

namespace spectra::doc
{

namespace
{

using Builder = flatbuffers::FlatBufferBuilder;
template <class T>
using Off = flatbuffers::Offset<T>;
template <class T>
using Vec = flatbuffers::Vector<T>;

// Arrays of one buffer, leaving room under FlatBuffers' 2 GB for the rest.
constexpr size_t MAX_SAMPLE_BYTES = (size_t{1} << 31) - (size_t{64} << 20);

Off<Vec<float>> floats(Builder& b, std::span<const float> v)
{
    return b.CreateVector(v.data(), v.size());
}

// Absent vectors read as empty.
template <class T>
std::span<const T> span_of(const Vec<T>* v)
{
    return v ? std::span<const T>(v->data(), v->size()) : std::span<const T>{};
}

// Without samples (NONE) the union is left out, its type too: a type without
// a value is what strict verifiers (Rust's) refuse.
std::vector<uint8_t> finish(Builder& b, const Series& s, fb::SeriesSamples type, Off<void> samples)
{
    fb::SeriesDataBuilder data(b);
    data.add_x_offset(s.x_offset());
    data.add_y_offset(s.y_offset());
    if (type != fb::SeriesSamples::NONE)
    {
        data.add_samples(samples);
        data.add_samples_type(type);
    }
    b.Finish(data.Finish());
    const uint8_t* p = b.GetBufferPointer();
    return {p, p + b.GetSize()};
}

// One buffer of @p s's samples, written by @p write(builder) -> Off<T>.
template <class T, class Write>
std::vector<uint8_t> one(const Series& s, Write&& write)
{
    Builder b;
    b.ForceDefaults(true);
    const Off<T> off = write(b);
    return finish(b, s, fb::SeriesSamplesTraits<T>::enum_value, off.Union());
}

// The chunked line in buffers of @p block points, each passed to @p write.
template <class Write>
bool write_chunked(const ChunkedLineSeries& s, size_t block, Write&& write)
{
    const size_t n   = s.point_count();
    size_t       off = 0;
    do
    {
        const size_t       k   = std::min(block, n - off);
        std::vector<float> xs  = s.x_range(off, k);
        std::vector<float> ys  = s.y_range(off, k);
        const auto         buf = one<fb::ChunkedLineData>(s,
                                                  [&](Builder& b)
                                                  {
                                                      auto x = floats(b, xs);
                                                      auto y = floats(b, ys);
                                                      return fb::CreateChunkedLineData(b, x, y);
                                                  });
        if (!write(std::span<const uint8_t>(buf)))
            return false;
        off += k;
    } while (off < n);
    return true;
}

// Bytes of the arrays one buffer of @p s holds (a chunked line: none, it is
// split).  FlatBuffers only asserts past its 2 GB limit, so this is checked
// before building.
size_t array_bytes(const Series& s)
{
    size_t n = 0;
    auto   f = [&n](size_t count, size_t size = sizeof(float)) { n += count * size; };
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        f(l->x_data().size() + l->y_data().size());
    else if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
        f(sc->x_data().size() + sc->y_data().size() + sc->color_values_data().size());
    else if (const auto* im = dynamic_cast<const ImageSeries*>(&s))
        f(im->data().size());
    else if (const auto* ct = dynamic_cast<const ContourSeries*>(&s))
        f(ct->z_data().size() + ct->x_coords().size() + ct->y_coords().size());
    else if (const auto* bd = dynamic_cast<const BandSeries*>(&s))
        f(bd->x_values().size() * 3);
    else if (const auto* bp = dynamic_cast<const BoxPlotSeries*>(&s))
        for (const auto& st : bp->stats())
            f(st.outliers.size() + 16);
    else if (const auto* vs = dynamic_cast<const ViolinSeries*>(&s))
        for (const auto& v : vs->violins())
            f(v.values.size() + 8);
    else if (const auto* h = dynamic_cast<const HistogramSeries*>(&s))
        f(h->raw_values().size());
    else if (const auto* br = dynamic_cast<const BarSeries*>(&s))
        f(br->bar_positions().size() + br->bar_heights().size());
    else if (const auto* st = dynamic_cast<const StemSeries*>(&s))
        f(st->stem_x().size() + st->stem_y().size());
    else if (const auto* cs = dynamic_cast<const CustomSeries*>(&s))
        f(cs->data_byte_size(), 1);
    else if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        f(l3->x_data().size() * 3);
    else if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
        f(s3->x_data().size() * 3 + s3->color_values_data().size() + s3->sizes_data().size());
    else if (const auto* sf = dynamic_cast<const SurfaceSeries*>(&s))
        f(sf->x_grid().size() + sf->y_grid().size() + sf->z_values().size());
    else if (const auto* m = dynamic_cast<const MeshSeries*>(&s))
        f(m->vertices().size() + m->indices().size());
    return n;
}

}   // namespace

std::vector<std::vector<uint8_t>> encode_samples(const Series& series, size_t block_points)
{
    const Series& s = series;
    // A chunked line's points are 8 bytes; keep each block well inside a buffer.
    const size_t block = std::clamp<size_t>(block_points, 1, MAX_SAMPLE_BYTES / 16);

    if (const auto* c = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        std::vector<std::vector<uint8_t>> out;
        write_chunked(*c,
                      block,
                      [&out](std::span<const uint8_t> b)
                      {
                          out.emplace_back(b.begin(), b.end());
                          return true;
                      });
        return out;
    }
    if (array_bytes(s) > MAX_SAMPLE_BYTES)
        return {};
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        return {one<fb::LineData>(s,
                                  [&](Builder& b)
                                  {
                                      auto x = floats(b, l->x_data());
                                      auto y = floats(b, l->y_data());
                                      return fb::CreateLineData(b, x, y);
                                  })};
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
        return {one<fb::ScatterData>(s,
                                     [&](Builder& b)
                                     {
                                         auto x = floats(b, sc->x_data());
                                         auto y = floats(b, sc->y_data());
                                         auto c = floats(b, sc->color_values_data());
                                         return fb::CreateScatterData(b, x, y, c);
                                     })};
    if (const auto* im = dynamic_cast<const ImageSeries*>(&s))
        return {one<fb::ImageData>(s,
                                   [&](Builder& b)
                                   {
                                       auto v = floats(b, im->data());
                                       return fb::CreateImageData(
                                           b,
                                           static_cast<uint32_t>(im->cols()),
                                           static_cast<uint32_t>(im->rows()),
                                           static_cast<uint8_t>(im->channels()),
                                           v);
                                   })};
    if (const auto* ct = dynamic_cast<const ContourSeries*>(&s))
        return {one<fb::ContourData>(s,
                                     [&](Builder& b)
                                     {
                                         auto z  = floats(b, ct->z_data());
                                         auto xs = Off<Vec<float>>();
                                         auto ys = Off<Vec<float>>();
                                         if (ct->explicit_coordinates())
                                         {
                                             xs = floats(b, ct->x_coords());
                                             ys = floats(b, ct->y_coords());
                                         }
                                         return fb::CreateContourData(
                                             b,
                                             static_cast<uint32_t>(ct->cols()),
                                             static_cast<uint32_t>(ct->rows()),
                                             z,
                                             xs,
                                             ys);
                                     })};
    if (const auto* bd = dynamic_cast<const BandSeries*>(&s))
        return {one<fb::BandData>(s,
                                  [&](Builder& b)
                                  {
                                      auto x  = floats(b, bd->x_values());
                                      auto lo = floats(b, bd->lower_values());
                                      auto hi = floats(b, bd->upper_values());
                                      return fb::CreateBandData(b, x, lo, hi);
                                  })};
    if (const auto* bp = dynamic_cast<const BoxPlotSeries*>(&s))
        return {one<fb::BoxPlotData>(
            s,
            [&](Builder& b)
            {
                std::vector<Off<fb::BoxStats>> boxes;
                const size_t n = std::min(bp->positions().size(), bp->stats().size());
                for (size_t i = 0; i < n; ++i)
                {
                    const BoxPlotStats& st  = bp->stats()[i];
                    auto                out = floats(b, st.outliers);
                    boxes.push_back(fb::CreateBoxStats(
                        b,
                        bp->positions()[i],
                        st.median,
                        st.q1,
                        st.q3,
                        st.whisker_low,
                        st.whisker_high,
                        out,
                        static_cast<uint32_t>(
                            std::min<size_t>(st.count, std::numeric_limits<uint32_t>::max()))));
                }
                return fb::CreateBoxPlotData(b, b.CreateVector(boxes));
            })};
    if (const auto* vs = dynamic_cast<const ViolinSeries*>(&s))
        return {one<fb::ViolinData>(s,
                                    [&](Builder& b)
                                    {
                                        std::vector<Off<fb::ViolinValues>> vio;
                                        for (const auto& v : vs->violins())
                                        {
                                            auto vals = floats(b, v.values);
                                            vio.push_back(
                                                fb::CreateViolinValues(b, v.x_position, vals));
                                        }
                                        return fb::CreateViolinData(b, b.CreateVector(vio));
                                    })};
    if (const auto* h = dynamic_cast<const HistogramSeries*>(&s))
        return {one<fb::HistogramData>(s,
                                       [&](Builder& b)
                                       {
                                           auto v = floats(b, h->raw_values());
                                           return fb::CreateHistogramData(b, v);
                                       })};
    if (const auto* br = dynamic_cast<const BarSeries*>(&s))
        return {one<fb::BarData>(s,
                                 [&](Builder& b)
                                 {
                                     auto p = floats(b, br->bar_positions());
                                     auto v = floats(b, br->bar_heights());
                                     return fb::CreateBarData(b, p, v);
                                 })};
    if (const auto* st = dynamic_cast<const StemSeries*>(&s))
        return {one<fb::StemData>(s,
                                  [&](Builder& b)
                                  {
                                      auto x = floats(b, st->stem_x());
                                      auto y = floats(b, st->stem_y());
                                      return fb::CreateStemData(b, x, y);
                                  })};
    if (const auto* cs = dynamic_cast<const CustomSeries*>(&s))
        return {one<fb::CustomData>(s,
                                    [&](Builder& b)
                                    {
                                        auto bytes =
                                            b.CreateVector(static_cast<const uint8_t*>(cs->data()),
                                                           cs->data_byte_size());
                                        return fb::CreateCustomData(b, cs->element_count(), bytes);
                                    })};
    if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        return {one<fb::Line3DData>(s,
                                    [&](Builder& b)
                                    {
                                        auto x = floats(b, l3->x_data());
                                        auto y = floats(b, l3->y_data());
                                        auto z = floats(b, l3->z_data());
                                        return fb::CreateLine3DData(b, x, y, z);
                                    })};
    if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
        return {one<fb::Scatter3DData>(s,
                                       [&](Builder& b)
                                       {
                                           auto x  = floats(b, s3->x_data());
                                           auto y  = floats(b, s3->y_data());
                                           auto z  = floats(b, s3->z_data());
                                           auto c  = floats(b, s3->color_values_data());
                                           auto sz = floats(b, s3->sizes_data());
                                           return fb::CreateScatter3DData(b, x, y, z, c, sz);
                                       })};
    if (const auto* sf = dynamic_cast<const SurfaceSeries*>(&s))
        return {one<fb::SurfaceData>(s,
                                     [&](Builder& b)
                                     {
                                         auto x = floats(b, sf->x_grid());
                                         auto y = floats(b, sf->y_grid());
                                         auto z = floats(b, sf->z_values());
                                         return fb::CreateSurfaceData(b, x, y, z);
                                     })};
    if (const auto* m = dynamic_cast<const MeshSeries*>(&s))
        return {one<fb::MeshData>(s,
                                  [&](Builder& b)
                                  {
                                      auto v = floats(b, m->vertices());
                                      auto i =
                                          b.CreateVector(m->indices().data(), m->indices().size());
                                      return fb::CreateMeshData(b, v, i);
                                  })};

    // Shape series: their shapes are a property; only the offsets.
    if (dynamic_cast<const ShapeSeries*>(&s) || dynamic_cast<const ShapeSeries3D*>(&s))
    {
        Builder b;
        b.ForceDefaults(true);
        return {finish(b, s, fb::SeriesSamples::NONE, Off<void>())};
    }
    return {};   // a series type without samples here
}

bool write_samples(const Series&                                        series,
                   const std::function<bool(std::span<const uint8_t>)>& write,
                   size_t                                               block_points)
{
    if (const auto* c = dynamic_cast<const ChunkedLineSeries*>(&series))
        return write_chunked(*c, std::clamp<size_t>(block_points, 1, MAX_SAMPLE_BYTES / 16), write);
    const auto buffers = encode_samples(series, block_points);
    if (buffers.empty())
        return false;
    for (const auto& b : buffers)
        if (!write(b))
            return false;
    return true;
}

namespace
{

bool same_size(size_t n, std::initializer_list<size_t> others)
{
    return std::all_of(others.begin(), others.end(), [n](size_t m) { return m == n; });
}

bool apply_one(const fb::SeriesData& d, Series& s)
{
    switch (d.samples_type())
    {
        case fb::SeriesSamples::NONE:
            return true;
        case fb::SeriesSamples::LineData:
        {
            auto* l = dynamic_cast<LineSeries*>(&s);
            auto* v = d.samples_as_LineData();
            if (!l || dynamic_cast<ChunkedLineSeries*>(&s))
                return false;
            l->set_x(span_of(v->x())).set_y(span_of(v->y()));
            return true;
        }
        case fb::SeriesSamples::ScatterData:
        {
            auto* sc = dynamic_cast<ScatterSeries*>(&s);
            auto* v  = d.samples_as_ScatterData();
            if (!sc)
                return false;
            // Per-point values: present ones (empty too) replace the old,
            // absent ones keep them (a client sets them on their own).
            sc->set_x(span_of(v->x())).set_y(span_of(v->y()));
            if (v->color_values())
                sc->color_values(span_of(v->color_values()));
            return true;
        }
        case fb::SeriesSamples::ChunkedLineData:
        {
            auto* c = dynamic_cast<ChunkedLineSeries*>(&s);
            auto* v = d.samples_as_ChunkedLineData();
            if (!c || span_of(v->x()).size() != span_of(v->y()).size())
                return false;
            if (!span_of(v->x()).empty())
                c->append_batch(span_of(v->x()), span_of(v->y()));
            return true;
        }
        case fb::SeriesSamples::ImageData:
        {
            auto*        im = dynamic_cast<ImageSeries*>(&s);
            auto*        v  = d.samples_as_ImageData();
            const size_t ch = v->channels() == 4 ? 4 : 1;
            const auto   px = span_of(v->values());
            if (!im || v->channels() != ch
                || px.size() != static_cast<size_t>(v->cols()) * v->rows() * ch)
                return false;
            if (ch == 4)
                im->set_rgba(px, v->cols(), v->rows(), 4);
            else
                im->set_data(px, v->cols(), v->rows());
            return true;
        }
        case fb::SeriesSamples::ContourData:
        {
            auto*      ct = dynamic_cast<ContourSeries*>(&s);
            auto*      v  = d.samples_as_ContourData();
            const auto z  = span_of(v->z());
            const auto xs = span_of(v->x_coords());
            const auto ys = span_of(v->y_coords());
            if (!ct || z.size() != static_cast<size_t>(v->cols()) * v->rows())
                return false;
            const bool coords = v->x_coords() || v->y_coords();
            if (coords && (xs.size() != v->cols() || ys.size() != v->rows()))
                return false;
            ct->set_data(z, v->cols(), v->rows());
            if (coords)
                ct->set_coordinates(xs, ys);
            return true;
        }
        case fb::SeriesSamples::BandData:
        {
            auto*      bd = dynamic_cast<BandSeries*>(&s);
            auto*      v  = d.samples_as_BandData();
            const auto x  = span_of(v->x());
            if (!bd
                || !same_size(x.size(), {span_of(v->lower()).size(), span_of(v->upper()).size()}))
                return false;
            bd->set_data(x, span_of(v->lower()), span_of(v->upper()));
            return true;
        }
        case fb::SeriesSamples::BoxPlotData:
        {
            auto* bp = dynamic_cast<BoxPlotSeries*>(&s);
            auto* v  = d.samples_as_BoxPlotData();
            if (!bp || !bp->positions().empty())
                return false;
            if (v->boxes())
                for (const fb::BoxStats* box : *v->boxes())
                {
                    BoxPlotStats st;
                    st.median       = box->median();
                    st.q1           = box->q1();
                    st.q3           = box->q3();
                    st.whisker_low  = box->whisker_low();
                    st.whisker_high = box->whisker_high();
                    const auto out  = span_of(box->outliers());
                    st.outliers.assign(out.begin(), out.end());
                    st.count = box->count();
                    bp->add_box(box->position(), std::move(st));
                }
            return true;
        }
        case fb::SeriesSamples::ViolinData:
        {
            auto* vs = dynamic_cast<ViolinSeries*>(&s);
            auto* v  = d.samples_as_ViolinData();
            if (!vs || !vs->violins().empty())
                return false;
            if (v->violins())
                for (const fb::ViolinValues* vio : *v->violins())
                    vs->add_violin(vio->position(), span_of(vio->values()));
            return true;
        }
        case fb::SeriesSamples::HistogramData:
        {
            auto* h = dynamic_cast<HistogramSeries*>(&s);
            if (!h)
                return false;
            h->set_data(span_of(d.samples_as_HistogramData()->values()), h->bins());
            return true;
        }
        case fb::SeriesSamples::BarData:
        {
            auto*      br = dynamic_cast<BarSeries*>(&s);
            auto*      v  = d.samples_as_BarData();
            const auto p  = span_of(v->positions());
            if (!br || p.size() != span_of(v->heights()).size())
                return false;
            br->set_data(p, span_of(v->heights()));
            return true;
        }
        case fb::SeriesSamples::StemData:
        {
            auto*      st = dynamic_cast<StemSeries*>(&s);
            auto*      v  = d.samples_as_StemData();
            const auto x  = span_of(v->x());
            if (!st || x.size() != span_of(v->y()).size())
                return false;
            st->set_data(x, span_of(v->y()));
            return true;
        }
        case fb::SeriesSamples::CustomData:
        {
            auto*      cs    = dynamic_cast<CustomSeries*>(&s);
            auto*      v     = d.samples_as_CustomData();
            const auto bytes = span_of(v->bytes());
            if (!cs)
                return false;
            cs->set_data(bytes.data(), bytes.size(), static_cast<size_t>(v->element_count()));
            return true;
        }
        case fb::SeriesSamples::Line3DData:
        {
            auto* l3 = dynamic_cast<LineSeries3D*>(&s);
            auto* v  = d.samples_as_Line3DData();
            if (!l3)
                return false;
            l3->set_x(span_of(v->x())).set_y(span_of(v->y())).set_z(span_of(v->z()));
            return true;
        }
        case fb::SeriesSamples::Scatter3DData:
        {
            auto* s3 = dynamic_cast<ScatterSeries3D*>(&s);
            auto* v  = d.samples_as_Scatter3DData();
            if (!s3)
                return false;
            // Per-point values: present ones (empty too) replace the old,
            // absent ones keep them.
            s3->set_x(span_of(v->x())).set_y(span_of(v->y())).set_z(span_of(v->z()));
            if (v->color_values())
                s3->color_values(span_of(v->color_values()));
            if (v->sizes())
                s3->sizes(span_of(v->sizes()));
            return true;
        }
        case fb::SeriesSamples::SurfaceData:
        {
            auto*      sf = dynamic_cast<SurfaceSeries*>(&s);
            auto*      v  = d.samples_as_SurfaceData();
            const auto x  = span_of(v->x_grid());
            const auto y  = span_of(v->y_grid());
            const auto z  = span_of(v->z());
            if (!sf || z.size() != x.size() * y.size())
                return false;
            sf->set_data(x, y, z);
            return true;
        }
        case fb::SeriesSamples::MeshData:
        {
            auto*      m   = dynamic_cast<MeshSeries*>(&s);
            auto*      v   = d.samples_as_MeshData();
            const auto vtx = span_of(v->vertices());
            const auto idx = span_of(v->indices());
            if (!m || vtx.size() % 6 != 0 || idx.size() % 3 != 0)
                return false;
            const size_t count = vtx.size() / 6;
            if (std::any_of(idx.begin(), idx.end(), [count](uint32_t i) { return i >= count; }))
                return false;
            m->set_vertices(vtx);
            m->set_indices(idx);
            return true;
        }
    }
    return false;   // a samples type this build does not know
}

}   // namespace

bool verify_samples(std::span<const uint8_t> bytes)
{
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    return verifier.VerifyBuffer<fb::SeriesData>(nullptr);
}

bool client_samples_ok(std::span<const uint8_t> bytes)
{
    if (!verify_samples(bytes))
        return false;
    const fb::SeriesData* d = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    switch (d->samples_type())
    {
        case fb::SeriesSamples::NONE:
            return false;
        case fb::SeriesSamples::LineData:
        {
            auto* v = d->samples_as_LineData();
            return span_of(v->x()).size() == span_of(v->y()).size();
        }
        case fb::SeriesSamples::ScatterData:
        {
            auto* v = d->samples_as_ScatterData();
            return span_of(v->x()).size() == span_of(v->y()).size();
        }
        case fb::SeriesSamples::Line3DData:
        {
            auto* v = d->samples_as_Line3DData();
            return same_size(span_of(v->x()).size(),
                             {span_of(v->y()).size(), span_of(v->z()).size()});
        }
        case fb::SeriesSamples::Scatter3DData:
        {
            auto* v = d->samples_as_Scatter3DData();
            return same_size(span_of(v->x()).size(),
                             {span_of(v->y()).size(), span_of(v->z()).size()});
        }
        default:
            return true;   // apply_samples() checks the other types' sizes
    }
}

bool apply_samples(std::span<const uint8_t> bytes, Series& series)
{
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!verifier.VerifyBuffer<fb::SeriesData>(nullptr))
        return false;
    const fb::SeriesData* d = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    if (!apply_one(*d, series))
        return false;
    series.x_offset(d->x_offset());
    series.y_offset(d->y_offset());
    return true;
}

}   // namespace spectra::doc
