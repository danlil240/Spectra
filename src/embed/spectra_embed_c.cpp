#include <spectra/spectra_embed_c.h>
#include <spectra/embed.hpp>
#include <spectra/export.hpp>
#include <spectra/figure.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/plot_style.hpp>

#include "../daemon/local_client.hpp"
#include "../doc/doc_state.hpp"
#include "../ipc/codec.hpp"
#include "../ipc/figure_document.hpp"
#include "embed_detail.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <variant>
#include <vector>

// Opaque handle wrappers — the C API uses pointers to these.
// EmbedSurface owns all figures/axes/series; wrappers just carry pointers plus
// the owning SpectraEmbed, which owns the wrappers themselves (see below).

struct SpectraEmbed;

struct SpectraClient
{
    spectra::daemon::LocalClient client;
};

struct SpectraFigure
{
    spectra::Figure* ptr   = nullptr;
    SpectraEmbed*    owner = nullptr;
};

struct SpectraAxes
{
    spectra::Axes*     axes_2d = nullptr;
    spectra::Axes3D*   axes_3d = nullptr;
    spectra::AxesBase* base    = nullptr;
    spectra::Figure*   fig     = nullptr;   // owning figure (for legend control)
    SpectraEmbed*      owner   = nullptr;
};

struct SpectraSeries
{
    spectra::Series* ptr      = nullptr;
    uint32_t         capacity = 0;   // ring-buffer cap (0 = unbounded)
};

struct SpectraEmbed
{
    spectra::EmbedSurface surface;
    SpectraFrameCb        frame_cb  = nullptr;
    void*                 frame_ud  = nullptr;
    SpectraRedrawCb       redraw_cb = nullptr;
    void*                 redraw_ud = nullptr;

    // Handle tables: one stable wrapper per underlying object, owned by the
    // surface so handles live exactly as long as it does (independent of the
    // calling thread) and repeated lookups don't allocate new wrappers.
    std::unordered_map<const spectra::Figure*, std::unique_ptr<SpectraFigure>> fig_handles;
    std::unordered_map<const spectra::AxesBase*, std::unique_ptr<SpectraAxes>> axes_handles;
    std::unordered_map<const spectra::Series*, std::unique_ptr<SpectraSeries>> series_handles;

    explicit SpectraEmbed(uint32_t w, uint32_t h) : surface(spectra::EmbedConfig{w, h}) {}
    explicit SpectraEmbed(const spectra::EmbedConfig& cfg) : surface(cfg) {}
};

static SpectraFigure* figure_handle(SpectraEmbed* owner, spectra::Figure* fig)
{
    if (!owner || !fig)
        return nullptr;
    auto& slot = owner->fig_handles[fig];
    if (!slot)
        slot = std::make_unique<SpectraFigure>();
    slot->ptr   = fig;
    slot->owner = owner;
    return slot.get();
}

static SpectraAxes* axes_handle(SpectraEmbed*    owner,
                                spectra::Figure* fig,
                                spectra::Axes*   axes_2d,
                                spectra::Axes3D* axes_3d)
{
    spectra::AxesBase* base = axes_2d ? static_cast<spectra::AxesBase*>(axes_2d)
                                      : static_cast<spectra::AxesBase*>(axes_3d);
    if (!owner || !base)
        return nullptr;
    auto& slot = owner->axes_handles[base];
    if (!slot)
        slot = std::make_unique<SpectraAxes>();
    slot->axes_2d = axes_2d;
    slot->axes_3d = axes_3d;
    slot->base    = base;
    slot->fig     = fig;
    slot->owner   = owner;
    return slot.get();
}

static SpectraSeries* series_handle(SpectraEmbed* owner, spectra::Series* series)
{
    if (!owner || !series)
        return nullptr;
    auto& slot = owner->series_handles[series];
    if (!slot)
        slot = std::make_unique<SpectraSeries>();
    // Only called for freshly created series: a removed series' address may be
    // reused, so never inherit the previous object's ring-buffer capacity.
    slot->ptr      = series;
    slot->capacity = 0;
    return slot.get();
}

// ── Enum mapping helpers ─────────────────────────────────────────────────────

static spectra::LineStyle to_line_style(int v)
{
    switch (v)
    {
        case SPECTRA_LINE_NONE:
            return spectra::LineStyle::None;
        case SPECTRA_LINE_DASHED:
            return spectra::LineStyle::Dashed;
        case SPECTRA_LINE_DOTTED:
            return spectra::LineStyle::Dotted;
        case SPECTRA_LINE_DASH_DOT:
            return spectra::LineStyle::DashDot;
        case SPECTRA_LINE_DASH_DOT_DOT:
            return spectra::LineStyle::DashDotDot;
        default:
            return spectra::LineStyle::Solid;
    }
}

static spectra::MarkerStyle to_marker_style(int v)
{
    using M = spectra::MarkerStyle;
    switch (v)
    {
        case SPECTRA_MARKER_NONE:
            return M::None;
        case SPECTRA_MARKER_CIRCLE:
            return M::Circle;
        case SPECTRA_MARKER_PLUS:
            return M::Plus;
        case SPECTRA_MARKER_CROSS:
            return M::Cross;
        case SPECTRA_MARKER_STAR:
            return M::Star;
        case SPECTRA_MARKER_SQUARE:
            return M::Square;
        case SPECTRA_MARKER_DIAMOND:
            return M::Diamond;
        case SPECTRA_MARKER_TRIANGLE_UP:
            return M::TriangleUp;
        case SPECTRA_MARKER_TRIANGLE_DOWN:
            return M::TriangleDown;
        case SPECTRA_MARKER_TRIANGLE_LEFT:
            return M::TriangleLeft;
        case SPECTRA_MARKER_TRIANGLE_RIGHT:
            return M::TriangleRight;
        default:
            return M::Circle;
    }
}

static spectra::ColormapType to_colormap(int v)
{
    using C = spectra::ColormapType;
    switch (v)
    {
        case SPECTRA_CMAP_VIRIDIS:
            return C::Viridis;
        case SPECTRA_CMAP_PLASMA:
            return C::Plasma;
        case SPECTRA_CMAP_INFERNO:
            return C::Inferno;
        case SPECTRA_CMAP_MAGMA:
            return C::Magma;
        case SPECTRA_CMAP_JET:
            return C::Jet;
        case SPECTRA_CMAP_COOLWARM:
            return C::Coolwarm;
        case SPECTRA_CMAP_GRAYSCALE:
            return C::Grayscale;
        case SPECTRA_CMAP_CIVIDIS:
            return C::Cividis;
        case SPECTRA_CMAP_TURBO:
            return C::Turbo;
        case SPECTRA_CMAP_TWILIGHT:
            return C::Twilight;
        case SPECTRA_CMAP_RDBU:
            return C::RdBu;
        case SPECTRA_CMAP_PUOR:
            return C::PuOr;
        case SPECTRA_CMAP_HOT:
            return C::Hot;
        default:
            return C::None;
    }
}

// Apply fn to the series if it is one of the colormapped types; false otherwise.
template <typename Fn>
static bool with_colormapped_series(SpectraSeries* s, Fn&& fn)
{
    if (!s || !s->ptr)
        return false;
    auto apply = [&](auto* p)
    {
        if (p)
            fn(*p);
        return p != nullptr;
    };
    return apply(dynamic_cast<spectra::ScatterSeries*>(s->ptr))
           || apply(dynamic_cast<spectra::SurfaceSeries*>(s->ptr))
           || apply(dynamic_cast<spectra::ImageSeries*>(s->ptr))
           || apply(dynamic_cast<spectra::ContourSeries*>(s->ptr));
}

static spectra::LegendPosition to_legend_position(int v)
{
    using L = spectra::LegendPosition;
    switch (v)
    {
        case SPECTRA_LEGEND_TOP_LEFT:
            return L::TopLeft;
        case SPECTRA_LEGEND_BOTTOM_RIGHT:
            return L::BottomRight;
        case SPECTRA_LEGEND_BOTTOM_LEFT:
            return L::BottomLeft;
        case SPECTRA_LEGEND_NONE:
            return L::None;
        case SPECTRA_LEGEND_BEST:
            return L::Best;
        case SPECTRA_LEGEND_OUTSIDE_RIGHT:
            return L::OutsideRight;
        default:
            return L::TopRight;
    }
}

// ── Samples ──────────────────────────────────────────────────────────────────
// Values of this API are absolute, float and double ones alike.

template <typename T>
static std::span<const T> samples(const T* values, uint32_t count)
{
    return count > 0 ? std::span<const T>(values, count) : std::span<const T>{};
}

// Calls @p use with the line or scatter series; false for another one.
template <typename F>
static bool with_xy_series(SpectraSeries* s, F&& use)
{
    if (auto* line = dynamic_cast<spectra::LineSeries*>(s->ptr))
        use(*line);
    else if (auto* scatter = dynamic_cast<spectra::ScatterSeries*>(s->ptr))
        use(*scatter);
    else
        return false;
    return true;
}

