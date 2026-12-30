// Samples of a series as fb::SeriesData buffers (see doc_state.hpp).  Built
// and read with the FlatBuffers builder and accessors, not the object API, so
// large arrays are copied once each way.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "data/sample_view.hpp"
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
constexpr size_t MAX_BLOCK_POINTS = MAX_SAMPLE_BYTES / 32;

Off<Vec<float>> floats(Builder& b, std::span<const float> v)
{
    return b.CreateVector(v.data(), v.size());
}

// Whether a float cannot hold one of the samples exactly.
bool needs_doubles(const data::SampleView& v)
{
    bool found = false;
    v.for_each_run(0,
                   v.size(),
                   [&found](auto run, size_t)
                   {
                       if constexpr (std::is_same_v<decltype(run), std::span<const double>>)
                           found = found || !std::all_of(run.begin(), run.end(), data::fits_float);
                   });
    return found;
}

template <class T>
Off<Vec<T>> copied(Builder& b, const data::SampleView& v)
{
    T*         out = nullptr;
    const auto off = b.CreateUninitializedVector(v.size(), &out);
    v.for_each_run(0,
                   v.size(),
                   [out](auto run, size_t at)
                   {
                       std::transform(run.begin(),
                                      run.end(),
                                      out + at,
                                      [](auto value) { return static_cast<T>(value); });
                   });
    return off;
}

// One axis of a line or scatter: in the schema's float array, or in its double
// one when the samples need it.
struct Axis
{
    Off<Vec<float>>  f32;
    Off<Vec<double>> f64;
};

Axis axis(Builder& b, const data::SampleView& v)
{
    Axis a;
    if (needs_doubles(v))
        a.f64 = copied<double>(b, v);
    else
        a.f32 = copied<float>(b, v);
    return a;
}

// One axis of a 3D series: always in the float array, for readers of before the
// double one, and also in that when the samples need it.
Axis axis_3d(Builder& b, const data::SampleView& v)
{
    Axis a;
    a.f32 = copied<float>(b, v);
    if (needs_doubles(v))
        a.f64 = copied<double>(b, v);
    return a;
}

size_t axis_3d_bytes(const data::SampleView& v)
{
    return v.size() * (sizeof(float) + (needs_doubles(v) ? sizeof(double) : 0));
}

size_t axis_bytes(const data::SampleView& v)
{
    return v.size() * (needs_doubles(v) ? sizeof(double) : sizeof(float));
}

// Absent vectors read as empty.
template <class T>
std::span<const T> span_of(const Vec<T>* v)
{
    return v ? std::span<const T>(v->data(), v->size()) : std::span<const T>{};
}

using Stored = spectra::detail::StoredSamples;
using spectra::detail::size_of;
using spectra::detail::value_at;

// The samples of an axis: its doubles when it has them.
Stored::Values values_of(const Vec<float>* f32, const Vec<double>* f64)
{
    if (f64)
        return {.floats = {}, .doubles = span_of(f64)};
    return {.floats = span_of(f32), .doubles = {}};
}

// x and y of a LineData, ScatterData or ChunkedLineData.
template <class T>
Stored::Values x_of(const T* v)
{
    return values_of(v->x(), v->x64());
}
template <class T>
Stored::Values y_of(const T* v)
{
    return values_of(v->y(), v->y64());
}

template <class T>
Stored::Values z_of(const T* v)
{
    return values_of(v->z(), v->z64());
}

// The third coordinate of the points of a LineData or ScatterData: one for each, or
// none.
template <class T>
Stored::Values depth_of(const T* v)
{
    const Stored::Values z = z_of(v);
    return size_of(z) == size_of(x_of(v)) && size_of(z) == size_of(y_of(v)) ? z : Stored::Values{};
}

// Calls @p use with the span that holds @p v.
template <class Use>
void with_span(const Stored::Values& v, Use&& use)
{
    if (!v.doubles.empty())
        use(v.doubles);
    else
        use(v.floats);
}

template <class S>
void set_points_3d(S& s, const Stored::Values& x, const Stored::Values& y, const Stored::Values& z)
{
    with_span(x, [&s](auto v) { s.set_x(v); });
    with_span(y, [&s](auto v) { s.set_y(v); });
    with_span(z, [&s](auto v) { s.set_z(v); });
}

// The numbers as doubles; @p own holds them if they were floats.
std::span<const double> as_doubles(const Stored::Values& v, std::vector<double>& own)
{
    if (!v.doubles.empty())
        return v.doubles;
    own.assign(v.floats.begin(), v.floats.end());
    return own;
}

// The offsets of a series, which go into every buffer of it.  Its time shift is a
// property of its own.
struct Offsets
{
    double x = 0.0;
    double y = 0.0;
    Offsets(const Series& s) : x(Stored::source_x_offset(s)), y(s.y_offset()) {}
};

// Without samples (NONE) the union is left out, its type too: a type without
// a value is what strict verifiers (Rust's) refuse.
std::vector<uint8_t> finish(Builder& b, const Offsets& s, fb::SeriesSamples type, Off<void> samples)
{
    fb::SeriesDataBuilder data(b);
    data.add_x_offset(s.x);
    data.add_y_offset(s.y);
    if (type != fb::SeriesSamples::NONE)
    {
        data.add_samples(samples);
        data.add_samples_type(type);
    }
    b.Finish(data.Finish());
    const uint8_t* p = b.GetBufferPointer();
    return {p, p + b.GetSize()};
}

// One buffer of the samples of a series with offsets @p s, written by @p write(builder) -> Off<T>.
// @p bytes: about how long its arrays are together.
template <class T, class Write>
std::vector<uint8_t> one(const Offsets& s, Write&& write, size_t bytes = 0)
{
    Builder b(bytes + 1024);
    b.ForceDefaults(true);
    const Off<T> off = write(b);
    return finish(b, s, fb::SeriesSamplesTraits<T>::enum_value, off.Union());
}

