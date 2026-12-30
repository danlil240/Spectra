// log_browser_panel.hpp — browse recorded log files (ULog, MCAP, ...) and
// plot their fields.
//
// The panel keeps a list of open log files, each read through a
// logs::LogReader picked by a logs::LogReaderRegistry, and shows their fields
// as a searchable topic → field tree.  A field is plotted by dragging it onto
// any 2D axes (payload LOG_FIELD_DRAG_TYPE; the canvas drop target lives in
// ImGuiIntegration) or by double-clicking it, which plots into the axes
// returned by the AxesProvider (the active figure, created if needed).
//
// Plotted series keep timestamps in double precision (Series::x_offset), so
// boot-time and epoch timestamps both stay exact.
//
// Plugins can show a file in more depth (LogFileView, add_file_view()): the
// PX4 add-on shows a ULog with its flight modes, events, parameters and
// presets.

#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/live_objects.hpp"
#include "io/logs/log_reader.hpp"
#include "io/logs/log_reader_registry.hpp"
#include "ui/commands/dimension_ops.hpp"
#include "ui/logs/log_file_view.hpp"

namespace spectra
{
class Axes;
class AxesBase;
class Figure;
class UndoManager;
class LineSeries;
class Series;
struct DataBinding;
}   // namespace spectra

namespace spectra::ui::logs
{

// ImGui drag-and-drop payload type id used by field rows.
inline constexpr const char* LOG_FIELD_DRAG_TYPE = "SPECTRA_LOG_FIELD";

// Fixed-size payload passed through ImGui drag/drop.
struct LogFieldDragPayload
{
    uint32_t file_id     = 0;
    uint32_t field_index = 0;
};

// What bindings call the log at @p path (DataBinding::file): its full path, with '/'.
std::string log_source(const std::string& path);

class LogBrowserPanel
{
   public:
    // Axes to plot into when no target is given (double-click, or a drop on
    // the empty-app welcome screen).  May create a figure; nullptr if none.
    using AxesProvider = std::function<Axes*()>;
    // Asks the host to show a native "open file" dialog (File > Open Log...).
    using OpenDialogFn = std::function<void()>;
    // A new, empty figure titled `title`, made current; nullptr if none.
    using FigureFactory = std::function<Figure*(const std::string& title)>;
    // Asks the user where to save a file (`default_name` suggested) and returns
    // at once; `on_path` runs on a later frame, and not when cancelled.
    using SavePathFn = std::function<void(const std::string&                      default_name,
                                          std::function<void(const std::string&)> on_path)>;

    struct OpenFile
    {
        uint32_t    id = 0;
        std::string path;
        std::string name;     // file name without directories
        std::string source;   // its name in bindings: log_source(path)
        std::unique_ptr<spectra::logs::LogReader> reader;
        spectra::logs::LogFieldNode               tree;
        std::unique_ptr<LogFileView>              view;               // a plugin's, or null
        uint64_t                                  view_factory = 0;   // its add_file_view() id
        // Nodes with a field that matches the search text `matches_for`:
        // worked out when the text changes, not on every frame.
        std::string                                            matches_for;
        std::unordered_set<const spectra::logs::LogFieldNode*> matches;
    };

    LogBrowserPanel();
    ~LogBrowserPanel();
    LogBrowserPanel(const LogBrowserPanel&)            = delete;
    LogBrowserPanel& operator=(const LogBrowserPanel&) = delete;

    // ─── Wiring ──────────────────────────────────────────────────────────

    // Registry used to pick readers (not owned).  nullptr selects a private
    // registry with the built-in readers.
    void                                    set_registry(const spectra::logs::LogReaderRegistry* r);
    const spectra::logs::LogReaderRegistry& registry() const;

