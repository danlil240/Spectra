#ifdef SPECTRA_USE_IMGUI

    #include "plot_overlay_dialog.hpp"

    #include <algorithm>
    #include <cmath>
    #include <cstring>
    #include <imgui.h>
    #include <spectra/axes.hpp>

    #include "math/expression_engine.hpp"
    #include "math/expression_points.hpp"
    #include "ui/commands/series_clipboard.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/plot/plot_annotations.hpp"
    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

void PlotOverlayDialog::open(Axes* axes, Mode mode, UndoManager* undo)
{
    axes_     = axes;
    mode_     = mode;
    undo_mgr_ = undo;
    open_     = true;
    value_    = 0.0;

    if (axes_)
    {
        const auto xl = axes_->x_limits();
        const auto yl = axes_->y_limits();
        xmin_         = xl.min;
        xmax_         = xl.max;
        if (mode_ == Mode::HorizontalLine)
        {
            const bool y_log =
                (axes_->yscale() == ScaleType::Log10 || axes_->yscale() == ScaleType::Log2);
            if (y_log && yl.min > 0.0 && yl.max > 0.0)
                value_ = std::sqrt(yl.min * yl.max);
            else
                value_ = 0.5 * (yl.min + yl.max);
        }
        else if (mode_ == Mode::VerticalLine)
        {
            const bool x_log =
                (axes_->xscale() == ScaleType::Log10 || axes_->xscale() == ScaleType::Log2);
            if (x_log && xl.min > 0.0 && xl.max > 0.0)
                value_ = std::sqrt(xl.min * xl.max);
            else
                value_ = 0.5 * (xl.min + xl.max);
        }
        else if (data_x_range(*axes_, xmin_, xmax_))
        {
            // Function: over the plotted data, not the padded view (S2-41).
        }
        else if (xmin_ == xmax_)
        {
            xmin_ = -1.0;
            xmax_ = 1.0;
        }
    }

    if (mode_ == Mode::Function)
    {
        std::strncpy(formula_, "x^2", sizeof(formula_) - 1);
        formula_[sizeof(formula_) - 1] = '\0';
        validate_function();
    }
}

void PlotOverlayDialog::close()
{
    open_     = false;
    axes_     = nullptr;
    undo_mgr_ = nullptr;
}

void PlotOverlayDialog::set_fonts(ImFont* body, ImFont* heading)
{
    font_body_    = body;
    font_heading_ = heading;
}

void PlotOverlayDialog::validate_function()
{
    validation_error_.clear();
    formula_valid_ = false;
    ExpressionEngine engine;
    CompileOptions   options;
    options.plain_names        = true;
    const CompileResult result = engine.compile(formula_, options);
    if (!result.ok)
    {
        validation_error_ = result.error.empty() ? "Invalid expression" : result.error;
        return;
    }
    // A misspelt name would plot NaN everywhere.
    validation_error_ = ExpressionPoints(engine).unknown_names_error();
    formula_valid_    = validation_error_.empty();
}

void PlotOverlayDialog::apply()
{
    if (!axes_)
        return;

    Axes*        ax      = axes_;
    UndoManager* undo    = undo_mgr_;
    Series*      created = nullptr;
    std::string  action_desc;

    switch (mode_)
    {
        case Mode::HorizontalLine:
            created     = &add_horizontal_reference_line(*ax, value_);
            action_desc = "Add horizontal reference line";
            break;
        case Mode::VerticalLine:
            created     = &add_vertical_reference_line(*ax, value_);
            action_desc = "Add vertical reference line";
            break;
        case Mode::Function:
        {
            ExpressionEngine engine;
            CompileOptions   options;
            options.plain_names = true;
            if (!engine.compile(formula_, options).ok)
                return;
            samples_    = std::clamp(samples_, 2, 100000);
            created     = &add_function_plot(*ax, engine, xmin_, xmax_, samples_, formula_);
            action_desc = std::string("Plot function: ") + formula_;
            break;
        }
    }

    if (created && undo)
    {
        auto         snap       = SeriesClipboard::snapshot(*created);
        const bool   is_ref     = created->is_reference_line();
        const bool   excl_auto  = created->excluded_from_autoscale();
        const bool   show_leg   = created->show_in_legend();
        const double x_off      = created->x_offset();
        const double y_off      = created->y_offset();
        auto         cur_series = std::make_shared<Series*>(created);

        undo->push(UndoAction{action_desc,
                              [ax, cur_series]()
                              {
                                  if (!*cur_series)
                                      return;
                                  const auto& sv = ax->series();
                                  for (size_t i = 0; i < sv.size(); ++i)
                                  {
                                      if (sv[i].get() == *cur_series)
                                      {
                                          ax->remove_series(i);
                                          *cur_series = nullptr;
                                          break;
                                      }
                                  }
                              },
                              [ax, cur_series, snap, is_ref, excl_auto, show_leg, x_off, y_off]()
                              {
                                  Series* s = SeriesClipboard::paste_to(*ax, snap);
                                  if (s)
                                  {
                                      s->x_offset(x_off);
                                      s->y_offset(y_off);
                                      s->set_reference_line(is_ref);
                                      s->set_excluded_from_autoscale(excl_auto);
                                      s->set_show_in_legend(show_leg);
                                  }
                                  *cur_series = s;
                              }});
    }

    close();
}

