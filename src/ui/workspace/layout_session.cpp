#include "layout_session.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <set>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "core/bidi.hpp"
#include "core/data_binding.hpp"
#include "core/figure_layout.hpp"
#include "ui/app/launch_files.hpp"
#include "ui/logs/log_browser_panel.hpp"
#include "../dialogs/file_dialog.hpp"
#include "ui/data/table_file.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include "imgui.h"
    #include "ui/overlay/overlay_scale.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra
{

namespace
{

bool from_log(const LayoutBindingSlot& slot)
{
    const auto b = parse_data_binding(slot.uri);
    return b && (b->scheme == BindingScheme::Ulog || b->scheme == BindingScheme::Log);
}

// Bindings write paths with '/' on every system, layout files as they came.
bool same_binding(const std::string& a, const std::string& b)
{
    auto x = parse_data_binding(a);
    auto y = parse_data_binding(b);
    if (!x || !y)
        return a == b;
    x->source = std::filesystem::path(x->source).generic_string();
    y->source = std::filesystem::path(y->source).generic_string();
    return format_data_binding(*x) == format_data_binding(*y);
}

// Of a series that has the data of its binding, which names the file by its path.
BindingResult bound_result(const std::string& uri)
{
    const auto b = parse_data_binding(uri);
    return {BindingStatus::Bound,
            "",
            b ? std::filesystem::path(binding_file(*b)).string() : std::string()};
}

bool from_csv(const Series& series)
{
    const auto b = parse_data_binding(series.data_binding());
    return b && b->scheme == BindingScheme::Csv;
}

}   // namespace

LayoutSession::LayoutSession() : recent_(RecentLayouts::default_path())
{
    recent_.load();
}

void LayoutSession::set_binding_provider(const std::string& scheme, BindingFn fn)
{
    if (fn)
        addon_bindings_[scheme] = std::move(fn);
    else
        addon_bindings_.erase(scheme);
}

void LayoutSession::poll()
{
    if (open_fn_ && !pending_opens_.empty())
    {
        std::vector<PendingOpen> opens;
        opens.swap(pending_opens_);
        for (auto& open : opens)
        {
            given_files_ = std::move(open.files);
            open_fn_(open.path);
            for (const std::string& spare : std::exchange(given_files_, {}))
                if (spare_file_fn_)
                    spare_file_fn_(spare);
        }
    }

    const bool csv_read = csv_.poll();
    if ((!csv_read && !retry_logs_) || !registry_)
        return;
    const auto fill = [&]()
    {
        std::vector<const LayoutBindingSlot*> filled;
        for (auto& slot : slots_)
        {
            const auto b = parse_data_binding(slot.uri);
            if (slot.result.status == BindingStatus::Waiting && b && b->scheme == BindingScheme::Csv
                && refill_slot(slot, *registry_, resolver()))
                filled.push_back(&slot);
        }
        if (retry_logs_)
            fill_from_logs(filled);
        for (const LayoutBindingSlot* slot : filled)
            show_data(*slot, *registry_);
    };
    if (fill_guard_)
        fill_guard_(fill);
    else
        fill();
    retry_logs_ = replace_logs_ = false;
    release_files();
    if (csv_read && unresolved_count() > 0)
        show_unresolved();
    else if (shown_unasked_ && unresolved_count() == 0 && selected_ < 0)
        set_visible(false);   // the log it was waiting for is there
}

std::vector<CsvMatch> LayoutSession::match_given_files(const std::vector<std::string>& bindings)
{
    std::vector<std::string> files;
    std::ranges::copy_if(given_files_,
                         std::back_inserter(files),
                         [](const std::string& f)
                         { return classify_open_file(f) == OpenFileKind::Csv; });
    if (files.empty())
        return {};
    auto matches = match_csv_files(bindings, files);
    std::erase_if(given_files_,
                  [&](const std::string& file)
                  {
                      std::error_code ec;
                      return std::ranges::any_of(
                          matches,
                          [&](const CsvMatch& m)
                          { return std::filesystem::equivalent(m.file, file, ec); });
                  });
    return matches;
}

std::vector<CsvMatch> LayoutSession::match_given_logs(const std::vector<std::string>& bindings,
                                                      bool                            take)
{
    // Bindings of open logs name them by their full path.
    std::vector<std::string> files = given_files_;
    for (std::string& file : files)
        file = ui::logs::log_source(file);
    auto matches = match_log_files(bindings, files);
    if (take)
        std::erase_if(
            given_files_,
            [&](const std::string& file)
            {
                return std::ranges::find(matches, ui::logs::log_source(file), &CsvMatch::file)
                       != matches.end();
            });
    return matches;
}

void LayoutSession::show_unresolved()
{
    shown_unasked_ = shown_unasked_ || !visible_;
    visible_       = true;
}

void LayoutSession::logs_changed(const std::string& opened)
{
    retry_logs_ = true;
    if (!opened.empty() && opened == replacing_log_)
    {
        replace_logs_ = true;
        picked_log_   = ui::logs::log_source(opened);
        replacing_log_.clear();
    }
}

void LayoutSession::log_replaced(const std::string& from, const std::string& to)
{
    for (auto& slot : slots_)
        if (auto b = parse_data_binding(slot.uri);
            b && from_log(slot) && !b->file.empty() && b->file == from
            && slot.result.status == BindingStatus::Unresolved)
        {
            b->file     = to;
            slot.uri    = format_data_binding(*b);
            retry_logs_ = true;
        }
}

void LayoutSession::fill_from_logs(std::vector<const LayoutBindingSlot*>& filled)
{
    // Those that name the log that the picked one takes the place of, else all of them when
    // they do not name several.
    std::set<std::string> named;
    for (const auto& slot : slots_)
        if (const auto b = parse_data_binding(slot.uri); b && from_log(slot) && !b->file.empty())
            named.insert(b->file);
    const auto replaced = [&](LayoutBindingSlot& slot)
    {
        auto b = parse_data_binding(slot.uri);
        if (!replace_logs_ || !b || (named.size() > 1 && b->file != replaced_log_))
            return false;
        if (!b->file.empty())
        {
            b->file  = picked_log_;
            slot.uri = format_data_binding(*b);
        }
        return true;
    };
    std::vector<LayoutBindingSlot*> slots;
    for (auto& slot : slots_)
    {
        if (!from_log(slot) || (!replaced(slot) && slot.result.status != BindingStatus::Unresolved))
            continue;
        slots.push_back(&slot);
        note_view(slot, *registry_);
    }
    // The first log curve on the axes sets the time of its 0: none of the old ones may be left.
    for (const LayoutBindingSlot* slot : slots)
        clear_slot(*slot, *registry_);
    for (LayoutBindingSlot* slot : slots)
        if (refill_slot(*slot, *registry_, resolver()))
            filled.push_back(slot);
}

void LayoutSession::release_files()
{
    if (!csv_.loading())
        csv_.clear_cache();
}

void LayoutSession::adopt(LayoutOpenResult result)
{
    prune();
    if (std::none_of(slots_.begin(), slots_.end(), from_log))
        logs_.clear();
    for (const std::string& log : result.logs)
        if (std::find(logs_.begin(), logs_.end(), log) == logs_.end())
            logs_.push_back(log);
    for (auto& slot : result.slots)
        slots_.push_back(std::move(slot));
    release_files();
    if (unresolved_count() > 0)
        show_unresolved();
}

size_t LayoutSession::unresolved_count() const
{
    return static_cast<size_t>(std::count_if(
        slots_.begin(),
        slots_.end(),
        [](const LayoutBindingSlot& s) { return s.result.status == BindingStatus::Unresolved; }));
}

bool LayoutSession::rebind(size_t index, const std::string& uri)
{
    if (index >= slots_.size() || !registry_)
        return false;
    note_view(slots_[index], *registry_);
    const bool found = rebind_slot(slots_[index], uri, *registry_, resolver());
    show_data(slots_[index], *registry_);
    release_files();
    return found;
}

std::string LayoutSession::csv_source_name(const std::string& replaced, const std::string& path)
{
    std::error_code   ec;
    const std::string name = std::filesystem::path(path).filename().string();
    if (!registry_ || std::filesystem::equivalent(csv_.locate(name), path, ec))
        return name;
    // Series that go on with another file of that name need it for themselves.
    bool taken = std::any_of(slots_.begin(),
                             slots_.end(),
                             [&](const LayoutBindingSlot& slot)
                             {
                                 const auto b = parse_data_binding(slot.uri);
                                 return b && b->scheme == BindingScheme::Csv && b->source == name
                                        && name != replaced && !slot.result.file.empty();
                             });
    for (FigureId id : registry_->all_ids())
    {
        const Figure* fig = registry_->get(id);
        if (!fig)
            continue;
        fig->for_each_axes(
            [&](const AxesBase* ax)
            {
                for (const auto& s : ax->series())
                {
                    const auto b = s ? parse_data_binding(s->data_binding()) : std::nullopt;
                    if (!b || b->scheme != BindingScheme::Csv || b->source != name)
                        continue;
                    taken = taken || name != replaced
                            || std::none_of(slots_.begin(),
                                            slots_.end(),
                                            [&](const LayoutBindingSlot& slot)
                                            { return slot.series == s.get(); });
                }
            });
    }
    return taken ? path : name;
}

size_t LayoutSession::use_csv_file(const std::string& file_name, const std::string& path)
{
    const std::string source = csv_source_name(file_name, path);
    csv_.set_file(source, path);
    if (!registry_)
        return 0;
    std::vector<size_t> replaced;
    for (size_t i = 0; i < slots_.size(); ++i)
    {
        const auto b = parse_data_binding(slots_[i].uri);
        if (!b || b->scheme != BindingScheme::Csv || b->source != file_name)
            continue;
        replaced.push_back(i);
        note_view(slots_[i], *registry_);
    }
    size_t bound = 0;
    for (const size_t i : replaced)
    {
        auto& slot = slots_[i];
        auto  b    = parse_data_binding(slot.uri);
        b->source  = source;
        if (rebind_slot(slot, format_data_binding(*b), *registry_, resolver())
            && slot.result.status == BindingStatus::Bound)
            ++bound;
        if (selected_ == static_cast<int>(i))
            std::snprintf(edit_buf_, sizeof(edit_buf_), "%s", slot.uri.c_str());
    }
    for (const size_t i : replaced)
        show_data(slots_[i], *registry_);
    release_files();
    return bound;
}

void LayoutSession::prune()
{
    if (!registry_)
        return;
    slots_.erase(
        std::remove_if(slots_.begin(),
                       slots_.end(),
                       [this](const LayoutBindingSlot& s)
                       { return find_series(*registry_, s.figure_id, s.series) == nullptr; }),
        slots_.end());
    if (selected_ >= static_cast<int>(slots_.size()))
        selected_ = -1;
}

void LayoutSession::follow_figures()
{
    if (!registry_)
        return;
    prune();
    std::set<uint64_t> listed;
    for (auto& slot : slots_)
    {
        Series* series = find_series(*registry_, slot.figure_id, slot.series);
        if (!series)
            continue;
        listed.insert(slot.series.id());
        const std::string& uri = series->data_binding();
        // What resolve_slot() gave it.
        if (uri.empty() || uri == slot.uri || same_binding(uri, series_binding(slot)))
            continue;
        if (slot.result.status == BindingStatus::Unresolved)
            series->label(slot.label);
        else
            slot.label = series->label();
        if (selected_ == static_cast<int>(&slot - slots_.data()))
            std::snprintf(edit_buf_, sizeof(edit_buf_), "%s", uri.c_str());
        slot.uri    = uri;
        slot.result = bound_result(uri);
    }
    for (const FigureId id : registry_->all_ids())
    {
        Figure* fig = registry_->get(id);
        for (size_t ai = 0; fig && ai < fig->axes().size(); ++ai)
        {
            const Axes* host = fig->axes()[ai].get();
            for (const Axes* ax : {host, host ? static_cast<const Axes*>(host->twin()) : nullptr})
                for (size_t si = 0; ax && si < ax->series().size(); ++si)
                {
                    const Series* series = ax->series()[si].get();
                    if (!series || listed.count(series->instance_id()) != 0 || !from_csv(*series))
                        continue;
                    LayoutBindingSlot slot;
                    slot.figure_id  = id;
                    slot.axes_index = static_cast<uint32_t>(ai);
                    slot.series     = series;
                    slot.uri        = series->data_binding();
                    slot.label      = series->label();
                    slot.result     = bound_result(slot.uri);
                    slots_.push_back(std::move(slot));
                }
        }
    }
}

bool LayoutSession::has_bindings() const
{
    if (!slots_.empty() || !registry_)
        return !slots_.empty();
    for (const FigureId id : registry_->all_ids())
        if (const Figure* fig = registry_->get(id))
            for (const Axes* ax : axes_with_twins(*fig))
                if (std::ranges::any_of(ax->series(),
                                        [](const auto& s) { return s && from_csv(*s); }))
                    return true;
    return false;
}

void LayoutSession::with_saved_labels(const std::function<void()>& fn)
{
    std::vector<std::pair<Series*, std::string>> changed;
    if (registry_)
    {
        for (const auto& slot : slots_)
        {
            if (slot.result.status != BindingStatus::Unresolved)
                continue;
            if (Series* s = find_series(*registry_, slot.figure_id, slot.series))
            {
                changed.emplace_back(s, s->label());
                s->label(slot.label);
            }
        }
    }
    fn();
    for (auto& [s, lbl] : changed)
        s->label(lbl);
}

void LayoutSession::pick_csv_for_selected()
{
    if (selected_ < 0 || selected_ >= static_cast<int>(slots_.size()))
        return;
    const auto b = parse_data_binding(slots_[selected_].uri);
    if (!b || b->scheme != BindingScheme::Csv)
        return;
    const std::string source = b->source;
    if (const auto& result = slots_[selected_].result;
        result.status == BindingStatus::Bound && replace_fn_)
    {
        replace_fn_(result.file.empty() ? source : result.file);
        return;
    }
    // Start in the last used folder, else the home folder.
    std::string start = last_dir;
    if (start.empty())
    {
        const char* home = std::getenv("HOME");
        if (!home || !*home)
            home = std::getenv("USERPROFILE");
        start = (home && *home) ? home : "/";
    }
    ask_open_path_async("Locate " + source,
                        table_file_patterns(),
                        "Tables",
                        start,
                        [this, source](const std::string& path)
                        {
                            const size_t n = use_csv_file(source, path);
                            status_ = n > 0 ? "Bound " + std::to_string(n) + " series to " + path
                                      : loading() ? "Loading " + path
                                                  : "Could not bind " + source + " to " + path;
                        });
}

// What the curves of a log need, and the button that gives it.
void LayoutSession::draw_log_row()
{
#ifdef SPECTRA_USE_IMGUI
    if (!pick_log_ || std::none_of(slots_.begin(), slots_.end(), from_log))
        return;
    const auto any = [this](BindingStatus status)
    {
        return std::any_of(slots_.begin(),
                           slots_.end(),
                           [status](const LayoutBindingSlot& s)
                           { return s.result.status == status && from_log(s); });
    };
    const bool missing = !any(BindingStatus::Bound);
    // One of several logs that the layout names.
    std::string closed;
    std::string shown;   // the log to replace: that of the selected curve, else the first
    std::vector<std::string> not_there;
    for (size_t i = 0; i < slots_.size(); ++i)
    {
        const auto b = parse_data_binding(slots_[i].uri);
        if (!b || !from_log(slots_[i]))
            continue;
        const auto& result = slots_[i].result;
        if (closed.empty() && result.status == BindingStatus::Unresolved && !result.no_field)
            closed = b->file;
        if (const std::string field = binding_field(*b);
            result.status == BindingStatus::Unresolved
            && std::ranges::find(not_there, field) == not_there.end())
            not_there.push_back(field);
        if (result.status == BindingStatus::Bound
            && (shown.empty() || selected_ == static_cast<int>(i)))
            shown = result.file;
    }
    std::string needed;   // in one piece: the order of the letters is that of the sentence
    if (missing)
    {
        std::string names;
        for (const std::string& log : logs_)
            names += (names.empty() ? "" : ", ") + std::filesystem::path(log).filename().string();
        needed = names.empty() ? "This layout needs a flight log or a recording."
                               : "This layout needs a log. It was made from " + names + ".";
    }
    else if (!closed.empty())
        needed = std::filesystem::path(closed).filename().string() + " is not open.";
    else if (any(BindingStatus::Unresolved))
        needed = "The open log does not have " + first_names(not_there) + ".";
    if (!needed.empty())
        ImGui::TextWrapped("%s", visual_order(needed).c_str());
    const bool opens = missing || !closed.empty();
    if (!ImGui::Button(opens ? "Open log..." : "Replace log..."))
        return;
    if (!opens && replace_log_fn_ && !shown.empty())
    {
        replace_log_fn_(shown);
        return;
    }
    std::string     folder;
    std::error_code ec;
    for (const std::string& log : logs_)
        if (const auto dir = std::filesystem::path(log).parent_path();
            folder.empty() && std::filesystem::is_directory(dir, ec))
            folder = dir.string();
    pick_log_(folder, [this, closed](const std::string& path) { use_log(path, closed); });
#endif
}

#ifdef SPECTRA_USE_IMGUI
ImVec2 LayoutSession::first_size()
{
    return {680.0f * ui::overlay_scale(), 420.0f * ui::overlay_scale()};
}
#endif

void LayoutSession::draw()
{
#ifdef SPECTRA_USE_IMGUI
    if (!visible_)
        return;
    follow_figures();

    ImGui::SetNextWindowSize(first_size(), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(TITLE, &visible_))
    {
        ImGui::End();
        return;
    }

    const size_t unresolved = unresolved_count();
    if (slots_.empty())
        ImGui::TextDisabled("No layout is open, and no curve is from a CSV file.");
    else if (unresolved == 0)
        ImGui::TextUnformatted("All data bindings are resolved.");
    else
        ImGui::Text("%zu unresolved binding%s: select one to pick a replacement.",
                    unresolved,
                    unresolved == 1 ? "" : "s");
    draw_log_row();

    // Tall enough for every row up to 8, then it scrolls (row height follows the UI scale).
    const float row_h = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f + 1.0f;
    const float table_h =
        row_h * static_cast<float>(std::min<size_t>(slots_.size(), 8) + 1) + row_h * 0.5f;
    if (!slots_.empty()
        && ImGui::BeginTable("##layout_bindings",
                             3,
                             ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH
                                 | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                             ImVec2(0.0f, table_h)))
    {
        ImGui::TableSetupColumn("Status",
                                ImGuiTableColumnFlags_WidthFixed,
                                ImGui::CalcTextSize("Unresolved").x + 8.0f);
        ImGui::TableSetupColumn("Series", ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableSetupColumn("Binding", ImGuiTableColumnFlags_WidthStretch, 0.65f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < slots_.size(); ++i)
        {
            const auto& slot = slots_[i];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(static_cast<int>(i));
            const char* status = "Bound";
            ImVec4      color  = ui::to_imvec4(ui::theme().success);
            if (slot.result.status == BindingStatus::Waiting)
            {
                status = "Waiting";
                color  = ui::to_imvec4(ui::theme().warning);
            }
            else if (slot.result.status == BindingStatus::Unresolved)
            {
                status = "Unresolved";
                color  = ui::to_imvec4(ui::theme().error);
            }
            ImGui::TextColored(color, "%s", status);
            ImGui::TableSetColumnIndex(1);
            if (ImGui::Selectable(slot.label.empty() ? "(unnamed)" : slot.label.c_str(),
                                  selected_ == static_cast<int>(i),
                                  ImGuiSelectableFlags_SpanAllColumns))
            {
                selected_ = static_cast<int>(i);
                std::snprintf(edit_buf_, sizeof(edit_buf_), "%s", slot.uri.c_str());
                status_.clear();
            }
            if (ImGui::IsItemHovered() && !slot.result.message.empty())
                ImGui::SetTooltip("%s", slot.result.message.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(slot.uri.empty() ? "(none)" : slot.uri.c_str());
            if (!slot.result.file.empty() && !same_binding(slot.uri, series_binding(slot)))
            {
                // Files of one name differ by their folder.
                const auto folder = std::filesystem::path(slot.result.file).parent_path();
                ImGui::SameLine();
                ImGui::TextDisabled(
                    "in %s",
                    (folder.has_filename() ? folder.filename() : folder).string().c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (selected_ >= 0 && selected_ < static_cast<int>(slots_.size()))
    {
        auto& slot = slots_[selected_];
        ImGui::Separator();
        ImGui::TextWrapped("%s", slot.result.message.c_str());
        const auto& style     = ImGui::GetStyle();
        const float buttons_w = ImGui::CalcTextSize("Apply").x
                                + ImGui::CalcTextSize("Locate file...").x
                                + style.FramePadding.x * 4.0f + style.ItemSpacing.x * 2.0f;
        ImGui::SetNextItemWidth(-buttons_w);
        const bool enter = ImGui::InputTextWithHint("##binding_uri",
                                                    "topic://name  or  csv://file.csv?x=col#col",
                                                    edit_buf_,
                                                    sizeof(edit_buf_),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Apply") || enter)
        {
            rebind(static_cast<size_t>(selected_), edit_buf_);
            status_ = slots_[selected_].result.message;
        }
        const auto b = parse_data_binding(slot.uri);
        if (b && b->scheme == BindingScheme::Csv)
        {
            ImGui::SameLine();
            const char* btn_lbl =
                (slot.result.status == BindingStatus::Bound) ? "Replace file..." : "Locate file...";
            if (ImGui::Button(btn_lbl))
                pick_csv_for_selected();
        }
        if (topic_names_fn)
        {
            const auto names = topic_names_fn();
            if (!names.empty())
            {
                ImGui::SetNextItemWidth(-buttons_w);
                if (ImGui::BeginCombo("##topic_pick", "Use a live topic..."))
                {
                    for (const auto& n : names)
                    {
                        if (ImGui::Selectable(n.c_str()))
                        {
                            const std::string uri = topic_binding_uri(n);
                            std::snprintf(edit_buf_, sizeof(edit_buf_), "%s", uri.c_str());
                            rebind(static_cast<size_t>(selected_), uri);
                            status_ = slots_[selected_].result.message;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
        }
    }
    if (!status_.empty())
        ImGui::TextDisabled("%s", status_.c_str());

    ImGui::End();
#endif
}

}   // namespace spectra
