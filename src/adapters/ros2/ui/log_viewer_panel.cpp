#include "ui/log_viewer_panel.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>

#include "local_time.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Static data
// ---------------------------------------------------------------------------

const char* const LogViewerPanel::severity_labels_[] = {
    "All (UNSET+)",
    "DEBUG+",
    "INFO+",
    "WARN+",
    "ERROR+",
    "FATAL only",
};

const LogSeverity LogViewerPanel::severity_values_[] = {
    LogSeverity::Unset,
    LogSeverity::Debug,
    LogSeverity::Info,
    LogSeverity::Warn,
    LogSeverity::Error,
    LogSeverity::Fatal,
};

#ifdef SPECTRA_USE_IMGUI
// Severity text colour, taken from the active theme so every level stays
// readable on light and dark surfaces.
static spectra::ui::Color severity_colour(LogSeverity s)
{
    const auto& th = spectra::ui::theme();
    switch (s)
    {
        case LogSeverity::Debug:
            return th.text_tertiary;
        case LogSeverity::Info:
            return th.text_primary;
        case LogSeverity::Warn:
            return th.warning;
        case LogSeverity::Error:
            return th.error;
        case LogSeverity::Fatal:
            return th.critical;
        default:
            return th.text_secondary;
    }
}
#endif

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