// A chunked line in buffers of @p block points, each passed to @p write.
template <class Write>
bool write_chunked(const Offsets&          s,
                   const data::SampleView& xs,
                   const data::SampleView& ys,
                   size_t                  block,
                   Write&&                 write)
{
    const size_t n   = std::min(xs.size(), ys.size());
    size_t       off = 0;
    do
    {
        const size_t k   = std::min(block, n - off);
        const auto   buf = one<fb::ChunkedLineData>(
            s,
            [&](Builder& b)
            {
                const Axis x = axis(b, xs.subview(off, k));
                const Axis y = axis(b, ys.subview(off, k));
                return fb::CreateChunkedLineData(b, x.f32, y.f32, x.f64, y.f64);
            });
        if (!write(std::span<const uint8_t>(buf)))
            return false;
        off += k;
    } while (off < n);
    return true;
}

// A line or scatter as one buffer.  @p depth: its third coordinate, or empty.
std::vector<uint8_t> line_buffer(const Offsets&          s,
                                 const data::SampleView& xs,
                                 const data::SampleView& ys,
                                 const data::SampleView& depth)
{
    return one<fb::LineData>(
        s,
        [&](Builder& b)
        {
            const Axis x = axis(b, xs);
            const Axis y = axis(b, ys);
            const Axis z = depth.size() > 0 ? axis(b, depth) : Axis{};
            return fb::CreateLineData(b, x.f32, y.f32, x.f64, y.f64, z.f32, z.f64);
        });
}

std::vector<uint8_t> scatter_buffer(const Offsets&          s,
                                    const data::SampleView& xs,
                                    const data::SampleView& ys,
                                    const data::SampleView& depth,
                                    std::span<const float>  colors)
{
    return one<fb::ScatterData>(
        s,
        [&](Builder& b)
        {
            const Axis x = axis(b, xs);
            const Axis y = axis(b, ys);
            const Axis z = depth.size() > 0 ? axis(b, depth) : Axis{};
            const auto c = floats(b, colors);
            return fb::CreateScatterData(b, x.f32, y.f32, c, x.f64, y.f64, z.f32, z.f64);
        });
}

// @p states: indices into the names, NaN = none (StateSeries::columns()).
std::vector<uint8_t> states_buffer(const Offsets&                  s,
                                   const data::SampleView&         xs,
                                   const data::SampleView&         states,
                                   const std::vector<std::string>& names,
                                   std::span<const uint32_t>       slots)
{
    return one<fb::StatesData>(
        s,
        [&](Builder& b)
        {
            const Axis x       = axis(b, xs);
            int32_t*   indices = nullptr;
            const auto index   = b.CreateUninitializedVector(states.size(), &indices);
            states.for_each_run(0,
                                states.size(),
                                [indices](auto run, size_t at)
                                {
                                    for (const auto v : run)
                                        indices[at++] = v >= 0 ? static_cast<int32_t>(v)
                                                               : StateSeries::NO_STATE;
                                });
            const auto n = b.CreateVectorOfStrings(names);
            const auto c = b.CreateVector(slots.data(), slots.size());
            return fb::CreateStatesData(b, x.f32, x.f64, index, n, c);
        });
}

// Points [first, first + count) of a line or scatter as one buffer.  An edit of
// points leaves their third coordinate and does not name it (@p with_depth).
data::SampleView depth_part(const Series& s, size_t first, size_t count, bool with_depth)
{
    const data::SampleView all = depth_samples(s);
    return with_depth && all.size() > 0 ? all.subview(first, count) : data::SampleView{};
}

std::vector<uint8_t> encode_xy(const LineSeries& s,
                               size_t            first,
                               size_t            count,
                               bool              with_depth = false)
{
    return line_buffer(s,
                       x_samples(s).subview(first, count),
                       y_samples(s).subview(first, count),
                       depth_part(s, first, count, with_depth));
}

std::vector<uint8_t> encode_xy(const ScatterSeries& s,
                               size_t               first,
                               size_t               count,
                               bool                 with_colors = false,
                               bool                 with_depth  = false)
{
    const data::SampleView depth = depth_part(s, first, count, with_depth);
    return one<fb::ScatterData>(
        s,
        [&](Builder& b)
        {
            const Axis x = axis(b, x_samples(s).subview(first, count));
            const Axis y = axis(b, y_samples(s).subview(first, count));
            const Axis z = depth.size() > 0 ? axis(b, depth) : Axis{};
            // Absent colour values keep the reader's.
            const auto c = with_colors ? floats(b, s.color_values_data()) : Off<Vec<float>>();
            return fb::CreateScatterData(b, x.f32, y.f32, c, x.f64, y.f64, z.f32, z.f64);
        });
}

// x, y and z of the points of a 3D series.
using Points3D = std::array<data::SampleView, 3>;

template <class S>
Points3D points_3d(const S& s, size_t first, size_t count)
{
    const auto part = [=](const data::SampleView& v) { return v.subview(first, count); };
    return {part(s.x_samples()), part(s.y_samples()), part(s.z_samples())};
}

Points3D points_3d(const Stored::Lent3D& p)
{
    return {p[0].samples(), p[1].samples(), p[2].samples()};
}

Off<fb::Line3DData> line_3d(Builder& b, const Points3D& p)
{
    const Axis x = axis_3d(b, p[0]);
    const Axis y = axis_3d(b, p[1]);
    const Axis z = axis_3d(b, p[2]);
    return fb::CreateLine3DData(b, x.f32, y.f32, z.f32, x.f64, y.f64, z.f64);
}