template <typename Series, typename T>
static void replace_x(Series& series, std::span<const T> x)
{
    // 0 but for the shift: floats are stored relative to it; doubles choose their own.
    series.x_offset(series.time_shift());
    series.set_x(x);
}

template <typename Series, typename T>
static void replace_y(Series& series, std::span<const T> y)
{
    series.y_offset(0.0);
    series.set_y(y);
}

template <typename T>
static void append_point(spectra::Series& series, T x, T y)
{
    if (series.x_offset() != 0.0 || series.y_offset() != 0.0)
        series.append(static_cast<double>(x), static_cast<double>(y));
    else
        series.append(x, y);
}

// Trim a line/scatter series to its configured ring-buffer capacity.
static void trim_to_capacity(SpectraSeries* s)
{
    if (s && s->ptr && s->capacity > 0)
        s->ptr->trim_to_max_points(s->capacity);
}

// ── Exception barrier ───────────────────────────────────────────────────────
// No C++ exception may cross the extern "C" boundary: FFI callers (C, ctypes,
// C#, Rust) have no unwind tables and the process would std::terminate.  Every
// entry point runs its body through one of these guards and reports failure
// through its documented return value instead.

static thread_local std::string g_last_error;

static void set_last_error(std::string msg) noexcept
{
    try
    {
        g_last_error = std::move(msg);
    }
    catch (...)
    {
    }
}

static void report_bad_argument() noexcept
{
    set_last_error("invalid argument: NULL, an empty or wrong size, or a handle of another kind "
                   "(such as 3D axes in a 2D call)");
}

template <typename R, typename F>
static R c_guard(R fail, F&& body) noexcept
{
    g_last_error.clear();
    try
    {
        R result = body();
        if constexpr (std::is_pointer_v<R>)
        {
            if (!result && g_last_error.empty())
                report_bad_argument();
        }
        return result;
    }
    catch (const std::exception& e)
    {
        set_last_error(e.what() ? e.what() : "std::exception");
        return fail;
    }
    catch (...)
    {
        set_last_error("unknown C++ exception");
        return fail;
    }
}

template <typename F>
static void c_guard_void(F&& body) noexcept
{
    g_last_error.clear();
    try
    {
        body();
    }
    catch (const std::exception& e)
    {
        set_last_error(e.what() ? e.what() : "std::exception");
    }
    catch (...)
    {
        set_last_error("unknown C++ exception");
    }
}

// ── Refusals ────────────────────────────────────────────────────────────────
// A void function has no other way to say that it did nothing: each of these
// leaves the reason in the last error when it returns false or nullptr.

template <typename T>
static bool given(const T* p)
{
    if (!p)
        report_bad_argument();
    return p != nullptr;
}

// @p kind names what the call works on, as in "a bar series".
template <typename T>
static T* series_as(SpectraSeries* s, const char* kind)
{
    if (!given(s))
        return nullptr;
    auto* series = dynamic_cast<T*>(s->ptr);
    if (!series)
        set_last_error(std::string("this call needs ") + kind);
    return series;
}

// Values of the enums in the header, which start at 0.
static bool known_value(int value, int last, const char* what)
{
    if (value >= 0 && value <= last)
        return true;
    set_last_error("unknown " + std::string(what) + " " + std::to_string(value) + ": 0 to "
                   + std::to_string(last) + " exist");
    return false;
}

static bool finite(double a, double b, const char* what)
{
    if (std::isfinite(a) && std::isfinite(b))
        return true;
    set_last_error(std::string(what) + " must be finite");
    return false;
}

// Calls @p use with the 2D or 3D axes.
template <typename F>
static bool with_axes(const SpectraAxes* ax, F&& use)
{
    if (ax && ax->axes_2d)
        use(*ax->axes_2d);
    else if (ax && ax->axes_3d)
        use(*ax->axes_3d);
    else
    {
        report_bad_argument();
        return false;
    }
    return true;
}

static bool needs_2d(const SpectraAxes* ax)
{
    if (!given(ax))
        return false;
    if (!ax->axes_2d)
        set_last_error("this call needs 2D axes");
    return ax->axes_2d != nullptr;
}

static SpectraEmbed* make_surface(const spectra::EmbedConfig& cfg)
{
    if (cfg.width == 0 || cfg.height == 0)
    {
        set_last_error("the width and the height of a surface must be at least 1");
        return nullptr;
    }
    if (!finite(cfg.dpi_scale, cfg.background_alpha, "the DPI scale and the background alpha"))
        return nullptr;
    auto s = std::make_unique<SpectraEmbed>(cfg);
    if (!s->surface.is_valid())
    {
        set_last_error("the surface could not be created: no Vulkan device that Spectra can use, "
                       "or a size it has no memory for");
        return nullptr;
    }
    if (s->surface.theme() != cfg.theme)
        set_last_error("unknown theme \"" + cfg.theme + "\": the default one is used");
    return s.release();
}

static bool draw(SpectraEmbed& s, uint8_t* out_rgba)
{
    if (s.surface.render_to_buffer(out_rgba))
        return true;
    set_last_error(s.surface.active_figure()
                       ? "the frame could not be drawn: the GPU is lost or out of memory"
                       : "there is no figure to draw");
    return false;
}

static bool save_png(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h)
{
    if (spectra::ImageExporter::write_png(path, rgba, w, h))
        return true;
    set_last_error(std::string("cannot write ") + path);
    return false;
}

// ── Properties by name ───────────────────────────────────────────────────────

enum NodeType
{
    NODE_FIGURE = 1,
    NODE_AXES,
    NODE_ANNOTATION,
    NODE_SERIES
};

static spectra::TextAnnotation* c_annotation_at(SpectraAxes* ax, int index);

// Calls @p use with the C++ object of @p node, and the name of its state table
// (the series type's own one with @p own_table).  Throws for a bad node.
template <typename F>
static auto with_node(const SpectraNode& node, bool own_table, F&& use)
{
    if (node.handle && (node.type == NODE_SERIES || !own_table))
    {
        if (node.type == NODE_FIGURE)
            return use(*static_cast<SpectraFigure*>(node.handle)->ptr, "FigureState");
        if (node.type == NODE_AXES)
        {
            auto* ax = static_cast<SpectraAxes*>(node.handle);
            return ax->axes_3d ? use(*ax->axes_3d, "Axes3DState") : use(*ax->axes_2d, "AxesState");
        }
        if (node.type == NODE_ANNOTATION)
        {
            if (auto* note = c_annotation_at(static_cast<SpectraAxes*>(node.handle), node.index))
                return use(*note, "AnnotationState");
        }
        if (node.type == NODE_SERIES)
        {
            auto& series = *static_cast<SpectraSeries*>(node.handle)->ptr;
            return use(series, own_table ? spectra::doc::kind_table_name(series) : "SeriesState");
        }
    }
    throw std::invalid_argument("not a node of a plot");
}

static int set_state(const SpectraNode&        node,
                     bool                      own_table,
                     std::span<const uint16_t> props,
                     std::span<const uint8_t>  state)
{
    const bool ok =
        with_node(node,
                  own_table,
                  [&](auto& object, const char*)
                  {
                      if constexpr (std::is_same_v<decltype(object), spectra::Series&>)
                          if (own_table)
                              return spectra::doc::set_kind_properties(object, props, state);
                      return spectra::doc::set_properties(object, props, state);
                  });
    if (!ok)
        throw std::invalid_argument(
            "the state does not verify, or a property ID is not one of the node's");
    return 1;
}

static int set_named(SpectraNode                        node,
                     const char*                        name,
                     const spectra::doc::PropertyValue& value) noexcept
{
    auto body = [&]() -> int
    {
        if (!name)
            throw std::invalid_argument("property name is NULL");
        const auto table = [](auto&, const char* t) { return std::string_view(t); };
        // Every series' table, then its type's own.
        std::string why;
        bool        own = false;
        auto p = spectra::doc::named_property(with_node(node, false, table), name, value, &why);
        if (!p && node.type == NODE_SERIES)
        {
            // The first reason stands when the name is in the first table.
            const auto common = with_node(node, false, table);
            const bool known =
                spectra::doc::named_property(common, name, std::monostate{}).has_value();
            if (!known)
            {
                own = true;
                p   = spectra::doc::named_property(with_node(node, true, table), name, value, &why);
            }
        }
        if (!p)
            throw std::invalid_argument(why);
        return set_state(node, own, {&p->id, 1}, p->state);
    };
    return c_guard<int>(0, body);
}

// Annotation @p index of a 2D axes handle, or nullptr.
static spectra::TextAnnotation* c_annotation_at(SpectraAxes* ax, int index)
{
    if (!ax || !ax->axes_2d || index < 0)
        return nullptr;
    const auto& list = ax->axes_2d->annotations();
    if (static_cast<size_t>(index) >= list.size())
        return nullptr;
    return list[static_cast<size_t>(index)].get();
}

// The same for a setter, which reports a wrong one.
static spectra::TextAnnotation* annotation_of(SpectraAxes* ax, int index)
{
    if (!needs_2d(ax))
        return nullptr;
    auto* note = c_annotation_at(ax, index);
    if (!note)
        set_last_error("these axes have no annotation " + std::to_string(index));
    return note;
}

