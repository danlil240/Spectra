#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/fit_dialog.hpp"

    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>

    #include <algorithm>
    #include <chrono>
    #include <cmath>
    #include <cstddef>
    #include <format>
    #include <iterator>
    #include <utility>

    #include "core/axis_scale.hpp"
    #include "core/value_limits.hpp"
    #include "ui/imgui/dialog.hpp"
    #include "ui/imgui/popup_keys.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/preview_plot.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra
{

namespace
{

struct ModelInfo
{
    FitModel    model;
    const char* name;
    const char* form;
};
constexpr ModelInfo MODELS[] = {
    {FitModel::Line, "Line", "y = a\xC2\xB7x + b"},
    {FitModel::Polynomial, "Polynomial", ""},
    {FitModel::Exponential,
     "Exponential",
     "y = a\xC2\xB7"
     "e^(b\xC2\xB7x) + c"},
    {FitModel::Power, "Power", "y = a\xC2\xB7x^b"},
    {FitModel::Sine,
     "Sine",
     "y = a\xC2\xB7sin(2\xCF\x80\xC2\xB7"
     "f\xC2\xB7x + p) + c"},
    {FitModel::Formula, "Own formula", ""},
};

const ModelInfo& info_of(FitModel model)
{
    return *std::ranges::find(MODELS, model, &ModelInfo::model);
}

std::string name_of(const Series& s)
{
    return s.label().empty() ? "Series" : s.label();
}

void label(const char* text, float width)
{
    ImGui::AlignTextToFramePadding();
    const float left = ImGui::GetCursorPosX();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(left + width);
}

// The small picture.
float preview_height()
{
    return 130.0f * ui::overlay_scale();
}

// What a fit of a formula with three numbers takes, its form in one line: the room that is
// kept while there is none.
float formula_result_height()
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       text  = ImGui::GetTextLineHeight();
    return preview_height() + ImGui::GetFrameHeight() + 3.0f * (text + 2.0f * style.CellPadding.y)
           + text + 4.0f * style.ItemSpacing.y;
}

// Some of the samples are enough for a small picture.
constexpr std::size_t MOST_DOTS = 4000;

}   // namespace

void FitDialog::open(Series* series)
{
    open_          = true;
    focus_         = true;
    result_height_ = 0.0f;
    if (series)
        series_ = series;
}

void FitDialog::close()
{
    open_ = false;
    job_.reset();
    shown_      = {};
    has_result_ = false;
    due_        = false;
}

void FitDialog::set_settings(const FitSettings& settings)
{
    settings_ = settings;
    names_.clear();
    set_formula(settings.formula);
    for (std::size_t i = 0; i < names_.size(); ++i)
        starts_[names_[i]] = i < settings.start.size() ? settings.start[i] : 1.0;
}

void FitDialog::choose_model(FitModel model)
{
    if (model != settings_.model)
        result_height_ = 0.0f;
    settings_.model = model;
    focus_formula_  = model == FitModel::Formula;
    if (model != FitModel::Formula || std::exchange(formula_offered_, true))
        return;
    if (settings_.formula.empty() && store_ && !store_->data().fit_formulas.empty())
        set_formula(store_->data().fit_formulas.front());
}

void FitDialog::set_formula(const std::string& formula)
{
    settings_.formula              = formula;
    std::vector<std::string> names = fit_formula_parameters(formula, formula_problem_);
    // The fields do not come and go while it is half typed.
    if (formula_problem_.empty() || formula.find_first_not_of(" \t") == std::string::npos)
        names_ = std::move(names);
}

std::vector<FitDialog::Target> FitDialog::targets(Figure& figure) const
{
    std::vector<Target> out;
    figure.for_each_axes(
        [&](AxesBase* base)
        {
            if (auto* axes = dynamic_cast<Axes*>(base))
                for (const auto& series : axes->series_mut())
                    if (series && takes_limits(*series))
                        out.push_back({axes, series.get()});
        });
    return out;
}