    void set_axes_provider(AxesProvider p) { axes_provider_ = std::move(p); }
    bool has_axes_provider() const { return static_cast<bool>(axes_provider_); }
    void set_open_dialog_callback(OpenDialogFn fn) { open_dialog_cb_ = std::move(fn); }
    void set_figure_factory(FigureFactory fn) { figure_factory_ = std::move(fn); }
    bool has_figure_factory() const { return static_cast<bool>(figure_factory_); }
    // Every figure there is, and making one of this window current (false: it holds it not).
    using FigureListFn = std::function<std::vector<Figure*>()>;
    using ShowFigureFn = std::function<bool(const Figure&)>;
    void set_figure_access(FigureListFn list, ShowFigureFn show)
    {
        figure_list_ = std::move(list);
        show_figure_ = std::move(show);
    }
    void set_save_path_callback(SavePathFn fn) { save_path_cb_ = std::move(fn); }
    // Runs `change` as one undo step named `label`, on the figure `figure`, else that of
    // `target`, else the current one.
    using EditFn = std::function<void(const Figure*                figure,
                                      const Axes*                  target,
                                      const std::string&           label,
                                      const std::function<void()>& change)>;
    void set_edit_recorder(EditFn fn) { edit_ = std::move(fn); }
    // Gives the curves of `axes` their third coordinate, called `label`, as an undo step, when
    // nothing uses the axes any more: 2D ones are replaced by 3D ones.  Calls `done` then.
    using RaiseFn = std::function<void(AxesBase&                         axes,
                                       std::vector<dimension_ops::Depth> depths,
                                       const std::string&                label,
                                       std::function<void()>             done)>;
    void set_raise(RaiseFn fn) { raise_ = std::move(fn); }
    // Opens the Shift in Time window for the curves of the file at `path`; `can`: whether
    // there are any.
    void set_shift_file(std::function<void(const std::string& path)> open,
                        std::function<bool(const std::string& path)> can)
    {
        shift_file_ = std::move(open);
        can_shift_  = std::move(can);
    }
    bool can_shift_in_time(uint32_t file_id) const;
    void shift_in_time(uint32_t file_id) const;

    // ─── Files ───────────────────────────────────────────────────────────

    // True if the registry has a reader for this file (by content or extension).
    bool can_open(const std::string& path) const;

    // Open (or re-open, replacing the old entry) a log file and show the
    // panel.  Returns false and sets status() on failure.
    bool open_file(const std::string& path);
    // True, with status() set, when there is no such file.
    bool report_missing(const std::string& path);
    void close_file(uint32_t file_id);
    // Reads a log that close_file() closed again, under the id it had (undo of Close).  False
    // when it was not closed, cannot be read, or has been opened again since.
    bool reopen_file(uint32_t file_id);

    enum class OpenState
    {
        Opened,
        Loading,   // on a worker thread: poll_loading() adds it when it is read
        Failed,    // status() says why
        Cancelled,
    };
    // Called by poll_loading() once a file that was Loading is Opened, Failed
    // or Cancelled.
    using LoadedFn = std::function<void(OpenState)>;

    // Like open_file(), but reads a large file on a worker thread when its
    // format allows that, one file at a time in the order of the calls.  A
    // file that is loading already is not read twice (`done` is dropped).
    OpenState open(const std::string& path, LoadedFn done = {});

    struct Loading
    {
        std::string name;   // file name without directories
        float       fraction = 0.0f;
    };
    // Whether `path` is being read or waits for its turn.
    bool is_loading(const std::string& path) const;
    // The file being read now, if any.
    std::optional<Loading> loading() const;
    // Stops reading that file; the ones behind it are read next.
    void cancel_loading();
    // Once per frame, on the UI thread: takes in a file that has been read.
    void poll_loading();
    // Files smaller than this are read at once.  Small: a compressed log holds
    // ten to twenty times its size.
    void     set_background_bytes(uint64_t bytes) { background_bytes_ = bytes; }
    uint64_t background_bytes() const { return background_bytes_; }

    const std::vector<OpenFile>& files() const { return files_; }
    const OpenFile*              find_file(uint32_t file_id) const;
    OpenFile*                    find_file(uint32_t file_id);

    // ─── Plotting ────────────────────────────────────────────────────────

