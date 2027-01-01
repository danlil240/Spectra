#ifdef SPECTRA_USE_IMGUI

    #include "ui/overlay/events_panel.hpp"

    #include <algorithm>
    #include <cfloat>
    #include <cmath>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <format>
    #include <imgui.h>
    #include <iterator>
    #include <spectra/axes.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <spectra/series_states.hpp>

    #include "core/bidi.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data/series_statistics.hpp"
    #include "ui/imgui/dialog.hpp"
    #include "ui/imgui/widgets.hpp"
    #include "ui/overlay/axis_mapping.hpp"
    #include "ui/overlay/custom_transform_dialog.hpp"
    #include "ui/overlay/formula_series.hpp"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/overlay/overlay_text_fit.hpp"
    #include "ui/overlay/time_cursors.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"

namespace spectra::ui
{

using events::Event;
using events::Kind;
using events::Query;

namespace
{

struct KindInfo
{
    Kind        kind;
    const char* label;
    const char* tooltip;
};
constexpr KindInfo KINDS[] = {
    {Kind::Condition, "Condition", "Where a condition over the curves is true"},
    {Kind::Rises, "Rises through", "From where a curve goes up through a value until it is below"},
    {Kind::Falls, "Falls through", "From where a curve goes below a value until it is above"},
    {Kind::Peaks, "Peaks above", "The tops of a curve that are higher than a value"},
    {Kind::Gaps, "Gaps longer than", "Where a curve has no samples for longer than a time"}};

const KindInfo& info_of(Kind kind)
{
    return *std::ranges::find(KINDS, kind, &KindInfo::kind);
}

ImU32 to_u32(const spectra::Color& c, float alpha)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, alpha));
}

ImU32 to_u32(const ui::Color& c, float alpha)
{
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, alpha));
}

template <std::size_t N>
void set_text(std::array<char, N>& into, const std::string& text)
{
    std::snprintf(into.data(), into.size(), "%s", text.c_str());
}

// What @p field has now.  A text longer than the field stays whole unless it was edited.
template <std::size_t N>
void take_text(std::string& text, const std::array<char, N>& field)
{
    std::array<char, N> shown{};
    set_text(shown, text);
    if (std::strcmp(shown.data(), field.data()) != 0)
        text = field.data();
}

// A number typed into a field; nothing while it is blank or no number.
std::optional<double> number(const char* text)
{
    char*        end   = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || std::strspn(end, " ") != std::strlen(end) || !std::isfinite(value))
        return std::nullopt;
    return value;
}

bool blank(const char* text)
{
    return std::strspn(text, " ") == std::strlen(text);
}

// A field for a number, @p width wide, in the colour of a problem when it is none.
template <std::size_t N>
void number_field(const char* id, const char* hint, std::array<char, N>& text, float width)
{
    const bool wrong = !blank(text.data()) && !number(text.data());
    if (wrong)
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec4(theme().error));
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint(id,
                             hint,
                             text.data(),
                             text.size(),
                             ImGuiInputTextFlags_CharsScientific);
    if (wrong)
        ImGui::PopStyleColor();
}

std::string with_unit(std::string text, const std::string& unit)
{
    return unit.empty() ? text : text + " " + unit;
}

std::string place_text(const Axes& axes, double x)
{
    return with_unit(
        statistics_text(&axes, 'x', x, XRange{axes.x_limits().min, axes.x_limits().max}),
        cursors::x_unit(axes));
}

std::string length_text(const Axes& axes, double length)
{
    return with_unit(statistics_text(&axes, 0, length, {}), cursors::length_unit(axes));
}

Axes* axes_of(Figure& figure, std::uint64_t id)
{
    Axes* found = nullptr;
    figure.for_each_axes(
        [&](AxesBase* base)
        {
            if (base && base->instance_id() == id)
                found = dynamic_cast<Axes*>(base);
        });
    return found;
}

// A field of a CSV or TSV line.
std::string field(const std::string& text, char sep)
{
    if (sep == '\t')
    {
        std::string flat = text;
        std::ranges::replace_if(
            flat,
            [](char c) { return c == '\t' || c == '\n' || c == '\r'; },
            ' ');
        return flat;
    }
    if (text.find_first_of(",\"\n\r") == std::string::npos)
        return text;
    std::string quoted = "\"";
    for (const char c : text)
        quoted += c == '"' ? "\"\"" : std::string(1, c);
    return quoted + '"';
}

std::string counted(std::size_t n, const char* one)
{
    return std::format("{} {}{}", n, one, n == 1 ? "" : "s");
}

bool enter_pressed()
{
    return ImGui::IsKeyPressed(ImGuiKey_Enter, false)
           || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
}

// A row of a list; the one gone to last stands out.
bool list_row(const char* text, bool current, ImGuiSelectableFlags flags = 0)
{
    ImVec4 color = to_imvec4(theme().accent);
    color.w      = 0.3f;
    ImGui::PushStyleColor(ImGuiCol_Header, color);
    const bool clicked =
        ImGui::Selectable(text, current, ImGuiSelectableFlags_SpanAllColumns | flags);
    ImGui::PopStyleColor();
    return clicked;
}

