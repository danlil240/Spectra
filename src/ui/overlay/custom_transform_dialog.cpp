#ifdef SPECTRA_USE_IMGUI

    #include "custom_transform_dialog.hpp"

    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/logger.hpp>
    #include <spectra/series.hpp>
    #include <algorithm>
    #include <cctype>
    #include <cmath>
    #include <cstring>
    #include <memory>
    #include <optional>

    #include "math/data_transform.hpp"
    #include "math/expression_engine.hpp"
    #include "math/expression_points.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"

namespace spectra::ui
{

namespace
{

// Every line and scatter series of the figure, in order: the formula's s0, s1, ...
// x is as stored (with its offset), y is logical (Series::y_offset() added).
struct FormulaSeries
{
    std::vector<ExpressionSeriesData> refs;
    std::vector<std::vector<float>>   y_storage;   // shifted y; refs point into it
};

std::shared_ptr<const FormulaSeries> formula_series(const Figure* figure)
{
    auto out = std::make_shared<FormulaSeries>();
    if (!figure)
        return out;
    for (auto& ax : figure->axes())
    {
        if (!ax)
            continue;
        for (auto& sp : ax->series())
        {
            if (!sp)
                continue;
            ExpressionSeriesData data;
            if (auto* l = dynamic_cast<const LineSeries*>(sp.get()))
                data = {l->x_data(), l->y_data()};
            else if (auto* s = dynamic_cast<const ScatterSeries*>(sp.get()))
                data = {s->x_data(), s->y_data()};
            data.x_offset   = sp->x_offset();
            data.label      = sp->label();
            const double yo = sp->y_offset();
            if (yo != 0.0)
            {
                auto& buf = out->y_storage.emplace_back(data.y.size());
                for (size_t k = 0; k < data.y.size(); ++k)
                    buf[k] = static_cast<float>(yo + static_cast<double>(data.y[k]));
                data.y = buf;
            }
            out->refs.push_back(data);
        }
    }
    return out;
}

// The x offset of the figure series whose x is `x` (0 when none is).
double formula_target_offset(const FormulaSeries& series, std::span<const float> x)
{
    for (const auto& ref : series.refs)
    {
        if (ref.x.data() == x.data() && ref.x.size() == x.size())
            return ref.x_offset;
    }
    return 0.0;
}

CompileResult compile_formula(ExpressionEngine& engine, const std::string& formula)
{
    CompileOptions options;
    options.plain_names = true;
    return engine.compile(formula, options);
}

// Data of every line / scatter series of `figure`, copied, for a preset that
// reads other series (s0_y, a series name): the Transforms menu runs it later,
// on any figure, with these series.
struct OwnedSeriesData
{
    std::vector<float> x;
    std::vector<float> y;
    double             x_offset = 0.0;
    std::string        label;
};

std::shared_ptr<std::vector<OwnedSeriesData>> snapshot_series(const Figure* figure)
{
    auto out = std::make_shared<std::vector<OwnedSeriesData>>();
    if (!figure)
        return out;
    for (const auto& ax : figure->axes())
    {
        if (!ax)
            continue;
        for (const auto& sp : ax->series())
        {
            if (!sp)
                continue;
            OwnedSeriesData od;
            od.label    = sp->label();
            od.x_offset = sp->x_offset();
            if (auto* l = dynamic_cast<const LineSeries*>(sp.get()))
            {
                od.x.assign(l->x_data().begin(), l->x_data().end());
                od.y.assign(l->y_data().begin(), l->y_data().end());
            }
            else if (auto* sc = dynamic_cast<const ScatterSeries*>(sp.get()))
            {
                od.x.assign(sc->x_data().begin(), sc->x_data().end());
                od.y.assign(sc->y_data().begin(), sc->y_data().end());
            }
            out->push_back(std::move(od));
        }
    }
    return out;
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
    {
        ExpressionEngine engine;
        if (name.empty() || !compile_formula(engine, formula).ok)
            return false;
    }
    auto snapped = formula_reads_series(formula) ? snapshot_series(series_from)
                                                 : std::make_shared<std::vector<OwnedSeriesData>>();
    // x_origin: the target's x offset, so s<k>_y is matched by absolute time
    // as in Apply (nullopt: x is taken as the time, for registry callers
    // that have no offset to give).
    auto evaluate = [formula, to_x, snapped](std::optional<double>  x_origin,
                                             std::span<const float> x_in,
                                             std::span<const float> y_in,
                                             std::vector<float>&    x_out,
                                             std::vector<float>&    y_out)
    {
        ExpressionEngine engine;
        if (!compile_formula(engine, formula).ok)
            return;

        const size_t n = std::min(x_in.size(), y_in.size());
        x_out.resize(n);
        y_out.resize(n);

        std::vector<ExpressionSeriesData> refs;
        refs.reserve(snapped->size());
        for (const auto& od : *snapped)
            refs.push_back(ExpressionSeriesData{od.x, od.y, od.x_offset, od.label});

        ExpressionPoints points(engine, std::move(refs));
        if (x_origin)
            points.set_target(x_in, *x_origin);
        for (size_t i = 0; i < n; ++i)
        {
            const float result = static_cast<float>(points.evaluate(x_in[i], y_in[i], i, n));
            x_out[i]           = to_x ? result : x_in[i];
            y_out[i]           = to_x ? y_in[i] : result;
        }
    };
    TransformRegistry::instance().register_xy_transform(
        name,
        [evaluate](std::span<const float> x_in,
                   std::span<const float> y_in,
                   std::vector<float>&    x_out,
                   std::vector<float>& y_out) { evaluate(std::nullopt, x_in, y_in, x_out, y_out); },
        "Custom: " + formula);
    set_origin_transform(name,
                         [evaluate](double                 x_origin,
                                    std::span<const float> x_in,
                                    std::span<const float> y_in,
                                    std::vector<float>&    x_out,
                                    std::vector<float>&    y_out)
                         { evaluate(x_origin, x_in, y_in, x_out, y_out); });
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
    formula_valid_   = false;
    formula_changed_ = true;
    target_axes_     = 0;
    target_series_   = -1;
    apply_to_x_      = false;
    refresh_series_info();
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
    series_info_.clear();
    if (!figure_)
        return;

    // The axes the indices below name (the list the loop walks): record their
    // IDs so layout_changed() can tell when the layout changed.
    axes_ids_.clear();
    axes_ids_.reserve(figure_->axes().size());
    for (const auto& ax : figure_->axes())
        axes_ids_.push_back(ax ? ax->instance_id() : 0);

    int ai = 0;
    for (auto& ax : figure_->axes())
    {
        if (!ax)
        {
            ++ai;
            continue;
        }
        int si = 0;
        for (auto& sp : ax->series())
        {
            if (!sp)
            {
                ++si;
                continue;
            }
            SeriesInfo info;
            info.label = sp->label().empty() ? ("Series " + std::to_string(si)) : sp->label();
            info.formula_name = series_formula_name(sp->label());
            info.axes_index   = ai;
            info.series_index = si;

            if (auto* ls = dynamic_cast<const LineSeries*>(sp.get()))
                info.point_count = ls->point_count();
            else if (auto* sc = dynamic_cast<const ScatterSeries*>(sp.get()))
                info.point_count = sc->point_count();
            else
                info.point_count = 0;

            series_info_.push_back(info);
            ++si;
        }
        ++ai;
    }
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

    const auto& colors = ui::theme();

    ImGuiIO& io       = ImGui::GetIO();
    float    dialog_w = 620.0f;
    float    dialog_h = 600.0f;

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

    // Refined floating card: elevated surface, large radius, accent hairline.
    ImGui::PushStyleColor(
        ImGuiCol_WindowBg,
        ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.28f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, tokens::MODAL_RADIUS);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

    bool             still_open = open_;
    ImGuiWindowFlags flags      = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
                             | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##custom_xform", nullptr, flags))
    {
        ImVec2      win_min = ImGui::GetWindowPos();
        ImVec2      win_sz  = ImGui::GetWindowSize();
        ImDrawList* dl      = ImGui::GetWindowDrawList();

        // ── Integrated header strip ──
        float  header_h   = tokens::MODAL_HEADER_H;
        ImVec2 header_max = ImVec2(win_min.x + win_sz.x, win_min.y + header_h);
        dl->AddRectFilledMultiColor(
            win_min,
            header_max,
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_secondary.r, colors.bg_secondary.g, colors.bg_secondary.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f)),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.bg_elevated.r, colors.bg_elevated.g, colors.bg_elevated.b, 1.0f)));
        // Accent top edge + bottom hairline ground the header.
        dl->AddRectFilled(win_min,
                          ImVec2(win_min.x + win_sz.x, win_min.y + 2.0f),
                          ImGui::ColorConvertFloat4ToU32(
                              ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 0.7f)),
                          tokens::MODAL_RADIUS,
                          ImDrawFlags_RoundCornersTop);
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
        ImVec2 title_sz = ImGui::CalcTextSize("Add Custom Transformation");
        dl->AddText(
            ImVec2(win_min.x + tokens::MODAL_PADDING, win_min.y + (header_h - title_sz.y) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colors.text_primary.r, colors.text_primary.g, colors.text_primary.b, 1.0f)),
            "Add Custom Transformation");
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

        draw_formula_input();
        ImGui::Spacing();
        draw_variable_reference();
        ImGui::Spacing();
        draw_function_reference();
        ImGui::Spacing();
        draw_preview();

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
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
            && ImGui::IsKeyPressed(ImGuiKey_Escape))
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