std::optional<FitDialog::Target> FitDialog::target(const std::vector<Target>& all) const
{
    if (all.empty())
        return std::nullopt;
    const auto it = std::ranges::find(all, series_.get(), &Target::series);
    return it == all.end() ? all.front() : *it;
}

std::optional<CursorRange> FitDialog::between(const Figure& figure, const Axes& axes) const
{
    auto range = host_.cursor_range ? host_.cursor_range(figure) : std::nullopt;
    // They cross some plots of the figure only.
    if (range
        && std::ranges::none_of(range->axes,
                                [&](const Axes* a) { return a == &axes || a->twin() == &axes; }))
        range.reset();
    return range;
}

const FitResult* FitDialog::result() const
{
    return has_result_ && request_ == wanted_ ? &shown_.fit : nullptr;
}

bool FitDialog::can_add() const
{
    return result() && result()->ok() && settings_ == request_.settings;
}

void FitDialog::update(double now)
{
    due_ = false;
    if (!open_)
        return;
    if (job_ && job_->done.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        Shown done = job_->done.get();
        if (!job_->stop)
        {
            shown_      = std::move(done);
            request_    = job_->request;
            state_      = job_->state;
            has_result_ = true;
        }
        job_.reset();
    }

    Figure* const figure = host_.figure ? host_.figure() : nullptr;
    const auto    chosen = figure ? target(targets(*figure)) : std::nullopt;
    if (!chosen)
    {
        has_result_ = false;
        job_.reset();
        return;
    }
    settings_.start.clear();
    if (settings_.model == FitModel::Formula)
        for (const std::string& name : names_)
            settings_.start.push_back(starts_.try_emplace(name, 1.0).first->second);

    Request want{chosen->series->instance_id(), settings_, range_, chosen->axes->xaxis_datetime()};
    State   state;
    state.generation = chosen->series->change_generation();
    if (range_ == Range::Visible)
    {
        const AxisLimits view = chosen->axes->x_limits();
        state.from            = std::min(view.min, view.max);
        state.to              = std::max(view.min, view.max);
    }
    else if (range_ == Range::Cursors)
    {
        const auto cursors = between(*figure, *chosen->axes);
        // Without them there is nothing to fit: the draw function says so.
        state.from = cursors ? cursors->x.lo : 0.0;
        state.to   = cursors ? cursors->x.hi : -1.0;
    }
    wanted_ = want;

    if (job_)
    {
        if (job_->request != want)
            job_->stop = true;   // what it finds is not asked for any more
        return;
    }
    const bool other = !has_result_ || request_ != want;
    if (!other && state_ == state)
        return;
    // New samples and a moving view: a few times a second.
    if (!other && now - started_ < 0.25)
    {
        due_ = true;
        return;
    }
    auto source = fit_source(*chosen->series);
    if (!source)
        return;
    started_         = now;
    job_             = std::make_unique<Job>();
    job_->request    = std::move(want);
    job_->state      = state;
    job_->source     = std::move(source);
    const bool log_x = is_log_scale(chosen->axes->xscale());
    job_->done       = std::async(std::launch::async,
                            [job = job_.get(), log_x]()
                            {
                                Shown         out;
                                const FitData data =
                                    fit_data(*job->source, job->request.dates, job->state.range());
                                out.fit = fit_curve(data, job->request.settings, &job->stop);
                                const std::size_t n    = data.x.size();
                                const std::size_t step = n / MOST_DOTS + 1;
                                for (std::size_t i = 0; i < n; i += step)
                                {
                                    out.x.push_back(data.x[i]);
                                    out.y.push_back(data.y[i]);
                                }
                                out.curve_x = fit_curve_x(out.fit, log_x);
                                for (double x : out.curve_x)
                                    out.curve_y.push_back(out.fit.at(x));
                                return out;
                            });
}