// Dates need wider columns than numbers: another table.
const char* table_id(const Axes& axes)
{
    return axes.xaxis_datetime() ? "##dates" : "##numbers";
}

constexpr ImGuiTableFlags LIST_FLAGS = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg
                                       | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable
                                       | ImGuiTableFlags_SizingStretchProp;

}   // namespace

ImVec2 EventsPanel::first_size()
{
    const ImVec2 room = ImGui::GetMainViewport()->WorkSize;
    return {std::min(520.0f * overlay_scale(), room.x * 0.7f),
            std::min(420.0f * overlay_scale(), room.y * 0.75f)};
}

void EventsPanel::open(Tab tab)
{
    open_       = true;
    tab_        = tab;
    select_tab_ = true;
    to_front_   = true;
    to_field_   = tab == Tab::Find;
}

void EventsPanel::step(int by)
{
    open_ = true;
    step_ += by;
}

bool EventsPanel::can_step(Figure* figure) const
{
    if (!figure)
        return false;
    if (tab_ == Tab::Marked)
        return std::ranges::any_of(figure->axes(),
                                   [](const auto& ax)
                                   { return ax && !ax->marked_ranges().empty(); });
    return query_.kind == Kind::Condition ? !blank(condition_.data())
                                          : query_.value || query_.kind == Kind::Gaps;
}

bool EventsPanel::wants_frame() const
{
    return open_ && (finder_.wants_frame() || step_ != 0 || select_tab_ || tab_settles_);
}

void EventsPanel::ask_to_keep(const Axes& axes, double start, double end)
{
    asked_       = {};
    asked_.open  = true;
    asked_.axes  = axes.is_twin() ? axes.twin_host()->instance_id() : axes.instance_id();
    asked_.start = std::min(start, end);
    asked_.end   = std::max(start, end);
}

void EventsPanel::ask_to_edit(const Event& event)
{
    const MarkedRange& r = event.range();
    asked_               = {};
    asked_.open          = true;
    asked_.event         = event.key;
    asked_.color         = r.color;
    set_text(asked_.name, r.name);
    set_text(asked_.note, r.note);
}

std::optional<EventsPanel::Action> EventsPanel::take_step(
    std::size_t                            count,
    const std::function<Row(std::size_t)>& row,
    double                                 view_start)
{
    const int by = std::exchange(step_, 0);
    if (by == 0 || count == 0)
        return std::nullopt;
    // From the row gone to last, else from what is in view.
    const double at   = current_ ? current_->first : view_start;
    std::size_t  next = count;
    bool         on   = false;
    for (std::size_t i = 0; i < count && next == count; ++i)
        if (const Row r = row(i); r.start >= at)
        {
            next = i;
            on   = current_ && is_current(r.start, r.end);
        }
    // Before the one found; on it, one further.  Round at the ends.
    const auto n    = static_cast<std::ptrdiff_t>(count);
    auto       goal = static_cast<std::ptrdiff_t>(next) + (by > 0 && !on ? by - 1 : by);
    goal            = ((goal % n) + n) % n;
    const Row to    = row(static_cast<std::size_t>(goal));
    current_        = {to.start, to.end};
    scroll_         = true;
    return Action{.kind = Action::Kind::Show, .axes = to.axes, .start = to.start, .end = to.end};
}

const std::vector<std::string>& EventsPanel::names_of(const std::vector<FormulaCurve>& curves)
{
    std::vector<std::pair<std::uint64_t, std::string>> of;
    of.reserve(curves.size());
    for (const FormulaCurve& c : curves)
        of.emplace_back(c.series->instance_id(), c.series->label());
    if (of != named_ || names_.size() != curves.size())
    {
        named_ = std::move(of);
        names_.clear();
        std::vector<ExpressionSeriesData> data;
        data.reserve(curves.size());
        for (const FormulaCurve& c : curves)
            data.push_back(formula_data(*c.series));
        for (std::size_t k = 0; k < curves.size(); ++k)
            names_.push_back(formula_name(data, k));
    }
    return names_;
}