// Colour values and sizes that are not given keep the reader's.
Off<fb::Scatter3DData> scatter_3d(Builder&                  b,
                                  const Points3D&           p,
                                  const std::vector<float>* color_values = nullptr,
                                  const std::vector<float>* sizes        = nullptr)
{
    const Axis x = axis_3d(b, p[0]);
    const Axis y = axis_3d(b, p[1]);
    const Axis z = axis_3d(b, p[2]);
    const auto c = color_values ? floats(b, *color_values) : Off<Vec<float>>();
    const auto r = sizes ? floats(b, *sizes) : Off<Vec<float>>();
    return fb::CreateScatter3DData(b, x.f32, y.f32, z.f32, c, r, x.f64, y.f64, z.f64);
}

// Bytes of the arrays one buffer of @p s holds (a chunked line: none, it is
// split).  FlatBuffers only asserts past its 2 GB limit, so this is checked
// before building.
size_t array_bytes(const Series& s)
{
    size_t n = 0;
    auto   f = [&n](size_t count, size_t size = sizeof(float)) { n += count * size; };
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        f(axis_bytes(x_samples(*l)) + axis_bytes(y_samples(*l)) + axis_bytes(depth_samples(*l)), 1);
    else if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
    {
        f(axis_bytes(x_samples(*sc)) + axis_bytes(y_samples(*sc)) + axis_bytes(depth_samples(*sc)),
          1);
        f(sc->color_values_data().size());
    }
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
    else if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        f(axis_bytes(states->columns().x()), 1);
        f(states->point_count(), sizeof(int32_t));
        for (const std::string& name : states->state_names())
            f(name.size() + 16, 1);
    }
    else if (const auto* cs = dynamic_cast<const CustomSeries*>(&s))
        f(cs->data_byte_size(), 1);
    else if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        f(axis_3d_bytes(l3->x_samples()) + axis_3d_bytes(l3->y_samples())
              + axis_3d_bytes(l3->z_samples()),
          1);
    else if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        f(axis_3d_bytes(s3->x_samples()) + axis_3d_bytes(s3->y_samples())
              + axis_3d_bytes(s3->z_samples()),
          1);
        f(s3->color_values_data().size() + s3->sizes_data().size());
    }
    else if (const auto* sf = dynamic_cast<const SurfaceSeries*>(&s))
        f(axis_3d_bytes(sf->x_grid_samples()) + axis_3d_bytes(sf->y_grid_samples())
              + axis_3d_bytes(sf->z_samples()),
          1);
    else if (const auto* m = dynamic_cast<const MeshSeries*>(&s))
        f(axis_3d_bytes(m->vertex_samples()) + m->indices().size() * sizeof(uint32_t), 1);
    return n;
}

using Encoder = std::function<std::vector<uint8_t>()>;

// Makes the one buffer of a series that lends its samples (SharedValues), also
// after the series changed; nothing for any other series.  @p bytes: array_bytes().
Encoder lent_encoder(const Series& s, size_t bytes)
{
    const Offsets offsets = s;
    if (const auto* im = dynamic_cast<const ImageSeries*>(&s))
        return [offsets,
                bytes,
                values   = Stored::values(*im),
                cols     = static_cast<uint32_t>(im->cols()),
                rows     = static_cast<uint32_t>(im->rows()),
                channels = static_cast<uint8_t>(im->channels())]
        {
            return one<fb::ImageData>(
                offsets,
                [&](Builder& b)
                { return fb::CreateImageData(b, cols, rows, channels, floats(b, *values)); },
                bytes);
        };
    if (const auto* ct = dynamic_cast<const ContourSeries*>(&s))
    {
        const bool given = ct->explicit_coordinates();
        const auto copy  = [](std::span<const float> v)
        { return std::vector<float>(v.begin(), v.end()); };
        Offsets at = offsets;
        if (given)
        {
            at.x += ct->x_origin();
            at.y += ct->y_origin();
        }
        return [at,
                bytes,
                given,
                values = Stored::values(*ct),
                x      = copy(ct->x_coords()),
                y      = copy(ct->y_coords()),
                cols   = static_cast<uint32_t>(ct->cols()),
                rows   = static_cast<uint32_t>(ct->rows())]
        {
            return one<fb::ContourData>(
                at,
                [&](Builder& b)
                {
                    const auto z  = floats(b, *values);
                    const auto xs = given ? floats(b, x) : Off<Vec<float>>();
                    const auto ys = given ? floats(b, y) : Off<Vec<float>>();
                    return fb::CreateContourData(b, cols, rows, z, xs, ys);
                },
                bytes);
        };
    }
    if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&s))
        return [offsets, bytes, points = Stored::points(*l3)]
        {
            return one<fb::Line3DData>(
                offsets,
                [&](Builder& b) { return line_3d(b, points_3d(points)); },
                bytes);
        };
    if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        const auto c = s3->color_values_data();
        const auto r = s3->sizes_data();
        return [offsets,
                bytes,
                points = Stored::points(*s3),
                colors = std::vector<float>(c.begin(), c.end()),
                sizes  = std::vector<float>(r.begin(), r.end())]
        {
            return one<fb::Scatter3DData>(
                offsets,
                [&](Builder& b) { return scatter_3d(b, points_3d(points), &colors, &sizes); },
                bytes);
        };
    }
    if (const auto* sf = dynamic_cast<const SurfaceSeries*>(&s))
        return [offsets, bytes, points = Stored::points(*sf)]
        {
            return one<fb::SurfaceData>(
                offsets,
                [&](Builder& b)
                {
                    const Axis x = axis_3d(b, points[0].samples());
                    const Axis y = axis_3d(b, points[1].samples());
                    const Axis z = axis_3d(b, points[2].samples());
                    return fb::CreateSurfaceData(b, x.f32, y.f32, z.f32, x.f64, y.f64, z.f64);
                },
                bytes);
        };
    if (const auto* m = dynamic_cast<const MeshSeries*>(&s))
        return [offsets, bytes, vertices = Stored::vertices(*m), indices = Stored::indices(*m)]
        {
            return one<fb::MeshData>(
                offsets,
                [&](Builder& b)
                {
                    const Axis v = axis_3d(b, vertices.samples());
                    const auto i = b.CreateVector(indices->data(), indices->size());
                    return fb::CreateMeshData(b, v.f32, i, v.f64);
                },
                bytes);
        };
    return {};
}

}   // namespace