void CustomTransformDialog::draw_formula_input()
{
    const auto& colors = ui::theme();

    // ── Saved presets: load one to edit or apply it, or delete it ──
    if (settings_ && !settings_->data().formula_presets.empty())
    {
        if (font_heading_)
            ImGui::PushFont(font_heading_);
        ImGui::TextColored(
            ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 1.0f),
            "SAVED PRESETS");
        if (font_heading_)
            ImGui::PopFont();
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
                    std::memset(name_buf_, 0, sizeof(name_buf_));
                    std::strncpy(name_buf_, p.name.c_str(), sizeof(name_buf_) - 1);
                    std::memset(formula_buf_, 0, sizeof(formula_buf_));
                    std::strncpy(formula_buf_, p.formula.c_str(), sizeof(formula_buf_) - 1);
                    apply_to_x_      = p.to_x;
                    formula_changed_ = true;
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
        if (!saved)
            ImGui::BeginDisabled();
        if (ImGui::Button("Delete##xform_preset_delete"))
            delete_preset(current);
        if (!saved)
            ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(saved ? "Delete the preset named in TRANSFORM NAME"
                                    : "Load a preset first; its name goes in TRANSFORM NAME");
        ImGui::Spacing();
    }

    // ── Name field ──
    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(
        ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 1.0f),
        "TRANSFORM NAME");
    if (font_heading_)
        ImGui::PopFont();

    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##xform_name",
                             "e.g. My Custom Transform",
                             name_buf_,
                             sizeof(name_buf_));
    // What Save Preset / Delete did, in the body so the footer keeps its height.
    if (!preset_status_.empty())
    {
        const auto& scol = preset_status_is_warn_ ? colors.warning : colors.success;
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImVec4(scol.r, scol.g, scol.b, 1.0f), "%s", preset_status_.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Spacing();

    // ── Formula field ──
    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(
        ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 1.0f),
        "FORMULA  (computes new Y value for each point)");
    if (font_heading_)
        ImGui::PopFont();

    // Multi-line input with monospace hint
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextMultiline("##xform_formula",
                                  formula_buf_,
                                  sizeof(formula_buf_),
                                  ImVec2(-1, 60.0f)))
    {
        formula_changed_ = true;
    }

    // Quick-insert buttons for common patterns
    ImGui::TextColored(
        ImVec4(colors.text_tertiary.r, colors.text_tertiary.g, colors.text_tertiary.b, 1.0f),
        "Quick insert:");
    ImGui::SameLine();

    // auto insert_text = [this](const char* text)
    // {
    //     size_t len      = std::strlen(formula_buf_);
    //     size_t text_len = std::strlen(text);
    //     if (len + text_len < sizeof(formula_buf_) - 1)
    //     {
    //         std::strcat(formula_buf_, text);
    //         formula_changed_ = true;
    //     }
    // };

    // float button_h = ImGui::GetFrameHeight() * 0.85f;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
    // Opaque neutral chips: a translucent accent fill left the white label at ~3.3:1.
    ImGui::PushStyleColor(
        ImGuiCol_Button,
        ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 1.0f));

    const char* snippets[] = {"sin(x)",
                              "log10(y)",
                              "y^2",
                              "sqrt(y)",
                              "abs(y)",
                              "s0_y",
                              "y * s1_y",
                              "exp(-x)",
                              "y > 0 ? y : 0"};
    // Wrap the chips to the dialog width instead of running off its edge.
    const float right_edge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (size_t k = 0; k < std::size(snippets); ++k)
    {
        const char* snip = snippets[k];
        if (k > 0)
        {
            const float w = ImGui::CalcTextSize(snip).x + 2.0f * 6.0f;
            ImGui::SameLine();
            if (ImGui::GetCursorScreenPos().x + w > right_edge)
                ImGui::NewLine();
        }
        if (ImGui::SmallButton(snip))
            insert_snippet(snip);
    }

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    // ── Target selection ──
    ImGui::Spacing();
    if (font_heading_)
        ImGui::PushFont(font_heading_);
    ImGui::TextColored(
        ImVec4(colors.text_secondary.r, colors.text_secondary.g, colors.text_secondary.b, 1.0f),
        "APPLY TO");
    if (font_heading_)
        ImGui::PopFont();

    // Each label sits before its control ("Series" read as the label of the
    // checkbox that followed it when labels trailed the combos).
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Axes");
    ImGui::SameLine();
    // Axes selector (1-indexed labels for humans: "Axes 1", "Axes 2", ...)
    {
        int               axes_count = static_cast<int>(figure_->axes().size());
        const std::string ax_preview =
            target_axes_ < 0 ? "All Axes" : ("Axes " + std::to_string(target_axes_ + 1));
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::BeginCombo("##xform_axes", ax_preview.c_str()))
        {
            if (ImGui::Selectable("All Axes", target_axes_ < 0))
            {
                target_axes_ = -1;
                refresh_series_info();
            }
            for (int i = 0; i < axes_count; ++i)
            {
                bool sel = (target_axes_ == i);
                if (ImGui::Selectable(("Axes " + std::to_string(i + 1)).c_str(), sel))
                {
                    target_axes_ = i;
                    if (target_series_ >= 0
                        && target_series_ < static_cast<int>(series_info_.size())
                        && series_info_[target_series_].axes_index != target_axes_)
                    {
                        target_series_ = -1;
                    }
                    refresh_series_info();
                }
            }
            ImGui::EndCombo();
        }
    }

    ImGui::SameLine(0.0f, tokens::SPACE_4);
    ImGui::TextUnformatted("Series");
    ImGui::SameLine();

    // Series selector (filtered to target_axes_ when a specific subplot is selected)
    {
        const char* series_label = "All Visible";
        if (target_series_ >= 0 && target_series_ < static_cast<int>(series_info_.size()))
        {
            series_label = series_info_[target_series_].label.c_str();
        }

        ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x, 120.0f, 200.0f));
        if (ImGui::BeginCombo("##xform_series", series_label))
        {
            if (ImGui::Selectable("All Visible", target_series_ < 0))
                target_series_ = -1;
            for (int i = 0; i < static_cast<int>(series_info_.size()); ++i)
            {
                if (target_axes_ >= 0 && series_info_[i].axes_index != target_axes_)
                    continue;
                bool sel = (target_series_ == i);
                if (ImGui::Selectable(series_info_[i].label.c_str(), sel))
                    target_series_ = i;
            }
            ImGui::EndCombo();
        }
    }

    // Own line: on a narrow dialog it would wrap off the right edge.
    ImGui::Checkbox("Output to X", &apply_to_x_);
    ImGui::SameLine(0.0f, tokens::SPACE_4);

    {
        bool overwrite = get_overwrite_ ? get_overwrite_() : local_overwrite_;
        if (ImGui::Checkbox("Overwrite current series", &overwrite))
        {
            if (set_overwrite_)
                set_overwrite_(overwrite);
            else
                local_overwrite_ = overwrite;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Off: add the result as a new series next to each source.\n"
                              "On: replace the series data.  Either way Ctrl+Z undoes it.");
    }

    // Validate on change
    if (formula_changed_)
    {
        validate_formula();
        formula_changed_ = false;
    }

    // Show validation result
    if (formula_buf_[0] != '\0')
    {
        if (formula_valid_)
        {
            ImGui::TextColored(ImVec4(colors.success.r, colors.success.g, colors.success.b, 1.0f),
                               "\xE2\x9C\x93 Valid expression");
        }
        else
        {
            ImGui::PushTextWrapPos(0.0f);   // the list of valid names can be long
            ImGui::TextColored(ImVec4(colors.error.r, colors.error.g, colors.error.b, 1.0f),
                               "\xE2\x9C\x97 %s",
                               validation_error_.c_str());
            ImGui::PopTextWrapPos();
        }
    }
}