    // Read a field and add it as a line series to `target` (or the
    // AxesProvider's axes when null).  Returns the new series, or nullptr
    // (with status() set) on failure.
    LineSeries* plot_field(uint32_t file_id, size_t field_index, Axes* target = nullptr);
    // The same for any field: a text becomes a strip of states.
    Series* plot_signal(uint32_t file_id, size_t field_index, Axes* target = nullptr);
    // Adds a line of a field over another one of the same file, in place of the time: a
    // track, a phase plot (read_xy_samples()).  `target` should have no curves over the time
    // (has_only_xy()).  Null (with status() set) on failure.
    LineSeries* plot_xy(uint32_t file_id, size_t x_field, size_t y_field, Axes* target = nullptr);
    // Whether a field on `ax` is a coordinate of its curves, no curve of its own: they are of
    // fields over each other.  plot_signal() on such a plot is plot_z().
    static bool takes_z(const AxesBase& ax);
    // Whether a curve of such a plot has none yet.
    static bool lacks_z(const AxesBase& ax);
    // Gives the curves of `ax` that have none the field as their z, which shows a 2D plot in
    // 3D (set_raise()): those of the field's topic, or when there are none all of its file.
    // Matched by time.  False (with status() set) when it cannot.
    bool plot_z(uint32_t file_id, size_t field_index, AxesBase& ax);
    // plot_signal() of a dropped field, as an undo step.
    Series* plot_payload(const LogFieldDragPayload& payload, Axes* target = nullptr);
    // `names` are the states of the numbers of the field that `binding`
    // (Series::data_binding()) names: calls them as an open log does.
    void name_states(const std::string& binding, std::vector<std::string>& names) const;

    // Plotted fields name their source in Series::data_binding(), so that a
    // layout finds them again: ulog://, and log:// for the other formats.
    // Fills `series`, a line, a scatter or states on `ax`, with the field that `binding`
    // names, of its file, else of the log opened last that has it.  Returns why it cannot.
    std::string fill_series(const DataBinding& binding, Axes& ax, Series& series) const;
    // That log, or null.
    const OpenFile* file_with(const DataBinding& binding) const;
    // The open log that a binding calls @p source: the file at that path, else one of that
    // name (a copy in another folder), or null.
    const OpenFile* file_named(const std::string& source) const;
    // Called when a log is opened (with its path) and when one is closed ("").
    using FilesChangedFn = std::function<void(const std::string& opened)>;
    void set_files_changed_callback(FilesChangedFn fn) { files_changed_ = std::move(fn); }

    // ─── File views (plugins) ────────────────────────────────────────────

    // Offers every file opened from now on, and those open now, to `factory`
    // (after the factories added before it).  Returns its id (never reused).
    uint64_t add_file_view(LogFileViewFactory factory);
    // Removes a factory and the views it made; their files show the plain
    // field tree again.
    void remove_file_view(uint64_t id);
    // The view of `file_id`, or null.
    LogFileView* file_view(uint32_t file_id) const;

    // For views: `target`, else the AxesProvider's axes (may create a figure);
    // null when there is none.
    Axes* axes_for(Axes* target = nullptr) const;
    // A new figure from the FigureFactory, or null.
    Figure* new_figure(const std::string& title) const;
    // What the user adds to a plot, as an undo step (see set_edit_recorder()).
    void edit(const Figure*                figure,
              const Axes*                  target,
              const std::string&           label,
              const std::function<void()>& change) const;
    // An undo step of a plotted field is about to change `figure`.
    void before_undo(Figure& figure);
    // For views that fill a figure later: whether figures() is wired, and every figure there
    // is.  A figure that is not listed has been destroyed or closed.
    bool                 can_list_figures() const { return static_cast<bool>(figure_list_); }
    std::vector<Figure*> figures() const;
    // Makes a listed figure current; false when this window does not hold it.
    bool show_figure(const Figure& figure) const;
    // Asks where to save a file (see SavePathFn).
    bool can_ask_save_path() const { return static_cast<bool>(save_path_cb_); }
    void ask_save_path(const std::string&                      default_name,
                       std::function<void(const std::string&)> on_path) const;

    // Once per frame with the figure on screen: lets the file views keep their
    // overlays on it current, and keeps tracks to scale.
    void update_figure(Figure& figure);

    // Last error or info line shown at the top of the panel.
    const std::string& status() const { return status_; }
    bool               status_is_error() const { return status_error_; }
    void               set_status(std::string msg, bool error);

    // ─── UI ──────────────────────────────────────────────────────────────

    bool is_visible() const { return visible_; }
    void set_visible(bool v) { visible_ = v; }

    // Field search text (case-insensitive substring of "topic/path").
    void set_filter(const std::string& text);
    // NUL-terminated; stays at this address (file views share the search box).
    const char* filter() const { return filter_buf_; }

    // Draw the panel window.  No-op when SPECTRA_USE_IMGUI is not defined.
    // `figure` is the one on screen (null on the welcome screen): CSV export
    // and seeking to a logged message act on it.
    void draw(Figure* figure = nullptr);

   private:
    struct ViewFactory
    {
        uint64_t           id = 0;
        LogFileViewFactory make;
    };

