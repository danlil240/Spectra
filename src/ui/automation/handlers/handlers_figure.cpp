// handlers_figure.cpp — create_figure, add_series, switch_figure,
//                       get_figure_info, get_state handlers.

#include "../automation_handler.hpp"
#include "../automation_json.hpp"
#include "../automation_server.hpp"

#include <spectra/app.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "ui/app/window_ui_context.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/subplot_ops.hpp"
#include "ui/native_dialog_policy.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "ui/theme/theme.hpp"
    #include "ui/input/input.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
#endif

#include <cmath>
#include <format>
#include <sstream>
#include <string>
#include <utility>

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI
namespace
{
const char* tool_mode_name(ToolMode mode)
{
    switch (mode)
    {
        case ToolMode::Pan:
            return "Pan";
        case ToolMode::BoxZoom:
            return "Zoom";
        case ToolMode::Select:
            return "Select";
        case ToolMode::Measure:
            return "Measure";
        case ToolMode::Annotate:
            return "Annotate";
        case ToolMode::ROI:
            return "ROI";
        case ToolMode::Cursors:
            return "Cursors";
    }
    return "Unknown";
}
}   // namespace
#endif

namespace
{
// The kind of a series, in the names of the Python package, and how many values
// (boxes, bins, shapes, ...) it has.
std::pair<std::string, size_t> kind_and_count(const Series& s)
{
    if (const auto* p = dynamic_cast<const LineSeries*>(&s))
        return {"line", p->point_count()};
    if (const auto* p = dynamic_cast<const ChunkedLineSeries*>(&s))
        return {"line", p->point_count()};
    if (const auto* p = dynamic_cast<const ScatterSeries*>(&s))
        return {"scatter", p->point_count()};
    if (const auto* p = dynamic_cast<const StateSeries*>(&s))
        return {"states", p->point_count()};
    if (const auto* p = dynamic_cast<const BarSeries*>(&s))
        return {"bar", p->bar_positions().size()};
    if (const auto* p = dynamic_cast<const HistogramSeries*>(&s))
        return {"histogram", p->bin_counts().size()};
    if (const auto* p = dynamic_cast<const BoxPlotSeries*>(&s))
        return {"box", p->stats().size()};
    if (const auto* p = dynamic_cast<const ViolinSeries*>(&s))
        return {"violin", p->violins().size()};
    if (const auto* p = dynamic_cast<const BandSeries*>(&s))
        return {"band", p->sample_count()};
    if (const auto* p = dynamic_cast<const StemSeries*>(&s))
        return {"stem", p->stem_x().size()};
    if (const auto* p = dynamic_cast<const ImageSeries*>(&s))
        return {"image", p->cols() * p->rows()};
    if (const auto* p = dynamic_cast<const ContourSeries*>(&s))
        return {"contour", p->cols() * p->rows()};
    if (const auto* p = dynamic_cast<const ShapeSeries*>(&s))
        return {"shapes", p->shape_count()};
    if (const auto* p = dynamic_cast<const LineSeries3D*>(&s))
        return {"line3d", p->point_count()};
    if (const auto* p = dynamic_cast<const ScatterSeries3D*>(&s))
        return {"scatter3d", p->point_count()};
    if (const auto* p = dynamic_cast<const SurfaceSeries*>(&s))
        return {"surface", p->z_values().size()};
    if (const auto* p = dynamic_cast<const MeshSeries*>(&s))
        return {"mesh", p->vertex_count()};
    if (const auto* p = dynamic_cast<const ShapeSeries3D*>(&s))
        return {"shapes3d", p->shape_count()};
    if (const auto* p = dynamic_cast<const CustomSeries*>(&s))
        return {"custom:" + p->type_name(), p->element_count()};
    return {"unknown", 0};
}

void append_series_json(std::ostringstream& oss, const AxesBase& axes)
{
    oss << ",\"series\":[";
    bool first = true;
    for (const auto& s : axes.series())
    {
        if (!first)
            oss << ",";
        first = false;
        if (!s)
        {
            oss << "null";
            continue;
        }
        const auto [kind, count] = kind_and_count(*s);
        oss << R"({"label":")" << json_escape(s->label()) << R"(","type":")" << json_escape(kind)
            << R"(","visible":)" << (s->visible() ? "true" : "false")
            << ",\"point_count\":" << count;
        // An event line or a band: on the plot, but no data and not in its legend.
        if (s->is_reference_line())
            oss << ",\"reference_line\":true";
        oss << "}";
    }
    oss << "]";
}
}   // namespace