std::vector<std::vector<uint8_t>> encode_samples(const Series& series, size_t block_points)
{
    const Series& s = series;
    // A point is up to 16 bytes; keep each block well inside a buffer.
    const size_t block = std::clamp<size_t>(block_points, 1, MAX_BLOCK_POINTS);

    if (const auto* c = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        std::vector<std::vector<uint8_t>> out;
        write_chunked(*c,
                      Stored::x(*c),
                      Stored::y(*c),
                      block,
                      [&out](std::span<const uint8_t> b)
                      {
                          out.emplace_back(b.begin(), b.end());
                          return true;
                      });
        return out;
    }
    const size_t bytes = array_bytes(s);
    if (bytes > MAX_SAMPLE_BYTES)
        return {};
    if (const auto* l = dynamic_cast<const LineSeries*>(&s))
        return {line_buffer(s, x_samples(*l), y_samples(*l), depth_samples(*l))};
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&s))
        return {scatter_buffer(s,
                               x_samples(*sc),
                               y_samples(*sc),
                               depth_samples(*sc),
                               sc->color_values_data())};
    if (const auto* st = dynamic_cast<const StateSeries*>(&s))
        return {states_buffer(s,
                              st->columns().x(),
                              st->columns().y(),
                              st->state_names(),
                              st->state_slots())};
    if (const Encoder encode = lent_encoder(s, bytes))
    {
        std::vector<std::vector<uint8_t>> out;
        out.push_back(encode());
        return out;
    }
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

    // Shape series: their shapes are a property; only the offsets.
    if (dynamic_cast<const ShapeSeries*>(&s) || dynamic_cast<const ShapeSeries3D*>(&s))
    {
        Builder b;
        b.ForceDefaults(true);
        return {finish(b, s, fb::SeriesSamples::NONE, Off<void>())};
    }
    return {};   // a series type without samples here
}

bool samples_need_doubles(const Series& series)
{
    if (const auto* st = dynamic_cast<const StateSeries*>(&series))
        return needs_doubles(st->columns().x());
    if (const auto* c = dynamic_cast<const ChunkedLineSeries*>(&series))
        return needs_doubles(Stored::x(*c)) || needs_doubles(Stored::y(*c));
    if (const auto* l = dynamic_cast<const LineSeries*>(&series))
        return needs_doubles(x_samples(*l)) || needs_doubles(y_samples(*l));
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&series))
        return needs_doubles(x_samples(*sc)) || needs_doubles(y_samples(*sc));
    return false;
}

bool write_samples(const Series&                                        series,
                   const std::function<bool(std::span<const uint8_t>)>& write,
                   size_t                                               block_points)
{
    return SamplesCopy(series).write(write, block_points);
}

struct SamplesCopy::Points
{
    enum class Type
    {
        Line,
        Scatter,
        Chunked,
        States,
    };
    Type                     type;
    Offsets                  offsets;
    Stored::Columns          columns;
    std::vector<float>       colors = {};   // of a scatter
    std::vector<std::string> names  = {};   // of states
    std::vector<uint32_t>    slots  = {};
    data::Column             depth  = data::Column();   // of a line or scatter; shares the samples
};

SamplesCopy::SamplesCopy(const Series& series)
{
    using Type = Points::Type;
    if (const auto* c = dynamic_cast<const ChunkedLineSeries*>(&series))
        points_ = std::make_shared<Points>(Points{Type::Chunked, series, Stored::columns(*c)});
    else if (const auto* l = dynamic_cast<const LineSeries*>(&series))
        points_ = std::make_shared<Points>(Points{.type    = Type::Line,
                                                  .offsets = series,
                                                  .columns = Stored::columns(*l),
                                                  .depth   = l->columns().depth()});
    else if (const auto* sc = dynamic_cast<const ScatterSeries*>(&series))
    {
        const auto colors = sc->color_values_data();
        points_           = std::make_shared<Points>(Points{.type    = Type::Scatter,
                                                            .offsets = series,
                                                            .columns = Stored::columns(*sc),
                                                            .colors  = {colors.begin(), colors.end()},
                                                            .depth   = sc->columns().depth()});
    }
    else if (const auto* st = dynamic_cast<const StateSeries*>(&series))
    {
        const auto slots = st->state_slots();
        points_          = std::make_shared<Points>(Points{.type    = Type::States,
                                                           .offsets = series,
                                                           .columns = Stored::columns(*st),
                                                           .names   = st->state_names(),
                                                           .slots   = {slots.begin(), slots.end()}});
    }
    else if (const size_t bytes = array_bytes(series); bytes <= MAX_SAMPLE_BYTES)
    {
        encode_ = lent_encoder(series, bytes);
        if (!encode_)
            encoded_ = encode_samples(series);
    }
}

bool SamplesCopy::needs_doubles() const
{
    return points_
           && (spectra::doc::needs_doubles(data::SampleView(points_->columns.first))
               || spectra::doc::needs_doubles(data::SampleView(points_->columns.second)));
}

bool SamplesCopy::write(const std::function<bool(std::span<const uint8_t>)>& write,
                        size_t                                               block_points) const
{
    if (encode_)
        return write(encode_());
    if (!points_)
        return !encoded_.empty() && std::ranges::all_of(encoded_, write);
    const data::SampleView x(points_->columns.first);
    const data::SampleView y(points_->columns.second);
    if (points_->type == Points::Type::Chunked)
        return write_chunked(points_->offsets,
                             x,
                             y,
                             std::clamp<size_t>(block_points, 1, MAX_BLOCK_POINTS),
                             write);
    const data::SampleView depth(points_->depth);
    if (axis_bytes(x) + axis_bytes(y) + axis_bytes(depth) + points_->colors.size() * sizeof(float)
        > MAX_SAMPLE_BYTES)
        return false;
    if (points_->type == Points::Type::States)
        return write(states_buffer(points_->offsets, x, y, points_->names, points_->slots));
    return write(points_->type == Points::Type::Line
                     ? line_buffer(points_->offsets, x, y, depth)
                     : scatter_buffer(points_->offsets, x, y, depth, points_->colors));
}