bool FitDialog::apply()
{
    Figure* const    figure = host_.figure ? host_.figure() : nullptr;
    const auto       chosen = figure ? target(targets(*figure)) : std::nullopt;
    const FitResult* fit    = result();
    if (!chosen || !can_add() || chosen->series->instance_id() != request_.series)
        return false;
    // The text first: the subplot can move the axes.
    const std::string equation = fit_equation(*fit, request_.settings, 5);
    const std::string text     = fit_text(*chosen->series,
                                      *fit,
                                      request_.settings,
                                      request_.dates,
                                      chosen->axes->date_zone());
    const AddedFit    made     = add_fit(host_.undo,
                                  *figure,
                                  *chosen->axes,
                                  *chosen->series,
                                  *fit,
                                  request_.settings,
                                  state_.range(),
                                  residuals_);
    if (!made.curve)
        return false;
    if (store_ && request_.settings.model == FitModel::Formula)
    {
        ui::settings::push_fit_formula(store_->data_mut().fit_formulas, request_.settings.formula);
        store_->notify_change();
    }
    if (host_.added)
        host_.added(equation, text);
    return true;
}

void FitDialog::draw_curve_choice()
{
    const float s       = ui::overlay_scale();
    const float label_w = 72.0f * s;
    label("Curve", label_w);
    const bool  power = settings_.model == FitModel::Polynomial;
    const float wide  = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(power ? wide * 0.5f : -FLT_MIN);
    if (ImGui::BeginCombo("##curve", info_of(settings_.model).name))
    {
        for (const ModelInfo& m : MODELS)
            if (ImGui::Selectable(m.name, m.model == settings_.model))
                choose_model(m.model);
        ImGui::EndCombo();
    }
    if (power)
    {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Degree");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        int choice = std::clamp(settings_.degree, 2, 5) - 2;
        if (ImGui::Combo("##degree",
                         &choice,
                         "2\0"
                         "3\0"
                         "4\0"
                         "5\0"))
        {
            settings_.degree = choice + 2;
            result_height_   = 0.0f;
        }
    }
    if (settings_.model == FitModel::Formula)
        draw_formula();
}

void FitDialog::draw_formula()
{
    const float s       = ui::overlay_scale();
    const float label_w = 72.0f * s;
    label("y =", label_w);
    char text[512];
    settings_.formula.copy(text, sizeof(text) - 1);
    text[std::min(settings_.formula.size(), sizeof(text) - 1)] = '\0';
    const bool used = store_ && !store_->data().fit_formulas.empty();
    ImGui::SetNextItemWidth(used ? -(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x)
                                 : -FLT_MIN);
    if (std::exchange(focus_formula_, false))
        ImGui::SetKeyboardFocusHere();
    if (ImGui::InputTextWithHint("##formula", "a * exp(-x / tau) + c", text, sizeof(text)))
        set_formula(text);
    if (used)
        draw_used_formulas();
    // Three in a row.  The row is there from the start: nothing below it moves.
    label("Start at", label_w);
    if (ImGui::IsItemHovered())
        ui::widgets::tooltip("Where the search for each number starts.\n"
                             "Only needed when it does not find the curve");
    if (names_.empty())
    {
        ImGui::TextColored(ui::to_imvec4(ui::theme().text_secondary), "the numbers in the formula");
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 0.0f));
    const bool table = ImGui::BeginTable("##starts", 3, ImGuiTableFlags_SizingStretchSame);
    for (std::size_t i = 0; table && i < names_.size(); ++i)
    {
        const std::string& name = names_[i];
        ImGui::TableNextColumn();
        if (i >= 3)
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::PushID(name.c_str());
        double& start = starts_.try_emplace(name, 1.0).first->second;
        double  typed = start;
        if (ImGui::InputDouble("##start", &typed, 0.0, 0.0, "%.6g") && std::isfinite(typed))
            start = typed;
        ImGui::PopID();
    }
    if (table)
        ImGui::EndTable();
    ImGui::PopStyleVar();
}