void EventsPanel::draw_query(Figure& figure)
{
    const float scale   = overlay_scale();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;

    // ── What to look for ────────────────────────────────────────────────
    float kinds_w = 0.0f;
    for (const KindInfo& k : KINDS)
        kinds_w = std::max(kinds_w, ImGui::CalcTextSize(k.label).x);
    ImGui::SetNextItemWidth(kinds_w + ImGui::GetFrameHeight()
                            + 2.0f * ImGui::GetStyle().FramePadding.x);
    if (ImGui::BeginCombo("##kind", info_of(query_.kind).label))
    {
        for (const KindInfo& k : KINDS)
        {
            if (ImGui::Selectable(k.label, k.kind == query_.kind))
            {
                query_.kind = k.kind;
                to_field_   = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("%s", k.tooltip);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();

    const std::vector<FormulaCurve> curves   = formula_curves(figure);
    const std::vector<std::string>& names    = names_of(curves);
    const auto                      label_of = [&](std::size_t k)
    {
        const std::string& label = curves[k].series->label();
        return label.empty() ? names[k] : widgets::name_label(label);
    };
    // The names of the states of a strip; nullptr for a curve with values.
    const auto states_of = [&](std::size_t k) -> const std::vector<std::string>*
    {
        const auto* strip = dynamic_cast<const StateSeries*>(curves[k].series);
        return strip && !strip->state_names().empty() ? &strip->state_names() : nullptr;
    };
    const auto compared = [&](std::size_t k)
    { return states_of(k) ? names[k] + " == \"" + states_of(k)->front() + '"' : names[k]; };

    if (query_.kind == Kind::Condition)
    {
        ImGui::SetNextItemWidth(ImGui::CalcTextSize("Insert curve").x + ImGui::GetFrameHeight()
                                + 2.0f * ImGui::GetStyle().FramePadding.x);
        if (ImGui::BeginCombo("##insert", "Insert curve"))
        {
            for (std::size_t k = 0; k < curves.size(); ++k)
            {
                const std::string& name = names[k];
                ImGui::PushID(static_cast<int>(k));
                if (ImGui::Selectable(label_of(k) == name ? name.c_str()
                                                          : (name + "   " + label_of(k)).c_str()))
                {
                    std::string text = condition_.data();
                    caret_begin_     = std::min(caret_begin_, text.size());
                    caret_end_       = std::min(caret_end_, text.size());
                    const auto caret =
                        insert_into_formula(text, caret_begin_, caret_end_, compared(k));
                    if (text.size() < condition_.size())
                    {
                        set_text(condition_, text);
                        caret_begin_ = caret_end_ = caret;
                        caret_set_                = true;
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        const auto track = [](ImGuiInputTextCallbackData* text) -> int
        {
            auto* self = static_cast<EventsPanel*>(text->UserData);
            if (std::exchange(self->caret_set_, false))
            {
                text->CursorPos = std::min(static_cast<int>(self->caret_end_), text->BufTextLen);
                text->SelectionStart = text->SelectionEnd = text->CursorPos;
            }
            if (std::exchange(self->select_all_, false))
                text->SelectAll();
            const int a        = text->HasSelection() ? text->SelectionStart : text->CursorPos;
            const int b        = text->HasSelection() ? text->SelectionEnd : text->CursorPos;
            self->caret_begin_ = static_cast<std::size_t>(std::min(a, b));
            self->caret_end_   = static_cast<std::size_t>(std::max(a, b));
            return 0;
        };
        const std::string hint = names.empty()  ? std::string("speed > 8")
                                 : states_of(0) ? compared(0)
                                                : names.front() + " > 8";
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (to_field_ || caret_set_)
            ImGui::SetKeyboardFocusHere();
        if (std::exchange(to_field_, false))
            select_all_ = true;   // also when the field has the keyboard already
        const bool entered = ImGui::InputTextWithHint("##condition",
                                                      hint.c_str(),
                                                      condition_.data(),
                                                      condition_.size(),
                                                      ImGuiInputTextFlags_CallbackAlways
                                                          | ImGuiInputTextFlags_EnterReturnsTrue
                                                          | ImGuiInputTextFlags_AutoSelectAll,
                                                      track,
                                                      this);
        // The field leaves Shift+Enter alone.
        if (entered || (ImGui::IsItemActive() && ImGui::GetIO().KeyShift && enter_pressed()))
        {
            step(ImGui::GetIO().KeyShift ? -1 : 1);
            caret_set_ = true;   // typing goes on where it was
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s\n%s\n%s",
                              "Compare with < > <= >= == !=, combine with && and ||.",
                              "Functions as in Custom Formula: abs(speed) > 3",
                              "States by their name: state == \"FAULT\"");
        query_.condition = condition_.data();
        return;
    }

    // ── A curve and a value ─────────────────────────────────────────────
    std::size_t chosen = curves.size();
    for (std::size_t k = 0; k < curves.size() && chosen == curves.size(); ++k)
        if (names[k] == query_.curve)
            chosen = k;
    for (std::size_t k = 0; k < curves.size() && chosen == curves.size(); ++k)
        if (!states_of(k))   // the first one with values
        {
            chosen       = k;
            query_.curve = names[k];
        }
    const float value_w = 90.0f * scale;
    ImGui::SetNextItemWidth(
        std::max(80.0f * scale, ImGui::GetContentRegionAvail().x - value_w - spacing));
    if (ImGui::BeginCombo("##curve", chosen < curves.size() ? label_of(chosen).c_str() : ""))
    {
        for (std::size_t k = 0; k < curves.size(); ++k)
        {
            if (states_of(k))
                continue;
            ImGui::PushID(static_cast<int>(k));
            if (ImGui::Selectable(label_of(k).c_str(), k == chosen))
                query_.curve = names[k];
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (std::exchange(to_field_, false))
        ImGui::SetKeyboardFocusHere();
    const auto& chosen_value = finder_.found().chosen;
    const bool  gaps         = query_.kind == Kind::Gaps;
    number_field("##value",
                 gaps && chosen_value ? std::format("{:.3g}", *chosen_value).c_str() : "value",
                 value_,
                 value_w);
    if (gaps && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("Empty: 10 times the usual time between samples");
    if (ImGui::IsItemFocused() && enter_pressed())
        step(ImGui::GetIO().KeyShift ? -1 : 1);
    query_.value = number(value_.data());
}

void EventsPanel::draw_options(const Axes* x_axes)
{
    const std::string unit  = x_axes ? cursors::length_unit(*x_axes) : std::string();
    const float       width = 90.0f * overlay_scale();
    const auto        line  = [&](const char*           label,
                          const char*           id,
                          const char*           hint,
                          std::array<char, 40>& text,
                          const std::string&    after)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(190.0f * overlay_scale());
        number_field(id, hint, text, width);
        if (!after.empty())
        {
            ImGui::SameLine();
            ImGui::TextUnformatted(after.c_str());
        }
    };
    const auto positive = [](const std::array<char, 40>& text)
    { return std::max(0.0, number(text.data()).value_or(0.0)); };

    const bool condition = query_.kind == Kind::Condition;
    const bool gaps      = query_.kind == Kind::Gaps;
    if (std::exchange(show_options_, false))
        ImGui::SetNextItemOpen(true);
    const bool options = !gaps && ImGui::TreeNode("Options");
    if (const auto& join_at = finder_.found().join_at; condition && join_at && blank(join_.data()))
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("Join close hits"))
        {
            set_text(join_, std::format("{:.3g}", *join_at));
            show_options_ = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("Most hits begin right after the one before, as when noise\n"
                              "goes back and forth over a value: count them as one");
    }
    grow_         = grow_ || (options && !options_open_);
    options_open_ = options;
    if (options)
    {
        line("Leave out shorter than", "##shortest", "0", shortest_, unit);
        if (condition)
            line("Join when closer than", "##join", "0", join_, unit);
        else
        {
            const auto& chosen = finder_.found().chosen;
            line("Ignore changes below",
                 "##ignore",
                 chosen ? std::format("{:.3g}", *chosen).c_str() : "auto",
                 ignore_,
                 "");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Empty: chosen from the noise of the curve");
        }
        ImGui::TreePop();
    }
    query_.shortest = positive(shortest_);
    query_.join     = condition ? positive(join_) : 0.0;
    query_.ignore   = number(ignore_.data());
    if (query_.ignore && *query_.ignore < 0.0)
        query_.ignore.reset();
}

ImVec2 EventsPanel::list_size()
{
    constexpr float ROWS = 5.0f;   // with the header
    const float     least =
        ROWS * (ImGui::GetTextLineHeight() + 2.0f * ImGui::GetStyle().CellPadding.y) + 2.0f;
    const float missing = least - ImGui::GetContentRegionAvail().y;
    const bool  grow    = std::exchange(grow_, false);
    if (missing <= 0.0f)
        return {0.0f, 0.0f};
    if (grow)
    {
        const ImGuiViewport& screen = *ImGui::GetWindowViewport();
        const ImVec2         size   = ImGui::GetWindowSize();
        const float room = screen.WorkPos.y + screen.WorkSize.y - ImGui::GetWindowPos().y - size.y;
        if (room > 0.0f)
            ImGui::SetWindowSize(ImVec2(size.x, size.y + std::min(std::ceil(missing), room)));
    }
    return {0.0f, least};   // the window scrolls
}

std::string EventsPanel::hits_text(char sep) const
{
    const events::Found& found = finder_.found();
    std::string          text  = std::format("start{0}end{0}duration", sep);
    if (!found.measured.empty())
        text += std::format("{0}{1}{0}{2}_at",
                            sep,
                            field((found.lowest ? "min " : "max ") + found.measured, sep),
                            found.lowest ? "min" : "max");
    text += '\n';
    for (const Interval& hit : found.hits)
    {
        text += std::format("{1}{0}{2}{0}{3}", sep, hit.start, hit.end, hit.duration());
        if (!found.measured.empty())
            text += std::format("{0}{1}{0}{2}", sep, hit.peak, hit.peak_x);
        text += '\n';
    }
    return text;
}

std::optional<EventsPanel::Action> EventsPanel::draw_find(Figure&                figure,
                                                          const AxisLinkManager* links)
{
    draw_query(figure);
    draw_options(axes_of(figure, finder_.found().x_axes));
    finder_.update(figure, query_, links);

    const events::Found& found = finder_.found();
    const ImVec4         muted = to_imvec4(theme().text_secondary);
    if (!found.asked || !found.problem.empty())
    {
        step_ = 0;
        current_.reset();
        ImGui::PushTextWrapPos(0.0f);
        if (!found.problem.empty())
            ImGui::TextColored(to_imvec4(theme().warning), "%s", found.problem.c_str());
        else
            ImGui::TextColored(muted,
                               "%s",
                               query_.kind == Kind::Condition
                                   ? "Type a condition over the curves of this figure to list "
                                     "every time it is true."
                                   : "Type a value.");
        ImGui::PopTextWrapPos();
        return std::nullopt;
    }
    Axes* const x_axes = axes_of(figure, found.x_axes);
    const Axes* y_axes = axes_of(figure, found.y_axes);
    if (!x_axes)
    {
        step_ = 0;
        return std::nullopt;
    }
    // A hit that goes on in live data has another end now.
    if (current_)
        for (const Interval& hit : found.hits)
            if (hit.start == current_->first)
            {
                current_->second = hit.end;
                break;
            }

    // ── How many, and what to do with all ───────────────────────────────
    std::optional<Action> action;
    const bool            old = finder_.searching();
    if (!old)
    {
        const auto row = [&](std::size_t i)
        { return Row{x_axes, found.hits[i].start, found.hits[i].end}; };
        action = take_step(found.hits.size(),
                           row,
                           std::min(x_axes->x_limits().min, x_axes->x_limits().max));
    }
    ImGui::AlignTextToFramePadding();
    if (found.hits.empty())
        ImGui::TextColored(muted, "%s", old ? "Searching..." : "No hits");
    else
    {
        const auto  at    = std::ranges::find_if(found.hits,
                                             [&](const Interval& hit)
                                             { return is_current(hit.start, hit.end); });
        std::string count = found.more ? std::format("The first {} hits", found.hits.size())
                                       : counted(found.hits.size(), "hit");
        if (at != found.hits.end())
            count = std::format("Hit {} of {}{}",
                                std::distance(found.hits.begin(), at) + 1,
                                found.hits.size(),
                                found.more ? " (the first ones)" : "");
        ImGui::TextUnformatted(count.c_str());
        const auto button = [&](const char* label)
        {
            const float width =
                ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < width)
                ImGui::NewLine();
            return ImGui::Button(label);
        };
        if (button("Previous"))
            step(-1);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("Go to the hit before (Shift+F3)");
        if (button("Next"))
            step(1);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("Go to the next hit (F3)");
        if (button("Copy as TSV"))
        {
            ImGui::SetClipboardText(hits_text('\t').c_str());
            copied_ = found.hits.size();
        }
        if (button("Export CSV..."))
            action =
                Action{.kind = Action::Kind::ExportList, .name = "hits", .text = hits_text(',')};
    }
    if (found.hits.empty())
        return action;

    // ── The hits ────────────────────────────────────────────────────────
    std::vector<std::string> headers = {"Start", "End", "Duration"};
    const std::string        peak    = (found.lowest ? "Min " : "Max ") + found.measured;
    if (!found.measured.empty())
        headers.push_back(overlay_fit::ellipsize(
            peak,
            220.0f * overlay_scale(),
            [](std::string_view s)
            { return ImGui::CalcTextSize(s.data(), s.data() + s.size()).x; }));
    if (!ImGui::BeginTable(table_id(*x_axes),
                           static_cast<int>(headers.size()),
                           LIST_FLAGS,
                           list_size()))
        return action;
    ImGui::TableSetupScrollFreeze(0, 1);
    for (const std::string& header : headers)
        ImGui::TableSetupColumn(header.c_str());
    ImGui::TableHeadersRow();
    if (!found.measured.empty() && headers.back() != peak
        && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        ImGui::SetTooltip("%s", peak.c_str());
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(found.hits.size()));
    int scroll_to = -1;
    if (scroll_)
        for (std::size_t i = 0; i < found.hits.size() && scroll_to < 0; ++i)
            if (is_current(found.hits[i].start, found.hits[i].end))
                scroll_to = static_cast<int>(i);
    if (scroll_to >= 0)
        clipper.IncludeItemByIndex(scroll_to);
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const Interval& hit = found.hits[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (list_row(place_text(*x_axes, hit.start).c_str(), is_current(hit.start, hit.end)))
            {
                current_ = {hit.start, hit.end};
                action   = Action{.kind  = Action::Kind::Show,
                                  .axes  = x_axes,
                                  .start = hit.start,
                                  .end   = hit.end};
            }
            if (i == scroll_to)
                ImGui::SetScrollHereY(0.5f);
            if (ImGui::BeginPopupContextItem("##hit"))
            {
                if (ImGui::MenuItem("Zoom To"))
                {
                    current_ = {hit.start, hit.end};
                    action   = Action{.kind  = Action::Kind::ZoomTo,
                                      .axes  = x_axes,
                                      .start = hit.start,
                                      .end   = hit.end};
                }
                if (ImGui::MenuItem("Keep as Event..."))
                    ask_to_keep(*x_axes, hit.start, hit.end);
                ImGui::EndPopup();
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(place_text(*x_axes, hit.end).c_str());
            ImGui::TableNextColumn();
            std::string lasted = length_text(*x_axes, hit.duration());
            if (hit.active)
                lasted += " so far";
            ImGui::TextUnformatted(lasted.c_str());
            if (!found.measured.empty())
            {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(statistics_text(y_axes, 'y', hit.peak, {}).c_str());
            }
            ImGui::PopID();
        }
    scroll_ = false;
    ImGui::EndTable();
    return action;
}

std::optional<EventsPanel::Action> EventsPanel::draw_event_items(Figure&                figure,
                                                                 const Event&           event,
                                                                 Axes*                  here,
                                                                 const AxisLinkManager* links,
                                                                 UndoManager*           undo)
{
    std::optional<Action> action;
    const MarkedRange     r  = event.range();
    Axes* const           at = here ? here : event.places.front().axes;
    const auto            of = [&](Action::Kind kind, Axes* axes, bool all = false)
    {
        return Action{
            .kind      = kind,
            .axes      = axes,
            .start     = r.start,
            .end       = r.end,
            .all_plots = all,
            .name      = r.name,
            .text      = {},
        };
    };
    if (ImGui::MenuItem("Edit..."))
        ask_to_edit(event);
    if (ImGui::MenuItem("Zoom To"))
        action = of(Action::Kind::ZoomTo, at);
    // Its data: of one plot or of all.
    const std::vector<Axes*> plots  = events::plots_with_x_of(figure, *at, links);
    const auto               choose = [&](const char* label, Action::Kind kind, const char* dots)
    {
        if (plots.size() < 2)
        {
            if (ImGui::MenuItem((std::string(label) + dots).c_str()))
                action = of(kind, at);
            return;
        }
        if (!ImGui::BeginMenu(label))
            return;
        if (ImGui::MenuItem((std::string("All Subplots") + dots).c_str()))
            action = of(kind, at, true);
        for (std::size_t i = 0; i < figure.axes().size(); ++i)
        {
            Axes* const axes = figure.axes_mut()[i].get();
            if (std::ranges::find(plots, axes) == plots.end() || (here && axes != here))
                continue;
            const std::string name = here                    ? "This Subplot"
                                     : axes->title().empty() ? std::format("Subplot {}", i + 1)
                                                             : axes->title();
            if (ImGui::MenuItem(std::format("{}{}##{}", name, dots, i).c_str()))
                action = of(kind, axes);
        }
        ImGui::EndMenu();
    };
    choose("Copy Data", Action::Kind::CopyData, "");
    choose("Export CSV", Action::Kind::ExportData, "...");
    ImGui::Separator();
    if (ImGui::MenuItem("Remove"))
        events::remove_event(undo, figure, event);
    return action;
}

std::optional<EventsPanel::Action> EventsPanel::draw_marked(Figure&                figure,
                                                            const AxisLinkManager* links,
                                                            UndoManager*           undo)
{
    std::optional<Action>    action;
    const std::vector<Event> marked = events::marked_events(figure);
    if (marked.empty())
    {
        step_ = 0;
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(to_imvec4(theme().text_secondary),
                           "No events yet. Drag a range with the ROI tool and choose Keep as "
                           "Event..., or right-click a hit in Find.");
        ImGui::PopTextWrapPos();
        return action;
    }
    const auto row = [&](std::size_t i)
    { return Row{marked[i].places.front().axes, marked[i].range().start, marked[i].range().end}; };
    const AxisLimits view = marked.front().places.front().axes->x_limits();
    action                = take_step(marked.size(), row, std::min(view.min, view.max));

    const auto list = [&](char sep)
    {
        std::string text = std::format("name{0}start{0}end{0}duration{0}note\n", sep);
        for (const Event& e : marked)
            text += std::format("{1}{0}{2}{0}{3}{0}{4}{0}{5}\n",
                                sep,
                                field(e.range().name, sep),
                                e.range().start,
                                e.range().end,
                                e.range().duration(),
                                field(e.range().note, sep));
        return text;
    };
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(counted(marked.size(), "event").c_str());
    ImGui::SameLine();
    if (ImGui::Button("Copy as TSV"))
    {
        ImGui::SetClipboardText(list('\t').c_str());
        copied_ = marked.size();
    }
    ImGui::SameLine();
    if (ImGui::Button("Export CSV..."))
        action = Action{.kind = Action::Kind::ExportList, .name = "events", .text = list(',')};

    static constexpr const char* HEADERS[] = {"Name", "Start", "End", "Duration", "Note"};
    const Axes&                  on        = *marked.front().places.front().axes;
    if (!ImGui::BeginTable(table_id(on),
                           static_cast<int>(std::size(HEADERS)),
                           LIST_FLAGS,
                           list_size()))
        return action;
    ImGui::TableSetupScrollFreeze(0, 1);
    for (const char* header : HEADERS)
        ImGui::TableSetupColumn(header);
    ImGui::TableHeadersRow();
    const float swatch = ImGui::GetTextLineHeight() * 0.7f;
    for (std::size_t i = 0; i < marked.size(); ++i)
    {
        const MarkedRange& r    = marked[i].range();
        const Axes&        axes = *marked[i].places.front().axes;
        ImGui::PushID(static_cast<int>(i));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float  y  = at.y + (ImGui::GetTextLineHeight() - swatch) * 0.5f;
        if (list_row("##row", is_current(r.start, r.end), ImGuiSelectableFlags_AllowDoubleClick))
        {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                ask_to_edit(marked[i]);
            current_ = {r.start, r.end};
            action   = Action{.kind  = Action::Kind::Show,
                              .axes  = marked[i].places.front().axes,
                              .start = r.start,
                              .end   = r.end};
        }
        if (scroll_ && is_current(r.start, r.end))
        {
            ImGui::SetScrollHereY(0.5f);
            scroll_ = false;
        }
        bool removed = false;
        if (ImGui::BeginPopupContextItem("##event"))
        {
            if (const auto chosen = draw_event_items(figure, marked[i], nullptr, links, undo))
                action = chosen;
            // Removed: what is left of the list is of before.
            removed = events::marked_events(figure).size() != marked.size();
            ImGui::EndPopup();
        }
        if (removed)
        {
            ImGui::PopID();
            break;
        }
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(at.x, y),
            ImVec2(at.x + swatch, y + swatch),
            r.color ? to_u32(*r.color, 1.0f) : to_u32(theme().accent, 1.0f),
            2.0f);
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorScreenPos(ImVec2(at.x + swatch * 1.6f, at.y));
        ImGui::TextUnformatted(visual_order(r.name).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(place_text(axes, r.start).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(place_text(axes, r.end).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(length_text(axes, r.duration()).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(visual_order(r.note).c_str());
        if (!r.note.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s", visual_order(r.note).c_str());
        ImGui::PopID();
    }
    ImGui::EndTable();
    return action;
}

void EventsPanel::draw_dialog(Figure*                figure,
                              const AxisLinkManager* links,
                              UndoManager*           undo,
                              const ThemeManager*    themes)
{
    const bool  adds  = !asked_.event;
    const char* title = adds ? "Keep as Event###event_dialog" : "Edit Event###event_dialog";
    if (std::exchange(asked_.open, false) && figure)
    {
        asked_.figure = figure->instance_id();
        if (adds)
            set_text(asked_.name, events::unused_name(*figure));
        ImGui::OpenPopup(title);
    }
    bool closed = false;
    if (!begin_modal_dialog(title, closed))
        return;

    // What it is about may be gone by now.
    Axes* const                axes = figure && adds ? axes_of(*figure, asked_.axes) : nullptr;
    const std::optional<Event> event =
        figure && asked_.event ? events::find_event(*figure, *asked_.event) : std::nullopt;
    if (!figure || figure->instance_id() != asked_.figure || (adds ? !axes : !event))
    {
        ImGui::CloseCurrentPopup();
        end_modal_dialog();
        return;
    }
    const Axes&  on    = adds ? *axes : *event->places.front().axes;
    const double start = adds ? asked_.start : event->range().start;
    const double end   = adds ? asked_.end : event->range().end;

    const float width = 300.0f * overlay_scale();
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(width);
    const bool entered =
        ImGui::InputText("Name",
                         asked_.name.data(),
                         asked_.name.size(),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::SetNextItemWidth(width);
    const bool entered_note = ImGui::InputTextWithHint("Note",
                                                       "optional",
                                                       asked_.note.data(),
                                                       asked_.note.size(),
                                                       ImGuiInputTextFlags_EnterReturnsTrue);

    const auto swatch = [&](const char* id, const ImVec4& color, bool chosen, const char* tip)
    {
        const float size = ImGui::GetFrameHeight() * 0.8f;
        if (chosen)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
            ImGui::PushStyleColor(ImGuiCol_Border, to_imvec4(theme().text_primary));
        }
        const bool hit =
            ImGui::ColorButton(id,
                               color,
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha
                                   | (chosen ? 0 : ImGuiColorEditFlags_NoBorder),
                               ImVec2(size, size));
        if (chosen)
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
        }
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s", tip);
        ImGui::SameLine(0.0f, 4.0f);
        return hit;
    };
    if (swatch("##usual",
               to_imvec4(theme().accent),
               !asked_.color,
               "The accent color of the theme"))
        asked_.color.reset();
    const DataPalette palette =
        themes ? themes->displayed_data_palette(figure->style().palette) : DataPalette{};
    bool listed = !asked_.color;
    for (std::size_t i = 0; i < std::min<std::size_t>(palette.colors.size(), 8); ++i)
    {
        const ui::Color& c      = palette.colors[i];
        const bool       chosen = asked_.color && asked_.color->r == c.r && asked_.color->g == c.g
                            && asked_.color->b == c.b;
        listed = listed || chosen;
        ImGui::PushID(static_cast<int>(i));
        if (swatch("##slot", ImVec4(c.r, c.g, c.b, 1.0f), chosen, nullptr))
            asked_.color = spectra::Color{c.r, c.g, c.b, 1.0f};
        ImGui::PopID();
    }
    if (!listed)
        swatch("##own",
               ImVec4(asked_.color->r, asked_.color->g, asked_.color->b, 1.0f),
               true,
               nullptr);
    ImGui::SameLine(ImGui::GetCursorStartPos().x + width + ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Color");
    ImGui::TextColored(to_imvec4(theme().text_secondary),
                       "%s to %s (%s)",
                       place_text(on, start).c_str(),
                       place_text(on, end).c_str(),
                       length_text(on, end - start).c_str());

    using widgets::DialogButton;
    const bool         named = !blank(asked_.name.data());
    const DialogButton hit   = widgets::dialog_buttons(adds ? "Keep" : "OK", named);
    const bool         apply = named && (hit == DialogButton::Main || entered || entered_note);
    if (apply && adds)
    {
        MarkedRange range;
        range.start = start;
        range.end   = end;
        range.name  = asked_.name.data();
        range.note  = asked_.note.data();
        range.color = asked_.color;
        events::keep_event(undo, *figure, *axes, range, links);
        kept_    = true;
        current_ = {start, end};
        tab_     = Tab::Marked;
        if (open_)
            select_tab_ = true;
    }
    else if (apply)
        events::change_event(undo,
                             *figure,
                             *event,
                             std::string("Edit event ") + asked_.name.data(),
                             [&](MarkedRange& r)
                             {
                                 take_text(r.name, asked_.name);
                                 take_text(r.note, asked_.note);
                                 r.color = asked_.color;
                             });
    if (apply || hit == DialogButton::Cancel)
        ImGui::CloseCurrentPopup();
    end_modal_dialog();
}

std::optional<EventsPanel::Action> EventsPanel::draw(Figure*                figure,
                                                     const AxisLinkManager* links,
                                                     UndoManager*           undo,
                                                     const ThemeManager*    themes)
{
    shown_ = false;
    if (figure && figure->instance_id() != figure_)
    {
        figure_ = figure->instance_id();
        current_.reset();
    }
    std::optional<Action> action;
    if (open_ && figure)
        action = draw_window(*figure, links, undo);
    draw_dialog(figure, links, undo, themes);
    return action;
}

std::optional<EventsPanel::Action> EventsPanel::draw_window(Figure&                figure,
                                                            const AxisLinkManager* links,
                                                            UndoManager*           undo)
{
    if (to_front_ || step_ != 0)
        ImGui::SetNextWindowCollapsed(false);
    ImGui::SetNextWindowSize(first_size(), ImGuiCond_FirstUseEver);
    if (std::exchange(to_front_, false))
        ImGui::SetNextWindowFocus();
    std::optional<Action> action;
    if (ImGui::Begin(TITLE, &open_))
    {
        shown_ = true;
        if (formula_curves(figure).empty() && events::marked_events(figure).empty())
        {
            step_ = 0;
            ImGui::TextColored(to_imvec4(theme().text_secondary),
                               "Plot a line or a scatter to find events in it.");
        }
        else if (ImGui::BeginTabBar("##events_tabs"))
        {
            const Tab  asked_for = tab_;
            const bool select    = std::exchange(select_tab_, false);
            tab_settles_         = select;   // it is in front in the next frame
            const auto flags     = [&](Tab tab) {
                return select && asked_for == tab ? ImGuiTabItemFlags_SetSelected
                                                      : ImGuiTabItemFlags_None;
            };
            if (ImGui::BeginTabItem("Find", nullptr, flags(Tab::Find)))
            {
                if (!select)
                    tab_ = Tab::Find;
                if (tab_ == Tab::Find)
                    action = draw_find(figure, links);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Marked", nullptr, flags(Tab::Marked)))
            {
                if (!select)
                    tab_ = Tab::Marked;
                if (tab_ == Tab::Marked)
                    action = draw_marked(figure, links, undo);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
    if (!open_)
        finder_.stop();
    return action;
}

void EventsPanel::draw_marks(Figure& figure, const AxisLinkManager* links, ImDrawList& dl) const
{
    if (!shown_ || !open_ || tab_ != Tab::Find)
        return;
    const events::Found& found = finder_.found();
    const Axes*          home  = axes_of(figure, found.x_axes);
    if (!home || found.hits.empty())
        return;
    const float scale = overlay_scale();
    const auto& th    = theme();
    for (const Axes* axes : events::plots_with_x_of(figure, *home, links))
    {
        const Rect& vp = axes->viewport();
        if (vp.w <= 0.0f || vp.h <= 0.0f)
            continue;
        const AxisMapping map(*axes);
        const float       right  = vp.x + vp.w;
        const float       bottom = vp.y + vp.h;
        // The pixels of a hit that are in the plot, at least two.
        const auto span = [&](double start, double end) -> std::optional<std::pair<float, float>>
        {
            double a = map.x_drawable(start) ? map.to_screen_x(start) : vp.x;
            double b = map.x_drawable(end) ? map.to_screen_x(end) : vp.x;
            if (a > b)
                std::swap(a, b);
            if (!(b >= vp.x) || !(a <= right))
                return std::nullopt;
            a = std::max<double>(a, vp.x);
            b = std::min<double>(b, right);
            if (const double least = 2.0 * scale; b - a < least)
            {
                const double middle = (a + b) * 0.5;
                a                   = middle - least * 0.5;
                b                   = middle + least * 0.5;
            }
            return std::pair{static_cast<float>(a), static_cast<float>(b)};
        };
        dl.PushClipRect(ImVec2(vp.x, vp.y), ImVec2(right, bottom), true);
        const float top   = bottom - 6.0f * scale;
        const ImU32 color = to_u32(th.warning, 0.95f);
        // Close ones in one piece: there can be more of them than pixels.
        std::optional<std::pair<float, float>> piece;
        const auto                             put = [&]()
        {
            if (piece)
                dl.AddRectFilled(ImVec2(piece->first, top), ImVec2(piece->second, bottom), color);
        };
        for (const Interval& hit : found.hits)
        {
            const auto s = span(hit.start, hit.end);
            if (!s)
                continue;
            if (piece && s->first <= piece->second + 0.5f && s->first >= piece->first)
                piece->second = std::max(piece->second, s->second);
            else
            {
                put();
                piece = s;
            }
        }
        put();
        if (current_)
            if (const auto s = span(current_->first, current_->second))
            {
                dl.AddRectFilled(ImVec2(s->first, vp.y),
                                 ImVec2(s->second, bottom),
                                 to_u32(th.warning, 0.16f));
                for (const float x : {s->first, s->second})
                    dl.AddLine(ImVec2(x, vp.y), ImVec2(x, bottom), to_u32(th.warning, 0.7f), scale);
            }
        dl.PopClipRect();
    }
}

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