void CustomTransformDialog::insert_snippet(const char* snip)
{
    const size_t cur_len = std::strlen(formula_buf_);
    const size_t cap     = sizeof(formula_buf_) - 1;
    if (cur_len == 0)
    {
        std::strncpy(formula_buf_, snip, cap);
        formula_buf_[cap] = '\0';
    }
    else
    {
        // Append snippet rather than wiping existing formula
        const char last = formula_buf_[cur_len - 1];
        const bool needs_op =
            !(last == ' ' || last == '+' || last == '-' || last == '*' || last == '/' || last == '^'
              || last == '(' || last == ',' || last == '?' || last == ':');
        std::string combined(formula_buf_);
        if (needs_op)
            combined += " + ";
        combined += snip;
        std::strncpy(formula_buf_, combined.c_str(), cap);
        formula_buf_[cap] = '\0';
    }
    formula_changed_ = true;
}

void CustomTransformDialog::draw_variable_reference()
{
    const auto& colors = ui::theme();

    if (!ImGui::CollapsingHeader("Available Variables", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    ImGui::Indent(tokens::SPACE_2);

    // Built-in variables
    ImGui::TextColored(ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f),
                       "Built-in:");

    ImGui::BulletText("x, t  — current X value (time)");
    ImGui::BulletText("y     — current Y value");
    ImGui::BulletText("i     — current point index (0-based)");
    ImGui::BulletText("n     — total number of points");
    ImGui::BulletText("pi    — 3.14159...");
    ImGui::BulletText("e     — 2.71828...");

    // Series variables
    if (!series_info_.empty())
    {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f),
                           "Series data:");

        // A series is s<k>_y or its name (S5-16); a click inserts the name.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
        ImGui::PushStyleColor(
            ImGuiCol_Button,
            ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 1.0f));
        for (size_t i = 0; i < series_info_.size(); ++i)
        {
            const auto&        si    = series_info_[i];
            const std::string  index = "s" + std::to_string(i) + "_y";
            const std::string& named = si.formula_name;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::SmallButton(index.c_str()))
                insert_snippet(index.c_str());
            if (!named.empty() && named != index)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton(named.c_str()))
                    insert_snippet(named.c_str());
            }
            ImGui::SameLine();
            ImGui::Text("%s (%zu pts; also s%zu_x)", si.label.c_str(), si.point_count, i);
            ImGui::PopID();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::Spacing();
        ImGui::TextColored(
            ImVec4(colors.text_tertiary.r, colors.text_tertiary.g, colors.text_tertiary.b, 1.0f),
            "Tip: click a name to insert it; s0_y * s1_y multiplies two series");
    }

    ImGui::Unindent(tokens::SPACE_2);
}