namespace
{

bool same_size(size_t n, std::initializer_list<size_t> others)
{
    return std::all_of(others.begin(), others.end(), [n](size_t m) { return m == n; });
}

bool apply_one(const fb::SeriesData& d, Series& s, bool check_only)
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
            if (check_only)
                return true;
            Stored::set(*l, x_of(v), y_of(v));
            if (const auto depth = depth_of(v); size_of(depth) > 0)
                Stored::set_depth(*l, spectra::detail::column_of(depth));
            return true;
        }
        case fb::SeriesSamples::ScatterData:
        {
            auto* sc = dynamic_cast<ScatterSeries*>(&s);
            auto* v  = d.samples_as_ScatterData();
            if (!sc)
                return false;
            if (check_only)
                return true;
            // Per-point values: present ones (empty too) replace the old,
            // absent ones keep them (a client sets them on their own).
            Stored::set(*sc, x_of(v), y_of(v));
            if (const auto depth = depth_of(v); size_of(depth) > 0)
                Stored::set_depth(*sc, spectra::detail::column_of(depth));
            if (v->color_values())
                sc->color_values(span_of(v->color_values()));
            return true;
        }
        case fb::SeriesSamples::ChunkedLineData:
        {
            auto* c = dynamic_cast<ChunkedLineSeries*>(&s);
            auto* v = d.samples_as_ChunkedLineData();
            if (!c || size_of(x_of(v)) != size_of(y_of(v)))
                return false;
            if (check_only)
                return true;
            if (size_of(x_of(v)) > 0)
                Stored::append(*c, x_of(v), y_of(v));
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
            if (check_only)
                return true;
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
            if (check_only)
                return true;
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
            if (check_only)
                return true;
            bd->set_data(x, span_of(v->lower()), span_of(v->upper()));
            return true;
        }
        case fb::SeriesSamples::BoxPlotData:
        {
            auto* bp = dynamic_cast<BoxPlotSeries*>(&s);
            auto* v  = d.samples_as_BoxPlotData();
            if (!bp || !bp->positions().empty())
                return false;
            if (check_only)
                return true;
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
            if (check_only)
                return true;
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
            if (check_only)
                return true;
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
            if (check_only)
                return true;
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
            if (check_only)
                return true;
            st->set_data(x, span_of(v->y()));
            return true;
        }
        case fb::SeriesSamples::StatesData:
        {
            auto*      st     = dynamic_cast<StateSeries*>(&s);
            auto*      v      = d.samples_as_StatesData();
            const auto x      = values_of(v->x(), v->x64());
            const auto states = span_of(v->states());
            if (!st || size_of(x) != states.size())
                return false;
            if (check_only)
                return true;
            std::vector<std::string> names;
            if (v->names())
                for (const auto* name : *v->names())
                    names.push_back(name->str());
            // An index outside the names is no state (StateSeries::state_at()).
            std::vector<float> indices(states.size());
            std::ranges::transform(states,
                                   indices.begin(),
                                   [](int32_t i) {
                                       return i >= 0 ? static_cast<float>(i)
                                                     : std::numeric_limits<float>::quiet_NaN();
                                   });
            Stored::set(*st,
                        x,
                        {.floats = indices, .doubles = {}},
                        std::move(names),
                        span_of(v->slots()));
            return true;
        }
        case fb::SeriesSamples::CustomData:
        {
            auto*      cs    = dynamic_cast<CustomSeries*>(&s);
            auto*      v     = d.samples_as_CustomData();
            const auto bytes = span_of(v->bytes());
            if (!cs)
                return false;
            if (check_only)
                return true;
            cs->set_data(bytes.data(), bytes.size(), static_cast<size_t>(v->element_count()));
            return true;
        }
        case fb::SeriesSamples::Line3DData:
        {
            auto* l3 = dynamic_cast<LineSeries3D*>(&s);
            auto* v  = d.samples_as_Line3DData();
            if (!l3)
                return false;
            if (check_only)
                return true;
            set_points_3d(*l3, x_of(v), y_of(v), z_of(v));
            return true;
        }
        case fb::SeriesSamples::Scatter3DData:
        {
            auto* s3 = dynamic_cast<ScatterSeries3D*>(&s);
            auto* v  = d.samples_as_Scatter3DData();
            if (!s3)
                return false;
            if (check_only)
                return true;
            // Per-point values: present ones (empty too) replace the old,
            // absent ones keep them.
            set_points_3d(*s3, x_of(v), y_of(v), z_of(v));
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
            const auto x  = values_of(v->x_grid(), v->x_grid64());
            const auto y  = values_of(v->y_grid(), v->y_grid64());
            const auto z  = z_of(v);
            if (!sf || size_of(z) != size_of(x) * size_of(y))
                return false;
            if (check_only)
                return true;
            if (x.doubles.empty() && y.doubles.empty() && z.doubles.empty())
                sf->set_data(x.floats, y.floats, z.floats);
            else
            {
                std::vector<double> own[3];
                sf->set_data(as_doubles(x, own[0]), as_doubles(y, own[1]), as_doubles(z, own[2]));
            }
            return true;
        }
        case fb::SeriesSamples::MeshData:
        {
            auto*      m   = dynamic_cast<MeshSeries*>(&s);
            auto*      v   = d.samples_as_MeshData();
            const auto vtx = values_of(v->vertices(), v->vertices64());
            const auto idx = span_of(v->indices());
            if (!m || size_of(vtx) % 6 != 0 || idx.size() % 3 != 0)
                return false;
            const size_t count = size_of(vtx) / 6;
            if (std::any_of(idx.begin(), idx.end(), [count](uint32_t i) { return i >= count; }))
                return false;
            if (check_only)
                return true;
            with_span(vtx, [m](auto values) { m->set_vertices(values); });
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
    if (!verifier.VerifyBuffer<fb::SeriesData>(nullptr))
        return false;
    // The verifier accepts a type of samples without the samples.
    const auto* d = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    return d->samples_type() == fb::SeriesSamples::NONE || d->samples() != nullptr;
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
            return size_of(x_of(v)) == size_of(y_of(v));
        }
        case fb::SeriesSamples::ScatterData:
        {
            auto* v = d->samples_as_ScatterData();
            return size_of(x_of(v)) == size_of(y_of(v));
        }
        case fb::SeriesSamples::Line3DData:
        {
            auto* v = d->samples_as_Line3DData();
            return same_size(size_of(x_of(v)), {size_of(y_of(v)), size_of(z_of(v))});
        }
        case fb::SeriesSamples::Scatter3DData:
        {
            auto* v = d->samples_as_Scatter3DData();
            return same_size(size_of(x_of(v)), {size_of(y_of(v)), size_of(z_of(v))});
        }
        default:
            return true;   // apply_samples() checks the other types' sizes
    }
}

