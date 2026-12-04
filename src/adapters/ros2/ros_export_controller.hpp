#pragma once

// RosExportController — plot data export and bag recording for the spectra-ros shell.
//
// One object ties three backends to the shell:
//   - RosCsvExport        "Export CSV..."          (file, never an OS dialog)
//   - RosClipboardExport  "Copy as TSV" / Ctrl+C
//   - BagRecorder         "Record Bag..."          (live mode only)
//
// The series come from the shell's SubplotManager (the plots on screen), not from
// RosPlotManager.  Paths are typed into in-app dialogs, like the session dialogs,
// so no OS file dialog opens, with or without SPECTRA_NO_NATIVE_DIALOGS.  For
// automation the commands registered here have "quick" variants that write to an
// automatic path (see default_export_dir()), and export_csv() takes an explicit path.
//
// Threading: everything except the recorder runs on the render thread.  The
// recorder's disk writes run on its own writer thread (see bag_recorder.hpp).

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "bag_recorder.hpp"
#include "ros_clipboard_export.hpp"
#include "ros_csv_export.hpp"

namespace spectra
{
class CommandRegistry;
}

namespace spectra::adapters::ros2
{

class SubplotManager;
class TopicDiscovery;

// Which plots an export covers.
enum class ExportScope
{
    Target,   // the selected plot, or every plot when none is selected
    All,      // every plot
};

// Result of one export / copy.
struct ExportOutcome
{
    bool        ok{false};
    std::string error;   // set when !ok
    std::string path;    // file written (CSV)
    std::size_t rows{0};
    std::size_t columns{0};   // including the three timestamp columns
    std::size_t series{0};    // series exported
    std::size_t skipped{0};   // plots left out (custom X axis)

    // One line for a toast.
    std::string message() const;
};

// Live recorder numbers for the toolbar.
struct RecordStatus
{
    bool                     recording{false};
    double                   elapsed_s{0.0};
    uint64_t                 messages{0};
    uint64_t                 bytes{0};
    uint64_t                 dropped{0};   // queue overflow + failed writes
    std::size_t              queued{0};
    std::string              path;
    std::vector<std::string> topics;
};

class RosExportController
{
   public:
    // True when the build can record bags (SPECTRA_ROS2_BAG).
    static constexpr bool recording_supported()
    {
#ifdef SPECTRA_ROS2_BAG
        return true;
#else
        return false;
#endif
    }

    RosExportController();
    ~RosExportController();

    RosExportController(const RosExportController&)            = delete;
    RosExportController& operator=(const RosExportController&) = delete;

    // ---------- wiring (all pointers must outlive the controller or unbind()) ------------

    // Point at the plots and the ROS graph.  `node` may be null (no recording).
    void bind(SubplotManager* subplots, rclcpp::Node::SharedPtr node, TopicDiscovery* discovery);

    // Stop any recording and forget the plots.  Call before the plots are destroyed.
    void unbind();

    // Slots (1-based) an ExportScope::Target export covers.  Default: every plot.
    void set_target_slots_provider(std::function<std::vector<int>()> fn)
    {
        target_slots_ = std::move(fn);
    }

    // Receives one-line messages for a toast (second argument: true for an error).
    void set_status_sink(std::function<void(const std::string&, bool)> fn)
    {
        status_ = std::move(fn);
    }

    // True while a bag is open: recording is live-only.
    void set_bag_open_probe(std::function<bool()> fn) { bag_open_ = std::move(fn); }

    // Register the export / record commands.  Ids:
    //   ros.export.csv, ros.export.csv_all            open the path dialog
    //   ros.export.csv_quick, ros.export.csv_all_quick  write to an automatic path
    //   ros.export.copy_tsv, ros.export.copy_tsv_all  copy to the clipboard
    //   ros.record.toggle                              dialog / stop
    //   ros.record.quick                               start with plotted topics / stop
    void register_commands(spectra::CommandRegistry& registry);

    // ---------- CSV / TSV ---------------------------------------------------------------

    // Series of the plots in `scope`, as the exporters want them.  Plots with a custom X
    // axis are left out (their X is not time) and counted in `skipped`.
    std::vector<RosCsvExport::SeriesData> collect_series(ExportScope  scope,
                                                         std::size_t* skipped = nullptr) const;