LogViewerPanel::LogViewerPanel(RosLogViewer& viewer) : viewer_(viewer), filter_(viewer.filter())
{
    // Mirror initial filter state into UI buffers.
    const LogFilter& f = filter_;
    std::strncpy(node_filter_buf_, f.node_filter.c_str(), sizeof(node_filter_buf_) - 1);
    std::strncpy(regex_filter_buf_, f.message_regex_str.c_str(), sizeof(regex_filter_buf_) - 1);

    // Find matching severity combo index.

    for (int i = 0; i < severity_count_; ++i)
    {
        if (severity_values_[i] == f.min_severity)
        {
            severity_combo_idx_ = i;
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------

double LogViewerPanel::wall_time_now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string LogViewerPanel::format_row(const LogEntry& e)
{
    return RosLogViewer::entry_time_text(e) + "\t" + severity_name(e.severity) + "\t" + e.node
           + "\t" + e.message;
}

std::string LogViewerPanel::build_copy_text(const std::deque<LogEntry>& entries) const
{
    if (entries.empty())
        return {};

    std::string out;
    out.reserve(entries.size() * 80);
    out += "Time\tSeverity\tNode\tMessage\n";
    for (const auto& e : entries)
        out += format_row(e) + "\n";
    return out;
}

void LogViewerPanel::set_clipboard(const std::string& text)
{
    last_clipboard_text_ = text;
#ifdef SPECTRA_USE_IMGUI
    ImGui::SetClipboardText(text.c_str());
#endif
}

// ---------------------------------------------------------------------------
// maybe_refresh — throttled snapshot
// ---------------------------------------------------------------------------

void LogViewerPanel::maybe_refresh()
{
    const double now = wall_time_now();
    if (!rebuild_ && now - last_refresh_time_s_ < display_interval_s_)
        return;
    last_refresh_time_s_ = now;
    refresh();
}

const LogEntry* LogViewerPanel::selected_entry() const
{
    const bool any = selected_row_ >= 0 && selected_row_ < static_cast<int>(cached_entries_.size());
    return any ? &cached_entries_[static_cast<size_t>(selected_row_)] : nullptr;
}

void LogViewerPanel::refresh()
{
    if (paused_ && !rebuild_)
        return;

    const LogEntry* selected = selected_entry();
    const uint64_t  seq      = selected ? selected->seq : 0;
    const bool      any      = selected != nullptr;

    if (filter_re_dirty_)
    {
        filter_re_valid_ = filter_.compile_regex(filter_re_);
        filter_re_dirty_ = false;
    }
    if (rebuild_)
    {
        cached_entries_.clear();
        cached_numbers_.clear();
        seen_ = cleared_total_;
    }

    // Only what came since the last time is copied and filtered.
    LogRange          live;
    const bool        frozen = paused_;
    const LogRange&   range  = frozen ? frozen_ : live;
    const std::regex* re =
        filter_re_valid_ && !filter_.message_regex_str.empty() ? &filter_re_ : nullptr;
    if (!frozen)
        live = viewer_.entries_after(seen_);
    uint64_t number  = range.end - range.entries.size();
    bool     changed = rebuild_;
    for (const LogEntry& e : range.entries)
    {
        if (number >= seen_ && severity_visible(e.severity) && filter_.passes_compiled(e, re))
        {
            cached_entries_.push_back(e);
            cached_numbers_.push_back(number);
            changed = true;
        }
        ++number;
    }
    seen_    = std::max(seen_, range.end);
    rebuild_ = false;

    while (!cached_numbers_.empty() && cached_numbers_.front() < range.oldest)
    {
        cached_entries_.pop_front();
        cached_numbers_.pop_front();
        changed = true;
    }
    if (!changed)
        return;

    severity_counts_.fill(0);
    for (const LogEntry& e : cached_entries_)
        ++severity_counts_[static_cast<size_t>(pill_index(e.severity))];

    // The selection stays on its message, not on its row.
    const auto it = std::ranges::find(cached_entries_, seq, &LogEntry::seq);
    selected_row_ =
        any && it != cached_entries_.end() ? static_cast<int>(it - cached_entries_.begin()) : -1;
}

// ---------------------------------------------------------------------------
// This panel's view: pause, clear, filter
// ---------------------------------------------------------------------------

int LogViewerPanel::pill_index(LogSeverity sev)
{
    const int idx = static_cast<int>(sev) / 10;   // Unset 0, Debug 10 … Fatal 50
    return idx < 0 ? 0 : (idx > 5 ? 5 : idx);
}

void LogViewerPanel::set_paused(bool paused)
{
    if (paused == paused_)
        return;
    paused_  = paused;
    frozen_  = paused ? viewer_.entries_after(cleared_total_) : LogRange{};
    rebuild_ = true;
}

void LogViewerPanel::clear_view()
{
    cleared_total_ = viewer_.total_received();
    frozen_        = LogRange{};
    cached_entries_.clear();
    cached_numbers_.clear();
    selected_row_ = -1;
    rebuild_      = true;
}

void LogViewerPanel::set_filter(const LogFilter& f)
{
    filter_          = f;
    filter_re_dirty_ = true;
    rebuild_         = true;
}

std::vector<LogEntry> LogViewerPanel::shown_entries()
{
    refresh();
    return {cached_entries_.begin(), cached_entries_.end()};
}

// ---------------------------------------------------------------------------
// draw
// ---------------------------------------------------------------------------

void LogViewerPanel::draw(bool* p_open)
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::SetNextWindowSize(ImVec2(900.0f, 340.0f), ImGuiCond_FirstUseEver);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar;
    if (!ImGui::Begin(title_.c_str(), p_open, flags))
    {
        ImGui::End();
        return;
    }

    note_shown();
    maybe_refresh();

    // One row above the table when it fits.
    const bool one_row = ImGui::GetContentRegionAvail().x >= 1350.0f;
    draw_toolbar();
    if (one_row)
        ImGui::SameLine();
    else
        draw_counts();
    draw_filter_bar();
    if (one_row)
        draw_counts();

    const float detail_height = show_detail_ && selected_row_ >= 0 ? 110.0f : 0.0f;
    const float status_height = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
    const float table_height =
        ImGui::GetContentRegionAvail().y - detail_height - status_height - 4.0f;

    draw_table(cached_entries_);
    (void)table_height;   // used inside draw_table via GetContentRegionAvail

    if (show_detail_ && selected_row_ >= 0
        && selected_row_ < static_cast<int>(cached_entries_.size()))
    {
        ImGui::Separator();
        draw_detail_pane(cached_entries_[selected_row_]);
    }

    ImGui::Separator();
    draw_status_bar(cached_entries_);

    ImGui::End();
#else
    (void)p_open;
    maybe_refresh();
#endif
}

// ---------------------------------------------------------------------------
// draw_toolbar
// ---------------------------------------------------------------------------

void LogViewerPanel::draw_toolbar()
{
#ifdef SPECTRA_USE_IMGUI
    // Pause / Resume: this panel only; the log keeps recording.
    if (paused_)
    {
        ImGui::PushStyleColor(ImGuiCol_Button,
                              spectra::ui::to_imvec4(spectra::ui::theme().warning, 0.35f));
        if (ImGui::Button("Resume"))
            set_paused(false);
        ImGui::PopStyleColor();
    }
    else
    {
        if (ImGui::Button("Pause"))
            set_paused(true);
    }
    ImGui::SameLine();

    // Clear: this panel only.
    if (ImGui::Button("Clear"))
        clear_view();
    ImGui::SameLine();

    // Copy all visible rows
    if (ImGui::Button("Copy All"))
    {
        set_clipboard(build_copy_text(cached_entries_));
    }
    ImGui::SameLine();

    // Copy selected row
    if (ImGui::Button("Copy Row") && selected_row_ >= 0
        && selected_row_ < static_cast<int>(cached_entries_.size()))
    {
        set_clipboard(format_row(cached_entries_[selected_row_]));
    }
    ImGui::SameLine();

    // Follow toggle
    if (auto_scroll_)
    {
        ImGui::PushStyleColor(ImGuiCol_Button,
                              spectra::ui::to_imvec4(spectra::ui::theme().success, 0.35f));
        if (ImGui::Button("Following"))
            auto_scroll_ = false;
        ImGui::PopStyleColor();
    }
    else
    {
        if (ImGui::Button("Follow"))
        {
            auto_scroll_      = true;
            scroll_to_bottom_ = true;
        }
    }
    ImGui::SameLine();

    // Detail toggle
    if (ImGui::Button(show_detail_ ? "Hide Detail" : "Show Detail"))
        show_detail_ = !show_detail_;
#endif
}

void LogViewerPanel::draw_counts()
{
#ifdef SPECTRA_USE_IMGUI
    // Severity badge counts: what this panel shows. Right-align when there is room,
    // otherwise wrap onto a second line so they never paint over the toolbar buttons.
    // indices: Debug=1, Info=2, Warn=3, Error=4, Fatal=5
    const std::array<uint32_t, 6>& counts = severity_counts_;
    const std::string              c_d    = std::format("D:{}", counts[1]);
    const std::string              c_i    = std::format("I:{}", counts[2]);
    const std::string              c_w    = std::format("W:{}", counts[3]);
    const std::string              c_e    = std::format("E:{}", counts[4]);
    const std::string              c_f    = std::format("F:{}", counts[5]);
    const float                    gap    = ImGui::GetStyle().ItemSpacing.x;
    const float counts_w = ImGui::CalcTextSize(c_d.c_str()).x + ImGui::CalcTextSize(c_i.c_str()).x
                           + ImGui::CalcTextSize(c_w.c_str()).x + ImGui::CalcTextSize(c_e.c_str()).x
                           + ImGui::CalcTextSize(c_f.c_str()).x + gap * 4.0f + 8.0f;
    const float right_edge = ImGui::GetWindowContentRegionMax().x;
    const float after_btn_x =
        ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + gap;
    if (after_btn_x + counts_w <= right_edge)
        ImGui::SameLine(right_edge - counts_w);

    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(severity_colour(LogSeverity::Debug)));
    ImGui::TextUnformatted(c_d.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(severity_colour(LogSeverity::Info)));
    ImGui::TextUnformatted(c_i.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(severity_colour(LogSeverity::Warn)));
    ImGui::TextUnformatted(c_w.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(severity_colour(LogSeverity::Error)));
    ImGui::TextUnformatted(c_e.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();

    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(severity_colour(LogSeverity::Fatal)));
    ImGui::TextUnformatted(c_f.c_str());
    ImGui::PopStyleColor();
#endif
}

// ---------------------------------------------------------------------------
// draw_filter_bar
// ---------------------------------------------------------------------------

void LogViewerPanel::draw_filter_bar()
{
#ifdef SPECTRA_USE_IMGUI
    bool filter_changed = false;

    // Severity pill toggles (DEBUG / INFO / WARN / ERROR / FATAL).
    // Each pill is a small toggle button that shows/hides entries of that level.
    struct PillDef
    {
        const char* label{};
        LogSeverity sev{};
    };
    static const PillDef kPills[] = {
        {"DBG", LogSeverity::Debug},
        {"INFO", LogSeverity::Info},
        {"WARN", LogSeverity::Warn},
        {"ERROR", LogSeverity::Error},
        {"FATAL", LogSeverity::Fatal},
    };
    for (int pi = 0; pi < 5; ++pi)
    {
        const bool  on = severity_visible(kPills[pi].sev);
        const auto& th = spectra::ui::theme();
        // On: tinted pill in the severity colour. Off: muted text, faint fill.
        const spectra::ui::Color col = on ? severity_colour(kPills[pi].sev) : th.text_tertiary;
        ImGui::PushStyleColor(ImGuiCol_Button, spectra::ui::to_imvec4(col, on ? 0.18f : 0.06f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              spectra::ui::to_imvec4(col, on ? 0.30f : 0.14f));
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(col, on ? 1.0f : 0.6f));
        const std::string btn_id = std::format("{}##pill", kPills[pi].label);
        if (ImGui::SmallButton(btn_id.c_str()))
        {
            set_severity_visible(kPills[pi].sev, !on);
            filter_changed = true;
        }
        ImGui::PopStyleColor(3);
        if (pi < 4)
            ImGui::SameLine(0.0f, 3.0f);
    }
    ImGui::SameLine(0.0f, 8.0f);

    // Node filter.
    ImGui::SetNextItemWidth(160.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, spectra::ui::to_imvec4(spectra::ui::theme().input_bg));
    if (ImGui::InputTextWithHint("##node", "Node", node_filter_buf_, sizeof(node_filter_buf_)))
    {
        filter_.node_filter = node_filter_buf_;
        filter_changed      = true;
    }
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show only nodes whose name contains this text");
    ImGui::SameLine();

    // Regex filter.
    const bool has_regex_error = !filter_.regex_error.empty();
    if (has_regex_error)
        ImGui::PushStyleColor(ImGuiCol_FrameBg,
                              spectra::ui::to_imvec4(spectra::ui::theme().error, 0.25f));
    else
        ImGui::PushStyleColor(ImGuiCol_FrameBg,
                              spectra::ui::to_imvec4(spectra::ui::theme().input_bg));

    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::InputTextWithHint("##regex",
                                 "Message (regex)",
                                 regex_filter_buf_,
                                 sizeof(regex_filter_buf_)))
    {
        filter_.message_regex_str = regex_filter_buf_;
        filter_re_dirty_          = true;
        filter_changed            = true;
    }
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show only messages that match this regular expression");

    if (has_regex_error)
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, spectra::ui::to_imvec4(spectra::ui::theme().error));
        ImGui::TextUnformatted("[bad regex]");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", filter_.regex_error.c_str());
        ImGui::PopStyleColor();
    }

    // Clear filters button.
    ImGui::SameLine();
    if (ImGui::SmallButton("X##clrfilter"))
    {
        node_filter_buf_[0]  = '\0';
        regex_filter_buf_[0] = '\0';
        severity_combo_idx_  = 0;
        for (int pi = 0; pi < 5; ++pi)
            set_severity_visible(kPills[pi].sev, true);
        filter_.node_filter.clear();
        filter_.message_regex_str.clear();
        filter_.min_severity = LogSeverity::Unset;
        filter_re_dirty_     = true;
        filter_changed       = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Clear all filters");

    if (filter_changed)
    {
        scroll_to_bottom_ = true;
    }
#endif
}

