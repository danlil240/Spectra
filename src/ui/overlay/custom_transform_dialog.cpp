#ifdef SPECTRA_USE_IMGUI

    #include "custom_transform_dialog.hpp"

    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/logger.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series_states.hpp>
    #include <algorithm>
    #include <cctype>
    #include <cfloat>
    #include <cmath>
    #include <cstdio>
    #include <cstring>
    #include <deque>
    #include <limits>
    #include <memory>
    #include <optional>

    #include "core/stored_samples.hpp"
    #include "math/data_transform.hpp"
    #include "math/expression_engine.hpp"
    #include "math/expression_points.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/glass_draw.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra::ui
{

namespace
{

// Calls fn(index, axes) for every 2D axes of the figure, and with the same index
// for its right Y axis.
template <typename Fn>
void for_each_side(const Figure& figure, Fn&& fn)
{
    for (size_t i = 0; i < figure.axes().size(); ++i)
    {
        Axes* ax = figure.axes()[i].get();
        if (!ax)
            continue;
        fn(i, *ax);
        if (Axes* twin = ax->twin())
            fn(i, *twin);
    }
}

// Every series of the figure, in order: the formula's s0, s1, ...  Lines, scatters and
// strips of states have samples.
// x is as stored (with its offset), y is logical (Series::y_offset() added).
struct FormulaSeries
{
    std::vector<ExpressionSeriesData> refs;
    std::deque<data::Column>          storage;   // shifted or copied samples; refs point into it
};

// `copy`: with samples of its own, for a preset that reads other series (s0_y,
// a series name): the Transforms menu runs it later, on any figure, with these.
std::shared_ptr<const FormulaSeries> formula_series(const Figure* figure, bool copy = false)
{
    auto out = std::make_shared<FormulaSeries>();
    if (!figure)
        return out;
    for_each_side(
        *figure,
        [&](size_t, const Axes& ax)
        {
            for (auto& sp : ax.series())
            {
                if (!sp)
                    continue;
                ExpressionSeriesData ref{detail::stored_x(*sp),
                                         detail::stored_y(*sp),
                                         sp->x_offset(),
                                         sp->label()};
                if (const auto* states = dynamic_cast<const StateSeries*>(sp.get()))
                {
                    ref.x      = states->columns().x();
                    ref.y      = states->columns().y();
                    ref.states = states->state_names();
                }
                if (copy)
                    ref.x = out->storage.emplace_back(detail::column_of(ref.x));
                if (copy || sp->y_offset() != 0.0)
                    ref.y = out->storage.emplace_back(detail::column_of(ref.y, sp->y_offset()));
                out->refs.push_back(std::move(ref));
            }
        });
    return out;
}

CompileResult compile_formula(ExpressionEngine& engine, const std::string& formula)
{
    CompileOptions options;
    options.plain_names = true;
    options.state_names = true;
    return engine.compile(formula, options);
}

// The compiled formula on the samples (x_in, y_in) of a series whose x offset
// is `x_origin` (none: x is taken as the time).  One unit of x is `seconds_per_x`
// seconds.  A formula of named series
// that does not read y gets the times of all of them instead.  Computes the
// first `limit` samples; returns how many there are.
size_t run_formula(ExpressionEngine&                 engine,
                   std::vector<ExpressionSeriesData> series,
                   bool                              to_x,
                   std::optional<double>             x_origin,
                   double                            seconds_per_x,
                   data::SampleView                  x_in,
                   data::SampleView                  y_in,
                   std::vector<double>&              x_out,
                   std::vector<double>&              y_out,
                   size_t                            limit = std::numeric_limits<size_t>::max())
{
    // A new binding per series: deriv / integ / lowpass start over.
    ExpressionPoints   points(engine, series);
    data::Column       times;
    std::vector<float> no_y;
    if (x_origin && !to_x && !points.reads_target_y())
    {
        std::vector<ExpressionSeriesData> read;
        for (const size_t k : points.series_read())
            read.push_back(series[k]);
        if (const auto merged = merged_times(read, *x_origin))
        {
            times.append(std::span<const double>(*merged));
            no_y.assign(merged->size(), std::numeric_limits<float>::quiet_NaN());
            x_in = times;
            y_in = no_y;
        }
    }
    const size_t n    = std::min(x_in.size(), y_in.size());
    const size_t used = std::min(n, limit);
    x_out.resize(used);
    y_out.resize(used);
    if (x_origin)
        points.set_target(x_in, *x_origin);
    points.set_seconds_per_x(seconds_per_x);
    for (size_t i = 0; i < used; ++i)
    {
        const double result = points.evaluate(x_in[i], y_in[i], i, n);
        x_out[i]            = to_x ? result - x_origin.value_or(0.0) : x_in[i];
        y_out[i]            = to_x ? y_in[i] : result;
    }
    return n;
}

ImVec4 opaque(const ui::Color& c)
{
    return ImVec4(c.r, c.g, c.b, 1.0f);
}

}   // namespace

bool formula_reads_series(const std::string& formula)
{
    ExpressionEngine engine;
    if (!compile_formula(engine, formula).ok)
        return false;
    return !ExpressionPoints(engine).unknown_names().empty();
}

bool register_formula_preset(const std::string& name,
                             const std::string& formula,
                             bool               to_x,
                             const Figure*      series_from)
{
    const bool reads_series = formula_reads_series(formula);
    bool       one_result   = false;
    {
        ExpressionEngine engine;
        if (name.empty() || !compile_formula(engine, formula).ok)
            return false;
        one_result = reads_series && !ExpressionPoints(engine).reads_target_y();
    }
    const auto snapped = formula_series(reads_series ? series_from : nullptr, true);
    // x_origin: the target's x offset, so s<k>_y is matched by absolute time
    // as in Apply (nullopt: x is taken as the time, for registry callers
    // that have no offset to give).
    auto evaluate = [formula, to_x, snapped](std::optional<double>   x_origin,
                                             double                  seconds_per_x,
                                             const data::SampleView& x_in,
                                             const data::SampleView& y_in,
                                             std::vector<double>&    x_out,
                                             std::vector<double>&    y_out)
    {
        ExpressionEngine engine;
        if (!compile_formula(engine, formula).ok)
            return;

        run_formula(engine, snapped->refs, to_x, x_origin, seconds_per_x, x_in, y_in, x_out, y_out);
    };
    TransformRegistry::instance().register_xy_transform(
        name,
        [evaluate](std::span<const float> x_in,
                   std::span<const float> y_in,
                   std::vector<float>&    x_out,
                   std::vector<float>&    y_out)
        {
            std::vector<double> x;
            std::vector<double> y;
            evaluate(std::nullopt, 1.0, x_in, y_in, x, y);
            x_out.assign(x.begin(), x.end());
            y_out.assign(y.begin(), y.end());
        },
        "Custom: " + formula);
    set_origin_transform(
        name,
        [evaluate](double                  x_origin,
                   double                  seconds_per_x,
                   const data::SampleView& x_in,
                   const data::SampleView& y_in,
                   std::vector<double>&    x_out,
                   std::vector<double>&    y_out)
        { evaluate(x_origin, seconds_per_x, x_in, y_in, x_out, y_out); },
        one_result);
    return true;
}

void CustomTransformDialog::save_preset()
{
    const std::string formula = formula_buf_;
    const std::string name    = name_buf_;
    if (!register_formula_preset(name, formula, apply_to_x_, figure_))
        return;

    // A preset that reads other series keeps a copy of this figure's series,
    // which is not saved: it lasts for this session only.
    const bool reads_series = formula_reads_series(formula);
    if (settings_ && !reads_series)
    {
        auto&                   list = settings_->data_mut().formula_presets;
        auto                    it   = std::find_if(list.begin(),
                               list.end(),
                               [&](const settings::FormulaPreset& p) { return p.name == name; });
        settings::FormulaPreset preset{name, formula, apply_to_x_};
        if (it != list.end())
            *it = std::move(preset);
        else
            list.push_back(std::move(preset));
        settings_->notify_change();
    }
    if (reads_series)
    {
        preset_status_ =
            "Saved preset '" + name + "' for this session (it reads this figure's series)";
        preset_status_is_warn_ = true;
    }
    else
    {
        preset_status_         = "Saved preset '" + name + "' to the Transforms menu";
        preset_status_is_warn_ = false;
    }
    SPECTRA_LOG_INFO("transform", "Saved custom transform preset: {}", name);
}

void CustomTransformDialog::delete_preset(const std::string& name)
{
    TransformRegistry::instance().unregister_transform(name);
    clear_origin_transform(name);
    if (settings_)
    {
        auto& list = settings_->data_mut().formula_presets;
        list.erase(std::remove_if(list.begin(),
                                  list.end(),
                                  [&](const settings::FormulaPreset& p) { return p.name == name; }),
                   list.end());
        settings_->notify_change();
    }
    preset_status_         = "Deleted preset '" + name + "'";
    preset_status_is_warn_ = false;
}

void CustomTransformDialog::open(Figure* figure)
{
    figure_       = figure;
    open_         = true;
    reset_scroll_ = true;
    std::memset(formula_buf_, 0, sizeof(formula_buf_));
    std::memset(name_buf_, 0, sizeof(name_buf_));
    validation_error_.clear();
    preset_status_.clear();
    starter_.clear();
    preview_key_.clear();
    formula_valid_   = false;
    formula_changed_ = true;
    one_result_      = false;
    cursor_begin_    = 0;
    cursor_end_      = 0;
    restore_cursor_  = true;
    apply_to_x_      = false;
    series_info_.clear();
    refresh_series_info();
    // The visible series of the first plot, until preselect() says otherwise.
    for (auto& info : series_info_)
    {
        const Series* sp = info.series.get();
        info.chosen      = info.usable && info.axes_index == 0 && sp && sp->visible();
    }
}

void CustomTransformDialog::close()
{
    open_   = false;
    figure_ = nullptr;
}

void CustomTransformDialog::set_fonts(ImFont* body, ImFont* heading, ImFont* title)
{
    font_body_    = body;
    font_heading_ = heading;
    font_title_   = title;
}

void CustomTransformDialog::refresh_series_info()
{
    const std::vector<SeriesInfo> before = std::move(series_info_);
    series_info_.clear();
    axes_ids_.clear();
    if (!figure_)
        return;

    // The axes the choices are on: record their IDs so layout_changed() can
    // tell when the layout changed.
    axes_ids_.reserve(figure_->axes().size());
    for (const auto& ax : figure_->axes())
        axes_ids_.push_back(ax ? ax->instance_id() : 0);

    // The same series, in the same order, as formula_series().
    const auto series   = formula_series(figure_);
    const auto add_side = [&](size_t ai, const Axes& ax)
    {
        for (size_t si = 0; si < ax.series().size(); ++si)
        {
            const Series* sp = ax.series()[si].get();
            if (!sp)
                continue;
            const size_t k = series_info_.size();
            SeriesInfo   info;
            info.series = sp;
            info.label  = sp->label().empty() ? "series " + std::to_string(si + 1) : sp->label();
            info.axes_index = ai;
            info.states     = !series->refs[k].states.empty();
            info.usable = !series->refs[k].x.empty() && !sp->is_reference_line() && !info.states;
            for (const auto& b : before)
                if (b.series == info.series)
                    info.chosen = b.chosen;

            // The name when a formula reads this series by it: not "x", "pi",
            // a name shared with an earlier series or one like s0_y.
            info.insert_name       = "s" + std::to_string(k) + "_y";
            const std::string name = series_formula_name(sp->label());
            ExpressionEngine  engine;
            if (!name.empty() && compile_formula(engine, name).ok)
            {
                const ExpressionPoints points(engine, series->refs);
                if (points.series_read() == std::vector<size_t>{k})
                    info.insert_name = name;
            }
            if (info.states)
                info.insert_name += " == \"" + series->refs[k].states.front() + '"';
            series_info_.push_back(std::move(info));
        }
    };
    for_each_side(*figure_, add_side);
}

bool CustomTransformDialog::series_changed() const
{
    size_t k       = 0;
    bool   changed = false;
    for_each_side(*figure_,
                  [&](size_t, const Axes& ax)
                  {
                      for (const auto& sp : ax.series())
                      {
                          if (!sp)
                              continue;
                          changed = changed || k >= series_info_.size()
                                    || series_info_[k].series.id() != sp->instance_id();
                          ++k;
                      }
                  });
    return changed || k != series_info_.size();
}

SeriesTransformTarget CustomTransformDialog::target(size_t k) const
{
    if (!figure_ || k >= series_info_.size() || !(series_info_[k].usable || series_info_[k].states))
        return {};
    auto& axes = figure_->axes_mut();
    if (series_info_[k].axes_index >= axes.size() || !axes[series_info_[k].axes_index])
        return {};
    Axes* ax = axes[series_info_[k].axes_index].get();
    for (Axes* side : {ax, ax->twin()})
    {
        if (!side)
            continue;
        for (auto& sp : side->series_mut())
            if (sp && sp->instance_id() == series_info_[k].series.id())
                return {side, sp.get()};
    }
    return {};
}

SeriesTransformMode CustomTransformDialog::output() const
{
    return get_output_ ? get_output_() : local_output_;
}

std::string CustomTransformDialog::insert_name(size_t k) const
{
    return k < series_info_.size() ? series_info_[k].insert_name : std::string{};
}

std::vector<std::string> CustomTransformDialog::starters() const
{
    // The chosen series first: they are the ones selected before opening.
    std::vector<std::string> names;
    for (const bool chosen : {true, false})
        for (const auto& info : series_info_)
            if (info.usable && info.chosen == chosen)
                names.push_back(info.insert_name);

    std::vector<std::string> out;
    if (names.size() >= 2)
    {
        const std::string &a = names[0], &b = names[1];
        out = {a + " - " + b, a + " + " + b, a + " / " + b, "abs(" + a + " - " + b + ")"};
    }
    out.insert(out.end(), {"y * 2", "deriv(y)", "integ(y)", "lowpass(y, 5)"});
    return out;
}

bool CustomTransformDialog::layout_changed() const
{
    if (!open_ || !figure_)
        return false;
    const auto& axes = figure_->axes();
    if (axes.size() != axes_ids_.size())
        return true;
    for (size_t i = 0; i < axes.size(); ++i)
        if ((axes[i] ? axes[i]->instance_id() : 0) != axes_ids_[i])
            return true;
    return false;
}

void CustomTransformDialog::draw()
{
    // An axes was added or removed while it was open (an undo, another
    // window's ops): its indices no longer name the series the user picked.
    if (open_ && layout_changed())
    {
        close();
        return;
    }

    if (!open_ || !figure_)
        return;
    if (series_changed())
    {
        refresh_series_info();
        formula_changed_ = true;
    }
    if (formula_changed_)
    {
        validate_formula();
        formula_changed_ = false;
    }

    const auto& colors = ui::theme();

    ImGuiIO& io       = ImGui::GetIO();
    float    dialog_w = 620.0f;
    // Everything but the function list in sight, when the window is tall enough.
    float dialog_h = std::clamp(io.DisplaySize.y - 60.0f, 400.0f, 740.0f);

    // ── Modal dim backdrop — focuses attention on the floating card ──
    {
        ImDrawList* bd = ImGui::GetBackgroundDrawList();
        bd->AddRectFilled(
            ImVec2(0.0f, 0.0f),
            io.DisplaySize,
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_overlay.r, colors.bg_overlay.g, colors.bg_overlay.b, 0.55f)));
    }

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(dialog_w, dialog_h), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(500.0f, 400.0f), ImVec2(900.0f, 860.0f));

    // Refined floating card: elevated surface, large radius.
    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    // Also the edge of the fields, so not a tint of the accent.
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(colors.border_default.r,
                                 colors.border_default.g,
                                 colors.border_default.b,
                                 colors.border_default.a));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::MODAL_RADIUS);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

    bool             still_open = open_;
    ImGuiWindowFlags flags      = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
                             | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##custom_xform", nullptr, flags))
    {
        ui::use_keyboard_in_dialog();
        ImVec2      win_min = ImGui::GetWindowPos();
        ImVec2      win_sz  = ImGui::GetWindowSize();
        ImDrawList* dl      = ImGui::GetWindowDrawList();

        // ── Integrated header strip ──
        float  header_h   = tokens::MODAL_HEADER_H;
        ImVec2 header_max = ImVec2(win_min.x + win_sz.x, win_min.y + header_h);
        glass_draw::add_gradient_rect(
            dl,
            win_min,
            header_max,
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f)),
            tokens::MODAL_RADIUS,
            ImDrawFlags_RoundCornersTop);
        // Accent top edge + bottom hairline ground the header.
        // Clipped, because a rectangle this low cannot have the window's round corners.
        dl->PushClipRect(win_min, ImVec2(header_max.x, win_min.y + 2.0f), true);
        dl->AddRectFilled(win_min,
                          header_max,
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.7f)),
                          tokens::MODAL_RADIUS,
                          ImDrawFlags_RoundCornersTop);
        dl->PopClipRect();
        dl->AddLine(ImVec2(win_min.x, header_max.y),
                    ImVec2(header_max.x, header_max.y),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                          colors.border_subtle.g,
                                                          colors.border_subtle.b,
                                                          0.6f)),
                    1.0f);

        // Title
        if (font_title_)
            ImGui::PushFont(font_title_);
        ImVec2 title_sz = ImGui::CalcTextSize("Custom Formula");
        dl->AddText(
            ImVec2(win_min.x + tokens::MODAL_PADDING, win_min.y + (header_h - title_sz.y) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f)),
            "Custom Formula");
        if (font_title_)
            ImGui::PopFont();

        // Close button (top-right)
        {
            float  cb = 28.0f;
            ImVec2 cb_min(header_max.x - cb - tokens::SPACE_3, win_min.y + (header_h - cb) * 0.5f);
            ImGui::SetCursorScreenPos(cb_min);
            if (ImGui::InvisibleButton("##xform_close", ImVec2(cb, cb)))
                still_open = false;
            bool ch = ImGui::IsItemHovered();
            if (ch)
                dl->AddRectFilled(
                    cb_min,
                    ImVec2(cb_min.x + cb, cb_min.y + cb),
                    ImGui::ColorConvertFloat4ToU32(
                        ImVec4(colors.error.r, colors.error.g, colors.error.b, 0.20f)),
                    tokens::RADIUS_SM);
            ImVec4 xc = ch ? ImVec4(colors.error.r, colors.error.g, colors.error.b, 1.0f)
                           : ImVec4(colors.text_secondary.r,
                                    colors.text_secondary.g,
                                    colors.text_secondary.b,
                                    0.8f);
            ImVec2 xs = ImGui::CalcTextSize("\xC3\x97");
            dl->AddText(ImVec2(cb_min.x + (cb - xs.x) * 0.5f, cb_min.y + (cb - xs.y) * 0.5f),
                        ImGui::ColorConvertFloat4ToU32(xc),
                        "\xC3\x97");
        }

        // ── Scrollable padded body ──
        ImGui::SetCursorScreenPos(ImVec2(win_min.x, header_max.y));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(tokens::MODAL_PADDING, tokens::SPACE_4));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(tokens::SPACE_2, tokens::SPACE_2));
        // The buttons sit in a fixed footer below the scrolling body, so
        // they are always visible and clear of the window's resize grip.
        const float footer_h = ImGui::GetFrameHeight() + 2.0f * tokens::SPACE_4;
        ImGui::BeginChild("##xform_body",
                          ImVec2(0, -footer_h),
                          ImGuiChildFlags_AlwaysUseWindowPadding);
        if (reset_scroll_)
        {
            ImGui::SetScrollY(0.0f);
            reset_scroll_ = false;
        }

        draw_presets();
        draw_series();
        draw_formula();
        draw_preview();
        draw_targets();
        draw_name();
        draw_reference();

        ImGui::EndChild();

        // Footer: hairline, then the buttons, right-aligned short of the grip.
        {
            const ImVec2 fp = ImGui::GetCursorScreenPos();
            dl->AddLine(ImVec2(win_min.x, fp.y),
                        ImVec2(win_min.x + win_sz.x, fp.y),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(colors.border_subtle.r,
                                                              colors.border_subtle.g,
                                                              colors.border_subtle.b,
                                                              0.6f)),
                        1.0f);
            ImGui::SetCursorScreenPos(ImVec2(win_min.x + tokens::MODAL_PADDING,
                                             fp.y + (footer_h - ImGui::GetFrameHeight()) * 0.5f));
            const float grip = ImGui::GetFontSize() * 1.35f;
            ImGui::BeginGroup();
            ImGui::PushItemWidth(win_sz.x - 2.0f * tokens::MODAL_PADDING - grip);
            draw_action_buttons(win_sz.x - 2.0f * tokens::MODAL_PADDING - grip);
            ImGui::PopItemWidth();
            ImGui::EndGroup();
        }
        ImGui::PopStyleVar(2);

        // Preserve ESC-to-dismiss now that the native title bar is gone.
        if (ui::dialog_escape_pressed())
        {
            still_open = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    if (!still_open)
        close();
}