void CustomTransformDialog::draw_function_reference()
{
    const auto& colors = ui::theme();

    if (!ImGui::CollapsingHeader("Available Functions"))
        return;

    ImGui::Indent(tokens::SPACE_2);

    // From the engine's own table, so every function it knows is listed;
    // a click inserts the call into the formula.
    const char* group = nullptr;
    int         chip  = 0;
    float       right = 0.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
    ImGui::PushStyleColor(
        ImGuiCol_Button,
        ImVec4(colors.bg_tertiary.r, colors.bg_tertiary.g, colors.bg_tertiary.b, 1.0f));
    for (const auto& f : ExpressionEngine::function_reference())
    {
        if (!group || std::strcmp(group, f.group) != 0)
        {
            group = f.group;
            ImGui::TextColored(ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f),
                               "%s:",
                               group);
            right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            chip  = 0;
        }
        if (chip++ > 0)
        {
            const float w = ImGui::CalcTextSize(f.insert).x + 2.0f * 6.0f;
            ImGui::SameLine();
            if (ImGui::GetCursorScreenPos().x + w > right)
                ImGui::NewLine();
        }
        ImGui::PushID(f.insert);
        if (ImGui::SmallButton(f.insert))
            insert_snippet(f.insert);
        if (f.note[0] != '\0' && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", f.note);
        ImGui::PopID();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::TextColored(ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f),
                       "Operators:");
    ImGui::SameLine();
    ImGui::TextWrapped("+ - * / %% (remainder) ^ (power)  < <= > >= == !=  cond ? a : b");
    ImGui::TextColored(ImVec4(colors.accent.r, colors.accent.g, colors.accent.b, 1.0f),
                       "Constants:");
    ImGui::SameLine();
    ImGui::TextWrapped("pi  e  inf  nan");

    ImGui::Unindent(tokens::SPACE_2);
}

