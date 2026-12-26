#pragma once

// ULogFilePanel — ImGui panel for browsing one PX4 ULog: its topics (with
// message counts and rates, filtered by topic or field), metadata, info keys,
// parameters and logged messages.  Fields are dragged onto a plot (payload
// PX4_FIELD_DRAG_TYPE) or double-clicked (the field callback).  Used by
// spectra-px4 and by the main app's log browser.

#include "adapters/px4/logs/px4_events.hpp"
#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_log_helpers.hpp"
#include "adapters/px4/logs/px4_ulog.hpp"

#include <ui/panel/panel_detach_controller.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace spectra
{
class WindowManager;
}

namespace spectra::px4
{

// ---------------------------------------------------------------------------
// ULogFilePanel
// ---------------------------------------------------------------------------

class ULogFilePanel
{
   public:
    // `topics` lists the topic tree (the log's fields, with its derived signals).
    ULogFilePanel(const ULogReader& reader, const Px4TopicLister& topics);

    ~ULogFilePanel();

    ULogFilePanel(const ULogFilePanel&)            = delete;
    ULogFilePanel& operator=(const ULogFilePanel&) = delete;

    // Set callback for when a field is double-clicked, activated with Enter or
    // added from its context menu (add to plot).
    // `field` is the full field path ("q[2]", "pos.x"); array_idx is -1.
    // `log_id` is 0 for the primary log, 1 for the comparison log.
    // `new_subplot`: Shift was held, or the menu's "Add to New Subplot" was picked.
    using FieldCallback = std::function<void(const std::string& topic,
                                             const std::string& field,
                                             int                array_idx,
                                             uint8_t            multi_id,
                                             uint8_t            log_id,
                                             bool               new_subplot)>;
    void set_field_callback(FieldCallback cb) { field_cb_ = std::move(cb); }
    // The host can put a field into a subplot of its own: the field menu then
    // offers "Add to New Subplot".
    void set_new_subplot_supported(bool on) { new_subplot_supported_ = on; }

    // Set callback for file open requests.
    using FileCallback = std::function<void(const std::string& path)>;
    void set_file_callback(FileCallback cb) { file_cb_ = std::move(cb); }

    // The comparison log shown as a second root of the topic tree (a null
    // reader removes it).  `topics` lists its topics and fields; both must
    // outlive the panel or be cleared first.  `name` is the file name.
    void set_comparison(const ULogReader* reader, const Px4TopicLister* topics, std::string name)
    {
        comparison_reader_ = reader;
        comparison_mgr_    = reader ? topics : nullptr;
        comparison_name_   = std::move(name);
    }
    // File name of the primary log, shown as the first root while a
    // comparison log is open.
    void set_primary_name(std::string name) { primary_name_ = std::move(name); }
    // A host with a search box of its own (the main app's Log Browser): the
    // topic tree follows `text` (which must outlive the panel or be reset to
    // null) and draws no filter box of its own.
    void set_external_filter(const char* text) { external_filter_ = text; }
    // Why the last open failed, shown while no log is loaded; empty clears it.
    void               set_load_error(std::string text) { load_error_ = std::move(text); }
    const std::string& load_error() const { return load_error_; }

    // Called with the log time (seconds) of a clicked Messages row that has a
    // timestamp; the shell brings it into view on its plots, and with `zoom` (a
    // double-click) shows the seconds around it.
    using SeekCallback = std::function<void(double t, bool zoom)>;
    void set_seek_callback(SeekCallback cb) { seek_cb_ = std::move(cb); }
    // Seconds subtracted from the times in the Messages tab (the plots' time
    // origin).  The seek callback still receives the logged boot time.
    // `time_of_day`: what is left then is a time of day.
    void set_time_offset(double seconds, bool time_of_day)
    {
        time_offset_s_ = seconds;
        time_of_day_   = time_of_day;
    }
    double time_offset() const { return time_offset_s_; }

    // The Parameters table's filters (non-default / changed / differences /
    // name text); the visible rows follow them.
    const ParamFilter& parameter_filter() const { return param_filter_; }
    void               set_parameter_filter(const ParamFilter& f) { param_filter_ = f; }

    // Rows of the Parameters table as last built (one per reader.parameters()).
    const std::vector<ParamRow>& parameter_rows() const { return param_rows_; }

    // Writes the parameters the table currently shows (its filters and sort
    // applied; file order when the table was never drawn) as a QGroundControl
    // .params file.  False and a message in
    // `error` when the file cannot be written.
    bool export_shown_parameters(const std::string& path, std::string& error);

    // Row order of the Parameters table as last drawn: indices into
    // reader.parameters(), following the table's click-to-sort state.
    const std::vector<size_t>& parameter_row_order() const { return param_order_; }

    /// Draw the panel — handles ImGui Begin/End and controller state.
    void draw(bool* p_open = nullptr);

    // The tabs (Topics, Messages, Parameters, Info) without a window or
    // the Open... header, for a host that embeds the panel in its own window.
    void draw_tabs();

    // Written into the drag payloads of field rows (Px4FieldDragPayload::source_id).
    void set_drag_source_id(uint32_t id) { drag_source_id_ = id; }

    /// Process deferred OS window create/destroy.
    void process_pending() { detach_ctrl_.process_pending(); }

    /// Wire WindowManager for OS-level panel tearoff.
    void set_window_manager(spectra::WindowManager* wm) { detach_ctrl_.set_window_manager(wm); }

    /// Access the detach controller.
    spectra::PanelDetachController&       detach_controller() { return detach_ctrl_; }
    const spectra::PanelDetachController& detach_controller() const { return detach_ctrl_; }