// ── Series bodies, for float and double samples ──────────────────────────────

template <typename T>
static SpectraSeries* add_line(SpectraAxes* ax,
                               const T*     x,
                               const T*     y,
                               uint32_t     n,
                               const char*  label)
{
    if (!ax || !ax->axes_2d || (n > 0 && (!x || !y)))
        return nullptr;
    auto& series = ax->axes_2d->line(samples(x, n), samples(y, n));
    if (label && label[0] != '\0')
        series.label(label);
    return series_handle(ax->owner, &series);
}

template <typename T>
static SpectraSeries* add_scatter(SpectraAxes* ax,
                                  const T*     x,
                                  const T*     y,
                                  uint32_t     n,
                                  const char*  label)
{
    if (!ax || !ax->axes_2d || (n > 0 && (!x || !y)))
        return nullptr;
    auto& series = ax->axes_2d->scatter(samples(x, n), samples(y, n));
    if (label && label[0] != '\0')
        series.label(label);
    return series_handle(ax->owner, &series);
}

template <typename T>
static SpectraSeries* named(SpectraAxes* ax, T& series, const char* label)
{
    if (label && label[0] != '\0')
        series.label(label);
    return series_handle(ax->owner, &series);
}

template <typename T>
static SpectraSeries* add_line_3d(SpectraAxes* ax,
                                  const T*     x,
                                  const T*     y,
                                  const T*     z,
                                  uint32_t     n,
                                  const char*  label)
{
    if (!ax || !ax->axes_3d || !x || !y || !z || n == 0)
        return nullptr;
    return named(ax, ax->axes_3d->line3d(samples(x, n), samples(y, n), samples(z, n)), label);
}

template <typename T>
static SpectraSeries* add_scatter_3d(SpectraAxes* ax,
                                     const T*     x,
                                     const T*     y,
                                     const T*     z,
                                     uint32_t     n,
                                     const char*  label)
{
    if (!ax || !ax->axes_3d || !x || !y || !z || n == 0)
        return nullptr;
    return named(ax, ax->axes_3d->scatter3d(samples(x, n), samples(y, n), samples(z, n)), label);
}

template <typename T>
static SpectraSeries* add_surface(SpectraAxes* ax,
                                  const T*     x_grid,
                                  uint32_t     nx,
                                  const T*     y_grid,
                                  uint32_t     ny,
                                  const T*     z_values,
                                  const char*  label)
{
    if (!ax || !ax->axes_3d || !x_grid || !y_grid || !z_values || nx == 0 || ny == 0)
        return nullptr;
    const std::span<const T> z(z_values, static_cast<size_t>(nx) * ny);
    return named(ax, ax->axes_3d->surface(samples(x_grid, nx), samples(y_grid, ny), z), label);
}

template <typename T>
static void replace_z(SpectraSeries* s, const T* z, uint32_t n)
{
    if (!s || !s->ptr || !z || n == 0)
        return report_bad_argument();
    if (auto* l3 = dynamic_cast<spectra::LineSeries3D*>(s->ptr))
        l3->set_z(samples(z, n));
    else if (auto* s3 = dynamic_cast<spectra::ScatterSeries3D*>(s->ptr))
        s3->set_z(samples(z, n));
    else
        set_last_error("this call needs a 3D line or scatter series");
}

template <typename T>
static void set_samples(SpectraSeries* s,
                        const T*       x,
                        bool           set_x,
                        const T*       y,
                        bool           set_y,
                        uint32_t       n)
{
    if (!s || !s->ptr || (n > 0 && (!x || !y)))
        return report_bad_argument();
    const bool xy = with_xy_series(s,
                                   [&](auto& series)
                                   {
                                       if (set_x)
                                           replace_x(series, samples(x, n));
                                       if (set_y)
                                           replace_y(series, samples(y, n));
                                   });
    if (!xy)
        set_last_error("this call needs a line or scatter series");
}

template <typename T>
static void append_samples(SpectraSeries* s, const T* x, const T* y, uint32_t n)
{
    if (!s || !s->ptr || !x || !y || n == 0)
        return report_bad_argument();
    const bool xy = with_xy_series(s,
                                   [&](auto& series)
                                   {
                                       for (uint32_t i = 0; i < n; ++i)
                                           append_point(series, x[i], y[i]);
                                   });
    if (!xy)
        return set_last_error("this call needs a line or scatter series");
    trim_to_capacity(s);
}