// ---------------------------------------------------------------------------
// Severity row colours
// ---------------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI
static ImVec4 severity_row_colour(LogSeverity s)
{
    return spectra::ui::to_imvec4(severity_colour(s));
}
#endif

// ---------------------------------------------------------------------------
// draw_table
// ---------------------------------------------------------------------------

void LogViewerPanel::draw_table(const std::deque<LogEntry>& entries)
{
#ifdef SPECTRA_USE_IMGUI
    const float detail_height = show_detail_ && selected_row_ >= 0 ? 110.0f : 0.0f;
    const float status_height = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
    const float avail         = ImGui::GetContentRegionAvail().y;
    const float table_height  = avail - detail_height - status_height - 4.0f;

    constexpr ImGuiTableFlags tbl_flags =
        ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY
        | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable
        | ImGuiTableFlags_Hideable | ImGuiTableFlags_SizingFixedFit;

    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 2.0f));
    if (!ImGui::BeginTable("##logtbl", 4, tbl_flags, ImVec2(0.0f, table_height)))
    {
        ImGui::PopStyleVar();
        return;
    }

    ImGui::TableSetupScrollFreeze(0, 1);
    // The zone in the header; the part behind ### is the identity of the column.
    const std::string time_header =
        std::format("Time ({})###Time",
                    local_time_text(std::time(nullptr) * 1'000'000'000LL, "%Z"));
    ImGui::TableSetupColumn(time_header.c_str(), ImGuiTableColumnFlags_WidthFixed, 88.0f);
    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 56.0f);
    ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthFixed, 150.0f);
    ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch, 0.0f);
    ImGui::TableHeadersRow();

    const int n = static_cast<int>(entries.size());
    if (n == 0)
    {
        // Say why the table is empty instead of showing nothing.
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(3);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled(
            "%s",
            empty_state_text(viewer_.received_from_source(), viewer_.source()).c_str());
        ImGui::PopTextWrapPos();
    }
    const auto draw_row = [&](int i)
    {
        const LogEntry& e = entries[static_cast<size_t>(i)];

        ImGui::PushID(static_cast<int>(e.seq));   // an open menu stays with its message
        ImGui::TableNextRow();

        const bool   is_selected = (selected_row_ == i);
        const ImVec4 col         = severity_row_colour(e.severity);

        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextUnformatted(RosLogViewer::entry_time_text(e).c_str());
        ImGui::PopStyleColor();

        ImGui::TableSetColumnIndex(1);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextUnformatted(severity_name(e.severity));
        ImGui::PopStyleColor();

        ImGui::TableSetColumnIndex(2);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextUnformatted(e.node.c_str());
        ImGui::PopStyleColor();

        ImGui::TableSetColumnIndex(3);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        // Selectable spanning the message column; clickable.
        const float row_h = ImGui::GetTextLineHeightWithSpacing();
        if (ImGui::Selectable(e.message.c_str(),
                              is_selected,
                              ImGuiSelectableFlags_SpanAllColumns,
                              ImVec2(0.0f, row_h - 2.0f)))
        {
            selected_row_     = (is_selected) ? -1 : i;
            scroll_to_bottom_ = false;   // user clicked — stop following
            auto_scroll_      = false;
            // Fire seek callback so subplot panels can jump to this timestamp.
            if (seek_cb_ && !is_selected)
                seek_cb_(e.bag_ns != 0 ? e.bag_ns : e.stamp_ns);
        }
        ImGui::PopStyleColor();

        // Right-click context menu on row.
        if (ImGui::BeginPopupContextItem())
        {
            selected_row_ = i;
            if (ImGui::MenuItem("Copy row"))
                set_clipboard(format_row(e));
            if (ImGui::MenuItem("Copy message"))
                set_clipboard(e.message);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    };
    ImGuiListClipper clipper;
    clipper.Begin(n);
    if (selected_row_ >= 0 && selected_row_ < n)
        clipper.IncludeItemByIndex(selected_row_);   // its menu may be open
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            draw_row(i);
    }

    // Auto-scroll: scroll to bottom if following and new entries arrived.
    if (auto_scroll_ || scroll_to_bottom_)
    {
        ImGui::SetScrollHereY(1.0f);
        scroll_to_bottom_ = false;
    }

    // Detect if user scrolled up manually.
    if (ImGui::GetScrollY() < ImGui::GetScrollMaxY() - 1.0f)
        auto_scroll_ = false;

    ImGui::EndTable();
    ImGui::PopStyleVar();