bool apply_samples(std::span<const uint8_t> bytes, Series& series, bool check_only)
{
    if (!verify_samples(bytes))
        return false;
    const fb::SeriesData* d = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    if (!apply_one(*d, series, check_only))
        return false;
    if (check_only)
        return true;
    Stored::source_x_offset(series, d->x_offset());
    series.y_offset(d->y_offset());
    return true;
}

bool replace_samples(std::span<const std::vector<uint8_t>> buffers, Series& series, bool check_only)
{
    if (buffers.empty())
        return false;
    for (const auto& b : buffers)
        if (!verify_samples(b))
            return false;
    // Box plots and violins only add boxes: one with data cannot start over.
    if (const auto* bp = dynamic_cast<const BoxPlotSeries*>(&series);
        bp && !bp->positions().empty())
        return false;
    if (const auto* vs = dynamic_cast<const ViolinSeries*>(&series); vs && !vs->violins().empty())
        return false;
    // A chunked line's buffers append: it starts empty, as a new one.
    if (auto* c = dynamic_cast<ChunkedLineSeries*>(&series))
    {
        const auto* d = flatbuffers::GetRoot<fb::SeriesData>(buffers.front().data());
        if (d->samples_type() != fb::SeriesSamples::ChunkedLineData)
            return false;
        if (!check_only)
            c->set_data({}, {});
    }
    for (size_t k = 0; k < buffers.size(); ++k)
        if (k == 0 || check_only ? !apply_samples(buffers[k], series, check_only)
                                 : !append_samples(buffers[k], series))
            return false;
    return true;
}

namespace
{

// The x, y and z (empty for 2D) arrays of a points buffer, and its type.
struct PointArrays
{
    fb::SeriesSamples type = fb::SeriesSamples::NONE;
    Stored::Values    x, y, z;
    Stored::Values    depth;   // 2D: the third coordinate, or empty
    // 3D: the floats, also when x, y and z are doubles.
    std::span<const float> rounded[3];
};

// Those of a Line3DData or Scatter3DData; false if they do not match.
template <class T>
bool take_points_3d(PointArrays& p, const T* v)
{
    p.x            = x_of(v);
    p.y            = y_of(v);
    p.z            = z_of(v);
    p.rounded[0]   = span_of(v->x());
    p.rounded[1]   = span_of(v->y());
    p.rounded[2]   = span_of(v->z());
    const size_t n = size_of(p.x);
    return size_of(p.z) == n
           && std::all_of(std::begin(p.rounded),
                          std::end(p.rounded),
                          [n](std::span<const float> f) { return f.empty() || f.size() == n; });
}

std::optional<PointArrays> point_arrays(std::span<const uint8_t> bytes)
{
    if (!verify_samples(bytes))
        return std::nullopt;
    const fb::SeriesData* d = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    PointArrays           p;
    p.type = d->samples_type();
    switch (p.type)
    {
        case fb::SeriesSamples::LineData:
            p.x     = x_of(d->samples_as_LineData());
            p.y     = y_of(d->samples_as_LineData());
            p.depth = depth_of(d->samples_as_LineData());
            break;
        case fb::SeriesSamples::ScatterData:
            p.x     = x_of(d->samples_as_ScatterData());
            p.y     = y_of(d->samples_as_ScatterData());
            p.depth = depth_of(d->samples_as_ScatterData());
            break;
        case fb::SeriesSamples::Line3DData:
            if (!take_points_3d(p, d->samples_as_Line3DData()))
                return std::nullopt;
            break;
        case fb::SeriesSamples::Scatter3DData:
            if (!take_points_3d(p, d->samples_as_Scatter3DData()))
                return std::nullopt;
            break;
        default:
            return std::nullopt;
    }
    if (size_of(p.y) != size_of(p.x))
        return std::nullopt;
    return p;
}

// Writes @p p's points into @p s from @p first on (2D: x, y; 3D: x, y, z).
template <class S>
bool write_points(S& s, const PointArrays& p, size_t first, bool check_only)
{
    const size_t n     = s.point_count();
    const size_t count = size_of(p.x);
    if (first > n || count > n - first)
        return false;
    if (check_only)
        return true;
    for (size_t i = 0; i < count; ++i)
    {
        if constexpr (requires { s.set_point_z(size_t{}, 0.0f); })
        {
            s.set_point_x(first + i, value_at(p.x, i));
            s.set_point_y(first + i, value_at(p.y, i));
            s.set_point_z(first + i, value_at(p.z, i));
        }
        else
            Stored::set_point(s, first + i, value_at(p.x, i), value_at(p.y, i));
    }
    return true;
}

}   // namespace

