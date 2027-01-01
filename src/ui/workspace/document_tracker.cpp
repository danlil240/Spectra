#include "document_tracker.hpp"

#include <algorithm>
#include <cstring>
#include <optional>
#include <spectra/annotation.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace spectra
{

namespace
{

// FNV-1a over 64-bit words: runs a few times per frame for every series.
class Hasher
{
   public:
    void value(const std::string& s)
    {
        value(s.size());
        bytes(s.data(), s.size());
    }
    void value(const Color& c) { values(c.r, c.g, c.b, c.a); }
    void value(const vec3& v) { values(v.x, v.y, v.z); }
    template <typename T>
    void value(const std::vector<T>& v)
    {
        value(v.size());
        for (const T& e : v)
            value(e);
    }
    template <typename T>
    void value(const std::optional<T>& v)
    {
        value(v.has_value());
        if (v)
            value(*v);
    }
    template <typename T>
    void value(const T& v)
    {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>, "hash its members");
        bytes(&v, sizeof(T));
    }
    template <typename... T>
    void values(const T&... v)
    {
        (value(v), ...);
    }
    uint64_t get() const { return h_; }

   private:
    void bytes(const void* data, size_t n)
    {
        const auto* p = static_cast<const unsigned char*>(data);
        while (n > 0)
        {
            uint64_t     word = 0;
            const size_t take = std::min(n, sizeof(word));
            std::memcpy(&word, p, take);
            h_ = (h_ ^ word) * 1099511628211ULL;
            h_ ^= h_ >> 32;
            p += take;
            n -= take;
        }
    }

    uint64_t h_ = 1469598103934665603ULL;
};

void hash_colormap(Hasher& h, const Colormap& cm)
{
    h.value(cm.type());
    if (cm.is_custom())
    {
        for (const Color& c : cm.custom_colors())
            h.value(c);
    }
}

// The properties a series type adds.  Their setters do not raise the data
// revision, so each one is read.  Shapes are left out: every change of them
// goes through the series and does raise it.
void hash_kind(Hasher& h, const Series& series)
{
    if (const auto* s = dynamic_cast<const LineSeries*>(&series))
    {
        h.values(s->width(), s->draw_style(), s->dense_mode());
    }
    else if (const auto* s = dynamic_cast<const ScatterSeries*>(&series))
    {
        h.values(s->size(), s->colormap_reversed(), s->colormap_range_set());
        h.values(s->colormap_min(), s->colormap_max());
        hash_colormap(h, s->cmap());
    }
    else if (const auto* s = dynamic_cast<const ChunkedLineSeries*>(&series))
    {
        h.values(s->width(), s->lod_enabled(), s->memory_budget(), s->chunk_size());
        h.values(s->max_visible_points(), s->prefetch_margin());
    }
    else if (const auto* s = dynamic_cast<const ImageSeries*>(&series))
    {
        h.value(s->extent_set());
        if (s->extent_set())
            h.values(s->x0(), s->x1(), s->y0(), s->y1());
        h.values(s->colormap_reversed(), s->colormap_range_set(), s->vmin(), s->vmax());
        hash_colormap(h, s->cmap());
        h.values(s->interpolation(), s->origin(), s->node_aligned(), s->levels());
        h.values(s->show_values(), s->value_decimals(), s->x_categories(), s->y_categories());
    }
    else if (const auto* s = dynamic_cast<const ContourSeries*>(&series))
    {
        const auto extent = s->explicit_extent();
        h.value(extent.has_value());
        if (extent)
            h.values((*extent)[0], (*extent)[1], (*extent)[2], (*extent)[3]);
        h.values(s->level_count(), s->explicit_levels(), s->width());
        h.values(s->colormap_reversed(), s->colormap_range_set(), s->vmin(), s->vmax());
        hash_colormap(h, s->cmap());
    }
    else if (const auto* s = dynamic_cast<const BandSeries*>(&series))
    {
        h.values(s->fill_opacity(), s->edge_width(), s->show_edges());
    }
    else if (const auto* s = dynamic_cast<const BoxPlotSeries*>(&series))
    {
        h.values(s->box_width(), s->show_outliers(), s->notched(), s->gradient());
        h.values(s->fill_alpha(), s->edge_width(), s->edge_color());
    }
    else if (const auto* s = dynamic_cast<const ViolinSeries*>(&series))
    {
        h.values(s->violin_width(), s->resolution(), s->show_box(), s->gradient());
        h.values(s->fill_alpha(), s->edge_width(), s->edge_color());
    }
    else if (const auto* s = dynamic_cast<const HistogramSeries*>(&series))
    {
        h.values(s->bins(), s->cumulative(), s->density(), s->gradient());
        h.values(s->fill_alpha(), s->edge_width(), s->edge_color());
        h.value(s->bin_range().has_value());
        if (s->bin_range())
            h.values(s->bin_range()->first, s->bin_range()->second);
    }
    else if (const auto* s = dynamic_cast<const BarSeries*>(&series))
    {
        h.values(s->bar_width(), s->baseline(), s->orientation(), s->gradient());
        h.values(s->fill_alpha(), s->edge_width(), s->edge_color(), s->categories());
        h.values(s->bottoms(), s->corner_radius());
    }
    else if (const auto* s = dynamic_cast<const StemSeries*>(&series))
    {
        h.values(s->baseline(), s->stem_width(), s->show_heads());
    }
    else if (const auto* s = dynamic_cast<const LineSeries3D*>(&series))
    {
        h.values(s->width(), s->blend_mode(), s->depth_shade());
    }
    else if (const auto* s = dynamic_cast<const ScatterSeries3D*>(&series))
    {
        h.values(s->size(), s->blend_mode(), s->depth_shade(), s->colormap_reversed());
        h.values(s->colormap_range_set(), s->colormap_min(), s->colormap_max());
        hash_colormap(h, s->cmap());
    }
    else if (const auto* s = dynamic_cast<const SurfaceSeries*>(&series))
    {
        h.values(s->colormap_reversed(), s->colormap_range_set());
        h.values(s->colormap_min(), s->colormap_max());
        hash_colormap(h, s->cmap());
        h.values(s->ambient(), s->specular(), s->shininess(), s->blend_mode());
        h.values(s->double_sided(), s->wireframe(), s->colormap_alpha());
        h.values(s->colormap_alpha_min(), s->colormap_alpha_max());
        h.values(s->show_edges(), s->edge_color());
        h.values(s->contour_projection(), s->contour_levels());
    }
    else if (const auto* s = dynamic_cast<const MeshSeries*>(&series))
    {
        h.values(s->ambient(), s->specular(), s->shininess(), s->blend_mode());
        h.values(s->double_sided(), s->wireframe());
    }
    else if (const auto* s = dynamic_cast<const ShapeSeries3D*>(&series))
    {
        h.values(s->ambient(), s->specular(), s->shininess());
    }
}

void hash_annotation(Hasher& h, const TextAnnotation& a)
{
    h.values(a.x(), a.y(), a.text(), a.color(), a.font_size(), a.halign(), a.valign());
    h.values(a.visible(), a.rotation(), a.halo(), a.halo_color(), a.halo_width());
    h.values(a.clip(), a.bold(), a.has_arrow());
    if (a.has_arrow())
        h.values(a.arrow_x(), a.arrow_y());
    const auto& box = a.bbox();
    h.value(box.has_value());
    if (box)
        h.values(box->pad, box->fill, box->edge, box->edge_width);
}

void hash_ticks(Hasher& h, const TickResult* t)
{
    h.value(t != nullptr);
    if (t)
        h.values(t->positions, t->labels);
}

void hash_axes(Hasher& h, const AxesBase& ax)
{
    h.values(ax.get_title(), ax.grid_enabled(), ax.axes_visible());
    const auto& st = ax.axis_style();
    h.values(st.tick_color, st.label_color, st.grid_color, st.tick_length, st.label_size);
    h.values(st.title_size, st.title_bold, st.grid_width, st.tick_size);
    h.values(ax.default_line_width(), ax.default_marker_size());
    // Left out: limits, the live window's edge and the camera.  Panning,
    // zooming, orbiting and new data change them (see view_state.hpp).
    if (const auto* a2 = dynamic_cast<const Axes*>(&ax))
    {
        h.values(a2->get_xlabel(), a2->get_ylabel(), a2->xscale(), a2->yscale());
        // The length of a live view is saved nowhere else, so it counts also
        // when the wheel changes it.
        h.values(a2->autoscale_mode(), a2->presented_buffer_seconds());
        h.values(a2->xaxis_datetime(), a2->yaxis_datetime(), a2->xaxis_time_origin());
        h.values(a2->keep_y_fitted(), a2->fitted_y_reversed());
        h.values(a2->minor_grid_enabled(), a2->minor_ticks_enabled(), a2->border_enabled());
        h.values(a2->despined(), a2->tick_direction(), a2->bar_mode());
        h.values(a2->x_tick_labels_enabled(), a2->y_tick_labels_enabled());
        hash_ticks(h, a2->manual_xticks());
        hash_ticks(h, a2->manual_yticks());
        h.values(a2->colorbar_visible(), a2->colorbar_label());
        h.values(a2->readout().x_name, a2->readout().y_name, a2->readout().slope);
        h.value(a2->marked_ranges().size());
        for (const MarkedRange& r : a2->marked_ranges())
            h.values(r.start, r.end, r.name, r.note, r.color, r.id);
        h.value(a2->annotations().size());
        for (const auto& a : a2->annotations())
        {
            if (a)
                hash_annotation(h, *a);
        }
    }
    else if (const auto* a3 = dynamic_cast<const Axes3D*>(&ax))
    {
        h.values(a3->get_xlabel(), a3->get_ylabel(), a3->get_zlabel(), a3->equal_aspect());
        h.values(a3->grid_planes(), a3->box_style(), a3->lighting_enabled(), a3->light_mode());
        h.values(a3->light_dir(), a3->fog(), a3->colorbar_visible(), a3->colorbar_label());
    }
    h.value(ax.series().size());
    for (const auto& s : ax.series())
    {
        if (s)
            h.values(s->data_revision(), series_properties_fingerprint(*s));
    }
}

}   // namespace