extern "C"
{
    // ── Lifecycle ───────────────────────────────────────────────────────────────

    SpectraEmbed* spectra_embed_create(uint32_t width, uint32_t height)
    {
        auto body = [&]() { return make_surface(spectra::EmbedConfig{width, height}); };
        return c_guard<SpectraEmbed*>(nullptr, body);
    }

    SpectraEmbed* spectra_embed_create_ex(uint32_t    width,
                                          uint32_t    height,
                                          const char* theme,
                                          float       dpi_scale,
                                          uint32_t    msaa,
                                          float       bg_alpha)
    {
        auto body = [&]() -> SpectraEmbed*
        {
            spectra::EmbedConfig cfg;
            cfg.width            = width;
            cfg.height           = height;
            cfg.dpi_scale        = dpi_scale <= 0.0f ? 1.0f : dpi_scale;
            cfg.msaa             = msaa > 0 ? msaa : 1;
            cfg.background_alpha = bg_alpha;
            if (theme)
                cfg.theme = theme;

            return make_surface(cfg);
        };
        return c_guard<SpectraEmbed*>(nullptr, body);
    }

    void spectra_embed_config_default(SpectraEmbedConfig* cfg)
    {
        auto body = [&]()
        {
            if (!cfg)
                return report_bad_argument();
            spectra::EmbedConfig def;
            cfg->width             = def.width;
            cfg->height            = def.height;
            cfg->msaa              = def.msaa;
            cfg->dpi_scale         = def.dpi_scale;
            cfg->background_alpha  = def.background_alpha;
            cfg->theme             = nullptr;
            cfg->show_imgui_chrome = def.show_imgui_chrome ? 1 : 0;
            cfg->show_command_bar  = def.show_command_bar ? 1 : 0;
            cfg->show_status_bar   = def.show_status_bar ? 1 : 0;
            cfg->show_nav_rail     = def.show_nav_rail ? 1 : 0;
            cfg->show_inspector    = def.show_inspector ? 1 : 0;
            cfg->show_legend       = def.show_legend ? 1 : 0;
            cfg->show_crosshair    = def.show_crosshair ? 1 : 0;
        };
        c_guard_void(body);
    }

    SpectraEmbed* spectra_embed_create_config(const SpectraEmbedConfig* in)
    {
        auto body = [&]() -> SpectraEmbed*
        {
            if (!in)
                return nullptr;

            spectra::EmbedConfig cfg;
            cfg.width            = in->width > 0 ? in->width : cfg.width;
            cfg.height           = in->height > 0 ? in->height : cfg.height;
            cfg.msaa             = in->msaa > 0 ? in->msaa : 1;
            cfg.dpi_scale        = in->dpi_scale <= 0.0f ? 1.0f : in->dpi_scale;
            cfg.background_alpha = in->background_alpha;
            if (in->theme)
                cfg.theme = in->theme;
            // Any explicit chrome request implies the ImGui pipeline must run.
            cfg.show_imgui_chrome = (in->show_imgui_chrome != 0) || (in->show_command_bar != 0)
                                    || (in->show_status_bar != 0) || (in->show_nav_rail != 0)
                                    || (in->show_inspector != 0);
            cfg.show_command_bar = in->show_command_bar != 0;
            cfg.show_status_bar  = in->show_status_bar != 0;
            cfg.show_nav_rail    = in->show_nav_rail != 0;
            cfg.show_inspector   = in->show_inspector != 0;
            cfg.show_legend      = in->show_legend != 0;
            cfg.show_crosshair   = in->show_crosshair != 0;

            return make_surface(cfg);
        };
        return c_guard<SpectraEmbed*>(nullptr, body);
    }

    void spectra_embed_destroy(SpectraEmbed* s)
    {
        auto body = [&]() { delete s; };
        c_guard_void(body);
    }

    int spectra_embed_is_valid(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.is_valid()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    // ── Figure management ───────────────────────────────────────────────────────

    SpectraFigure* spectra_embed_figure(SpectraEmbed* s)
    {
        auto body = [&]() -> SpectraFigure*
        {
            if (!s)
                return nullptr;
            auto& fig = s->surface.figure();
            return figure_handle(s, &fig);
        };
        return c_guard<SpectraFigure*>(nullptr, body);
    }

    SpectraFigure* spectra_embed_active_figure(SpectraEmbed* s)
    {
        auto body = [&]() -> SpectraFigure*
        {
            if (!s)
                return nullptr;
            auto* fig = s->surface.active_figure();
            if (!fig)
                set_last_error("the surface has no figure");
            return figure_handle(s, fig);
        };
        return c_guard<SpectraFigure*>(nullptr, body);
    }

    int spectra_embed_set_active_figure(SpectraEmbed* s, SpectraFigure* fig)
    {
        auto body = [&]() -> int
        {
            if (!given(s) || !given(fig))
                return 0;
            if (fig->owner != s)
            {
                set_last_error("the figure belongs to another surface");
                return 0;
            }
            s->surface.set_active_figure(fig->ptr);
            return 1;
        };
        return c_guard<int>(0, body);
    }

    // ── Axes management ─────────────────────────────────────────────────────────

    SpectraAxes* spectra_figure_subplot(SpectraFigure* fig, int rows, int cols, int index)
    {
        auto body = [&]() -> SpectraAxes*
        {
            if (!fig || !fig->ptr)
                return nullptr;
            // Figure::subplot throws on invalid arguments; report NULL instead.
            if (!spectra::embed_detail::valid_subplot_args(rows, cols, index))
                return nullptr;
            auto& ax = fig->ptr->subplot(rows, cols, index);
            return axes_handle(fig->owner, fig->ptr, &ax, nullptr);
        };
        return c_guard<SpectraAxes*>(nullptr, body);
    }

    SpectraAxes* spectra_figure_subplot3d(SpectraFigure* fig, int rows, int cols, int index)
    {
        auto body = [&]() -> SpectraAxes*
        {
            if (!fig || !fig->ptr)
                return nullptr;
            if (!spectra::embed_detail::valid_subplot_args(rows, cols, index))
                return nullptr;
            auto& ax = fig->ptr->subplot3d(rows, cols, index);
            return axes_handle(fig->owner, fig->ptr, nullptr, &ax);
        };
        return c_guard<SpectraAxes*>(nullptr, body);
    }

    // ── Series creation ─────────────────────────────────────────────────────────

    SpectraSeries* spectra_axes_line(SpectraAxes* ax,
                                     const float* x,
                                     const float* y,
                                     uint32_t     count,
                                     const char*  label)
    {
        auto body = [&]() { return add_line(ax, x, y, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes_line_f64(SpectraAxes*  ax,
                                         const double* x,
                                         const double* y,
                                         uint32_t      count,
                                         const char*   label)
    {
        auto body = [&]() { return add_line(ax, x, y, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes_scatter(SpectraAxes* ax,
                                        const float* x,
                                        const float* y,
                                        uint32_t     count,
                                        const char*  label)
    {
        auto body = [&]() { return add_scatter(ax, x, y, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes_scatter_f64(SpectraAxes*  ax,
                                            const double* x,
                                            const double* y,
                                            uint32_t      count,
                                            const char*   label)
    {
        auto body = [&]() { return add_scatter(ax, x, y, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    // ── Series data update ──────────────────────────────────────────────────────

    void spectra_series_set_x(SpectraSeries* s, const float* x, uint32_t count)
    {
        c_guard_void([&]() { set_samples(s, x, true, x, false, count); });
    }

    void spectra_series_set_y(SpectraSeries* s, const float* y, uint32_t count)
    {
        c_guard_void([&]() { set_samples(s, y, false, y, true, count); });
    }

    void spectra_series_set_data(SpectraSeries* s, const float* x, const float* y, uint32_t count)
    {
        c_guard_void([&]() { set_samples(s, x, true, y, true, count); });
    }

    void spectra_series_set_x_f64(SpectraSeries* s, const double* x, uint32_t count)
    {
        c_guard_void([&]() { set_samples(s, x, true, x, false, count); });
    }

    void spectra_series_set_y_f64(SpectraSeries* s, const double* y, uint32_t count)
    {
        c_guard_void([&]() { set_samples(s, y, false, y, true, count); });
    }

    void spectra_series_set_data_f64(SpectraSeries* s,
                                     const double*  x,
                                     const double*  y,
                                     uint32_t       count)
    {
        c_guard_void([&]() { set_samples(s, x, true, y, true, count); });
    }

    // ── Series styling ───────────────────────────────────────────────────────

    void spectra_series_set_color(SpectraSeries* s, float r, float g, float b, float a)
    {
        auto body = [&]()
        {
            if (!s || !s->ptr)
                return report_bad_argument();
            s->ptr->set_color(spectra::Color{r, g, b, a});
        };
        c_guard_void(body);
    }

    void spectra_series_set_opacity(SpectraSeries* s, float v)
    {
        auto body = [&]()
        {
            if (given(s))
                s->ptr->opacity(v);
        };
        c_guard_void(body);
    }

    void spectra_series_set_line_width(SpectraSeries* s, float v)
    {
        auto body = [&]()
        {
            if (!s || !s->ptr)
                return report_bad_argument();
            if (auto* line = dynamic_cast<spectra::LineSeries*>(s->ptr))
                line->width(v);
            else if (auto* l3 = dynamic_cast<spectra::LineSeries3D*>(s->ptr))
                l3->width(v);
            else
                s->ptr->plot_style_mut().line_width = v;
        };
        c_guard_void(body);
    }

    void spectra_series_set_marker_size(SpectraSeries* s, float v)
    {
        auto body = [&]()
        {
            if (given(s))
                s->ptr->marker_size(v);
        };
        c_guard_void(body);
    }

    void spectra_series_set_marker_style(SpectraSeries* s, int style)
    {
        auto body = [&]()
        {
            if (given(s) && known_value(style, SPECTRA_MARKER_TRIANGLE_RIGHT, "marker style"))
                s->ptr->marker_style(to_marker_style(style));
        };
        c_guard_void(body);
    }

    void spectra_series_set_line_style(SpectraSeries* s, int style)
    {
        auto body = [&]()
        {
            if (given(s) && known_value(style, SPECTRA_LINE_DASH_DOT_DOT, "line style"))
                s->ptr->line_style(to_line_style(style));
        };
        c_guard_void(body);
    }

    void spectra_series_set_label(SpectraSeries* s, const char* label)
    {
        auto body = [&]()
        {
            if (given(s) && given(label))
                s->ptr->label(label);
        };
        c_guard_void(body);
    }

    // ── Series streaming helpers ─────────────────────────────────────────────

    void spectra_series_append_xy(SpectraSeries* s, float x, float y)
    {
        c_guard_void([&]() { append_samples(s, &x, &y, 1); });
    }

    void spectra_series_append_data(SpectraSeries* s,
                                    const float*   x,
                                    const float*   y,
                                    uint32_t       count)
    {
        c_guard_void([&]() { append_samples(s, x, y, count); });
    }

    void spectra_series_append_xy_f64(SpectraSeries* s, double x, double y)
    {
        c_guard_void([&]() { append_samples(s, &x, &y, 1); });
    }

    void spectra_series_append_data_f64(SpectraSeries* s,
                                        const double*  x,
                                        const double*  y,
                                        uint32_t       count)
    {
        c_guard_void([&]() { append_samples(s, x, y, count); });
    }

    void spectra_series_set_capacity(SpectraSeries* s, uint32_t max_points)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            s->capacity = max_points;
            trim_to_capacity(s);
        };
        c_guard_void(body);
    }

    void spectra_series_clear(SpectraSeries* s)
    {
        auto body = [&]()
        {
            if (!s || !s->ptr)
                return report_bad_argument();
            const std::span<const double> none{};
            const bool                    xy = with_xy_series(s,
                                           [&](auto& series)
                                           {
                                               series.set_x(none);
                                               series.set_y(none);
                                           });
            if (!xy)
                set_last_error("this call needs a line or scatter series");
        };
        c_guard_void(body);
    }

    // ── Bar series options ───────────────────────────────────────────────────

    void spectra_series_set_bar_width(SpectraSeries* s, float width)
    {
        auto body = [&]()
        {
            if (auto* bar = series_as<spectra::BarSeries>(s, "a bar series"))
                bar->bar_width(width);
        };
        c_guard_void(body);
    }

    void spectra_series_set_bar_baseline(SpectraSeries* s, float baseline)
    {
        auto body = [&]()
        {
            if (auto* bar = series_as<spectra::BarSeries>(s, "a bar series"))
                bar->baseline(baseline);
        };
        c_guard_void(body);
    }

    void spectra_series_set_bar_orientation(SpectraSeries* s, int orientation)
    {
        auto body = [&]()
        {
            if (auto* bar = series_as<spectra::BarSeries>(s, "a bar series"))
                if (known_value(orientation, SPECTRA_BAR_HORIZONTAL, "bar orientation"))
                    bar->orientation(orientation == SPECTRA_BAR_HORIZONTAL
                                         ? spectra::BarOrientation::Horizontal
                                         : spectra::BarOrientation::Vertical);
        };
        c_guard_void(body);
    }

    void spectra_series_set_bar_gradient(SpectraSeries* s, int enabled)
    {
        auto body = [&]()
        {
            if (auto* bar = series_as<spectra::BarSeries>(s, "a bar series"))
                bar->gradient(enabled != 0);
        };
        c_guard_void(body);
    }

    void spectra_series_set_bar_corner_radius(SpectraSeries* s, float radius)
    {
        auto body = [&]()
        {
            if (auto* bar = series_as<spectra::BarSeries>(s, "a bar series"))
                bar->corner_radius(radius);
        };
        c_guard_void(body);
    }

    // ── Histogram series options ─────────────────────────────────────────────

    void spectra_series_set_histogram_bins(SpectraSeries* s, int bins)
    {
        auto body = [&]()
        {
            if (auto* h = series_as<spectra::HistogramSeries>(s, "a histogram"))
            {
                h->bins(bins > 0 ? bins : 30);
                h->rebuild_geometry();
            }
        };
        c_guard_void(body);
    }

    void spectra_series_set_histogram_cumulative(SpectraSeries* s, int enabled)
    {
        auto body = [&]()
        {
            if (auto* h = series_as<spectra::HistogramSeries>(s, "a histogram"))
            {
                h->cumulative(enabled != 0);
                h->rebuild_geometry();
            }
        };
        c_guard_void(body);
    }

    void spectra_series_set_histogram_density(SpectraSeries* s, int enabled)
    {
        auto body = [&]()
        {
            if (auto* h = series_as<spectra::HistogramSeries>(s, "a histogram"))
            {
                h->density(enabled != 0);
                h->rebuild_geometry();
            }
        };
        c_guard_void(body);
    }

    void spectra_series_set_histogram_gradient(SpectraSeries* s, int enabled)
    {
        auto body = [&]()
        {
            if (auto* h = series_as<spectra::HistogramSeries>(s, "a histogram"))
            {
                h->gradient(enabled != 0);
                h->rebuild_geometry();
            }
        };
        c_guard_void(body);
    }

    // ── 3D series ────────────────────────────────────────────────────────────

    SpectraSeries* spectra_axes3d_line(SpectraAxes* ax,
                                       const float* x,
                                       const float* y,
                                       const float* z,
                                       uint32_t     count,
                                       const char*  label)
    {
        auto body = [&]() { return add_line_3d(ax, x, y, z, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes3d_scatter(SpectraAxes* ax,
                                          const float* x,
                                          const float* y,
                                          const float* z,
                                          uint32_t     count,
                                          const char*  label)
    {
        auto body = [&]() { return add_scatter_3d(ax, x, y, z, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes3d_surf(SpectraAxes* ax,
                                       const float* x_grid,
                                       uint32_t     nx,
                                       const float* y_grid,
                                       uint32_t     ny,
                                       const float* z_values,
                                       const char*  label)
    {
        auto body = [&]() { return add_surface(ax, x_grid, nx, y_grid, ny, z_values, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    void spectra_series_set_z(SpectraSeries* s, const float* z, uint32_t count)
    {
        c_guard_void([&]() { replace_z(s, z, count); });
    }

    SpectraSeries* spectra_axes3d_line_f64(SpectraAxes*  ax,
                                           const double* x,
                                           const double* y,
                                           const double* z,
                                           uint32_t      count,
                                           const char*   label)
    {
        auto body = [&]() { return add_line_3d(ax, x, y, z, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes3d_scatter_f64(SpectraAxes*  ax,
                                              const double* x,
                                              const double* y,
                                              const double* z,
                                              uint32_t      count,
                                              const char*   label)
    {
        auto body = [&]() { return add_scatter_3d(ax, x, y, z, count, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes3d_surf_f64(SpectraAxes*  ax,
                                           const double* x_grid,
                                           uint32_t      nx,
                                           const double* y_grid,
                                           uint32_t      ny,
                                           const double* z_values,
                                           const char*   label)
    {
        auto body = [&]() { return add_surface(ax, x_grid, nx, y_grid, ny, z_values, label); };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    void spectra_series_set_z_f64(SpectraSeries* s, const double* z, uint32_t count)
    {
        c_guard_void([&]() { replace_z(s, z, count); });
    }

    void spectra_series_set_colormap(SpectraSeries* s, int colormap)
    {
        auto body = [&]()
        {
            if (auto* surf = series_as<spectra::SurfaceSeries>(s, "a surface series"))
                if (known_value(colormap, SPECTRA_CMAP_HOT, "colormap"))
                    surf->colormap(to_colormap(colormap));
        };
        c_guard_void(body);
    }

    void spectra_series_set_colormap_range(SpectraSeries* s, float min_val, float max_val)
    {
        auto body = [&]()
        {
            if (auto* surf = series_as<spectra::SurfaceSeries>(s, "a surface series"))
                if (finite(min_val, max_val, "the colormap range"))
                    surf->colormap_range(min_val, max_val);
        };
        c_guard_void(body);
    }

    int spectra_series_set_colormap_name(SpectraSeries* s, const char* name)
    {
        auto body = [&]() -> int
        {
            if (!given(s) || !given(name))
                return 0;
            const auto cm = spectra::Colormap::from_name(name);
            if (!cm)
            {
                set_last_error("unknown colormap \"" + std::string(name) + '"');
                return 0;
            }
            if (with_colormapped_series(s, [&](auto& series) { series.colormap(*cm); }))
                return 1;
            set_last_error("this call needs a scatter, surface, image or contour series");
            return 0;
        };
        return c_guard(0, body);
    }

    void spectra_series_set_colormap_reversed(SpectraSeries* s, int reversed)
    {
        auto body = [&]()
        {
            const auto set = [&](auto& series) { series.colormap_reversed(reversed != 0); };
            if (given(s) && !with_colormapped_series(s, set))
                set_last_error("this call needs a scatter, surface, image or contour series");
        };
        c_guard_void(body);
    }

    // ── Rendering ───────────────────────────────────────────────────────────────

    int spectra_embed_render(SpectraEmbed* s, uint8_t* out_rgba)
    {
        auto body = [&]() -> int
        {
            if (!given(s) || !given(out_rgba))
                return 0;
            return draw(*s, out_rgba) ? 1 : 0;
        };
        return c_guard<int>(0, body);
    }

    int spectra_embed_resize(SpectraEmbed* s, uint32_t width, uint32_t height)
    {
        auto body = [&]() -> int
        {
            if (!given(s))
                return 0;
            if (s->surface.resize(width, height))
                return 1;
            set_last_error("cannot resize to " + std::to_string(width) + "x"
                           + std::to_string(height)
                           + (width == 0 || height == 0
                                  ? ": both must be at least 1"
                                  : ": the GPU has no memory for it, or no pictures of that size"));
            return 0;
        };
        return c_guard<int>(0, body);
    }

    int spectra_embed_render_png(SpectraEmbed* s, const char* path)
    {
        auto body = [&]() -> int
        {
            if (!given(s) || !given(path))
                return 0;
            uint32_t             w = s->surface.width();
            uint32_t             h = s->surface.height();
            std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4);
            return draw(*s, buf.data()) && save_png(path, buf.data(), w, h) ? 1 : 0;
        };
        return c_guard<int>(0, body);
    }

    uint32_t spectra_embed_width(const SpectraEmbed* s)
    {
        auto body = [&]() -> uint32_t { return s ? s->surface.width() : 0; };
        return c_guard<uint32_t>(0, body);
    }

    uint32_t spectra_embed_height(const SpectraEmbed* s)
    {
        auto body = [&]() -> uint32_t { return s ? s->surface.height() : 0; };
        return c_guard<uint32_t>(0, body);
    }

    // ── Input forwarding ────────────────────────────────────────────────────────

    void spectra_embed_mouse_move(SpectraEmbed* s, float x, float y)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.inject_mouse_move(x, y);
        };
        c_guard_void(body);
    }

    void spectra_embed_mouse_button(SpectraEmbed* s,
                                    int           button,
                                    int           action,
                                    int           mods,
                                    float         x,
                                    float         y)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.inject_mouse_button(button, action, mods, x, y);
        };
        c_guard_void(body);
    }

    void spectra_embed_scroll(SpectraEmbed* s, float dx, float dy, float cx, float cy)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.inject_scroll(dx, dy, cx, cy);
        };
        c_guard_void(body);
    }

    void spectra_embed_key(SpectraEmbed* s, int key, int action, int mods)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.inject_key(key, action, mods);
        };
        c_guard_void(body);
    }

    void spectra_embed_char(SpectraEmbed* s, unsigned int codepoint)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.inject_char(codepoint);
        };
        c_guard_void(body);
    }

    const char* spectra_last_error(void)
    {
        return g_last_error.c_str();
    }

    void spectra_clear_last_error(void)
    {
        g_last_error.clear();
    }

    void spectra_embed_update(SpectraEmbed* s, float dt)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.update(dt);
        };
        c_guard_void(body);
    }

    // ── Display configuration ────────────────────────────────────────────────────

    void spectra_embed_set_dpi_scale(SpectraEmbed* s, float scale)
    {
        auto body = [&]()
        {
            if (!given(s))
                return;
            if (!(scale > 0.0f) || !std::isfinite(scale))
                return set_last_error("the DPI scale must be above 0 and finite");
            s->surface.set_dpi_scale(scale);
        };
        c_guard_void(body);
    }

    float spectra_embed_get_dpi_scale(const SpectraEmbed* s)
    {
        auto body = [&]() -> float { return s ? s->surface.dpi_scale() : 1.0f; };
        return c_guard<float>(1.0f, body);
    }

    int spectra_embed_get_cursor_data(const SpectraEmbed* s, double* x, double* y)
    {
        auto body = [&]() -> int
        {
            if (!s || !x || !y)
                return 0;
            double dx = 0.0;
            double dy = 0.0;
            if (!s->surface.cursor_data(dx, dy))
                return 0;
            *x = dx;
            *y = dy;
            return 1;
        };
        return c_guard<int>(0, body);
    }

    void spectra_embed_set_background_alpha(SpectraEmbed* s, float alpha)
    {
        auto body = [&]()
        {
            if (given(s) && finite(alpha, alpha, "the background alpha"))
                s->surface.set_background_alpha(alpha);
        };
        c_guard_void(body);
    }

    float spectra_embed_get_background_alpha(const SpectraEmbed* s)
    {
        auto body = [&]() -> float { return s ? s->surface.background_alpha() : 1.0f; };
        return c_guard<float>(1.0f, body);
    }

    // ── Theme & UI chrome ────────────────────────────────────────────────────────

    void spectra_embed_set_theme(SpectraEmbed* s, const char* theme)
    {
        auto body = [&]()
        {
            if (!s || !theme)
                return report_bad_argument();
            // Apply to this surface's own ThemeManager — never the process-wide
            // redirect, which may belong to a different (or destroyed) surface.
            const std::string before = s->surface.theme();
            s->surface.set_theme(theme);
            if (s->surface.theme() != theme)
            {
                s->surface.set_theme(before);
                set_last_error("unknown theme \"" + std::string(theme) + '"');
            }
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_command_bar(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_command_bar(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_status_bar(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_status_bar(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_nav_rail(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_nav_rail(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_inspector(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_inspector(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_legend(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_legend(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_embed_set_show_crosshair(SpectraEmbed* s, int visible)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.set_show_crosshair(visible != 0);
        };
        c_guard_void(body);
    }

    int spectra_embed_is_command_bar_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_command_bar()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    int spectra_embed_is_status_bar_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_status_bar()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    int spectra_embed_is_nav_rail_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_nav_rail()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    int spectra_embed_is_inspector_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_inspector()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    int spectra_embed_is_legend_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_legend()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    int spectra_embed_is_crosshair_visible(const SpectraEmbed* s)
    {
        auto body = [&]() -> int { return (s && s->surface.show_crosshair()) ? 1 : 0; };
        return c_guard<int>(0, body);
    }

    // ── Animation & live data ────────────────────────────────────────────────

    void spectra_embed_set_on_frame(SpectraEmbed* s, SpectraFrameCb cb, void* user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            s->frame_cb = cb;
            s->frame_ud = user_data;
            if (cb)
            {
                SpectraEmbed* self = s;
                s->surface.set_frame_callback([self](float t, float dt)
                                              { self->frame_cb(self, t, dt, self->frame_ud); });
            }
            else
            {
                s->surface.clear_frame_callback();
            }
        };
        c_guard_void(body);
    }

    void spectra_embed_clear_on_frame(SpectraEmbed* s)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            s->frame_cb = nullptr;
            s->frame_ud = nullptr;
            s->surface.clear_frame_callback();
        };
        c_guard_void(body);
    }

    void spectra_embed_set_redraw_callback(SpectraEmbed* s, SpectraRedrawCb cb, void* user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            s->redraw_cb = cb;
            s->redraw_ud = user_data;
            if (cb)
            {
                SpectraEmbed* self = s;
                s->surface.set_redraw_callback([self]() { self->redraw_cb(self->redraw_ud); });
            }
            else
            {
                s->surface.set_redraw_callback(nullptr);
            }
        };
        c_guard_void(body);
    }

    int spectra_embed_animation_play(SpectraEmbed* s, float fps, float duration_sec)
    {
        auto body = [&]() -> int
        {
            if (!given(s))
                return 0;
            // Sanitized step and an integer frame count: a float accumulator
            // stalls (infinite loop) for fps = inf, huge fps or huge durations.
            const float step   = spectra::embed_detail::animation_step(fps);
            const int   frames = spectra::embed_detail::animation_frame_count(fps, duration_sec);
            for (int i = 0; i < frames; ++i)
                s->surface.update(step);
            return frames;
        };
        return c_guard<int>(0, body);
    }

    void spectra_embed_animation_stop(SpectraEmbed* s)
    {
        auto body = [&]()
        {
            if (given(s))
                s->surface.reset_frame_clock();
        };
        c_guard_void(body);
    }

    // ── Interactive event callbacks ──────────────────────────────────────────────

    void spectra_embed_set_on_point_selected(SpectraEmbed*          s,
                                             SpectraPointSelectedCb cb,
                                             void*                  user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            if (!cb)
            {
                s->surface.set_on_point_selected(nullptr);
                return;
            }
            s->surface.set_on_point_selected(
                [cb, user_data](int ai, int si, std::size_t pi, double x, double y)
                { cb(ai, si, pi, x, y, user_data); });
        };
        c_guard_void(body);
    }

    void spectra_embed_set_on_series_selected(SpectraEmbed*           s,
                                              SpectraSeriesSelectedCb cb,
                                              void*                   user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            if (!cb)
            {
                s->surface.set_on_series_selected(nullptr);
                return;
            }
            s->surface.set_on_series_selected([cb, user_data](int ai, int si)
                                              { cb(ai, si, user_data); });
        };
        c_guard_void(body);
    }

    void spectra_embed_set_on_hover(SpectraEmbed* s, SpectraHoverCb cb, void* user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            if (!cb)
            {
                s->surface.set_on_hover(nullptr);
                return;
            }
            s->surface.set_on_hover(
                [cb, user_data](int ai, int si, std::size_t pi, double x, double y)
                { cb(ai, si, pi, x, y, user_data); });
        };
        c_guard_void(body);
    }

    void spectra_embed_set_on_view_changed(SpectraEmbed*        s,
                                           SpectraViewChangedCb cb,
                                           void*                user_data)
    {
        auto body = [&]()
        {
            if (!s)
                return report_bad_argument();
            if (!cb)
            {
                s->surface.set_on_view_changed(nullptr);
                return;
            }
            s->surface.set_on_view_changed(
                [cb, user_data](double xmin, double xmax, double ymin, double ymax)
                { cb(xmin, xmax, ymin, ymax, user_data); });
        };
        c_guard_void(body);
    }

    // ── Axes configuration ──────────────────────────────────────────────────────

    void spectra_axes_set_xlabel(SpectraAxes* ax, const char* label)
    {
        auto body = [&]()
        {
            if (given(label))
                with_axes(ax, [&](auto& axes) { axes.xlabel(label); });
        };
        c_guard_void(body);
    }

    void spectra_axes_set_ylabel(SpectraAxes* ax, const char* label)
    {
        auto body = [&]()
        {
            if (given(label))
                with_axes(ax, [&](auto& axes) { axes.ylabel(label); });
        };
        c_guard_void(body);
    }

    void spectra_axes_set_title(SpectraAxes* ax, const char* title)
    {
        auto body = [&]()
        {
            if (given(title))
                with_axes(ax, [&](auto& axes) { axes.title(title); });
        };
        c_guard_void(body);
    }

    // ── Text annotations ───────────────────────────────────────────────────────

    int spectra_axes_text(SpectraAxes* ax, float x, float y, const char* text)
    {
        auto body = [&]() -> int
        {
            if (!needs_2d(ax) || !given(text))
                return -1;
            ax->axes_2d->text(x, y, text);
            return static_cast<int>(ax->axes_2d->annotations().size()) - 1;
        };
        return c_guard<int>(-1, body);
    }

    int spectra_axes_annotate(SpectraAxes* ax,
                              const char*  text,
                              float        x,
                              float        y,
                              float        text_x,
                              float        text_y)
    {
        auto body = [&]() -> int
        {
            if (!needs_2d(ax) || !given(text))
                return -1;
            ax->axes_2d->annotate(text, x, y, text_x, text_y);
            return static_cast<int>(ax->axes_2d->annotations().size()) - 1;
        };
        return c_guard<int>(-1, body);
    }

    int spectra_axes_annotation_count(SpectraAxes* ax)
    {
        auto body = [&]() -> int
        {
            if (!needs_2d(ax))
                return 0;
            return static_cast<int>(ax->axes_2d->annotations().size());
        };
        return c_guard<int>(0, body);
    }

    void spectra_axes_annotation_set_color(SpectraAxes* ax,
                                           int          index,
                                           float        r,
                                           float        g,
                                           float        b,
                                           float        a)
    {
        auto body = [&]()
        {
            if (auto* t = annotation_of(ax, index))
                t->color(spectra::Color(r, g, b, a));
        };
        c_guard_void(body);
    }

    void spectra_axes_annotation_set_font_size(SpectraAxes* ax, int index, float font_size)
    {
        auto body = [&]()
        {
            if (auto* t = annotation_of(ax, index))
                t->font_size(font_size);
        };
        c_guard_void(body);
    }

    void spectra_axes_annotation_set_bold(SpectraAxes* ax, int index, int enabled)
    {
        auto body = [&]()
        {
            if (auto* t = annotation_of(ax, index))
                t->bold(enabled != 0);
        };
        c_guard_void(body);
    }

    void spectra_axes_annotation_set_align(SpectraAxes* ax, int index, int halign, int valign)
    {
        auto body = [&]()
        {
            auto* t = annotation_of(ax, index);
            if (!t)
                return;
            if (known_value(halign, SPECTRA_HALIGN_RIGHT, "horizontal alignment"))
                t->halign(static_cast<spectra::TextAnnotation::HAlign>(halign));
            if (known_value(valign, SPECTRA_VALIGN_BOTTOM, "vertical alignment"))
                t->valign(static_cast<spectra::TextAnnotation::VAlign>(valign));
        };
        c_guard_void(body);
    }

    void spectra_axes_annotation_set_visible(SpectraAxes* ax, int index, int visible)
    {
        auto body = [&]()
        {
            if (auto* t = annotation_of(ax, index))
                t->visible(visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_axes_clear_annotations(SpectraAxes* ax)
    {
        auto body = [&]()
        {
            if (needs_2d(ax))
                ax->axes_2d->clear_annotations();
        };
        c_guard_void(body);
    }

    void spectra_axes_set_xlim_f64(SpectraAxes* ax, double min_val, double max_val)
    {
        auto body = [&]()
        {
            if (finite(min_val, max_val, "the limits"))
                with_axes(ax, [&](auto& axes) { axes.xlim(min_val, max_val); });
        };
        c_guard_void(body);
    }

    void spectra_axes_set_xlim(SpectraAxes* ax, float min_val, float max_val)
    {
        spectra_axes_set_xlim_f64(ax, static_cast<double>(min_val), static_cast<double>(max_val));
    }

    void spectra_axes_set_ylim_f64(SpectraAxes* ax, double min_val, double max_val)
    {
        auto body = [&]()
        {
            if (finite(min_val, max_val, "the limits"))
                with_axes(ax, [&](auto& axes) { axes.ylim(min_val, max_val); });
        };
        c_guard_void(body);
    }

    void spectra_axes_set_ylim(SpectraAxes* ax, float min_val, float max_val)
    {
        spectra_axes_set_ylim_f64(ax, static_cast<double>(min_val), static_cast<double>(max_val));
    }

    int spectra_axes_get_xlim(const SpectraAxes* ax, double* out_min, double* out_max)
    {
        auto body = [&]() -> int
        {
            spectra::AxisLimits lim{};
            if (!with_axes(ax, [&](const auto& axes) { lim = axes.x_limits(); }))
                return 0;
            if (out_min)
                *out_min = lim.min;
            if (out_max)
                *out_max = lim.max;
            return 1;
        };
        return c_guard<int>(0, body);
    }

    int spectra_axes_get_ylim(const SpectraAxes* ax, double* out_min, double* out_max)
    {
        auto body = [&]() -> int
        {
            spectra::AxisLimits lim{};
            if (!with_axes(ax, [&](const auto& axes) { lim = axes.y_limits(); }))
                return 0;
            if (out_min)
                *out_min = lim.min;
            if (out_max)
                *out_max = lim.max;
            return 1;
        };
        return c_guard<int>(0, body);
    }

    void spectra_axes_set_grid(SpectraAxes* ax, int enabled)
    {
        auto body = [&]() { with_axes(ax, [&](auto& axes) { axes.grid(enabled != 0); }); };
        c_guard_void(body);
    }

    void spectra_axes_show_border(SpectraAxes* ax, int enabled)
    {
        auto body = [&]() { with_axes(ax, [&](auto& axes) { axes.show_border(enabled != 0); }); };
        c_guard_void(body);
    }

    void spectra_axes_auto_fit(SpectraAxes* ax)
    {
        auto body = [&]() { with_axes(ax, [](auto& axes) { axes.auto_fit(); }); };
        c_guard_void(body);
    }

    void spectra_axes_set_xscale(SpectraAxes* ax, int scale_type)
    {
        auto body = [&]()
        {
            if (!needs_2d(ax) || !known_value(scale_type, SPECTRA_SCALE_SQRT, "scale"))
                return;
            switch (scale_type)
            {
                case SPECTRA_SCALE_LOG10:
                    ax->axes_2d->xscale(spectra::ScaleType::Log10);
                    break;
                case SPECTRA_SCALE_LOG2:
                    ax->axes_2d->xscale(spectra::ScaleType::Log2);
                    break;
                case SPECTRA_SCALE_SQRT:
                    ax->axes_2d->xscale(spectra::ScaleType::Sqrt);
                    break;
                default:
                    ax->axes_2d->xscale(spectra::ScaleType::Linear);
                    break;
            }
        };
        c_guard_void(body);
    }

    void spectra_axes_set_yscale(SpectraAxes* ax, int scale_type)
    {
        auto body = [&]()
        {
            if (!needs_2d(ax) || !known_value(scale_type, SPECTRA_SCALE_SQRT, "scale"))
                return;
            switch (scale_type)
            {
                case SPECTRA_SCALE_LOG10:
                    ax->axes_2d->yscale(spectra::ScaleType::Log10);
                    break;
                case SPECTRA_SCALE_LOG2:
                    ax->axes_2d->yscale(spectra::ScaleType::Log2);
                    break;
                case SPECTRA_SCALE_SQRT:
                    ax->axes_2d->yscale(spectra::ScaleType::Sqrt);
                    break;
                default:
                    ax->axes_2d->yscale(spectra::ScaleType::Linear);
                    break;
            }
        };
        c_guard_void(body);
    }

    void spectra_axes_show_legend(SpectraAxes* ax, int visible)
    {
        auto body = [&]()
        {
            if (!ax || !ax->fig)
                return report_bad_argument();
            ax->fig->legend().visible = (visible != 0);
        };
        c_guard_void(body);
    }

    void spectra_axes_set_legend_position(SpectraAxes* ax, int position)
    {
        auto body = [&]()
        {
            if (!ax || !ax->fig)
                return report_bad_argument();
            if (!known_value(position, SPECTRA_LEGEND_OUTSIDE_RIGHT, "legend position"))
                return;
            ax->fig->legend().position = to_legend_position(position);
            if (position == SPECTRA_LEGEND_NONE)
                ax->fig->legend().visible = false;
        };
        c_guard_void(body);
    }

    SpectraSeries* spectra_axes_histogram(SpectraAxes* ax,
                                          const float* values,
                                          uint32_t     count,
                                          int          bins,
                                          const char*  label)
    {
        auto body = [&]() -> SpectraSeries*
        {
            if (!ax || !ax->axes_2d || !values || count == 0)
                return nullptr;

            std::span<const float> vs(values, count);
            auto&                  series = ax->axes_2d->histogram(vs, bins > 0 ? bins : 30);
            if (label && label[0] != '\0')
                series.label(label);

            return series_handle(ax->owner, &series);
        };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes_bar(SpectraAxes* ax,
                                    const float* positions,
                                    const float* heights,
                                    uint32_t     count,
                                    const char*  label)
    {
        auto body = [&]() -> SpectraSeries*
        {
            if (!ax || !ax->axes_2d || !positions || !heights || count == 0)
                return nullptr;

            std::span<const float> ps(positions, count);
            std::span<const float> hs(heights, count);
            auto&                  series = ax->axes_2d->bar(ps, hs);
            if (label && label[0] != '\0')
                series.label(label);

            return series_handle(ax->owner, &series);
        };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    SpectraSeries* spectra_axes_stem(SpectraAxes* ax,
                                     const float* x,
                                     const float* y,
                                     uint32_t     count,
                                     const char*  label)
    {
        auto body = [&]() -> SpectraSeries*
        {
            if (!ax || !ax->axes_2d || !x || !y || count == 0)
                return nullptr;

            std::span<const float> xs(x, count);
            std::span<const float> ys(y, count);
            auto&                  series = ax->axes_2d->stem(xs, ys);
            if (label && label[0] != '\0')
                series.label(label);
            // Default stem appearance: filled circle heads, thin
            // stems
            series.stem_width(1.5f);
            series.marker_style(spectra::MarkerStyle::FilledCircle);
            series.marker_size(6.0f);

            return series_handle(ax->owner, &series);
        };
        return c_guard<SpectraSeries*>(nullptr, body);
    }

    // ── Scatter colormap ───────────────────────────────────────────────────

    void spectra_series_set_scatter_colors(SpectraSeries* s, const float* values, uint32_t count)
    {
        auto body = [&]()
        {
            if (auto* sc = series_as<spectra::ScatterSeries>(s, "a scatter series"))
            {
                if (count > 0 && !given(values))
                    return;
                sc->color_values(samples(values, count));
                if (count > 0 && count != sc->point_count())
                    set_last_error("the series has " + std::to_string(sc->point_count())
                                   + " points but " + std::to_string(count)
                                   + " colour values: they show once there is one per point");
            }
        };
        c_guard_void(body);
    }

    void spectra_series_set_scatter_colormap(SpectraSeries* s, int colormap)
    {
        auto body = [&]()
        {
            if (auto* sc = series_as<spectra::ScatterSeries>(s, "a scatter series"))
                if (known_value(colormap, SPECTRA_CMAP_HOT, "colormap"))
                    sc->colormap(to_colormap(colormap));
        };
        c_guard_void(body);
    }

    void spectra_series_set_scatter_colormap_range(SpectraSeries* s, float min_val, float max_val)
    {
        auto body = [&]()
        {
            if (auto* sc = series_as<spectra::ScatterSeries>(s, "a scatter series"))
                if (finite(min_val, max_val, "the colormap range"))
                    sc->colormap_range(min_val, max_val);
        };
        c_guard_void(body);
    }

    // ── Figure configuration ────────────────────────────────────────────────────

    void spectra_figure_set_title(SpectraFigure* fig, const char* title)
    {
        auto body = [&]()
        {
            if (!fig || !fig->ptr || !title)
                return report_bad_argument();
            fig->ptr->suptitle(title);
        };
        c_guard_void(body);
    }

    // ── Easy Render API ──────────────────────────────────────────────────────────

    // Internal helper: create surface, add series, render to heap-allocated buffer.
    static uint8_t* render_easy(const float* x,
                                const float* y,
                                uint32_t     count,
                                uint32_t     width,
                                uint32_t     height,
                                uint32_t*    out_width,
                                uint32_t*    out_height,
                                bool         scatter)
    {
        std::size_t buf_size = 0;
        if (!x || !y || count == 0
            || !spectra::embed_detail::rgba_buffer_size(width, height, buf_size))
            return nullptr;

        spectra::EmbedSurface surface(spectra::EmbedConfig{width, height});
        if (!surface.is_valid())
        {
            set_last_error("the picture could not be drawn: no Vulkan device that Spectra can use, "
                           "or a size it has no memory for");
            return nullptr;
        }

        auto& fig = surface.figure();
        auto& ax  = fig.subplot(1, 1, 1);

        std::span<const float> xs(x, count);
        std::span<const float> ys(y, count);

        if (scatter)
            ax.scatter(xs, ys);
        else
            ax.line(xs, ys);

        ax.auto_fit();

        auto* buf = new (std::nothrow) uint8_t[buf_size];
        if (!buf)
            return nullptr;

        if (!surface.render_to_buffer(buf))
        {
            delete[] buf;
            return nullptr;
        }

        if (out_width)
            *out_width = width;
        if (out_height)
            *out_height = height;
        return buf;
    }

    uint8_t* spectra_render_line(const float* x,
                                 const float* y,
                                 uint32_t     count,
                                 uint32_t     width,
                                 uint32_t     height,
                                 uint32_t*    out_width,
                                 uint32_t*    out_height)
    {
        auto body = [&]() -> uint8_t*
        { return render_easy(x, y, count, width, height, out_width, out_height, false); };
        return c_guard<uint8_t*>(nullptr, body);
    }

    uint8_t* spectra_render_scatter(const float* x,
                                    const float* y,
                                    uint32_t     count,
                                    uint32_t     width,
                                    uint32_t     height,
                                    uint32_t*    out_width,
                                    uint32_t*    out_height)
    {
        auto body = [&]() -> uint8_t*
        { return render_easy(x, y, count, width, height, out_width, out_height, true); };
        return c_guard<uint8_t*>(nullptr, body);
    }

    int spectra_render_line_png(const float* x,
                                const float* y,
                                uint32_t     count,
                                uint32_t     width,
                                uint32_t     height,
                                const char*  path)
    {
        auto body = [&]() -> int
        {
            if (!given(path))
                return 0;
            uint32_t w   = 0;
            uint32_t h   = 0;
            uint8_t* buf = render_easy(x, y, count, width, height, &w, &h, false);
            if (!buf)
                return 0;
            bool ok = save_png(path, buf, w, h);
            delete[] buf;
            return ok ? 1 : 0;
        };
        return c_guard<int>(0, body);
    }

    int spectra_render_scatter_png(const float* x,
                                   const float* y,
                                   uint32_t     count,
                                   uint32_t     width,
                                   uint32_t     height,
                                   const char*  path)
    {
        auto body = [&]() -> int
        {
            if (!given(path))
                return 0;
            uint32_t w   = 0;
            uint32_t h   = 0;
            uint8_t* buf = render_easy(x, y, count, width, height, &w, &h, true);
            if (!buf)
                return 0;
            bool ok = save_png(path, buf, w, h);
            delete[] buf;
            return ok ? 1 : 0;
        };
        return c_guard<int>(0, body);
    }

    void spectra_free_pixels(uint8_t* pixels)
    {
        auto body = [&]() { delete[] pixels; };
        c_guard_void(body);
    }

    // ── Any property ────────────────────────────────────────────────────────────

    SpectraNode spectra_figure_node(SpectraFigure* fig)
    {
        return {fig, NODE_FIGURE, 0};
    }

    SpectraNode spectra_axes_node(SpectraAxes* ax)
    {
        return {ax, NODE_AXES, 0};
    }

    SpectraNode spectra_annotation_node(SpectraAxes* ax, int index)
    {
        return {ax, NODE_ANNOTATION, index};
    }

    SpectraNode spectra_series_node(SpectraSeries* s)
    {
        return {s, NODE_SERIES, 0};
    }

    int spectra_set_bool(SpectraNode node, const char* name, int value)
    {
        return set_named(node, name, value != 0);
    }

    int spectra_set_int(SpectraNode node, const char* name, int64_t value)
    {
        return set_named(node, name, value);
    }

    int spectra_set_float(SpectraNode node, const char* name, double value)
    {
        return set_named(node, name, value);
    }

    int spectra_set_string(SpectraNode node, const char* name, const char* value)
    {
        return set_named(node, name, std::string_view(value ? value : ""));
    }

    int spectra_set_color(SpectraNode node, const char* name, float r, float g, float b, float a)
    {
        return set_named(node, name, spectra::doc::fb::Color(r, g, b, a));
    }

    int spectra_set_default(SpectraNode node, const char* name)
    {
        return set_named(node, name, std::monostate{});
    }

    int spectra_set_state(SpectraNode     node,
                          int             own_table,
                          const uint16_t* props,
                          size_t          count,
                          const uint8_t*  state,
                          size_t          size)
    {
        auto body = [&]() -> int
        {
            if ((!props && count) || !state)
                throw std::invalid_argument("spectra_set_state: null argument");
            return set_state(node, own_table != 0, {props, count}, {state, size});
        };
        return c_guard<int>(0, body);
    }

    const char* spectra_node_table(SpectraNode node, int own_table)
    {
        auto body = [&]
        { return with_node(node, own_table != 0, [](auto&, const char* t) { return t; }); };
        return c_guard<const char*>(nullptr, body);
    }

    uint8_t* spectra_figure_document(SpectraFigure* fig, size_t* size)
    {
        if (size)
            *size = 0;
        auto body = [&]() -> uint8_t*
        {
            if (!fig || !size)
                throw std::invalid_argument("spectra_figure_document: null argument");
            const auto doc = spectra::ipc::encode_figure_doc(*fig->ptr);
            auto*      out = new uint8_t[doc.size() + 1];
            std::copy(doc.begin(), doc.end(), out);
            *size = doc.size();
            return out;
        };
        return c_guard<uint8_t*>(nullptr, body);
    }

    // ── In-process client ───────────────────────────────────────────────────────

    SpectraClient* spectra_client_create(void)
    {
        return c_guard<SpectraClient*>(nullptr, [] { return new SpectraClient; });
    }

    void spectra_client_destroy(SpectraClient* client)
    {
        c_guard_void([&] { delete client; });
    }

    uint8_t* spectra_client_request(SpectraClient* client,
                                    const uint8_t* message,
                                    size_t         size,
                                    size_t*        reply_size)
    {
        if (reply_size)
            *reply_size = 0;
        auto body = [&]() -> uint8_t*
        {
            if (!client || !message || !reply_size)
                throw std::invalid_argument("spectra_client_request: null argument");
            const auto header = spectra::ipc::decode_header({message, size});
            if (!header || size - spectra::ipc::HEADER_SIZE != header->payload_len)
                throw std::invalid_argument("spectra_client_request: not one whole message");
            spectra::ipc::Message request;
            request.header = *header;
            request.payload.assign(message + spectra::ipc::HEADER_SIZE, message + size);

            std::vector<uint8_t> all;
            for (const auto& reply : client->client.request(request))
            {
                const auto wire = spectra::ipc::encode_message(reply);
                all.insert(all.end(), wire.begin(), wire.end());
            }
            auto* out = new uint8_t[all.size() + 1];
            std::copy(all.begin(), all.end(), out);
            *reply_size = all.size();
            return out;
        };
        return c_guard<uint8_t*>(nullptr, body);
    }

    void spectra_client_free_reply(uint8_t* reply)
    {
        c_guard_void([&] { delete[] reply; });
    }

}   // extern "C"