std::vector<AutomationHandlerEntry> make_figure_handlers()
{
    using Ctx = AutomationContextFlag;
    std::vector<AutomationHandlerEntry> entries;

    entries.push_back(automation_handler(
        "get_state",
        "Get the current state of the Spectra application.",
        Ctx::None,
        {},
        [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
        {
            std::ostringstream oss;
            oss << "{";
            auto ids = app->figure_registry().all_ids();
            oss << "\"figure_count\":" << ids.size();

            FigureId active_id = INVALID_FIGURE_ID;
#ifdef SPECTRA_USE_IMGUI
            if (ui_ctx && ui_ctx->fig_mgr)
                active_id = ui_ctx->fig_mgr->active_index();
#endif
            if (active_id == INVALID_FIGURE_ID)
                oss << ",\"active_figure_id\":null";
            else
                oss << ",\"active_figure_id\":" << active_id;

            oss << ",\"figures\":[";
            for (size_t i = 0; i < ids.size(); ++i)
            {
                if (i > 0)
                    oss << ",";
                Figure* fig = app->figure_registry().get(ids[i]);
                oss << "{\"id\":" << ids[i];
                if (fig)
                {
                    oss << ",\"width\":" << fig->width() << ",\"height\":" << fig->height()
                        << ",\"axes_count\":" << fig->axes().size();
                    size_t ts = 0;
                    for (const auto& ax : fig->axes())
                    {
                        if (ax)
                            ts += ax->series().size();
                    }
                    for (const auto& ax : fig->all_axes())
                    {
                        if (ax)
                            ts += ax->series().size();
                    }
                    oss << ",\"total_series\":" << ts;
                }
                oss << "}";
            }
            oss << "]";

#ifdef SPECTRA_USE_IMGUI
            if (ui_ctx)
            {
                bool has_3d_axes = false;
                if (ui_ctx->fig_mgr)
                {
                    if (Figure* fig = ui_ctx->fig_mgr->active_figure())
                    {
                        for (const auto& ax_base : fig->all_axes())
                        {
                            if (ax_base && dynamic_cast<Axes3D*>(ax_base.get()))
                            {
                                has_3d_axes = true;
                                break;
                            }
                        }
                    }
                }
                oss << ",\"undo_count\":" << ui_ctx->undo_mgr.undo_count()
                    << ",\"redo_count\":" << ui_ctx->undo_mgr.redo_count()
                    << ",\"is_3d_mode\":" << (has_3d_axes ? "true" : "false") << R"(,"theme":")"
                    << json_escape(ui_ctx->theme_mgr ? ui_ctx->theme_mgr->current_theme_name() : "")
                    << '"';
                if (ui_ctx->imgui_ui)
                {
                    auto& imgui = *ui_ctx->imgui_ui;
                    auto& lm    = imgui.get_layout_manager();
                    oss << R"(,"ui":{)" << R"("interaction_mode":")"
                        << tool_mode_name(imgui.get_interaction_mode())
                        << R"(","timeline_visible":)"
                        << (imgui.is_timeline_visible() ? "true" : "false")
                        << R"(,"plugins_panel_visible":)"
                        << (imgui.is_plugins_panel_visible() ? "true" : "false")
                        << R"(,"inspector_visible":)"
                        << (lm.is_inspector_visible() ? "true" : "false")
                        << R"(,"nav_rail_visible":)"
                        << (lm.is_nav_rail_visible() ? "true" : "false")
                        << R"(,"transform_dialog_open":)"
                        << (imgui.is_transform_dialog_open() ? "true" : "false")
                        << R"(,"theme_settings_visible":)"
                        << (imgui.is_theme_settings_visible() ? "true" : "false")
                        << R"(,"tab_drag_active":)"
                        << ((ui_ctx->tab_drag_controller.is_active() || imgui.is_tab_interacting())
                                ? "true"
                                : "false")
                        << "}";
                    if (auto* shell = imgui.app_shell())
                    {
                        oss << R"(,"panels":{)";
                        bool first = true;
                        for (const auto& [panel_id, visible] : shell->capture_panel_visibility())
                        {
                            if (!first)
                                oss << ",";
                            first = false;
                            oss << "\"" << json_escape(panel_id)
                                << "\":" << (visible ? "true" : "false");
                        }
                        oss << "}";
                    }
                }
            }
#else
            (void)ui_ctx;
#endif
            oss << ",\"native_dialogs_enabled\":" << (native_dialogs_enabled() ? "true" : "false");
            oss << "}";
            req.response_json = json_ok(req.id, oss.str());
        }));

    entries.push_back(automation_handler(
        "create_figure",
        "Create a new figure in Spectra.",
        Ctx::None,
        {{.name = "width", .kind = ParamKind::Int, .required = false, .min = 1, .max = 16384},
         {.name = "height", .kind = ParamKind::Int, .required = false, .min = 1, .max = 16384}},
        [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
        {
            uint32_t w       = static_cast<uint32_t>(json_get_int(req.params_json, "width", 1280));
            uint32_t h       = static_cast<uint32_t>(json_get_int(req.params_json, "height", 720));
            Figure&  new_fig = app->figure({w, h});
            FigureId new_id  = app->figure_registry().find_id(&new_fig);
#ifdef SPECTRA_USE_IMGUI
            // Show it, as File > New Figure does (the welcome screen stayed up
            // until a separate switch_figure).
            if (ui_ctx && ui_ctx->fig_mgr)
                ui_ctx->fig_mgr->queue_switch(new_id);
#else
            (void)ui_ctx;
#endif
            req.response_json = json_ok(req.id, "{\"figure_id\":" + std::to_string(new_id) + "}");
        }));

    entries.push_back(automation_handler(
        "add_series",
        "Add a data series to a figure.",
        Ctx::None,
        {{.name = "figure_id", .kind = ParamKind::Int, .required = true},
         {.name     = "type",
          .kind     = ParamKind::String,
          .required = false,
          .choices  = "line|scatter|bar|histogram"},
         {.name = "x", .kind = ParamKind::NumberList, .required = false},
         {.name = "y", .kind = ParamKind::NumberList, .required = false},
         {.name = "bins", .kind = ParamKind::Int, .required = false, .min = 1, .max = 100'000},
         {.name     = "n_points",
          .kind     = ParamKind::Int,
          .required = false,
          .min      = 1,
          .max      = 10'000'000},
         {.name = "label", .kind = ParamKind::String, .required = false}},
        [](AutomationRequest& req, App* app, WindowUIContext* /*ui_ctx*/)
        {
            uint64_t    fig_id = json_get_uint64(req.params_json, "figure_id", 0);
            std::string type   = json_get_string(req.params_json, "type");
            if (type.empty())
                type = "line";

            Figure* fig = app->figure_registry().get(static_cast<FigureId>(fig_id));
            if (!fig)
            {
                req.response_json = json_error(req.id, "Figure not found");
                return;
            }

            std::vector<float> x;
            std::vector<float> y;
            std::string        error;
            if (!json_get_float_array(req.params_json, "x", x, error)
                || !json_get_float_array(req.params_json, "y", y, error))
            {
                req.response_json = json_error(req.id, error);
                return;
            }

            const auto given = [&](const char* key)
            {
                const size_t pos = json_value_pos(req.params_json, key);
                return pos != std::string::npos && req.params_json[pos] == '[';
            };
            if (given("x") || given("y"))
            {
                // Sample data in place of the caller's would be taken for his.
                if (y.empty())
                {
                    req.response_json =
                        json_error(req.id, given("y") ? "y is empty" : "Missing parameter: y");
                    return;
                }
                // A histogram counts y only.
                if (given("x") && x.size() != y.size() && type != "histogram")
                {
                    req.response_json =
                        json_error(req.id,
                                   std::format("x and y must have the same length: {} and {}",
                                               x.size(),
                                               y.size()));
                    return;
                }
                if (!given("x"))
                {
                    x.resize(y.size());
                    for (size_t i = 0; i < x.size(); ++i)
                        x[i] = static_cast<float>(i);
                }
            }
            else
            {
                const auto n = static_cast<size_t>(json_get_int(req.params_json, "n_points", 100));
                x.resize(n);
                y.resize(n);
                for (size_t i = 0; i < n; ++i)
                {
                    x[i] = static_cast<float>(i);
                    y[i] = std::sin(static_cast<float>(i) * 0.1f);
                }
            }

            Axes* first = first_plot(*fig);
            Axes& ax    = first ? *first : fig->subplot(1, 1, 1);

            std::string label   = json_get_string(req.params_json, "label");
            Series*     new_ser = nullptr;
            if (type == "scatter")
                new_ser = &ax.scatter(x, y);
            else if (type == "bar")
                new_ser = &ax.bar(x, y);
            else if (type == "histogram")
                new_ser = &ax.histogram(y, json_get_int(req.params_json, "bins", 30));
            else
                new_ser = &ax.line(x, y);
            if (new_ser && !label.empty())
                new_ser->label(label);

            req.response_json =
                json_ok(req.id, "{\"series_count\":" + std::to_string(ax.series().size()) + "}");
        }));

    entries.push_back(
        automation_handler("switch_figure",
                           "Switch to a specific figure by its ID.",
                           Ctx::ImGui | Ctx::FigureMgr,
                           {{.name = "figure_id", .kind = ParamKind::Int, .required = true}},
                           [](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
                           {
#ifdef SPECTRA_USE_IMGUI
                               uint64_t fig_id = json_get_uint64(req.params_json, "figure_id", 0);
                               if (!app->figure_registry().get(static_cast<FigureId>(fig_id)))
                               {
                                   req.response_json = json_error(req.id, "Figure not found");
                                   return;
                               }
                               ui_ctx->fig_mgr->queue_switch(static_cast<FigureId>(fig_id));
                               req.response_json = json_ok(req.id);
#else
            (void)app;
            (void)ui_ctx;
            req.response_json = json_error(req.id, "ImGui not available");
#endif
                           }));

    entries.push_back(automation_handler(
        "get_figure_info",
        "Get detailed information about a figure.",
        Ctx::None,
        {{.name = "figure_id", .kind = ParamKind::Int, .required = true}},
        [](AutomationRequest& req, App* app, WindowUIContext* /*ui_ctx*/)
        {
            uint64_t fig_id = json_get_uint64(req.params_json, "figure_id", 0);
            Figure*  fig    = app->figure_registry().get(static_cast<FigureId>(fig_id));
            if (!fig)
            {
                req.response_json = json_error(req.id, "Figure not found");
                return;
            }

            // As many digits as the value has (epoch times).
            const auto         num = [](double v) { return std::format("{}", v); };
            std::ostringstream oss;
            oss << "{\"figure_id\":" << fig_id << ",\"width\":" << fig->width()
                << ",\"height\":" << fig->height() << ",\"axes_count\":" << fig->axes().size()
                << ",\"all_axes_count\":" << fig->all_axes().size();

            oss << ",\"axes\":[";
            for (size_t ai = 0; ai < fig->axes().size(); ++ai)
            {
                if (ai > 0)
                    oss << ",";
                auto* ax = fig->axes()[ai].get();
                if (!ax)
                {
                    oss << "null";
                    continue;
                }
                auto xl = ax->x_limits();
                auto yl = ax->y_limits();
                oss << "{\"index\":" << ai << ",\"x_min\":" << num(xl.min)
                    << ",\"x_max\":" << num(xl.max) << ",\"y_min\":" << num(yl.min)
                    << ",\"y_max\":" << num(yl.max);
                if (const Axes* right = ax->twin())
                    oss << ",\"right_y_min\":" << num(right->y_limits().min)
                        << ",\"right_y_max\":" << num(right->y_limits().max);
                append_series_json(oss, *ax);
                oss << "}";
            }
            oss << "]";

            oss << ",\"axes_3d\":[";
            size_t a3i = 0;
            for (size_t ai = 0; ai < fig->all_axes().size(); ++ai)
            {
                auto* ax_base = fig->all_axes()[ai].get();
                if (!ax_base)
                    continue;
                auto* ax3d = dynamic_cast<Axes3D*>(ax_base);
                if (!ax3d)
                    continue;
                if (a3i > 0)
                    oss << ",";
                auto xl = ax3d->x_limits();
                auto yl = ax3d->y_limits();
                auto zl = ax3d->z_limits();
                oss << "{\"index\":" << ai << ",\"x_min\":" << num(xl.min)
                    << ",\"x_max\":" << num(xl.max) << ",\"y_min\":" << num(yl.min)
                    << ",\"y_max\":" << num(yl.max) << ",\"z_min\":" << num(zl.min)
                    << ",\"z_max\":" << num(zl.max)
                    << ",\"series_count\":" << ax3d->series().size();
                append_series_json(oss, *ax3d);
                oss << "}";
                ++a3i;
            }
            oss << "]}";

            req.response_json = json_ok(req.id, oss.str());
        }));

    return entries;
}

}   // namespace spectra