#else
    (void)entries;
#endif
}

// ---------------------------------------------------------------------------
// draw_detail_pane
// ---------------------------------------------------------------------------

void LogViewerPanel::draw_detail_pane(const LogEntry& e)
{
#ifdef SPECTRA_USE_IMGUI
    const auto& th = spectra::ui::theme();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, spectra::ui::to_imvec4(th.bg_tertiary));
    ImGui::BeginChild("##detail", ImVec2(0.0f, 106.0f), 0, ImGuiWindowFlags_HorizontalScrollbar);

    const ImVec4 label_col = spectra::ui::to_imvec4(th.accent);
    const ImVec4 val_col   = spectra::ui::to_imvec4(th.text_primary);

    auto row = [&](const char* lbl, const std::string& val)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, label_col);
        ImGui::Text("%-12s", lbl);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, val_col);
        ImGui::TextUnformatted(val.c_str());
        ImGui::PopStyleColor();
    };

    row("Stamp:", RosLogViewer::format_stamp(e.stamp_ns));
    row("Node:", e.node);
    row("Severity:", severity_name(e.severity));
    row("Message:", e.message);
    if (!e.file.empty() || e.line > 0)
    {
        const std::string loc = e.line > 0 ? std::format("{}:{}", e.file, e.line) : e.file;
        row("Location:", loc.c_str());
    }
    if (!e.function.empty())
        row("Function:", e.function);

    ImGui::EndChild();
    ImGui::PopStyleColor();