    // Write `scope` to `path` as CSV (parent directories are created).
    ExportOutcome export_csv(const std::string& path, ExportScope scope);

    // Same for series the caller collected.
    ExportOutcome export_csv_series(const std::vector<RosCsvExport::SeriesData>& series,
                                    const std::string&                           path,
                                    double time_origin_s = 0.0);

    // TSV text of `scope`; empty with an error in `error` when there is no data.
    std::string tsv_text(ExportScope scope, std::string* error = nullptr);

    // Put the TSV of `scope` on the clipboard.
    ExportOutcome copy_tsv(ExportScope scope);

    // Path of the last CSV written.
    const std::string& last_export_path() const { return last_export_path_; }

    // Directory for automatic paths: $SPECTRA_ROS_EXPORT_DIR, else the temp directory.
    static std::string default_export_dir();

    // "<dir>/<prefix>_YYYYmmdd_HHMMSS<ext>" in local time; `when` 0 means now.
    static std::string make_export_path(const std::string& dir,
                                        const std::string& prefix,
                                        const std::string& ext,
                                        std::time_t        when = 0);

    // Column name of a series; repeated names get " (plot N)".
    static std::string unique_column_name(const std::string&              topic,
                                          const std::string&              field_path,
                                          int                             slot,
                                          const std::vector<std::string>& taken);
    // Same, for a name that is ready to use (a computed series).
    static std::string unique_column_name(const std::string&              base,
                                          int                             slot,
                                          const std::vector<std::string>& taken);

    // ---------- bag recording -----------------------------------------------------------

    // Topics shown in the plots, in plot order, without repeats.
    std::vector<std::string> plotted_topics() const;

    // Start recording `topics` to `bag_path` (a .db3 file name, like the recorder takes).
    // Fails with a message in `error` when a bag is open, a recording runs, or the
    // recorder cannot start.
    bool start_recording(const std::string&              bag_path,
                         const std::vector<std::string>& topics,
                         std::string&                    error);

    // Stop and flush.  Returns a one-line summary (messages, bytes, dropped).
    std::string stop_recording();

    bool         recording() const;
    RecordStatus record_status() const;

    // The recorder itself, for tuning (queue bounds, split limits).  Null before bind().
    BagRecorder* recorder() const { return recorder_.get(); }

    // ---------- dialogs (render thread, inside an ImGui frame) ---------------------------

    void open_csv_dialog(ExportScope scope);
    void open_record_dialog();
    bool csv_dialog_open() const { return csv_dialog_open_; }
    bool record_dialog_open() const { return record_dialog_open_; }

    // Draw whichever dialogs are open.  No-op without ImGui.
    void draw_dialogs();

    // Button text for the toolbar, e.g. "REC 0:12  340 msgs  3 dropped"; empty when idle.
    std::string record_chip_text() const;

    // Start a recording of the plotted topics at an automatic path, or stop the running one.
    void toggle_recording_quick();

    // Dialog entry for Record: stops a running recording, otherwise opens the dialog.
    void toggle_recording_dialog();

   private:
    void   notify(const std::string& msg, bool error) const;
    double time_origin() const;

    SubplotManager*         subplots_{nullptr};
    rclcpp::Node::SharedPtr node_;
    TopicDiscovery*         discovery_{nullptr};

    std::function<std::vector<int>()>             target_slots_;
    std::function<void(const std::string&, bool)> status_;
    std::function<bool()>                         bag_open_;

    RosCsvExport       csv_;
    RosClipboardExport clip_;

    std::unique_ptr<BagRecorder> recorder_;
    std::string                  last_export_path_;

    // CSV dialog.
    bool        csv_dialog_open_{false};
    ExportScope csv_dialog_scope_{ExportScope::Target};
    std::string csv_path_;
    std::string csv_error_;

    // Record dialog.
    bool                                      record_dialog_open_{false};
    std::string                               record_dir_;
    std::vector<std::pair<std::string, bool>> record_topics_;   // (topic, selected)
    bool                                      record_all_topics_{false};
    std::string                               record_error_;
};

}   // namespace spectra::adapters::ros2
