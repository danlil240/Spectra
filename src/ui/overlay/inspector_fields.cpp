#include "ui/overlay/inspector_fields.hpp"

#include <format>
#include <memory>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/camera.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "ui/commands/plot_kind.hpp"
#include "ui/input/axes_selection.hpp"
#include "ui/input/selection_context.hpp"

namespace spectra::ui
{

namespace
{

struct Target
{
    AxesSlot  axes;
    Series*   series    = nullptr;
    AxesBase* series_on = nullptr;   // the axes that hold it

    template <typename T>
    const T* as() const
    {
        return dynamic_cast<const T*>(series);
    }
};

using Shown = bool (*)(const Target&);

// Of the axes.
bool any_axes(const Target& t)
{
    return t.axes.base != nullptr;
}
bool in_2d(const Target& t)
{
    return t.axes.axes2d != nullptr;
}
bool in_3d(const Target& t)
{
    return t.axes.axes3d != nullptr;
}
bool x_dates(const Target& t)
{
    return in_2d(t) && t.axes.axes2d->xaxis_datetime();
}
bool only_y_dates(const Target& t)
{
    return in_2d(t) && t.axes.axes2d->yaxis_datetime() && !x_dates(t);
}
bool right_axis(const Target& t)
{
    return in_2d(t) && t.axes.axes2d->twin() != nullptr;
}
bool has_bars(const Target& t)
{
    if (!in_2d(t))
        return false;
    for (const auto& s : t.axes.axes2d->series())
        if (dynamic_cast<const BarSeries*>(s.get()))
            return true;
    return false;
}
bool lit(const Target& t)
{
    return in_3d(t) && t.axes.axes3d->lighting_enabled();
}
bool fixed_light(const Target& t)
{
    return lit(t) && t.axes.axes3d->light_mode() == LightMode::Fixed;
}
bool perspective(const Target& t)
{
    return in_3d(t)
           && t.axes.axes3d->camera().projection_mode == Camera::ProjectionMode::Perspective;
}

// Of the series.
bool any_series(const Target& t)
{
    return t.series != nullptr;
}
template <typename... T>
bool one_of(const Target& t)
{
    return (... || (t.as<T>() != nullptr));
}
bool other_type(const Target& t)
{
    const auto kind = t.series ? plot_kind_of(*t.series) : std::nullopt;
    return kind && *kind != PlotKind::Histogram;
}
bool other_side(const Target& t)
{
    return any_series(t) && !t.as<StateSeries>() && dynamic_cast<const Axes*>(t.series_on);
}
const Colormap* colormap_of(const Target& t)
{
    if (const auto* s = t.as<ScatterSeries>())
        return s->color_values_data().empty() ? nullptr : &s->cmap();
    if (const auto* s = t.as<ScatterSeries3D>())
        return s->color_values_data().empty() ? nullptr : &s->cmap();
    if (const auto* s = t.as<SurfaceSeries>())
        return &s->cmap();
    if (const auto* s = t.as<ImageSeries>())
        return s->is_rgba() ? nullptr : &s->cmap();
    if (const auto* s = t.as<ContourSeries>())
        return &s->cmap();
    return nullptr;
}
bool has_colormap(const Target& t)
{
    return colormap_of(t) != nullptr;
}
bool uses_colormap(const Target& t)
{
    const Colormap* map = colormap_of(t);
    return map && !map->is_none();
}
bool solid_surface(const Target& t)
{
    const auto* s = t.as<SurfaceSeries>();
    return s && !s->wireframe();
}
bool edged_surface(const Target& t)
{
    return solid_surface(t) && t.as<SurfaceSeries>()->show_edges();
}
bool floor_contours(const Target& t)
{
    const auto* s = t.as<SurfaceSeries>();
    return s && s->contour_projection();
}

struct Row
{
    const char*  name;
    InspectorTab tab;
    const char*  section;
    const char*  label;
    const char*  keywords;
    Shown        shown = nullptr;   // nullptr: always
};

constexpr InspectorTab F = InspectorTab::Figure;
constexpr InspectorTab A = InspectorTab::Axes;
constexpr InspectorTab S = InspectorTab::Series;

constexpr const char* GRID2   = "GRID & BORDER";
constexpr const char* GRID3   = "GRID & BOX";
constexpr const char* LOOK    = "APPEARANCE";
constexpr Shown       SURFACE = one_of<SurfaceSeries>;
constexpr Shown       SOLID   = one_of<SurfaceSeries, MeshSeries>;

// Section and label are the texts Inspector draws; test_palette_fields checks that every row
// reaches its field and that no field is missing.
const Row ROWS[] = {
    {"Figure Title", F, "", "Figure Title", "suptitle heading name"},
    {"Figure Background Color", F, "BACKGROUND", "Background Color", "colour canvas"},
    {"Fit Labels", F, "LAYOUT", "Fit Labels", "constrained tight layout margins"},
    {"Top Margin", F, "LAYOUT", "Top", "layout space"},
    {"Bottom Margin", F, "LAYOUT", "Bottom", "layout space"},
    {"Left Margin", F, "LAYOUT", "Left", "layout space"},
    {"Right Margin", F, "LAYOUT", "Right", "layout space"},
    {"Column Gap", F, "LAYOUT", "Column Gap", "subplots space horizontal hgap"},
    {"Row Gap", F, "LAYOUT", "Row Gap", "subplots space vertical vgap"},
    {"Min Row Height", F, "LAYOUT", "Min Row Height", "subplots minimum"},
    {"Share X Axes", F, "LAYOUT", "Share X", "subplots link"},
    {"Share Y Axes", F, "LAYOUT", "Share Y", "subplots link"},
    {"Show Legend", F, "LEGEND", "Show Legend", "hide"},
    {"Legend Position", F, "LEGEND", "Position", "place corner outside"},
    {"Legend Font Size", F, "LEGEND", "Font Size", "text"},
    {"Legend Padding", F, "LEGEND", "Padding", "space"},
    {"Legend Background", F, "LEGEND", "Background", "color colour"},
    {"Legend Border", F, "LEGEND", "Border", "color colour frame"},

    {"Axes Title", A, "", "Title", "plot name heading", any_axes},
    {"X Axis Range", A, "X AXIS", "Range", "limits min max xlim", any_axes},
    {"X Axis Scale", A, "X AXIS", "Scale", "log linear logarithmic", in_2d},
    {"X Axis Dates", A, "X AXIS", "Date/Time Axis", "datetime time clock", in_2d},
    {"Time Zone", A, "X AXIS", "Time Zone", "dates utc local clock", x_dates},
    {"X Axis Label", A, "X AXIS", "Label", "name xlabel", any_axes},
    {"Y Axis Range", A, "Y AXIS", "Range", "limits min max ylim", any_axes},
    {"Y Axis Scale", A, "Y AXIS", "Scale", "log linear logarithmic", in_2d},
    {"Y Axis Dates", A, "Y AXIS", "Date/Time Axis", "datetime time clock", in_2d},
    {"Time Zone", A, "Y AXIS", "Time Zone", "dates utc local clock", only_y_dates},
    {"Y Axis Label", A, "Y AXIS", "Label", "name ylabel", any_axes},
    {"Right Y Axis Range", A, "RIGHT Y AXIS", "Range", "limits min max second twin", right_axis},
    {"Right Y Axis Scale", A, "RIGHT Y AXIS", "Scale", "log linear second twin", right_axis},
    {"Right Y Axis Label", A, "RIGHT Y AXIS", "Label", "name second twin", right_axis},
    {"Z Axis Range", A, "Z AXIS", "Range", "limits min max zlim", in_3d},
    {"Z Axis Label", A, "Z AXIS", "Label", "name zlabel", in_3d},

    {"Show Axes", A, GRID2, "Show Axes", "hide", in_2d},
    {"Show Grid", A, GRID2, "Show Grid", "hide lines", in_2d},
    {"Show Border", A, GRID2, "Show Border", "hide frame box", in_2d},
    {"Minor Grid", A, GRID2, "Minor Grid", "lines", in_2d},
    {"Minor Ticks", A, GRID2, "Minor Ticks", "", in_2d},
    {"Hide Top/Right Border", A, GRID2, "Hide Top/Right Border", "despine spines", in_2d},
    {"Tick Direction", A, GRID2, "Ticks", "in out inside outside", in_2d},
    {"Grid Color", A, GRID2, "Grid Color", "colour lines", in_2d},
    {"Grid Width", A, GRID2, "Grid Width", "lines thickness", in_2d},
    {"Tick Length", A, GRID2, "Tick Length", "marks", in_2d},
    {"Tick Label Size", A, GRID2, "Tick Size", "font text numbers", in_2d},
    {"Axis Label Size", A, GRID2, "Label Size", "font text", in_2d},
    {"Axes Title Size", A, GRID2, "Title Size", "font text", in_2d},
    {"Bold Axes Title", A, GRID2, "Bold Title", "font text weight", in_2d},
    {"Tick Label Color", A, GRID2, "Tick Label Color", "colour text numbers", in_2d},
    {"Axis Label Color", A, GRID2, "Label Color", "colour text", in_2d},
    {"Show Axes", A, GRID3, "Show Axes", "hide", in_3d},
    {"Show Grid", A, GRID3, "Show Grid", "hide lines", in_3d},
    {"XY Grid Plane", A, GRID3, "XY Plane", "floor", in_3d},
    {"XZ Grid Plane", A, GRID3, "XZ Plane", "wall", in_3d},
    {"YZ Grid Plane", A, GRID3, "YZ Plane", "wall", in_3d},
    {"3D Box", A, GRID3, "Box", "panes edges frame", in_3d},

    {"Autoscale Mode", A, "AUTOSCALE", "Mode", "fit tight padded manual", in_2d},
    {"Bar Mode", A, "BARS", "Mode", "grouped stacked overlay", has_bars},
    {"Lighting", A, "LIGHTING", "Enable Lighting", "light shading 3d", in_3d},
    {"Light Mode", A, "LIGHTING", "Light", "fixed headlight", lit},
    {"Light Azimuth", A, "LIGHTING", "Azimuth", "direction angle", fixed_light},
    {"Light Elevation", A, "LIGHTING", "Elevation", "direction angle", fixed_light},
    {"Fog", A, "LIGHTING", "Fog", "depth", in_3d},
    {"Camera Projection", A, "CAMERA", "Projection", "perspective orthographic view", in_3d},
    {"Equal Aspect", A, "CAMERA", "Equal Aspect", "ratio scale 3d", in_3d},
    {"Camera Azimuth", A, "CAMERA", "Azimuth", "view angle rotate", in_3d},
    {"Camera Elevation", A, "CAMERA", "Elevation", "view angle rotate", in_3d},
    {"Field of View", A, "CAMERA", "Field of View", "fov camera zoom", perspective},

    {"Series Type", S, LOOK, "Type", "line scatter bar states plot kind", other_type},
    {"Series Label", S, LOOK, "Label", "name rename legend", any_series},
    {"Series Y Axis", S, LOOK, "Y Axis", "left right second side twin", other_side},
    {"Series Color", S, LOOK, "Color", "colour", any_series},
    {"Series Visible", S, LOOK, "Visible", "show hide", any_series},
    {"Line Style",
     S,
     LOOK,
     "Line Style",
     "dashed dotted solid",
     one_of<LineSeries, BandSeries, StemSeries, ContourSeries>},
    {"Bar Width", S, LOOK, "Bar Width", "thickness", one_of<BarSeries>},
    {"Bar Corner Radius", S, LOOK, "Corner Radius", "round", one_of<BarSeries>},
    {"Histogram Bins", S, LOOK, "Bins", "number count", one_of<HistogramSeries>},
    {"Marker",
     S,
     LOOK,
     "Marker",
     "point shape symbol circle",
     one_of<LineSeries, ScatterSeries, ScatterSeries3D>},
    {"Stem Dots", S, LOOK, "Dots", "heads markers", one_of<StemSeries>},
    {"Marker Size", S, LOOK, "Marker Size", "points", one_of<LineSeries, StemSeries>},
    {"Series Opacity", S, LOOK, "Opacity", "alpha transparency", any_series},
    {"Line Width", S, LOOK, "Line Width", "thickness", one_of<LineSeries, LineSeries3D>},
    {"Draw Style", S, LOOK, "Draw Style", "steps line", one_of<LineSeries>},
    {"Dense Data", S, LOOK, "Dense Data", "density min max decimation points", one_of<LineSeries>},
    {"Point Size", S, LOOK, "Point Size", "marker scatter", one_of<ScatterSeries, ScatterSeries3D>},
    {"Depth Shade",
     S,
     LOOK,
     "Depth Shade",
     "3d fade distance",
     one_of<LineSeries3D, ScatterSeries3D>},
    {"Colormap", S, LOOK, "Colormap", "colors colours viridis jet heatmap", has_colormap},
    {"Reverse Colormap", S, LOOK, "Reversed", "invert colors", uses_colormap},
    {"Colormap Alpha", S, LOOK, "Colormap Alpha", "transparency surface", SURFACE},
    {"Wireframe", S, LOOK, "Wireframe", "surface mesh lines", SOLID},
    {"Surface Edges", S, LOOK, "Edges", "mesh lines", solid_surface},
    {"Edge Color", S, LOOK, "Edge Color", "colour surface", edged_surface},
    {"Floor Contours", S, LOOK, "Floor Contours", "surface projection", SURFACE},
    {"Contour Levels", S, LOOK, "Contour Levels", "number floor", floor_contours},
    {"Ambient Light", S, LOOK, "Ambient", "material", SOLID},
    {"Specular Light", S, LOOK, "Specular", "material shine", SOLID},
    {"Shininess", S, LOOK, "Shininess", "material gloss", SOLID},
    {"Double-sided", S, LOOK, "Double-sided", "material back faces", SOLID},
};

bool can_edit(const std::unique_ptr<Series>& s)
{
    return s && s->visible() && !s->is_reference_line();
}

Target find_target(Figure& figure, const SelectionContext& sel, const AxesBase* active)
{
    Target     t;
    const auto slots    = figure_axes_slots(figure);
    const bool selected = sel.figure == &figure;
    const auto pick     = [&](const AxesBase* ax)
    {
        for (const AxesSlot& slot : slots)
            if (!t.axes.base && ax && slot.base == ax)
                t.axes = slot;
    };
    if (selected && (sel.type == SelectionType::Axes || sel.type == SelectionType::Series))
    {
        pick(sel.axes_base.get());
        pick(sel.axes.get());
    }
    pick(active);
    if (!t.axes.base && !slots.empty())
        t.axes = slots.front();

    // Each axes with the second axes that stands on it.
    std::vector<AxesBase*> places;
    const auto             add = [&](const AxesSlot& slot)
    {
        places.push_back(slot.base);
        if (slot.axes2d && slot.axes2d->twin())
            places.push_back(slot.axes2d->twin());
    };
    if (t.axes.base)
        add(t.axes);
    for (const AxesSlot& slot : slots)
        if (slot.base != t.axes.base)
            add(slot);
    if (selected && sel.type == SelectionType::Series && sel.series)
    {
        for (AxesBase* ax : places)
            for (const auto& s : ax->series())
                if (s.get() == sel.series.get())
                    return {t.axes, s.get(), ax};
    }
    for (AxesBase* ax : places)
        for (const auto& s : ax->series())
            if (can_edit(s))
                return {t.axes, s.get(), ax};
    return t;
}

}   // namespace

std::vector<PaletteField> list_inspector_fields(Figure&                 figure,
                                                const SelectionContext& selection,
                                                const AxesBase*         active)
{
    const Target              t = find_target(figure, selection, active);
    std::vector<PaletteField> fields;
    for (const Row& row : ROWS)
    {
        if (row.shown && !row.shown(t))
            continue;
        PaletteField f;
        f.name     = row.name;
        f.keywords = row.keywords;
        f.panel    = PaletteField::Panel::Inspector;
        f.tab      = static_cast<int>(row.tab);
        f.section  = row.section;
        f.label    = row.label;
        switch (row.tab)
        {
            case InspectorTab::Figure:
                f.where = "Inspector, Figure";
                break;
            case InspectorTab::Axes:
                f.where      = std::format("Inspector, Axes {}", t.axes.index + 1);
                f.axes_index = t.axes.index;
                break;
            case InspectorTab::Series:
                f.where = "Inspector, "
                          + (t.series->label().empty() ? std::string("Series") : t.series->label());
                f.series_id = t.series->instance_id();
                break;
        }
        fields.push_back(std::move(f));
    }
    return fields;
}

}   // namespace spectra::ui