void PlotOverlayDialog::draw()
{
    if (!open_ || !axes_)
        return;

    const char* title = "Plot Overlay";
    switch (mode_)
    {
        case Mode::HorizontalLine:
            title = "Add Horizontal Line";
            break;
        case Mode::VerticalLine:
            title = "Add Vertical Line";
            break;
        case Mode::Function:
            title = "Plot Function";
            break;
    }

    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f),
                            ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(420.0f, 0.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(title,
                      &open_,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
        && ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        ImGui::End();
        close();
        return;
    }

    bool submit = false;
    if (font_heading_)
        ImGui::PushFont(font_heading_);

    switch (mode_)
    {
        case Mode::HorizontalLine:
            ImGui::TextUnformatted("Draw a reference line at constant y.");
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere();
            if (ImGui::InputDouble("Y value",
                                   &value_,
                                   0.0,
                                   0.0,
                                   "%.8g",
                                   ImGuiInputTextFlags_EnterReturnsTrue))
                submit = true;
            break;
        case Mode::VerticalLine:
            ImGui::TextUnformatted("Draw a reference line at constant x.");
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere();
            if (ImGui::InputDouble("X value",
                                   &value_,
                                   0.0,
                                   0.0,
                                   "%.8g",
                                   ImGuiInputTextFlags_EnterReturnsTrue))
                submit = true;
            break;
        case Mode::Function:
            ImGui::TextUnformatted("Plot y = f(x) on the active axes.");
            if (ImGui::IsWindowAppearing())
                ImGui::SetKeyboardFocusHere();
            if (ImGui::InputText("f(x)",
                                 formula_,
                                 sizeof(formula_),
                                 ImGuiInputTextFlags_EnterReturnsTrue))
            {
                validate_function();
                submit = true;
            }
            else if (ImGui::IsItemEdited())
            {
                validate_function();
            }
            ImGui::InputDouble("X min", &xmin_, 0.0, 0.0, "%.8g");
            ImGui::InputDouble("X max", &xmax_, 0.0, 0.0, "%.8g");
            ImGui::InputInt("Samples", &samples_);
            samples_ = std::clamp(samples_, 2, 100000);
            if (!formula_valid_ && !validation_error_.empty())
                ImGui::TextColored(to_imvec4(theme().error), "%s", validation_error_.c_str());
            ImGui::TextDisabled("Use variable x; e.g. x^2, sin(x), 2*x+1");
            break;
    }

    if (font_heading_)
        ImGui::PopFont();

    ImGui::Separator();
    const bool can_apply = mode_ != Mode::Function || formula_valid_;
    if (submit && can_apply)
    {
        ImGui::End();
        apply();
        return;
    }

    const auto& colors = theme();
    if (!can_apply)
        ImGui::BeginDisabled();
    ImGui::PushStyleColor(ImGuiCol_Button, to_imvec4(colors.accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, to_imvec4(colors.accent_hover));
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(colors.text_inverse));
    const bool clicked_add = ImGui::Button("Add", ImVec2(100, 0));
    ImGui::PopStyleColor(3);
    if (clicked_add)
        apply();
    if (!can_apply)
        ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(100, 0)))
        close();

    ImGui::End();

    if (!open_)
        close();
}

}   // namespace spectra::ui

#endif