uint64_t series_properties_fingerprint(const Series& s)
{
    Hasher h;
    h.values(s.label(), s.visible(), s.excluded_from_autoscale(), s.show_in_legend());
    h.values(s.is_reference_line(), s.data_binding(), s.computed_from());
    h.value(s.time_shift());
    const ValueLimits& limits = s.value_limits();
    for (const auto& level :
         {limits.warning_low, limits.warning_high, limits.alarm_low, limits.alarm_high})
        h.values(level.has_value(), level.value_or(0.0));
    const PlotStyle& st = s.plot_style();
    h.values(st.line_style, st.marker_style, st.line_width, st.marker_size, st.opacity);
    h.values(s.auto_color_index(), s.color_letter());
    // Theme-resolved colours change with the theme, explicit ones are the user's.
    if (!s.has_auto_color() && s.color_letter() == '\0')
        h.value(s.color());
    hash_kind(h, s);
    return h.get();
}

uint64_t figure_fingerprint(const Figure& figure)
{
    Hasher h;
    h.values(figure.grid_rows(), figure.grid_cols(), figure.tab_title(), figure.suptitle());
    // Its size is left out: it follows the window.
    h.values(figure.share_x(), figure.share_y(), figure.style_name(), figure.time_zone());
    const FigureStyle& st = figure.style();
    h.values(st.palette, st.margin_top, st.margin_bottom, st.margin_left, st.margin_right);
    h.values(st.subplot_hgap, st.subplot_vgap, st.min_subplot_height, st.constrained_layout);
    h.value(st.background_override);
    if (st.background_override)
        h.value(st.background);
    const LegendConfig& legend = figure.legend();
    h.values(legend.visible, legend.position, legend.font_size, legend.padding);
    h.values(legend.uses_bg_color(), legend.uses_border_color());
    if (legend.uses_bg_color())
        h.value(legend.bg_color);
    if (legend.uses_border_color())
        h.value(legend.border_color);
    const auto& sp = figure.spectrum();
    h.value(sp.has_value());
    if (sp)
    {
        h.values(sp->view, sp->window, sp->nperseg, sp->overlap, sp->linear, sp->unit);
        h.values(sp->source, sp->live, sp->taken, sp->amplitude, sp->detrend);
    }
    h.value(figure.axes().size());
    h.value(figure.all_axes().size());
    // Includes the right Y axes (twinx): their series, range and label are
    // saved too.  Which axes has one is part of the document.
    figure.for_each_axes([&h](const AxesBase* ax) { hash_axes(h, *ax); });
    for (const auto& ax : figure.axes())
        h.value(ax && ax->twin() ? 1 : 0);
    // Links made with Axes::sharex() / sharey(); those of the share modes follow from the mode.
    const auto hash_shared = [&](const Axes& ax, const std::vector<Axes*>& peers)
    {
        for (size_t i = 0; i < figure.axes().size(); ++i)
            if (const Axes* a = figure.axes()[i].get(); a && a != &ax)
                h.value(std::ranges::find(peers, a) != peers.end() ? i + 1 : 0);
    };
    for (const auto& ax : figure.axes())
    {
        if (ax && figure.share_x() == ShareAxes::None && ax->x_shared())
            hash_shared(*ax, ax->shared_x_axes());
        if (ax && figure.share_y() == ShareAxes::None && ax->y_shared())
            hash_shared(*ax, ax->shared_y_axes());
    }
    return h.get();
}

