#pragma once

// LogViewerPanel — ImGui /rosout log viewer panel (F5).
//
// Renders a scrolling, filterable table of ROS2 log messages from a
// RosLogViewer backend.  Designed as a dockable ImGui window.
//
// Features:
//   - Colour-coded severity rows: DEBUG=gray, INFO=white, WARN=yellow,
//     ERROR=red, FATAL=bright-red/magenta
//   - Per-severity badge counts in the toolbar
//   - Filter toolbar: severity dropdown, node filter text input, message
//     regex input (with error indicator), AND logic
//   - Auto-scroll to newest entry (paused while user scrolls up)
//   - Pause / Resume / Clear buttons
//   - Copy selected row (or all visible rows) to clipboard as plain text
//   - Expandable detail pane for selected row (file, function, line, stamp)
//   - "Follow" toggle — re-enables auto-scroll
//   - 10 K-entry ring buffer indicator in status bar
//
// Per-panel state:
//   Several panels (one per window) may show one RosLogViewer.  Each panel
//   has its own filter, pause (a frozen snapshot; the viewer keeps recording)
//   and clear (hides what was received before; the viewer keeps it).
//
// Thread-safety:
//   All draw() calls must come from the render thread.
//   RosLogViewer is internally thread-safe; LogViewerPanel takes a snapshot
//   each frame (capped at display_hz_) and filters it itself.
//
// Typical usage:
//   RosLogViewer viewer(node);
//   viewer.subscribe();
//   LogViewerPanel panel(viewer);
//
//   // In ImGui render loop:
//   panel.draw();

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "ros_log_viewer.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// LogViewerPanel
// ---------------------------------------------------------------------------

class LogViewerPanel
{
   public:
    // viewer — must outlive this panel (non-owning reference).
    explicit LogViewerPanel(RosLogViewer& viewer);
    ~LogViewerPanel() = default;

    LogViewerPanel(const LogViewerPanel&)            = delete;
    LogViewerPanel& operator=(const LogViewerPanel&) = delete;
    LogViewerPanel(LogViewerPanel&&)                 = delete;
    LogViewerPanel& operator=(LogViewerPanel&&)      = delete;

    // -----------------------------------------------------------------------
    // ImGui rendering
    // -----------------------------------------------------------------------

    // Render the panel as a standalone dockable window.
    // p_open — if non-null, a close button is shown.
    void draw(bool* p_open = nullptr);

    // -----------------------------------------------------------------------
    // Configuration
    // -----------------------------------------------------------------------

    void               set_title(const std::string& t) { title_ = t; }
    const std::string& title() const { return title_; }

    // Maximum display refresh rate (default 20 Hz).
    void   set_display_hz(double hz) { display_interval_s_ = (hz > 0.0) ? 1.0 / hz : 0.0; }
    double display_hz() const
    {
        return (display_interval_s_ > 0.0) ? 1.0 / display_interval_s_ : 0.0;
    }

    // -----------------------------------------------------------------------
    // State accessors (testing / inspection — no ImGui dependency)
    // -----------------------------------------------------------------------

    bool auto_scroll() const { return auto_scroll_; }
    int  selected_row() const { return selected_row_; }
    // The message of the detail pane, by its row in the table; it stays selected when
    // other messages move it to another row.  Null when none is.
    void            select_row(int row) { selected_row_ = row; }
    const LogEntry* selected_entry() const;
    // Takes the messages of the viewer now; draw() does it display_hz() times a second.
    void refresh();

    // -----------------------------------------------------------------------
    // This panel's view of the shared log
    // -----------------------------------------------------------------------

    // Paused: the panel shows what it showed when paused.
    bool is_paused() const { return paused_; }
    void set_paused(bool paused);

    // Hides everything received so far in this panel only.
    void clear_view();

    // Starts as the viewer's filter; changing it changes this panel only.
    const LogFilter& filter() const { return filter_; }
    void             set_filter(const LogFilter& f);

    // What the table shows now (not throttled): pause, clear, the filter and
    // the severity pills applied, oldest first.
    std::vector<LogEntry> shown_entries();

    // -----------------------------------------------------------------------
    // Seek callback
    // -----------------------------------------------------------------------