void FitDialog::draw_used_formulas()
{
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ImGui::BeginCombo("##used",
                          nullptr,
                          ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft))
    {
        for (const std::string& formula : store_->data().fit_formulas)
            if (ImGui::Selectable(formula.c_str(), formula == settings_.formula))
                set_formula(formula);
        ImGui::EndCombo();
    }
    else if (ImGui::IsItemHovered())
        ui::widgets::tooltip("Formulas of the curves you added");
}

void FitDialog::draw_result(const Target& target)
{
    const auto&  c     = ui::theme();
    const ImVec4 muted = ui::to_imvec4(c.text_secondary);

    // The last one stays until the next is there, so that the window keeps still.
    const FitResult*  fit     = has_result_ ? &shown_.fit : nullptr;
    const bool        stale   = !result() && ImGui::GetTime() - started_ > 0.2;
    const std::string problem = settings_.model == FitModel::Formula && !formula_problem_.empty()
                                    ? formula_problem_
                                : fit ? fit->problem
                                      : "";
    const bool        good    = fit && problem.empty();

    // The samples are wider than the curve, so that they show beside it.
    const ui::PreviewCurve curves[]{
        {shown_.x, shown_.y, ui::to_imu32(c.text_secondary, 0.6f), 2.0f, true},
        {good ? std::span<const double>(shown_.curve_x) : std::span<const double>(),
         good ? std::span<const double>(shown_.curve_y) : std::span<const double>(),
         ui::to_imu32(c.accent, 1.0f),
         1.25f},
    };
    ui::draw_preview_plot(ImVec2(ImGui::GetContentRegionAvail().x, preview_height()), curves);

    ImGui::PushTextWrapPos(0.0f);
    if (!problem.empty())
    {
        // Nothing typed yet is no error.
        const bool wrong = settings_.model != FitModel::Formula || !settings_.formula.empty();
        ImGui::PushStyleColor(ImGuiCol_Text, wrong ? ui::to_imvec4(c.error) : muted);
        ImGui::TextUnformatted(problem.c_str());
        ImGui::PopStyleColor();
    }
    else if (!fit)
        ImGui::TextColored(muted, "Fitting...");
    ImGui::PopTextWrapPos();
    if (!good)
        return;
    ImGui::BeginDisabled(stale);

    const float copy_x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x
                         - ImGui::CalcTextSize("Copy").x - 2.0f * ImGui::GetStyle().FramePadding.x;
    const float form_y = ImGui::GetCursorPosY();
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(copy_x - ImGui::GetStyle().ItemSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(fit->form.c_str());
    const TimeZone* const zone = target.axes->date_zone();
    if (const std::string origin = fit_origin_text(*fit, request_.dates, zone); !origin.empty())
        ImGui::TextColored(muted, "%s", origin.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(copy_x, form_y));
    if (ImGui::Button("Copy"))
        ImGui::SetClipboardText(
            fit_text(*target.series, *fit, request_.settings, request_.dates, zone).c_str());
    if (ImGui::IsItemHovered())
        ui::widgets::tooltip("The equation and all numbers, with all digits");

    if (ImGui::BeginTable("##numbers",
                          3,
                          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
    {
        for (const FitParameter& p : fit->parameters)
        {
            ImGui::TableNextColumn();
            ImGui::TextColored(muted, "%s", p.name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(std::format("{:.7g}", p.value).c_str());
            ImGui::TableNextColumn();
            if (std::isfinite(p.error))
                ImGui::TextUnformatted(std::format("\xC2\xB1 {:.3g}", p.error).c_str());
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Standard error: how far off the number may well be when the\n"
                                     "samples scatter around the curve independently");
        }
        ImGui::EndTable();
    }
    std::string quality;
    if (stale)
        quality = "Fitting...";
    else if (std::isfinite(fit->r_squared))
        quality = std::format("R\xC2\xB2 {:.6g}    ", fit->r_squared);
    if (!stale)
        quality += std::format("RMSE {:.4g}    {} points", fit->rmse, fit->points);
    if (!stale && fit->left_out > 0)
        quality += std::format(" ({} without a value)", fit->left_out);
    ImGui::TextUnformatted(quality.c_str());
    if (ImGui::IsItemHovered())
        ui::widgets::tooltip(
            "R\xC2\xB2: the part of the variation that the curve explains, up to 1\n"
            "RMSE: how far the samples are from the curve, in the unit of y");
    ImGui::EndDisabled();
}

void FitDialog::draw()
{
    if (!open_)
        return;
    const float s = ui::overlay_scale();
    update(ImGui::GetTime());

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (std::exchange(focus_, false))
        ImGui::SetNextWindowFocus();
    // As high as what is in it.
    ImGui::SetNextWindowSize(ImVec2(470.0f * s, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(display.x, display.y * 0.96f));
    bool closed = false;
    if (ui::begin_dialog("Fit###spectra_fit",
                         closed,
                         {.flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings}))
    {
        const bool  enter   = ui::dialog_enter_pressed();
        const float label_w = 72.0f * s;

        Figure* const figure = host_.figure ? host_.figure() : nullptr;
        const auto    all    = figure ? targets(*figure) : std::vector<Target>{};
        const auto    chosen = target(all);
        ui::begin_dialog_body("##body");
        if (!chosen)
            ImGui::TextUnformatted("This figure has no line or scatter to fit a curve to.");
        else
        {
            label("Series", label_w);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##series", name_of(*chosen->series).c_str()))
            {
                for (const Target& t : all)
                {
                    ImGui::PushID(t.series);
                    if (ImGui::Selectable(name_of(*t.series).c_str(), t.series == chosen->series))
                        series_ = t.series;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            draw_curve_choice();

            // Beside radio buttons, which are not as high as a field.
            const ImVec2 row = ImGui::GetCursorPos();
            ImGui::SetCursorPosY(
                row.y + 0.5f * (ui::widgets::check_box_size() - ImGui::GetTextLineHeight()));
            ImGui::TextUnformatted("Samples");
            ImGui::SetCursorPos(ImVec2(row.x + label_w, row.y));
            const bool cursors = between(*figure, *chosen->axes).has_value();
            if (range_ == Range::Cursors && !cursors)
                range_ = Range::All;
            static constexpr const char* RANGES[] = {"All", "In view", "Between cursors"};
            for (int i = 0; i < static_cast<int>(std::size(RANGES)); ++i)
            {
                if (i > 0)
                    ImGui::SameLine(0.0f, 14.0f * s);
                const auto range = static_cast<Range>(i);
                ImGui::BeginDisabled(range == Range::Cursors && !cursors);
                if (ui::widgets::radio_field(RANGES[i], range_ == range))
                    range_ = range;
                ImGui::EndDisabled();
                if (range == Range::Cursors && !cursors
                    && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ui::widgets::tooltip("Place both cursors first, with the Cursors tool");
            }
            ImGui::Spacing();
            const float top = ImGui::GetCursorPosY();
            draw_result(*chosen);
            const float height = (ImGui::GetCursorPosY() - top) / s;
            if (result())
                result_height_ = std::max(result_height_, height);
            if (settings_.model == FitModel::Formula)
                result_height_ = std::max(result_height_, formula_result_height() / s);
            if (height < result_height_)
                ImGui::SetCursorPosY(top + result_height_ * s);
            ImGui::Spacing();
            ui::widgets::checkbox_field("Residuals in a new subplot", residuals_);
            if (ImGui::IsItemHovered())
                ui::widgets::tooltip("Each sample minus the curve");
        }
        ui::end_dialog_body();
        ImGui::Separator();
        const auto hit = ui::widgets::dialog_buttons("Add Curve", can_add());
        if ((hit == ui::widgets::DialogButton::Main || enter) && apply())
            closed = true;
        if (hit == ui::widgets::DialogButton::Cancel)
            closed = true;
        ui::end_dialog();
    }
    if (closed)
        close();
}

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