void CustomTransformDialog::draw_preview()
{
    const auto& colors = ui::theme();

    if (!formula_valid_ || formula_buf_[0] == '\0')
        return;

    if (!ImGui::CollapsingHeader("Preview (first 8 values)", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    // Parse the formula
    ExpressionEngine engine;
    if (!compile_formula(engine, formula_buf_).ok)
        return;

    // Find the series to preview — honor target_series_ when chosen!
    const Series*        preview_series = nullptr;
    const LineSeries*    ls_preview     = nullptr;
    const ScatterSeries* sc_preview     = nullptr;

    const auto targets = current_targets();
    if (!targets.empty() && targets.front().series)
    {
        preview_series = targets.front().series;
        ls_preview     = dynamic_cast<const LineSeries*>(preview_series);
        sc_preview     = dynamic_cast<const ScatterSeries*>(preview_series);
    }

    std::span<const float> x_data;
    std::span<const float> y_data;
    double                 x_off = preview_series ? preview_series->x_offset() : 0.0;
    double                 y_off = preview_series ? preview_series->y_offset() : 0.0;
    if (ls_preview)
    {
        x_data = ls_preview->x_data();
        y_data = ls_preview->y_data();
    }
    else if (sc_preview)
    {
        x_data = sc_preview->x_data();
        y_data = sc_preview->y_data();
    }

    if (x_data.empty() || y_data.empty())
    {
        ImGui::TextColored(
            ImVec4(colors.text_tertiary.r, colors.text_tertiary.g, colors.text_tertiary.b, 1.0f),
            "No series data available for preview");
        return;
    }

    // The figure's series are matched to this one by time, as in apply().
    const size_t     n      = std::min(x_data.size(), y_data.size());
    const auto       series = formula_series(figure_);
    ExpressionPoints points(engine, series->refs);
    points.set_target(x_data, x_off);

    // Show preview table
    if (ImGui::BeginTable("##preview_table", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
    {
        ImGui::TableSetupColumn("i", ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableSetupColumn("x", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("y (input)", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(apply_to_x_ ? "x (result)" : "y (result)",
                                ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        size_t preview_n = std::min(n, size_t{8});
        for (size_t i = 0; i < preview_n; ++i)
        {
            const double xv     = x_off + static_cast<double>(x_data[i]);
            const double yv     = y_off + static_cast<double>(y_data[i]);
            const double result = points.evaluate(xv, yv, i, n);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%zu", i);
            ImGui::TableNextColumn();
            ImGui::Text("%.4g", static_cast<double>(xv));
            ImGui::TableNextColumn();
            ImGui::Text("%.4g", static_cast<double>(yv));
            ImGui::TableNextColumn();

            if (std::isnan(result))
            {
                ImGui::TextColored(
                    ImVec4(colors.warning.r, colors.warning.g, colors.warning.b, 1.0f),
                    "NaN");
            }
            else if (std::isinf(result))
            {
                ImGui::TextColored(
                    ImVec4(colors.warning.r, colors.warning.g, colors.warning.b, 1.0f),
                    "%sInf",
                    result < 0 ? "-" : "+");
            }
            else
            {
                ImGui::TextColored(
                    ImVec4(colors.success.r, colors.success.g, colors.success.b, 1.0f),
                    "%.4g",
                    result);
            }
        }
        ImGui::EndTable();
    }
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
    if (!formula_valid_)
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
        apply_transform();
    }

    ImGui::PopStyleColor(3);

    if (!formula_valid_)
        ImGui::EndDisabled();
}

void CustomTransformDialog::validate_formula()
{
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

    // A name the formula cannot be given (a typo, a column name) would be NaN
    // at every point: refuse it and say which names exist.
    const auto             series = formula_series(figure_);
    const ExpressionPoints points(engine, series->refs);
    validation_error_ = points.unknown_names_error();
    formula_valid_    = validation_error_.empty();
    if (formula_valid_)
        return;
    for (const auto& name : points.unknown_names())
    {
        for (size_t k = 0; k < series_info_.size(); ++k)
        {
            if (series_info_[k].label == name)
            {
                validation_error_ += "\n'" + name + "' is series " + std::to_string(k) + ": write s"
                                     + std::to_string(k) + "_y";
                const std::string named = series_formula_name(name);
                if (!named.empty())
                    validation_error_ += " or " + named;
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

    auto axes_index = [this](const Axes* ax) -> int
    {
        const auto& axes = figure_->axes();
        for (size_t i = 0; i < axes.size(); ++i)
        {
            if (axes[i].get() == ax)
                return static_cast<int>(i);
        }
        return -1;
    };

    const auto& first = targets.targets.front();
    const int   ai    = axes_index(first.axes);
    if (ai < 0)
        return;
    target_axes_   = ai;
    target_series_ = -1;
    if (targets.from_selection && targets.targets.size() == 1)
    {
        const auto& sv = first.axes->series();
        for (size_t si = 0; si < sv.size(); ++si)
        {
            if (sv[si].get() != first.series)
                continue;
            for (size_t k = 0; k < series_info_.size(); ++k)
            {
                if (series_info_[k].axes_index == ai
                    && series_info_[k].series_index == static_cast<int>(si))
                    target_series_ = static_cast<int>(k);
            }
        }
    }
}

std::vector<SeriesTransformTarget> CustomTransformDialog::current_targets() const
{
    std::vector<SeriesTransformTarget> out;
    if (!figure_)
        return out;
    auto&     axes  = figure_->axes_mut();
    const int n_ax  = static_cast<int>(axes.size());
    auto      is_xy = [](const Series* s)
    {
        return dynamic_cast<const LineSeries*>(s) != nullptr
               || dynamic_cast<const ScatterSeries*>(s) != nullptr;
    };

    // One series picked in the selector (indices into series_info_).
    if (target_series_ >= 0 && target_series_ < static_cast<int>(series_info_.size()))
    {
        const auto& info = series_info_[target_series_];
        if (info.axes_index < n_ax && axes[info.axes_index])
        {
            auto& sv = axes[info.axes_index]->series_mut();
            if (info.series_index < static_cast<int>(sv.size()) && sv[info.series_index]
                && is_xy(sv[info.series_index].get()))
                out.push_back({axes[info.axes_index].get(), sv[info.series_index].get()});
        }
        return out;
    }

    // All visible series of the chosen axes (or of every axes).
    const int ax_start = target_axes_ >= 0 ? target_axes_ : 0;
    const int ax_end   = target_axes_ >= 0 ? std::min(target_axes_ + 1, n_ax) : n_ax;
    for (int ai = ax_start; ai < ax_end; ++ai)
    {
        if (!axes[ai])
            continue;
        for (auto& sp : axes[ai]->series_mut())
        {
            if (sp && sp->visible() && is_xy(sp.get()))
                out.push_back({axes[ai].get(), sp.get()});
        }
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
    if (!ExpressionPoints(*engine, series->refs).unknown_names().empty())
        return false;   // the series changed since validate_formula()
    const bool          to_x = apply_to_x_;
    SeriesTransformSpec spec;
    spec.fn = [engine, series, to_x](std::span<const float> x_data,
                                     std::span<const float> y_data,
                                     std::vector<float>&    result_x,
                                     std::vector<float>&    result_y)
    {
        const size_t n = std::min(x_data.size(), y_data.size());
        // A new binding per series: deriv / integ / lowpass start over.  The
        // other series are matched to this one by time.
        ExpressionPoints points(*engine, series->refs);
        points.set_target(x_data, formula_target_offset(*series, x_data));
        result_x.resize(n);
        result_y.resize(n);
        for (size_t i = 0; i < n; ++i)
        {
            const float result = static_cast<float>(points.evaluate(x_data[i], y_data[i], i, n));
            result_x[i]        = to_x ? result : x_data[i];
            result_y[i]        = to_x ? y_data[i] : result;
        }
    };

    std::string formula = formula_buf_;
    std::string suffix  = name_buf_[0] != '\0' ? std::string(name_buf_) : formula;
    if (suffix.size() > 24)
        suffix = suffix.substr(0, 23) + "\xE2\x80\xA6";   // ellipsis
    spec.suffix      = suffix;
    spec.description = "Transform: " + formula;

    const bool overwrite = get_overwrite_ ? get_overwrite_() : local_overwrite_;
    apply_gaps_.clear();
    const auto result = apply_series_transform(
        current_targets(),
        spec,
        overwrite ? SeriesTransformMode::Overwrite : SeriesTransformMode::Copy,
        undo_manager_,
        hooks_);
    SPECTRA_LOG_INFO("transform",
                     "Applied custom transform '{}' to {} series ({})",
                     formula,
                     result.applied,
                     overwrite ? "overwrite" : "copy");
    // A formula that is valid can still have no value at some samples
    // (sqrt of a negative): they are gaps, and the user is told (S5-28).
    apply_gaps_ = transform_gaps_message(result, formula);
    if (!apply_gaps_.empty() && toasts_)
        toasts_->warning(formula + ": some samples have no value", apply_gaps_);
    return result.applied > 0;
}

void CustomTransformDialog::apply_transform()
{
    if (apply())
        close();
}

}   // namespace spectra::ui

#endif