bool is_blank_figure(const Figure& figure)
{
    bool blank = figure.suptitle().empty();
    figure.for_each_axes(
        [&blank](const AxesBase* ax)
        {
            blank = blank && ax->series().empty() && ax->get_title().empty();
            if (const auto* a2 = dynamic_cast<const Axes*>(ax))
                blank = blank && a2->get_xlabel().empty() && a2->get_ylabel().empty()
                        && a2->annotations().empty();
            else if (const auto* a3 = dynamic_cast<const Axes3D*>(ax))
                blank = blank && a3->get_xlabel().empty() && a3->get_ylabel().empty()
                        && a3->get_zlabel().empty();
        });
    return blank;
}

bool DocumentTracker::Snapshot::blank() const
{
    return std::ranges::all_of(figures, [](const auto& f) { return f.second == k_blank_figure; });
}

bool DocumentTracker::detect(const Snapshot& now)
{
    if (!initialized_)
    {
        mark_saved(now);
        return false;
    }

    // A part is modified while it differs from its saved state, so undoing
    // back to that state clears the mark again (S2-32).
    auto check = [](Entry& e, uint64_t fp)
    {
        if (e.baseline == fp)
            return false;
        e.baseline = fp;
        e.modified = fp != e.saved;
        return true;   // newly changed, changing on, or back to saved
    };
    bool changed = false;
    for (const auto& [id, fp] : now.figures)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
        {
            // A figure that appeared since the last check (structure tracks it).
            figures_[id] = Entry{fp, fp, false, true};
            continue;
        }
        changed = check(it->second, fp) || changed;
    }
    // One that was made and closed again leaves nothing.
    std::erase_if(figures_,
                  [&now](const auto& f)
                  {
                      return f.second.added
                             && std::ranges::none_of(now.figures,
                                                     [&f](const auto& n)
                                                     { return n.first == f.first; });
                  });
    changed = check(structure_, now.structure) || changed;
    return changed;
}