    // Convenience forwarders.
    const std::string& title() const { return detach_ctrl_.title(); }
    void               set_dock_id(uint32_t id) { detach_ctrl_.set_dock_id(id); }
    bool               is_detached() const { return detach_ctrl_.is_detached(); }
    void               detach() { detach_ctrl_.detach(); }
    void               attach() { detach_ctrl_.attach(); }

   private:
    void draw_content();
    void draw_context_menu();
    void draw_file_header();
    void draw_metadata();
    void draw_topic_tree();
    // One row of the topic tree, built once per log: listing the fields of every topic is too
    // slow to do in each frame while a filter is set.
    struct TopicRow
    {
        std::string              key;   // "name" or "name[N]"
        std::string              topic;
        uint8_t                  multi_id{0};
        std::string              label;
        std::vector<std::string> fields;
        size_t                   samples{0};   // 0: declared in the log but never logged
    };
    struct TopicRows
    {
        const Px4TopicLister* mgr{nullptr};
        uint64_t              generation{static_cast<uint64_t>(-1)};
        std::vector<TopicRow> rows;
        // What `filter` leaves of each row.
        std::string             filter;
        std::vector<TopicMatch> matches;
    };
    const std::vector<TopicRow>& topic_rows(const ULogReader&     reader,
                                            const Px4TopicLister& mgr,
                                            uint8_t               log_id);

    // Topics of one log; returns true when at least one passed the filter.
    bool draw_log_topics(const ULogReader&     reader,
                         const Px4TopicLister& mgr,
                         uint8_t               log_id,
                         const std::string&    filter);
    void draw_info_table();
    void draw_params_table();
    // Refreshes param_rows_ when the log, the comparison log or the filters
    // changed; true when the visible row order must be rebuilt.
    bool        refresh_param_rows();
    void        draw_log_messages();
    void        draw_wrapped_messages();   // for a narrow panel
    void        draw_message_actions(const ULogLogMessage& log, const char* tooltip);
    std::string message_time_text(const ULogLogMessage& log) const;

    spectra::PanelDetachController detach_ctrl_;

    // Track docked state for undock-transition detection.
    bool was_docked_{true};

    const ULogReader&     reader_;
    const Px4TopicLister* topics_;
    uint32_t              drag_source_id_{0};

    const ULogReader*     comparison_reader_{nullptr};
    const Px4TopicLister* comparison_mgr_{nullptr};
    std::string           comparison_name_;
    std::string           primary_name_;
    std::string           load_error_;
    const char*           external_filter_{nullptr};

    // Hover text of the field row under the mouse, computed once per field (QA S7-09).
    struct FieldHover
    {
        uint64_t    generation{static_cast<uint64_t>(-1)};
        uint8_t     log_id{0};
        std::string key;   // "topic[N].path"
        std::string text;
    };
    FieldHover         field_hover_;
    const std::string& field_hover_text(const ULogReader&     reader,
                                        const Px4TopicLister& mgr,
                                        uint8_t               log_id,
                                        const std::string&    topic,
                                        uint8_t               multi_id,
                                        const std::string&    path);

    // Topic tree filter.
    char topic_filter_buf_[128]{};
    // Topics without a single sample ("(0)") are hidden unless asked for.
    bool      show_empty_topics_{false};
    size_t    hidden_empty_topics_{0};   // counted by the last draw_topic_tree()
    TopicRows topic_rows_[2];            // primary, comparison log

    // Messages tab: what it lists, read once per log.
    Px4Messages        messages_;
    uint64_t           messages_of_{static_cast<uint64_t>(-1)};   // generation
    const Px4Messages& messages();
    // The filters, and the rows that pass them.
    LogSeverityFilter   log_severity_{LogSeverityFilter::All};
    char                log_text_buf_[96]{};
    std::vector<size_t> log_rows_;
    uint64_t            log_rows_generation_{static_cast<uint64_t>(-1)};
    size_t              log_rows_total_{0};
    LogSeverityFilter   log_rows_severity_{LogSeverityFilter::All};
    std::string         log_rows_text_;
    // Where each row ends in a narrow panel, whose texts wrap, and the width
    // and font size this is for.
    std::vector<float>      log_row_ends_;
    std::pair<float, float> log_row_ends_for_{0.0f, 0.0f};

    // Cached Parameters-table row order (indices into reader_.parameters()),
    // rebuilt when the table's sort specs change or the reader loads a file
    // (tracked by ULogReader::generation(), so re-opening the same path after
    // the file changed re-sorts too).
    std::vector<size_t>       param_order_;
    uint64_t                  param_order_generation_{static_cast<uint64_t>(-1)};
    std::vector<ParamSortKey> param_sort_;   // as the table's headers were clicked

    // Row model of the table (defaults, changes, comparison values) and the
    // state it was built for.
    std::vector<ParamRow> param_rows_;
    uint64_t              param_rows_generation_{static_cast<uint64_t>(-1)};
    const ULogReader*     param_rows_other_{nullptr};
    uint64_t              param_rows_other_generation_{static_cast<uint64_t>(-1)};
    ParamFilter           param_filter_;
    ParamFilter           param_filter_applied_;
    // Texts of the Info tab, for the log of this generation.
    std::optional<uint64_t> metadata_of_;
    std::string             release_text_;
    std::string             airframe_text_;
    std::string             utc_start_text_;
    char                    param_text_buf_[96]{};
    std::string             param_export_status_;
    std::string             param_export_dir_;
    // Set by the save dialog, which may outlive this panel.
    std::shared_ptr<std::string> param_export_chosen_ = std::make_shared<std::string>();

    FieldCallback field_cb_;
    bool          new_subplot_supported_{false};
    FileCallback  file_cb_;
    SeekCallback  seek_cb_;
    double        time_offset_s_{0.0};
    bool          time_of_day_{false};
};

}   // namespace spectra::px4