    // A file being read on a worker thread, or waiting for its turn.
    struct LoadJob;
    // What is kept of a closed log (see reopen_file()).
    struct ClosedFile;

    // open_file(), open() and adding what was read; with `closed`, the log is that one again.
    // `closed` is left as it is when opening fails.
    bool      open_file(const std::string& path, ClosedFile* closed);
    OpenState open(const std::string& path, LoadedFn done, ClosedFile* closed);
    void      add_file(const std::string&                        path,
                       std::unique_ptr<spectra::logs::LogReader> reader,
                       ClosedFile*                               closed);
    // Names `line`, `field` of the log `path`, by its file when `ax` shows the same field of
    // another log; that one too, unless the user named it.
    void name_by_file(Axes& ax, Series& line, const std::string& path, const std::string& field);
    void start_next_load();
    // Asks the factories, in order, for a view of `file` (one without a view).
    void make_view(OpenFile& file);
    void draw_file(OpenFile& file, bool filtering);
    // The file with a view to unfold now, the others folded: the one opened last, then that of
    // `figure` when another one comes on screen.  0: leave them as they are.
    uint32_t file_to_unfold(const Figure* figure);
    // Returns true if any leaf under `node` passes the filter.
    bool draw_node(const OpenFile& file, const spectra::logs::LogFieldNode& node, bool filtering);
    // Fills file.matches for the nodes under `node`; true if any matched.
    bool collect_matches(OpenFile& file, const spectra::logs::LogFieldNode& node) const;

    const spectra::logs::LogReaderRegistry*                   registry_ = nullptr;
    mutable std::unique_ptr<spectra::logs::LogReaderRegistry> own_registry_;

    std::vector<OpenFile> files_;
    uint32_t              next_file_id_ = 1;
    struct ClosedFile
    {
        uint32_t                                id = 0;
        std::string                             path;
        uint64_t                                view_factory = 0;   // that made `plots`
        std::unique_ptr<LogFileView::PlotState> plots;
    };
    std::vector<ClosedFile> closed_;   // lately, the newest last
    // The lines plotted here, to tell the fields of two logs apart.
    struct PlottedField
    {
        LivePtr<Series> line;
        std::string     path;
        std::string     field;
    };
    std::vector<PlottedField> plotted_;

    std::deque<std::unique_ptr<LoadJob>> loads_;   // the first one is being read
    uint64_t                             background_bytes_ = 1024u * 1024u;

    AxesProvider  axes_provider_;
    EditFn        edit_;
    RaiseFn       raise_;
    std::uint64_t raising_ = 0;   // AxesBase::instance_id() of axes that wait for raise_
    OpenDialogFn  open_dialog_cb_;
    FigureFactory figure_factory_;
    FigureListFn  figure_list_;
    ShowFigureFn  show_figure_;
    SavePathFn    save_path_cb_;

    std::function<void(const std::string& path)> shift_file_;
    std::function<bool(const std::string& path)> can_shift_;
    FilesChangedFn                               files_changed_;
    std::vector<ViewFactory>                     view_factories_;
    uint64_t                                     next_view_factory_ = 1;
    Figure* draw_figure_ = nullptr;   // draw()'s figure, only while it runs

    std::string status_;
    bool        status_error_    = false;
    size_t      hint_size_       = 0;   // of the add-on hint that ends status_
    bool        visible_         = false;
    char        filter_buf_[128] = {};
    uint32_t    pending_close_   = 0;   // file closed after the frame's draw
    // See file_to_unfold(): what it saw last, and what it answered.
    uint32_t      newest_file_   = 0;
    const Figure* front_figure_  = nullptr;
    uint32_t      unfolded_file_ = 0;
    uint32_t      unfold_now_    = 0;
};

// Runs `change`, which plots fields into `figure`, as one undo step named `label`.  `find`
// gives the figure when the step is undone, null when it is gone.
void edit_plots(UndoManager&                 undo,
                LogBrowserPanel&             panel,
                Figure&                      figure,
                std::function<Figure*()>     find,
                const std::string&           label,
                const std::function<void()>& change);
// The part of that step that calls LogBrowserPanel::before_undo(): pushed last into a group,
// so that it is undone first.
void push_before_undo(UndoManager& undo, LogBrowserPanel& panel, std::function<Figure*()> find);

}   // namespace spectra::ui::logs