std::vector<uint8_t> encode_points(const Series& series, size_t first, size_t count)
{
    const auto fits = [first, count](size_t n) { return first <= n && count <= n - first; };
    if (const auto* l = dynamic_cast<const LineSeries*>(&series))
        return fits(l->point_count()) ? encode_xy(*l, first, count) : std::vector<uint8_t>{};
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&series))
        return fits(sc->point_count()) ? encode_xy(*sc, first, count) : std::vector<uint8_t>{};
    if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&series))
    {
        if (!fits(l3->point_count()))
            return {};
        return one<fb::Line3DData>(series,
                                   [&](Builder& b)
                                   { return line_3d(b, points_3d(*l3, first, count)); });
    }
    if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&series))
    {
        if (!fits(s3->point_count()))
            return {};
        return one<fb::Scatter3DData>(series,
                                      [&](Builder& b)
                                      { return scatter_3d(b, points_3d(*s3, first, count)); });
    }
    return {};
}

std::vector<std::vector<uint8_t>> encode_point_blocks(const Series& series, size_t block_points)
{
    const auto split = [block_points](const auto& s, auto&& encode)
    {
        const size_t n     = s.point_count();
        const size_t block = std::clamp<size_t>(block_points, 1, MAX_BLOCK_POINTS);
        std::vector<std::vector<uint8_t>> out;
        for (size_t at = 0; at < n; at += block)
            out.push_back(encode(at, std::min(block, n - at)));
        return out;
    };
    if (const auto* l = dynamic_cast<const LineSeries*>(&series))
        return split(*l, [l](size_t at, size_t n) { return encode_xy(*l, at, n, true); });
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&series))
        return split(*sc,
                     [sc](size_t at, size_t n) { return encode_xy(*sc, at, n, at == 0, true); });
    return {};
}

bool append_points(std::span<const uint8_t> bytes, Series& series)
{
    const auto p = point_arrays(bytes);
    if (!p)
        return false;
    auto* line    = dynamic_cast<LineSeries*>(&series);
    auto* scatter = dynamic_cast<ScatterSeries*>(&series);
    if (p->type == fb::SeriesSamples::LineData && line)
        Stored::append(*line, p->x, p->y, p->depth);
    else if (p->type == fb::SeriesSamples::ScatterData && scatter)
        Stored::append(*scatter, p->x, p->y, p->depth);
    else
    {
        const auto add = [&p](auto* s)
        {
            for (size_t i = 0; s && i < size_of(p->z); ++i)
                s->append(value_at(p->x, i), value_at(p->y, i), value_at(p->z, i));
            return s != nullptr;
        };
        if (p->type == fb::SeriesSamples::Line3DData)
            return add(dynamic_cast<LineSeries3D*>(&series));
        return p->type == fb::SeriesSamples::Scatter3DData
               && add(dynamic_cast<ScatterSeries3D*>(&series));
    }
    return true;
}

namespace
{

Stored::Values slice_of(const Stored::Values& v, size_t first, size_t count)
{
    if (!v.doubles.empty())
        return {.floats = {}, .doubles = v.doubles.subspan(first, count)};
    return {.floats = v.floats.subspan(first, count), .doubles = {}};
}

bool all_fit_float(const Stored::Values& v)
{
    return std::all_of(v.doubles.begin(), v.doubles.end(), data::fits_float);
}

// Whether axis @p to keeps its number type with @p from written at @p first.
bool keeps_type(const Stored::Values& to, size_t first, const Stored::Values& from)
{
    if (to.doubles.empty())
        return all_fit_float(from);
    const size_t end = first + size_of(from);
    return !all_fit_float(from) || !all_fit_float(slice_of(to, 0, first))
           || !all_fit_float(slice_of(to, end, to.doubles.size() - end));
}

// Writes @p from over the elements of @p to from @p first on; @p to points
// into @p bytes.
template <class T, class Get>
void put(std::span<uint8_t> bytes, std::span<const T> to, size_t first, size_t count, Get&& get)
{
    const auto at = static_cast<size_t>(reinterpret_cast<const uint8_t*>(to.data()) - bytes.data());
    for (size_t i = 0; i < count; ++i)
    {
        const T v = static_cast<T>(get(i));
        std::memcpy(bytes.data() + at + (first + i) * sizeof(T), &v, sizeof(T));
    }
}

void put(std::span<uint8_t>    bytes,
         const Stored::Values& to,
         size_t                first,
         const Stored::Values& from)
{
    const auto get = [&from](size_t i) { return value_at(from, i); };
    if (!to.doubles.empty())
        put(bytes, to.doubles, first, size_of(from), get);
    else
        put(bytes, to.floats, first, size_of(from), get);
}

bool same_value(double a, double b)
{
    return a == b || (std::isnan(a) && std::isnan(b));
}

}   // namespace

std::vector<uint8_t> points_slice(std::span<const uint8_t> bytes, size_t first, size_t count)
{
    const auto p = point_arrays(bytes);
    if (!p || first > size_of(p->x) || count > size_of(p->x) - first)
        return {};
    const auto* d     = flatbuffers::GetRoot<fb::SeriesData>(bytes.data());
    const auto  slice = [&](auto s)
    {
        s.x_offset(d->x_offset());
        s.y_offset(d->y_offset());
        const auto x = slice_of(p->x, first, count);
        const auto y = slice_of(p->y, first, count);
        if constexpr (requires { s.set_z(p->z.floats); })
            set_points_3d(s, x, y, slice_of(p->z, first, count));
        else
            Stored::set(s, x, y);
        return encode_points(s, 0, count);
    };
    switch (p->type)
    {
        case fb::SeriesSamples::LineData:
            return slice(LineSeries{});
        case fb::SeriesSamples::ScatterData:
            return slice(ScatterSeries{});
        case fb::SeriesSamples::Line3DData:
            return slice(LineSeries3D{});
        case fb::SeriesSamples::Scatter3DData:
            return slice(ScatterSeries3D{});
        default:
            return {};
    }
}

