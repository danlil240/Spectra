#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/time_shift_panel.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <cstdio>
    #include <cstdlib>
    #include <format>
    #include <imgui.h>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <utility>

    #include "core/bidi.hpp"
    #include "core/x_unit.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/shell/floating_panel.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

namespace
{

// A field for a number: @p text shows @p value unless it is being typed in.  The number,
// once it was typed.
std::optional<double> number_field(const char* id, std::array<char, 40>& text, double value)
{
    ImGui::SetNextItemWidth(130.0f * overlay_scale());
    ImGui::InputText(id, text.data(), text.size(), ImGuiInputTextFlags_CharsScientific);
    std::optional<double> typed;
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        char*        end    = nullptr;
        const double number = std::strtod(text.data(), &end);
        if (end != text.data() && std::isfinite(number))
            typed = number;
    }
    if (!ImGui::IsItemActive())
        std::snprintf(text.data(),
                      text.size(),
                      "%s",
                      std::format("{:.12g}", typed.value_or(value)).c_str());
    return typed;
}

void row(const char* label)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

// "6 curves of run2.csv move, in 2 figures."
std::string what_moves(const ShiftGroup& group)
{
    if (!group.is_file)
        return "Only this curve moves: it is from no file.";
    std::string text = group.curves.size() == 1
                           ? "1 curve of " + group.name + " moves"
                           : std::format("{} curves of {} move", group.curves.size(), group.name);
    if (group.figures > 1)
        text += std::format(", in {} figures", group.figures);
    return text + ".";
}

std::uint64_t id_of(const Series* series)
{
    return series ? series->instance_id() : 0;
}

}   // namespace

TimeShiftPanel::~TimeShiftPanel()
{
    stop_job();
}

void TimeShiftPanel::stop_job()
{
    if (job_)
        job_->cancel = true;   // the future waits for the end of it
    job_.reset();
}

ImVec2 TimeShiftPanel::first_size()
{
    // It is as high as what it says needs: about this.
    return {440.0f * overlay_scale(), 400.0f * overlay_scale()};
}

void TimeShiftPanel::open(Series* series)
{
    open_        = true;
    figure_only_ = !series;
    if (!series || moving_.is(series))
        return;
    moving_ = series;
    fixed_.reset();
    level_.reset();
}

void TimeShiftPanel::draw_amount(const ShiftGroup&  group,
                                 const std::string& unit,
                                 UndoManager*       undo)
{
    row("Shift");
    if (const auto typed = number_field("##shift", amount_text_, group.shift()))
        set_time_shift(undo, group, *typed);
    if (!unit.empty())
    {
        ImGui::SameLine();
        ImGui::TextUnformatted(visual_order(unit).c_str());
    }
    ImGui::SameLine(0.0f, 14.0f * overlay_scale());
    ImGui::BeginDisabled(group.shift() == 0.0);
    if (ImGui::Button("Reset"))
        set_time_shift(undo, group, 0.0);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Back to the times of the file");
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().text_secondary));
    ImGui::TextWrapped("%s", visual_order(what_moves(group) + " Above 0 is to the right.").c_str());
    ImGui::PopStyleColor();
}

void TimeShiftPanel::find(const Context& context, const Key& key, const ShiftGroup& group)
{
    const Series& moving = *group.curves.front().series;
    const Series* fixed  = fixed_.get();
    stop_job();
    key_             = key;
    data_            = {moving.data_revision(), fixed ? fixed->data_revision() : 0};
    found_           = {};
    const auto start = Clock::now();
    if (by_ == align::By::BestMatch)
    {
        if (!align::is_curve(moving))
            found_.text = align::NO_VALUES;
        else if (fixed)
        {
            auto job    = std::make_unique<Job>();
            job->shift  = moving.time_shift();
            job->result = std::async(std::launch::async,
                                     [curves = align::read_curves(moving, *fixed), &job = *job]
                                     { return align::best_match(curves, &job.cancel); });
            job_        = std::move(job);
        }
        else
            found_.text = "There is no other curve over the same x.";
    }
    else
    {
        const auto answer = align::find_shift({.by      = by_,
                                               .moving  = &moving,
                                               .fixed   = fixed,
                                               .to_zero = key.to_zero,
                                               .level   = key.level,
                                               .group   = &group,
                                               .cursors = context.cursors,
                                               .tips    = context.tips});
        if (answer.add)
            found_.total = moving.time_shift() + *answer.add;
        found_.text = answer.why_not;
        if (answer.add && by_ == align::By::Cursors && !key.to_zero)
            found_.text =
                answer.b_to_a ? "Cursor B goes to cursor A." : "Cursor A goes to cursor B.";
    }
    found_at_ = Clock::now();
    took_     = found_at_ - start;
}