    // Called when the user clicks a log entry row.
    // Signature: void(int64_t timestamp_ns)
    // Callers can seek subplot scroll controllers to this timestamp.
    using SeekCallback = std::function<void(int64_t timestamp_ns)>;
    void set_seek_callback(SeekCallback cb) { seek_cb_ = std::move(cb); }
    void clear_seek_callback() { seek_cb_ = {}; }

    // -----------------------------------------------------------------------
    // Severity pill toggles (testable without ImGui)
    // -----------------------------------------------------------------------

    // Show/hide entries of a specific severity (complement to the old dropdown).
    void set_severity_visible(LogSeverity sev, bool visible);
    bool severity_visible(LogSeverity sev) const;

    // Copy text of all visible rows to a string (clipboard content).
    // Public so tests can verify without ImGui.
    std::string build_copy_text(const std::deque<LogEntry>& entries) const;

    // Format a single row as a tab-separated line.
    static std::string format_row(const LogEntry& e);

    // Text in the empty table: why there is nothing (no message received yet, or the
    // filters hide every one).
    static std::string empty_state_text(uint64_t             received,
                                        RosLogViewer::Source source = RosLogViewer::Source::Live);

    // The panel is on screen: the log of the open bag is read then.
    void note_shown() { shown_ = true; }
    bool take_shown() { return std::exchange(shown_, false); }

   private:
    // -----------------------------------------------------------------------
    // ImGui sub-components (SPECTRA_USE_IMGUI guard in .cpp)
    // -----------------------------------------------------------------------

    void draw_toolbar();
    void draw_counts();
    void draw_filter_bar();
    void draw_table(const std::deque<LogEntry>& entries);
    void draw_detail_pane(const LogEntry& e);
    void draw_status_bar(const std::deque<LogEntry>& entries);

    // Refresh display snapshot if enough time has passed.
    void maybe_refresh();

    // Copy text to clipboard (ImGui or fallback store).
    void set_clipboard(const std::string& text);

    // Wall-clock helper.
    static double wall_time_now();

    // Index of a severity in severity_pill_visible_ (Unset 0 … Fatal 5).
    static int pill_index(LogSeverity sev);

    // -----------------------------------------------------------------------
    // Members
    // -----------------------------------------------------------------------

    RosLogViewer& viewer_;
    std::string   title_{"Log Viewer"};

    // Display rate throttle (render thread only).
    double display_interval_s_{1.0 / 20.0};
    double last_refresh_time_s_{0.0};

    // The rows, with the number of each entry in the viewer's count; refresh() appends to
    // them, or makes them again when rebuild_ is set.
    std::deque<LogEntry>    cached_entries_;
    std::deque<uint64_t>    cached_numbers_;
    std::array<uint32_t, 6> severity_counts_{};   // of the rows, by pill_index()
    uint64_t                seen_{0};             // entries of the viewer looked at so far
    bool                    rebuild_{true};

    // Auto-scroll state.
    bool auto_scroll_{true};
    bool scroll_to_bottom_{false};

    // Selected row index into cached_entries_ (-1 = none).
    int selected_row_{-1};

    // Whether the detail pane is shown.
    bool show_detail_{true};

    // Filter UI state (mirrored from/to viewer filter).
    // We store local copies so we can edit them in text inputs.
    char node_filter_buf_[256]{};
    char regex_filter_buf_[256]{};
    int  severity_combo_idx_{0};   // kept for backward compat; pills take precedence

    // Per-severity pill visibility, by pill_index().
    bool severity_pill_visible_[6]{true, true, true, true, true, true};

    // This panel's filter, and its compiled regex.
    LogFilter  filter_;
    std::regex filter_re_;
    bool       filter_re_valid_{false};
    bool       filter_re_dirty_{true};

    // Pause: the entries when paused.
    bool     paused_{false};
    LogRange frozen_;

    // Clear: the receive count when cleared; older entries are hidden.
    uint64_t cleared_total_{0};

    bool shown_{false};

    // Seek callback.
    SeekCallback seek_cb_;

    // Last clipboard text (headless fallback for tests).
    std::string last_clipboard_text_;

    // Static list of severity combo labels (maps to LogSeverity values).
    static const char* const severity_labels_[];
    static const LogSeverity severity_values_[];
    static constexpr int     severity_count_ = 6;
};

}   // namespace spectra::adapters::ros2