#else
    (void)e;
#endif
}

// ---------------------------------------------------------------------------
// draw_status_bar
// ---------------------------------------------------------------------------

void LogViewerPanel::draw_status_bar(const std::deque<LogEntry>& entries)
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::PushStyleColor(ImGuiCol_Text,
                          spectra::ui::to_imvec4(spectra::ui::theme().text_tertiary));
    const bool        live   = viewer_.source() == RosLogViewer::Source::Live;
    const std::string status = std::format("Showing {}  |  {}: {}  |  Buffer: {} / {}",
                                           entries.size(),
                                           live ? "Total received" : "In the open bag",
                                           viewer_.received_from_source(),
                                           viewer_.entry_count(),
                                           viewer_.capacity());
    ImGui::TextUnformatted(status.c_str());
    ImGui::PopStyleColor();
#else
    (void)entries;
#endif
}

std::string LogViewerPanel::empty_state_text(uint64_t received, RosLogViewer::Source source)
{
    if (received > 0)
        return "No message matches the filters.";
    switch (source)
    {
        case RosLogViewer::Source::BagLoading:
            return "Reading the log messages of the open bag...";
        case RosLogViewer::Source::Bag:
            return "The open bag has no log messages: /rosout was not recorded.";
        case RosLogViewer::Source::Live:
            break;
    }
    return "No log messages yet. Nodes log on /rosout.";
}

// ---------------------------------------------------------------------------
// Severity pill helpers (always compiled — no ImGui dependency)
// ---------------------------------------------------------------------------

void LogViewerPanel::set_severity_visible(LogSeverity sev, bool visible)
{
    severity_pill_visible_[pill_index(sev)] = visible;
    rebuild_                                = true;
}

bool LogViewerPanel::severity_visible(LogSeverity sev) const
{
    return severity_pill_visible_[pill_index(sev)];
}

}   // namespace spectra::adapters::ros2