void TimeShiftPanel::poll(const std::string& unit)
{
    if (!job_ || job_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    const auto match = job_->result.get();
    if (match)
    {
        found_.total   = job_->shift + match->shift;
        found_.quality = match->quality;
        found_.text    = align::match_warning(*match, *found_.total, unit);
        found_.warning = !found_.text.empty();
    }
    else
        found_.text = "Nothing found: a curve is flat, or has too few values.";
    job_.reset();
    found_at_ = Clock::now();
}

void TimeShiftPanel::draw_finder(const Context&     context,
                                 const ShiftGroup&  group,
                                 const std::string& unit)
{
    using align::By;
    const Series& moving = *group.curves.front().series;
    const bool    dates  = [&]
    {
        const Axes& axes = *group.curves.front().axes;
        return (axes.is_twin() ? *axes.twin_host() : axes).xaxis_datetime();
    }();
    const auto others = align::partners(align::curves_of(context.figures), group, context.links);

    row("Line up by");
    if (ImGui::BeginCombo("##by", align::by_name(by_)))
    {
        for (const By by : align::ALL_WAYS)
            if (ImGui::Selectable(align::by_name(by), by == by_))
                by_ = by;
        ImGui::EndCombo();
    }

    // ── The curve that stays, or x = 0 ──────────────────────────────────
    const bool curves   = by_ != By::Cursors && by_ != By::DataTips;
    const bool can_zero = !dates && by_ != By::BestMatch;   // 1970 is no place to go to
    auto       chosen   = std::ranges::find(others, fixed_.get(), &align::Choice::series);
    if (chosen == others.end())
        chosen = others.begin();
    fixed_                    = chosen == others.end() ? nullptr : chosen->series;
    const bool        to_zero = can_zero && (to_zero_ || (curves && others.empty()));
    const char* const the_other =
        by_ == By::Cursors ? "The other cursor" : "A tip on another curve";
    const std::string zero = unit.empty() ? "x = 0" : widgets::name_label("0 " + unit);
    row(curves ? "With" : "To");
    if (ImGui::BeginCombo("##with",
                          to_zero                  ? zero.c_str()
                          : !curves                ? the_other
                          : chosen == others.end() ? "No other curve"
                                                   : widgets::name_label(chosen->name).c_str()))
    {
        if (curves)
            for (const align::Choice& other : others)
            {
                ImGui::PushID(other.series);
                if (ImGui::Selectable(widgets::name_label(other.name).c_str(),
                                      !to_zero && other.series == fixed_.get()))
                {
                    fixed_   = other.series;
                    to_zero_ = false;
                }
                ImGui::PopID();
            }
        else if (ImGui::Selectable(the_other, !to_zero))
            to_zero_ = false;
        if (can_zero && ImGui::Selectable(zero.c_str(), to_zero))
            to_zero_ = true;
        ImGui::EndCombo();
    }

    const Series* fixed = curves && !to_zero ? fixed_.get() : nullptr;
    const bool    level = (by_ == By::Rise || by_ == By::Fall) && align::is_curve(moving);
    if (level)
    {
        if (const std::array of{id_of(&moving), id_of(fixed)}; of != level_of_)
        {
            level_of_  = of;
            suggested_ = align::shared_level(moving, fixed).value_or(0.0);
        }
        row("Value");
        if (const auto typed = number_field("##level", level_text_, level_.value_or(suggested_)))
            level_ = typed;
    }

    // ── What was found ──────────────────────────────────────────────────
    Key key{.by           = by_,
            .to_zero      = to_zero,
            .moving       = id_of(&moving),
            .fixed        = id_of(fixed),
            .fixed_offset = fixed ? fixed->x_offset() : 0.0,
            .level        = level ? level_.value_or(suggested_) : 0.0,
            .cursors      = {}};
    if (by_ == By::Cursors && context.cursors)
        key.cursors = {context.cursors->a ? context.cursors->a->x : 0.0,
                       context.cursors->b ? context.cursors->b->x : 0.0};
    const std::array data{moving.data_revision(), fixed ? fixed->data_revision() : 0};
    // Live data: again from time to time, so that long curves do not take up every frame.
    // Not with cursors: they stay where they are when the curve moves away from them.
    const bool newer = curves && data != data_ && !job_
                       && Clock::now() - found_at_
                              > std::max<Clock::duration>(std::chrono::seconds(1), 20 * took_);
    if (key_ != key || newer || by_ == By::DataTips)
        find(context, key, group);
    poll(unit);

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TableNextColumn();
    ImGui::PushTextWrapPos(0.0f);
    if (job_)
        ImGui::TextUnformatted("Searching...");
    if (found_.total)
    {
        std::string text = "Shift found: " + time_shift_text(*found_.total, unit);
        if (found_.quality)
            text += std::format(", match {:.0f} %", 100.0 * std::max(0.0, *found_.quality));
        ImGui::TextUnformatted(visual_order(text).c_str());
    }
    if (!found_.text.empty())
        ImGui::TextColored(to_imvec4(found_.warning ? theme().warning : theme().text_secondary),
                           "%s",
                           visual_order(found_.text).c_str());
    ImGui::PopTextWrapPos();
    // Less than the times are exact to is no shift.
    const double now  = group.shift();
    const bool   done = found_.total
                      && std::abs(*found_.total - now)
                             <= 1e-9 * std::max({1e-3, std::abs(now), std::abs(*found_.total)});
    ImGui::BeginDisabled(!found_.total || done);
    if (ImGui::Button(done ? "Applied" : "Apply"))
        set_time_shift(context.undo, group, *found_.total);
    ImGui::EndDisabled();
}

void TimeShiftPanel::draw(const Context& context)
{
    if (!open_ || !context.figure)
    {
        stop_job();
        key_.reset();
        return;
    }
    // As high as what it says needs, on the screen.
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    const float  width  = std::min(first_size().x, screen.x);
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, screen.y));
    if (!ImGui::Begin(TITLE,
                      &open_,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const ImVec2 at  = ImGui::GetWindowPos();
        const ImVec2 fit = shell::keep_on_screen(at, ImGui::GetWindowSize(), screen);
        if (fit.x != at.x || fit.y != at.y)
            ImGui::SetWindowPos(fit);
    }

    // The curves of the figure shown, and the chosen one wherever it is.
    Figure*    shown[] = {context.figure};
    const auto all     = align::curves_of(shown);
    Series*    moving  = moving_.get();
    ShiftGroup group   = moving ? shift_group(context.figures, *moving) : ShiftGroup{};
    if (std::exchange(figure_only_, false) && group
        && group.curves.front().figure != context.figure)
    {
        group = {};
        moving_.reset();
        fixed_.reset();
        level_.reset();
    }
    if (!group)
    {
        moving = align::curve_to_move(all, context.figures);
        group  = moving ? shift_group(context.figures, *moving) : ShiftGroup{};
    }
    // Of a file the curves have values to line up by, its states have not.
    if (group && !align::is_curve(*moving))
        if (const auto curve = std::ranges::find_if(group.curves,
                                                    [](const ShiftGroup::Curve& c)
                                                    { return align::is_curve(*c.series); });
            curve != group.curves.end())
        {
            moving = curve->series;
            group  = shift_group(context.figures, *moving);
        }
    if (!group)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().text_secondary));
        ImGui::TextWrapped("Plot a line or a scatter to move it.");
        ImGui::PopStyleColor();
        ImGui::End();
        return;
    }
    moving_                = moving;
    const std::string unit = shift_unit(*group.curves.front().axes);
    if (ImGui::BeginTable("##shift_table", 2))
    {
        ImGui::TableSetupColumn("##label", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
        row("Curve");
        const auto        entry = std::ranges::find(all, moving, &align::Choice::series);
        const std::string name  = entry != all.end()        ? entry->name
                                  : moving->label().empty() ? "Unnamed curve"
                                                            : moving->label();
        if (ImGui::BeginCombo("##curve", widgets::name_label(name).c_str()))
        {
            for (const align::Choice& c : all)
            {
                ImGui::PushID(c.series);
                if (ImGui::Selectable(widgets::name_label(c.name).c_str(), c.series == moving))
                    open(c.series);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        draw_amount(group, unit, context.undo);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::Separator();
        draw_finder(context, group, unit);
        ImGui::EndTable();
    }
    ImGui::End();
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