void CustomTransformDialog::section_label(const char* text)
{
    ImGui::Spacing();
    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(opaque(ui::theme().text_secondary), "%s", text);
    if (font_heading_)
        ImGui::PopFont();
}

bool CustomTransformDialog::chip(const char* text, bool first)
{
    constexpr float PAD = 8.0f;
    if (!first)
    {
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const float w     = ImGui::CalcTextSize(text, nullptr, true).x + 2.0f * PAD;
        ImGui::SameLine();
        if (ImGui::GetCursorScreenPos().x + w > right)
            ImGui::NewLine();
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(PAD, 3.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, opaque(ui::theme().bg_tertiary));
    const bool clicked = ImGui::Button(text);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return clicked;
}

void CustomTransformDialog::draw_presets()
{
    // Load a saved preset to edit or apply it, or delete it.
    if (!settings_ || settings_->data().formula_presets.empty())
        return;
    const auto& presets = settings_->data().formula_presets;
    ImGui::SetNextItemWidth(-(ImGui::CalcTextSize("Delete").x
                              + 2.0f * ImGui::GetStyle().FramePadding.x
                              + ImGui::GetStyle().ItemSpacing.x));
    if (ImGui::BeginCombo("##xform_presets", "Load a saved preset..."))
    {
        for (const auto& p : presets)
        {
            if (ImGui::Selectable(p.name.c_str()))
            {
                set_name(p.name);
                apply_to_x_ = p.to_x;   // before the formula: it is checked with it
                set_formula(p.formula);
                restore_cursor_ = true;
                preset_status_.clear();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", p.formula.c_str());
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    const std::string current = name_buf_;
    const bool        saved =
        std::any_of(presets.begin(),
                    presets.end(),
                    [&](const settings::FormulaPreset& p) { return p.name == current; });
    ImGui::BeginDisabled(!saved);
    if (ImGui::Button("Delete##xform_preset_delete"))
        delete_preset(current);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(saved ? "Delete the preset named below" : "Load a preset first");
}

void CustomTransformDialog::draw_series()
{
    section_label("YOUR SERIES  (click to insert)");
    if (series_info_.empty())
    {
        ImGui::TextColored(opaque(ui::theme().text_tertiary), "This figure has no series yet");
        return;
    }

    // Many series scroll in a box of their own: the formula stays in sight.
    const float row = ImGui::GetTextLineHeight() + 6.0f + ImGui::GetStyle().ItemSpacing.y;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, 4.0f * row));
    ImGui::BeginChild("##xform_series_list", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
    const bool several_plots = axes_ids_.size() > 1;
    bool       first         = true;
    for (size_t k = 0; k < series_info_.size(); ++k)
    {
        const SeriesInfo& info = series_info_[k];
        const Series*     sp   = info.series.get();
        if (!sp || !(info.usable || info.states))
            continue;
        ImGui::PushID(static_cast<int>(k));
        // Room for the colour in front of the name.
        const float sq  = std::floor(ImGui::GetFontSize() * 0.6f);
        const int   pad = static_cast<int>(std::ceil((sq + 6.0f) / ImGui::CalcTextSize(" ").x));
        const std::string text = std::string(static_cast<size_t>(pad), ' ') + info.label + "##s";
        if (chip(text.c_str(), first))
            insert_at_cursor(info.insert_name);
        first           = false;
        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();
        const float  y  = std::floor((lo.y + hi.y - sq) * 0.5f);
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(lo.x + 8.0f, y),
            ImVec2(lo.x + 8.0f + sq, y + sq),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(sp->color().r, sp->color().g, sp->color().b, 1.0f)),
            2.0f);
        if (ImGui::IsItemHovered())
        {
            const std::string s = "s" + std::to_string(k);
            const std::string plot =
                several_plots ? "Plot " + std::to_string(info.axes_index + 1) + "\n" : "";
            ImGui::SetTooltip("%sInserts %s\n%s_x is its time, %s_n its number of samples",
                              plot.c_str(),
                              info.insert_name.c_str(),
                              s.c_str(),
                              s.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void CustomTransformDialog::draw_formula()
{
    const auto& colors = ui::theme();

    section_label("FORMULA");

    // The cursor is read while the field has the focus and put back after a
    // button inserted something.
    const auto track_cursor = [](ImGuiInputTextCallbackData* data) -> int
    {
        auto* self = static_cast<CustomTransformDialog*>(data->UserData);
        if (self->restore_cursor_)
        {
            self->restore_cursor_ = false;
            data->CursorPos       = std::min(static_cast<int>(self->cursor_end_), data->BufTextLen);
            data->SelectionStart  = data->CursorPos;
            data->SelectionEnd    = data->CursorPos;
        }
        const int a         = data->HasSelection() ? data->SelectionStart : data->CursorPos;
        const int b         = data->HasSelection() ? data->SelectionEnd : data->CursorPos;
        self->cursor_begin_ = static_cast<size_t>(std::min(a, b));
        self->cursor_end_   = static_cast<size_t>(std::max(a, b));
        return 0;
    };
    if (restore_cursor_)
        ImGui::SetKeyboardFocusHere();
    if (ImGui::InputTextMultiline("##xform_formula",
                                  formula_buf_,
                                  sizeof(formula_buf_),
                                  ImVec2(-1, ImGui::GetTextLineHeight() * 2.0f + 14.0f),
                                  ImGuiInputTextFlags_CallbackAlways,
                                  track_cursor,
                                  this))
    {
        formula_changed_ = true;
    }

    ImGui::PushID("starters");
    bool first = true;
    for (const auto& text : starters())
    {
        if (chip(text.c_str(), first))
        {
            // Replaces an empty formula or another starter, never typed text.
            if (formula_buf_[0] == '\0' || starter_ == formula_buf_)
            {
                set_formula(text);
                starter_ = text;
            }
            else
            {
                insert_at_cursor(text);
            }
            restore_cursor_ = true;
        }
        first = false;
    }
    ImGui::PopID();

    // What the formula does, or what is wrong with it.
    ImGui::PushTextWrapPos(0.0f);
    if (formula_buf_[0] == '\0')
        ImGui::TextColored(opaque(colors.text_tertiary),
                           "Click your series and type, or start from one of these. "
                           "y is each series you apply the formula to.");
    else if (!formula_valid_)
        ImGui::TextColored(opaque(colors.error), "%s", validation_error_.c_str());
    else if (current_targets().empty())
        ImGui::TextColored(opaque(colors.warning), "Choose a series to apply it to.");
    else if (one_result_)
        ImGui::TextColored(opaque(colors.text_secondary),
                           "Gives one new series, at the times of %s.",
                           result_times_.c_str());
    else
    {
        const size_t n = current_targets().size();
        ImGui::TextColored(
            opaque(colors.text_secondary),
            n == 1 ? "Runs on %zu series, as y." : "Runs on each of %zu series, as y.",
            n);
    }
    ImGui::PopTextWrapPos();

    // 5 Hz, or a slope per second, needs to know what x is counted in.
    const auto targets = current_targets();
    if (reads_seconds_ && formula_valid_ && !targets.empty())
    {
        SpectrumTimeUnit unit = time_unit();
        if (draw_time_unit_choice(unit, targets.front().axes))
        {
            if (set_time_unit_)
                set_time_unit_(unit);
            else
                unit_ = unit;
        }
    }
}

size_t insert_into_formula(std::string& formula, size_t begin, size_t end, const std::string& text)
{
    begin = std::min(begin, formula.size());
    end   = std::clamp(end, begin, formula.size());
    // An operand ends in, or starts with, one of these (a name, a number, a call).
    const auto word = [](char c)
    { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '.'; };
    // The nearest character that is not a space.
    size_t l = begin;
    while (l > 0 && std::isspace(static_cast<unsigned char>(formula[l - 1])))
        --l;
    size_t r = end;
    while (r < formula.size() && std::isspace(static_cast<unsigned char>(formula[r])))
        ++r;
    const bool operand_before = l > 0 && (word(formula[l - 1]) || formula[l - 1] == ')');
    const bool operand_after  = r < formula.size() && (word(formula[r]) || formula[r] == '(');

    std::string put = text;
    if (operand_before)
        put = (l == begin ? " + " : "+ ") + put;
    const size_t cursor = begin + put.size();
    if (operand_after)
        put += r == end ? " + " : " +";
    formula.replace(begin, end - begin, put);
    return cursor;
}

void CustomTransformDialog::insert_at_cursor(const std::string& text)
{
    std::string  formula = formula_buf_;
    const size_t cursor  = insert_into_formula(formula, cursor_begin_, cursor_end_, text);
    if (formula.size() >= sizeof(formula_buf_))
        return;   // half a name would be another formula
    set_formula(formula);
    set_cursor(cursor, cursor);
    restore_cursor_ = true;
}

void CustomTransformDialog::set_cursor(size_t begin, size_t end)
{
    const size_t len = std::strlen(formula_buf_);
    cursor_begin_    = std::min(begin, len);
    cursor_end_      = std::clamp(end, cursor_begin_, len);
}

bool draw_transform_output_choice(SeriesTransformMode& mode, bool can_replace)
{
    const SeriesTransformMode before = mode;
    const bool                same   = mode == SeriesTransformMode::Copy
                      || (mode == SeriesTransformMode::Overwrite && !can_replace);
    if (widgets::radio_field("Same plot", same))
        mode = SeriesTransformMode::Copy;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Adds the result to the plot; the source stays");
    ImGui::SameLine(0.0f, tokens::SPACE_4);
    if (widgets::radio_field("New subplot", mode == SeriesTransformMode::NewSubplot))
        mode = SeriesTransformMode::NewSubplot;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Puts the result in a new subplot below; the source stays");
    ImGui::SameLine(0.0f, tokens::SPACE_4);
    ImGui::BeginDisabled(!can_replace);
    if (widgets::radio_field("Replace source",
                             can_replace && mode == SeriesTransformMode::Overwrite))
        mode = SeriesTransformMode::Overwrite;
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(can_replace ? "Changes the data of the source series (Ctrl+Z undoes)"
                                      : "One result from several series cannot replace them");
    return mode != before;
}

bool draw_time_unit_choice(SpectrumTimeUnit& unit, const Axes* axes)
{
    const std::string automatic =
        std::string("Auto: ") + spectrum_time_unit_name(x_time_unit(axes));
    const auto name = [&](SpectrumTimeUnit u)
    { return u == SpectrumTimeUnit::Auto ? automatic.c_str() : spectrum_time_unit_name(u); };
    bool changed = false;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("x is in");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("Auto: Microseconds (us)").x
                            + 2.0f * ImGui::GetStyle().FramePadding.x + ImGui::GetFrameHeight());
    if (ImGui::BeginCombo("##time_unit", name(unit)))
    {
        for (int k = 0; k <= static_cast<int>(SpectrumTimeUnit::Nanoseconds); ++k)
        {
            const auto u = static_cast<SpectrumTimeUnit>(k);
            if (ImGui::Selectable(name(u), u == unit) && u != unit)
            {
                unit    = u;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "Auto takes the unit from the label of the x axis, such as \"Time (ms)\"");
    return changed;
}

void CustomTransformDialog::draw_targets()
{
    // One result has no choice of series: the formula names them.
    if (!one_result_)
    {
        section_label("APPLY TO");
        std::string label;
        size_t      count = 0;
        for (const auto& info : series_info_)
        {
            if (!info.chosen)
                continue;
            if (++count <= 3)
                label += (label.empty() ? "" : ", ") + info.label;
        }
        if (count == 0)
            label = "No series chosen";
        else if (count > 3)
            label = std::to_string(count) + " series";
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##xform_targets", label.c_str(), ImGuiComboFlags_HeightLarge))
        {
            const bool several_plots = axes_ids_.size() > 1;
            for (size_t k = 0; k < series_info_.size(); ++k)
            {
                auto& info = series_info_[k];
                if (!info.usable)
                    continue;
                if (several_plots && (k == 0 || series_info_[k - 1].axes_index != info.axes_index))
                    ImGui::TextColored(opaque(ui::theme().text_tertiary),
                                       "Plot %zu",
                                       info.axes_index + 1);
                ImGui::PushID(static_cast<int>(k));
                widgets::checkbox_field(info.label.c_str(), info.chosen);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }

    section_label("PUT THE RESULT IN");
    SeriesTransformMode mode = output();
    if (draw_transform_output_choice(mode, !one_result_))
    {
        if (set_output_)
            set_output_(mode);
        else
            local_output_ = mode;
    }
}

void CustomTransformDialog::draw_name()
{
    const auto& colors = ui::theme();
    section_label("NAME  (optional; needed for a preset)");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##xform_name",
                             "The formula is the name",
                             name_buf_,
                             sizeof(name_buf_));
    // What Save Preset / Delete did, in the body so the footer keeps its height.
    if (!preset_status_.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(opaque(preset_status_is_warn_ ? colors.warning : colors.success),
                           "%s",
                           preset_status_.c_str());
        ImGui::PopTextWrapPos();
    }
}

void CustomTransformDialog::draw_reference()
{
    const auto& colors = ui::theme();

    ImGui::Spacing();
    if (!ImGui::CollapsingHeader("Functions and variables"))
        return;

    struct Variable
    {
        const char* name;
        const char* note;
    };
    static constexpr Variable VARIABLES[] = {
        {"y", "The value of the series the formula is applied to"},
        {"x", "The time (x value) of the sample"},
        {"i", "Index of the sample, from 0"},
        {"n", "Number of samples"},
        {"pi", "3.14159..."},
        {"e", "2.71828..."},
    };
    ImGui::TextColored(opaque(colors.text_secondary), "Variables");
    bool first = true;
    for (const auto& v : VARIABLES)
    {
        if (chip(v.name, first))
            insert_at_cursor(v.name);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", v.note);
        first = false;
    }

    // From the engine's own table, so every function it knows is listed.
    const char* group = nullptr;
    for (const auto& f : ExpressionEngine::function_reference())
    {
        const bool starts_group = !group || std::strcmp(group, f.group) != 0;
        if (starts_group)
        {
            group = f.group;
            ImGui::TextColored(opaque(colors.text_secondary), "%s", group);
        }
        ImGui::PushID(f.insert);
        if (chip(f.insert, starts_group))
            insert_at_cursor(f.insert);
        if (f.note[0] != '\0' && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", f.note);
        ImGui::PopID();
    }

    ImGui::TextColored(opaque(colors.text_secondary), "Operators");
    ImGui::TextWrapped("+ - * / %% (remainder) ^ (power)  < <= > >= == !=  cond ? a : b  "
                       "state == \"FAULT\" (1 or 0)");
    if (widgets::checkbox_field("The formula computes x instead of y", apply_to_x_))
        validate_formula();
}

FormulaPreview CustomTransformDialog::preview() const
{
    FormulaPreview   out;
    const auto       targets = current_targets();
    ExpressionEngine engine;
    if (!formula_valid_ || targets.empty() || !compile_formula(engine, formula_buf_).ok)
        return out;

    // The same series data as Apply, on the first samples of a long series.
    const Series& src    = *targets.front().series;
    const auto    series = formula_series(figure_);
    for (size_t k = 0; k < series_info_.size() && k < series->refs.size(); ++k)
    {
        if (series_info_[k].series.id() != src.instance_id())
            continue;
        const auto& ref = series->refs[k];
        out.source      = series_info_[k].label;
        out.samples =
            run_formula(engine,
                        series->refs,
                        apply_to_x_,
                        ref.x_offset,
                        spectrum_seconds_per_unit(x_time_unit(targets.front().axes, time_unit())),
                        ref.x,
                        ref.y,
                        out.x,
                        out.y,
                        FormulaPreview::MAX_SAMPLES);
        break;
    }

    bool any = false;
    for (size_t i = 0; i < out.y.size(); ++i)
    {
        const double v = apply_to_x_ ? out.x[i] : out.y[i];
        if (!std::isfinite(v))
        {
            ++out.gaps;
            continue;
        }
        out.lo = any ? std::min(out.lo, v) : v;
        out.hi = any ? std::max(out.hi, v) : v;
        any    = true;
    }
    return out;
}

const FormulaPreview& CustomTransformDialog::shown_preview(double now)
{
    const auto targets = current_targets();
    if (targets.empty())
        return preview_ = {};

    const Series&     src = *targets.front().series;
    const std::string key =
        std::string(formula_buf_) + (apply_to_x_ ? "\nx" : "\ny")
        + std::to_string(src.instance_id())
        + spectrum_time_unit_symbol(x_time_unit(targets.front().axes, time_unit()));
    // Generations only go up, so any change of any series raises the highest.
    std::uint64_t data = 0;
    for (const auto& info : series_info_)
        if (const auto* s = info.series.get())
            data = std::max(data, s->change_generation());
    if (key != preview_key_ || (data != preview_data_ && now - preview_time_ > 0.25))
    {
        preview_      = preview();
        preview_key_  = key;
        preview_data_ = data;
        preview_time_ = now;
    }
    return preview_;
}

void CustomTransformDialog::draw_preview()
{
    const auto& colors = ui::theme();

    const auto targets = current_targets();
    if (!formula_valid_ || targets.empty())
        return;

    const FormulaPreview& p = shown_preview(ImGui::GetTime());

    section_label("PREVIEW");
    const ImVec2 size(ImGui::GetContentRegionAvail().x, 90.0f);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + size.x, min.y + size.y);
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(min,
                      max,
                      ImGui::ColorConvertFloat4ToU32(opaque(colors.bg_primary)),
                      tokens::RADIUS_SM);

    // One vertical min..max stroke per pixel column, joined by the line
    // through them: every peak of a long series shows.  Samples are placed by
    // time; a formula that computes x is drawn in sample order.
    const size_t n    = p.y.size();
    double       x_lo = 0.0, x_hi = n > 1 ? static_cast<double>(n - 1) : 1.0;
    bool by_time = !apply_to_x_ && n > 1 && std::isfinite(p.x.front()) && std::isfinite(p.x.back())
                   && p.x.back() > p.x.front();
    if (by_time)
    {
        x_lo = p.x.front();
        x_hi = p.x.back();
    }
    const float  w    = size.x - 16.0f;
    const float  h    = size.y - 16.0f;
    const double span = p.hi > p.lo ? p.hi - p.lo : 1.0;
    const double mid  = (p.hi + p.lo) * 0.5;
    const auto   y_of = [&](double v)
    { return min.y + 8.0f + h * static_cast<float>(0.5 - (v - mid) / span); };
    const ImU32 line = ImGui::ColorConvertFloat4ToU32(opaque(colors.accent));

    std::vector<ImVec2> points;
    const auto          flush = [&]()
    {
        if (points.size() == 1)
            dl->AddCircleFilled(points[0], 1.5f, line);
        else if (points.size() > 1)
            dl->AddPolyline(points.data(), static_cast<int>(points.size()), line, 0, 1.5f);
        points.clear();
    };
    float      col    = -1.0f;
    double     col_lo = 0.0, col_hi = 0.0, col_last = 0.0;
    bool       has_col    = false;
    const auto end_column = [&]()
    {
        if (!has_col)
            return;
        const float px = min.x + 8.0f + col;
        // Ends on the side of the last sample, so a slope stays a slope.
        const bool up = col_last * 2.0 >= col_lo + col_hi;
        points.emplace_back(px, y_of(up ? col_lo : col_hi));
        if (col_hi > col_lo)
            points.emplace_back(px, y_of(up ? col_hi : col_lo));
        has_col = false;
    };
    dl->PushClipRect(min, max, true);
    for (size_t i = 0; i < n; ++i)
    {
        const double v = apply_to_x_ ? p.x[i] : p.y[i];
        if (!std::isfinite(v) || (by_time && !std::isfinite(p.x[i])))
        {
            end_column();
            flush();
            continue;
        }
        const double at = by_time ? p.x[i] : static_cast<double>(i);
        const float  c  = std::floor(w * static_cast<float>((at - x_lo) / (x_hi - x_lo)));
        if (!has_col || c != col)
        {
            end_column();
            col     = c;
            col_lo  = v;
            col_hi  = v;
            has_col = true;
        }
        col_lo   = std::min(col_lo, v);
        col_hi   = std::max(col_hi, v);
        col_last = v;
    }
    end_column();
    flush();
    dl->PopClipRect();

    if (p.gaps == n)
    {
        ImGui::TextColored(opaque(colors.warning), "No sample of %s has a value", p.source.c_str());
        return;
    }
    std::string note = one_result_ ? "Result: " : "Result for " + p.source + ": ";
    char        range[64];
    std::snprintf(range, sizeof(range), "%.4g to %.4g", p.lo, p.hi);
    note += range;
    if (p.gaps > 0)
        note += ", with " + std::to_string(p.gaps) + " of " + std::to_string(n)
                + " samples left as gaps";
    if (n < p.samples)
        note += " (first " + std::to_string(n) + " of " + std::to_string(p.samples) + " samples)";
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(opaque(p.gaps > 0 ? colors.warning : colors.text_secondary),
                       "%s",
                       note.c_str());
    ImGui::PopTextWrapPos();
}

void CustomTransformDialog::draw_action_buttons(float avail)
{
    const auto& colors = ui::theme();

    float btn_w   = 120.0f;
    float spacing = tokens::SPACE_2;

    // Right-align buttons
    float total_btns = btn_w * 3 + spacing * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - total_btns);

    // Cancel
    if (ImGui::Button("Cancel", ImVec2(btn_w, 0)))
    {
        close();
        return;
    }

    ImGui::SameLine(0.0f, spacing);

    // Save as preset (registers in TransformRegistry)
    bool can_save = formula_valid_ && name_buf_[0] != '\0';
    if (!can_save)
        ImGui::BeginDisabled();
    if (ImGui::Button("Save Preset", ImVec2(btn_w, 0)))
        save_preset();
    if (!can_save)
        ImGui::EndDisabled();

    ImGui::SameLine(0.0f, spacing);

    // Apply
    const bool can_apply = formula_valid_ && !current_targets().empty();
    if (!can_apply)
        ImGui::BeginDisabled();

    ImGui::PushStyleColor(ImGuiCol_Button,
                          ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_ButtonHovered,
        ImVec4(colors.accent_hover.r, colors.accent_hover.g, colors.accent_hover.b, 1.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        ImVec4(colors.text_inverse.r, colors.text_inverse.g, colors.text_inverse.b, 1.0f));

    if (ImGui::Button("Apply", ImVec2(btn_w, 0)))
    {
        if (apply())
            close();
    }

    ImGui::PopStyleColor(3);

    if (!can_apply)
        ImGui::EndDisabled();
}

void CustomTransformDialog::validate_formula()
{
    one_result_    = false;
    reads_seconds_ = false;
    if (formula_buf_[0] == '\0')
    {
        formula_valid_ = false;
        validation_error_.clear();
        return;
    }

    ExpressionEngine    engine;
    const CompileResult result = compile_formula(engine, formula_buf_);
    if (!result.ok)
    {
        formula_valid_    = false;
        validation_error_ = result.error;
        // Where: "(column 4)", counted from 1 as an editor shows it.
        if (result.error_col >= 0)
            validation_error_ += " (column " + std::to_string(result.error_col + 1) + ")";
        return;
    }

    reads_seconds_ = engine.is_stateful();

    // A name the formula cannot be given (a typo, a column name) would be NaN
    // at every point: refuse it and say which names exist.
    const auto             series = formula_series(figure_);
    const ExpressionPoints points(engine, series->refs);
    validation_error_ = points.errors();
    formula_valid_    = validation_error_.empty();
    if (formula_valid_)
    {
        const std::vector<size_t> read = points.series_read();
        one_result_                    = !read.empty() && !points.reads_target_y();
        if (one_result_)
        {
            // The first series it names that has samples.
            const auto it = std::find_if(read.begin(),
                                         read.end(),
                                         [&](size_t k) { return target(k).series != nullptr; });
            base_series_  = it != read.end() ? *it : read.front();
            // A formula that computes x keeps that series' y, so its samples.
            result_times_ = series_info_[base_series_].label;
            if (!apply_to_x_ && read.size() > 3)
                result_times_ = "all " + std::to_string(read.size()) + " series";
            else if (!apply_to_x_)
            {
                result_times_.clear();
                for (size_t i = 0; i < read.size(); ++i)
                    result_times_ += (i == 0                ? ""
                                      : i + 1 < read.size() ? ", "
                                                            : " and ")
                                     + series_info_[read[i]].label;
            }
        }
        return;
    }
    for (const auto& name : points.unknown_names())
    {
        for (size_t k = 0; k < series_info_.size(); ++k)
        {
            if (series_info_[k].label == name)
            {
                validation_error_ += "\nFor '" + name + "' write " + insert_name(k);
                break;
            }
        }
    }
}

void CustomTransformDialog::set_name(const std::string& name)
{
    std::memset(name_buf_, 0, sizeof(name_buf_));
    std::strncpy(name_buf_, name.c_str(), sizeof(name_buf_) - 1);
}

void CustomTransformDialog::set_computes_x(bool x)
{
    apply_to_x_ = x;
    validate_formula();
}

void CustomTransformDialog::set_formula(const std::string& formula)
{
    std::memset(formula_buf_, 0, sizeof(formula_buf_));
    std::strncpy(formula_buf_, formula.c_str(), sizeof(formula_buf_) - 1);
    validate_formula();
    formula_changed_ = false;
}

void CustomTransformDialog::preselect(const SeriesTransformTargets& targets)
{
    if (!figure_ || targets.targets.empty())
        return;
    for (auto& info : series_info_)
    {
        info.chosen =
            info.usable
            && std::any_of(targets.targets.begin(),
                           targets.targets.end(),
                           [&](const SeriesTransformTarget& t)
                           { return t.series && t.series->instance_id() == info.series.id(); });
    }
}

std::vector<SeriesTransformTarget> CustomTransformDialog::current_targets() const
{
    std::vector<SeriesTransformTarget> out;
    if (one_result_)
    {
        if (const auto t = target(base_series_); t.series)
            out.push_back(t);
        return out;
    }
    for (size_t k = 0; k < series_info_.size(); ++k)
    {
        if (!series_info_[k].chosen)
            continue;
        if (const auto t = target(k); t.series)
            out.push_back(t);
    }
    return out;
}

bool CustomTransformDialog::apply()
{
    if (!figure_ || !formula_valid_)
        return false;

    auto engine = std::make_shared<ExpressionEngine>();
    if (!compile_formula(*engine, formula_buf_).ok)
        return false;

    // Every series is a variable of the formula.  The spans stay valid while
    // the outputs are computed: apply_series_transform() computes all of
    // them before it changes any series.
    const auto series = formula_series(figure_);
    if (!ExpressionPoints(*engine, series->refs).errors().empty())
        return false;   // the series changed since validate_formula()
    const bool          to_x = apply_to_x_;
    SeriesTransformSpec spec;
    spec.x_unit = time_unit();
    spec.fn_at  = [engine, series, to_x](double                  x_origin,
                                        double                  seconds_per_x,
                                        const data::SampleView& x_data,
                                        const data::SampleView& y_data,
                                        std::vector<double>&    result_x,
                                        std::vector<double>&    result_y)
    {
        run_formula(*engine,
                    series->refs,
                    to_x,
                    x_origin,
                    seconds_per_x,
                    x_data,
                    y_data,
                    result_x,
                    result_y);
    };

    std::string formula = formula_buf_;
    std::string suffix  = name_buf_[0] != '\0' ? std::string(name_buf_) : formula;
    if (suffix.size() > 24)
        suffix = suffix.substr(0, 23) + "\xE2\x80\xA6";   // ellipsis
    spec.suffix = suffix;
    if (name_buf_[0] == '\0' && !apply_to_x_)
        spec.formula = formula;
    spec.description = "Transform: " + formula;
    // Nobody knows the units of a formula: a new subplot does not claim the
    // source's y label for them.
    spec.changes_units = output() == SeriesTransformMode::NewSubplot;
    if (one_result_)
        spec.series_name = name_buf_[0] != '\0' ? std::string(name_buf_) : formula;

    apply_gaps_.clear();
    const auto result =
        apply_series_transform(current_targets(), spec, output(), undo_manager_, hooks_);
    SPECTRA_LOG_INFO("transform",
                     "Applied custom transform '{}' to {} series",
                     formula,
                     result.applied);
    if (result.applied == 0 && output() == SeriesTransformMode::NewSubplot && toasts_)
        toasts_->warning(
            "No subplot added",
            "The result has no samples, or the figure has 3D plots, which take no subplot");
    // A formula that is valid can still have no value at some samples
    // (sqrt of a negative): they are gaps, and the user is told (S5-28).
    apply_gaps_ = transform_gaps_message(result, formula);
    if (!apply_gaps_.empty() && toasts_)
        toasts_->warning(formula + ": some samples have no value", apply_gaps_);
    return result.applied > 0;
}

}   // namespace spectra::ui

#endif