bool same_points(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
    const auto p = point_arrays(a);
    const auto q = point_arrays(b);
    if (!p || !q || p->type != q->type || size_of(p->x) != size_of(q->x)
        || size_of(p->z) != size_of(q->z) || size_of(p->depth) != size_of(q->depth))
        return false;
    for (size_t i = 0; i < size_of(p->depth); ++i)
        if (!same_value(value_at(p->depth, i), value_at(q->depth, i)))
            return false;
    for (size_t i = 0; i < size_of(p->x); ++i)
        if (!same_value(value_at(p->x, i), value_at(q->x, i))
            || !same_value(value_at(p->y, i), value_at(q->y, i))
            || (size_of(p->z) > 0 && !same_value(value_at(p->z, i), value_at(q->z, i))))
            return false;
    return true;
}

std::optional<size_t> find_points(const Series&            series,
                                  std::span<const uint8_t> points,
                                  size_t                   first)
{
    const auto p = point_arrays(points);
    if (!p || size_of(p->x) == 0)
        return std::nullopt;
    const size_t count = size_of(p->x);
    const auto search = [&](const auto& xs, const auto& ys, const auto& zs) -> std::optional<size_t>
    {
        const size_t n = xs.size();
        if (count > n)
            return std::nullopt;
        const auto same = [&](size_t at, size_t i)
        {
            return same_value(xs[at + i], value_at(p->x, i))
                   && same_value(ys[at + i], value_at(p->y, i))
                   && (size_of(p->z) == 0 || same_value(zs[at + i], value_at(p->z, i)));
        };
        for (size_t at = std::min(first, n - count) + 1; at-- > 0;)
        {
            size_t i = 0;
            while (i < count && same(at, i))
                ++i;
            if (i == count)
                return at;
        }
        return std::nullopt;
    };
    const std::span<const float> none;
    if (const auto* l = dynamic_cast<const LineSeries*>(&series);
        l && p->type == fb::SeriesSamples::LineData)
        return search(x_samples(*l), y_samples(*l), none);
    if (const auto* sc = dynamic_cast<const ScatterSeries*>(&series);
        sc && p->type == fb::SeriesSamples::ScatterData)
        return search(x_samples(*sc), y_samples(*sc), none);
    if (const auto* l3 = dynamic_cast<const LineSeries3D*>(&series);
        l3 && p->type == fb::SeriesSamples::Line3DData)
        return search(l3->x_samples(), l3->y_samples(), l3->z_samples());
    if (const auto* s3 = dynamic_cast<const ScatterSeries3D*>(&series);
        s3 && p->type == fb::SeriesSamples::Scatter3DData)
        return search(s3->x_samples(), s3->y_samples(), s3->z_samples());
    return std::nullopt;
}

bool rewrite_points(std::span<uint8_t> bytes, size_t first, std::span<const uint8_t> points)
{
    const auto to   = point_arrays(bytes);
    const auto from = point_arrays(points);
    if (!to || !from || to->type != from->type || first > size_of(to->x)
        || size_of(from->x) > size_of(to->x) - first)
        return false;
    if (!keeps_type(to->x, first, from->x) || !keeps_type(to->y, first, from->y)
        || !keeps_type(to->z, first, from->z))
        return false;
    put(bytes, to->x, first, from->x);
    put(bytes, to->y, first, from->y);
    put(bytes, to->z, first, from->z);
    // The floats beside doubles stay the same numbers.
    const Stored::Values* values[3] = {&from->x, &from->y, &from->z};
    for (int a = 0; a < 3; ++a)
        if (!to->rounded[a].empty())
            put(bytes,
                to->rounded[a],
                first,
                size_of(*values[a]),
                [&](size_t i) { return value_at(*values[a], i); });
    return true;
}

bool append_samples(std::span<const uint8_t> bytes, Series& series)
{
    const bool points =
        !dynamic_cast<ChunkedLineSeries*>(&series)
        && (dynamic_cast<LineSeries*>(&series) || dynamic_cast<ScatterSeries*>(&series));
    return points ? append_points(bytes, series) : apply_samples(bytes, series);
}

std::optional<size_t> points_in(std::span<const uint8_t> bytes)
{
    const auto p = point_arrays(bytes);
    return p ? std::optional<size_t>(size_of(p->x)) : std::nullopt;
}

fb::SeriesSamples samples_type_of(std::span<const uint8_t> bytes)
{
    if (!verify_samples(bytes))
        return fb::SeriesSamples::NONE;
    return flatbuffers::GetRoot<fb::SeriesData>(bytes.data())->samples_type();
}

bool apply_points(std::span<const uint8_t> bytes, size_t first, Series& series, bool check_only)
{
    const auto p = point_arrays(bytes);
    if (!p)
        return false;
    switch (p->type)
    {
        case fb::SeriesSamples::LineData:
            if (auto* l = dynamic_cast<LineSeries*>(&series))
                return write_points(*l, *p, first, check_only);
            return false;
        case fb::SeriesSamples::ScatterData:
            if (auto* sc = dynamic_cast<ScatterSeries*>(&series))
                return write_points(*sc, *p, first, check_only);
            return false;
        case fb::SeriesSamples::Line3DData:
            if (auto* l3 = dynamic_cast<LineSeries3D*>(&series))
                return write_points(*l3, *p, first, check_only);
            return false;
        case fb::SeriesSamples::Scatter3DData:
            if (auto* s3 = dynamic_cast<ScatterSeries3D*>(&series))
                return write_points(*s3, *p, first, check_only);
            return false;
        default:
            return false;
    }
}

}   // namespace spectra::doc