void DocumentTracker::absorb(const Snapshot& now)
{
    if (!initialized_)
    {
        mark_saved(now);
        return;
    }
    // A modified part keeps its saved state, so it stays modified, but the
    // program's change is not reported by the next detect().
    auto fold = [](Entry& e, uint64_t fp)
    {
        e.baseline = fp;
        if (!e.modified)
            e.saved = fp;
    };
    std::unordered_map<FigureId, Entry> next;
    next.reserve(now.figures.size());
    for (const auto& [id, fp] : now.figures)
    {
        auto it = figures_.find(id);
        if (it == figures_.end())
        {
            next[id] = Entry{fp, fp, false};
            continue;
        }
        next[id] = it->second;
        fold(next[id], fp);
    }
    figures_ = std::move(next);
    fold(structure_, now.structure);
}

void DocumentTracker::mark_saved(const Snapshot& now)
{
    figures_.clear();
    saved_ids_.clear();
    for (const auto& [id, fp] : now.figures)
    {
        figures_[id] = Entry{fp, fp, false};
        saved_ids_.push_back(id);
    }
    structure_   = Entry{now.structure, now.structure, false};
    initialized_ = true;
    forced_      = false;
}

void DocumentTracker::set_plotted(FigureId id, const Snapshot& now)
{
    absorb(now);
    if (auto it = figures_.find(id); it != figures_.end())
    {
        it->second.added   = false;
        it->second.plotted = true;
    }
}

void DocumentTracker::set_filed(const Snapshot& now)
{
    detect(now);
    saved_ids_.clear();
    for (const auto& [id, fp] : now.figures)
    {
        saved_ids_.push_back(id);
        figures_[id].added   = false;
        figures_[id].unfiled = false;
    }
    structure_ = Entry{now.structure, now.structure, false};
    forced_    = false;
}

bool DocumentTracker::is_modified() const
{
    if (forced_ || structure_.modified)
        return true;
    for (const auto& [id, e] : figures_)
    {
        if (e.unsaved())
            return true;
    }
    return false;
}

bool DocumentTracker::is_figure_modified(FigureId id) const
{
    auto it = figures_.find(id);
    if (it == figures_.end())
        return false;
    // A document-wide mark (restored autosave, merged open) cannot say which
    // figure changed: treat every figure as modified so closing one prompts.
    return forced_ || it->second.unsaved();
}

bool DocumentTracker::was_saved(FigureId id) const
{
    return std::find(saved_ids_.begin(), saved_ids_.end(), id) != saved_ids_.end();
}

size_t DocumentTracker::modified_figure_count() const
{
    size_t n = 0;
    for (const auto& [id, e] : figures_)
        n += e.unsaved() ? 1 : 0;
    return n;
}

DocumentTracker::Entry DocumentTracker::take_figure(FigureId id)
{
    auto it = figures_.find(id);
    if (it == figures_.end())
        return {};
    const Entry entry = it->second;
    figures_.erase(it);
    return entry;
}

void DocumentTracker::put_figure(FigureId id, const Entry& entry, const Snapshot& now)
{
    // A window that was just made has no baseline yet; without one the next
    // check would call everything saved.
    if (!initialized_)
        mark_saved(now);
    figures_[id] = entry;
}

}   // namespace spectra
