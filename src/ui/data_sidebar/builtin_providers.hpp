// builtin_providers.hpp — Data sidebar adapters for the built-in sources.
//
//   LogFileProvider  — files open in the Log Browser (ULog, MCAP, ...)
//   TopicProvider    — live topics (UDP / plugin bridges, Python publishers)
//                      and plugin data sources from the Topics panel
//   CsvProvider      — CSV / TSV files loaded through File > Load CSV or drop
//
// Each is a thin wrapper: the panels keep owning the data and stay usable as
// the sidebar's "details" windows.

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ipc/message.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/data/csv_watch.hpp"
#include "ui/data_sidebar/data_provider.hpp"

namespace spectra
{
class Figure;
class FigureManager;
class UlogBindingProvider;
class UndoManager;
}   // namespace spectra

namespace spectra::ui::logs
{
class LogBrowserPanel;
}
namespace spectra::ui::topics
{
class TopicsPanel;
}

namespace spectra::ui::data_sidebar
{

class DataSidebarModel;

// Opens a file the way File > Open does.
using OpenFileFn = std::function<void(const std::string& path)>;

// Files of an opened workspace that are not read yet (DataSource::NotLoaded).
class UnloadedFiles
{
   public:
    explicit UnloadedFiles(OpenFileFn open) : open_(std::move(open)) {}

    void add(const std::string& path);
    void remove(const std::string& path);
    // The source of a file: false when @p key is none of these.
    bool open(uint64_t key) const;
    bool close(uint64_t key);
    // Its path, "" when @p key is none of these.
    std::string path_of(uint64_t key) const;

    void                            list_sources(std::vector<DataSource>& out) const;
    const std::vector<std::string>& paths() const { return paths_; }

   private:
    std::vector<std::string> paths_;
    OpenFileFn               open_;
};

// ─── Log files ──────────────────────────────────────────────────────────────

class LogFileProvider final : public DataProvider
{
   public:
    // `open_dialog` shows the host's "Open Log" file dialog (may be empty).
    explicit LogFileProvider(logs::LogBrowserPanel* panel,
                             std::function<void()>  open_dialog = {},
                             OpenFileFn             open_file   = {})
        : panel_(panel), open_dialog_(std::move(open_dialog)), unloaded_(std::move(open_file))
    {
    }
    // `replace_file` asks for the log that takes the place of one; `shown_figure` is the
    // one on screen; `ulog` reads the ULog fields (may give null).  Each may be empty.
    void set_plot_hooks(OpenFileFn                            replace_file,
                        std::function<Figure*()>              shown_figure,
                        std::function<UlogBindingProvider*()> ulog)
    {
        replace_file_ = std::move(replace_file);
        shown_figure_ = std::move(shown_figure);
        ulog_         = std::move(ulog);
    }

    std::string_view id() const override { return "logs"; }
    std::string_view title() const override { return "Log files"; }
    Icon             icon() const override { return Icon::FolderOpen; }

    void        list_sources(std::vector<DataSource>& out) override;
    PlotResult  plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t) override;
    DragPayload drag_payload(uint64_t source_key, uint64_t field_key) const override;
    bool        can_plot_xy(uint64_t source_key, uint64_t x_field, uint64_t y_field) const override;
    bool        fits_xy(const Axes& axes) const override;
    PlotResult  plot_xy(uint64_t          source_key,
                        uint64_t          x_field,
                        uint64_t          y_field,
                        const PlotTarget& t) override;
    bool        supports_close() const override { return true; }
    bool        close_source(uint64_t source_key) override;
    // Reads the file again.
    bool supports_reopen() const override { return true; }
    bool reopen_source(uint64_t source_key) override;

    bool        supports_replace() const override { return static_cast<bool>(replace_file_); }
    void        replace_source(uint64_t source_key) override;
    bool        supports_add_to_plots() const override { return static_cast<bool>(shown_figure_); }
    bool        can_add_to_plots(uint64_t source_key) const override;
    std::string add_to_plots(uint64_t source_key) override;
    std::vector<std::pair<uint64_t, uint64_t>> same_fields(uint64_t source_key,
                                                           uint64_t field_key) const override;

    std::string open_label() const override { return open_dialog_ ? "Open Log..." : ""; }
    void        open() override;
    void        list_files(std::vector<std::string>& out) const override;
    std::string source_path(uint64_t source_key) const override;
    bool        add_unloaded(const std::string& path) override;
    bool        set_source_running(uint64_t source_key, bool run) override;
    std::string details_label() const override { return "Show Log Browser"; }
    void        open_details() override;
    std::string empty_hint() const override;

   private:
    logs::LogBrowserPanel*                panel_ = nullptr;
    std::function<void()>                 open_dialog_;
    UnloadedFiles                         unloaded_;
    OpenFileFn                            replace_file_;
    std::function<Figure*()>              shown_figure_;
    std::function<UlogBindingProvider*()> ulog_;
};

// ─── Live topics ────────────────────────────────────────────────────────────

class TopicProvider final : public DataProvider
{
   public:
    explicit TopicProvider(topics::TopicsPanel* panel) : panel_(panel) {}

    std::string_view id() const override { return "topics"; }
    std::string_view title() const override { return "Live topics"; }
    Icon             icon() const override { return Icon::Broadcast; }

    void        list_sources(std::vector<DataSource>& out) override;
    PlotResult  plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t) override;
    DragPayload drag_payload(uint64_t source_key, uint64_t field_key) const override;
    bool        plots_at_once() const override;
    bool        set_source_running(uint64_t source_key, bool run) override;

    std::string details_label() const override { return "Show Topics Panel"; }
    void        open_details() override;
    std::string empty_hint() const override;

    // Source key of the "Topics" source that holds topics no plugin source owns.
    static constexpr uint64_t PUBLISHED_SOURCE_KEY = 0;

    // Key used for a topic / plugin-source name (stable across refreshes).
    static uint64_t key_for(const std::string& name);

   private:
    topics::TopicsPanel*                              panel_ = nullptr;
    std::unordered_map<uint64_t, ipc::TopicInfoEntry> topics_by_key_;
    std::unordered_map<uint64_t, std::string>         source_names_;
};

// ─── Table files ────────────────────────────────────────────────────────────

// Following the files, when the app can (see CsvFollowHost).
struct CsvFollowing
{
    std::function<bool()>                                     available{};
    std::function<bool(const std::string& path)>              is_followed{};
    std::function<void(const std::string& path, bool follow)> follow{};
};

class CsvProvider final : public DataProvider
{
   public:
    struct File
    {
        uint64_t                       id = 0;
        std::string                    path;
        std::string                    name;   // file name without directories
        std::shared_ptr<const CsvData> data;
        int                            x_col = -1;   // column on x, -1 for the row number
        std::string                    size_text;    // of the file: "12.3 MB"
        // The file on disk when it was added, to see that it changed since.
        std::uintmax_t                  bytes = 0;
        std::filesystem::file_time_type written{};
        // Curves may still show what an earlier version of the file had.
        bool outdated = false;
        // `data` when it was read another way than the rows that come in: they are
        // put below it as they are read here.
        std::shared_ptr<CsvData> own{};
    };

    // `open_dialog` shows the host's CSV file dialog (may be empty).
    // `replace_file` asks for the file that takes the place of one, `reload_file` reads
    // one again for its curves too (may be empty).
    explicit CsvProvider(std::function<void()> open_dialog  = {},
                         OpenFileFn            open_file    = {},
                         OpenFileFn            replace_file = {},
                         OpenFileFn            reload_file  = {},
                         CsvFollowing          following    = {})
        : open_dialog_(std::move(open_dialog)), unloaded_(std::move(open_file)),
          replace_file_(std::move(replace_file)), reload_file_(std::move(reload_file)),
          following_(std::move(following))
    {
    }

    std::string_view id() const override { return "csv"; }
    std::string_view title() const override { return "Table files"; }
    Icon             icon() const override { return Icon::FileText; }

    void        list_sources(std::vector<DataSource>& out) override;
    PlotResult  plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t) override;
    std::string field_binding(uint64_t source_key, uint64_t field_key) const override;
    bool        supports_close() const override { return true; }
    bool        close_source(uint64_t source_key) override;
    void        list_files(std::vector<std::string>& out) const override;
    std::string source_path(uint64_t source_key) const override;
    bool        add_unloaded(const std::string& path) override;
    bool        set_source_running(uint64_t source_key, bool run) override;
    bool        supports_replace() const override { return static_cast<bool>(replace_file_); }
    void        replace_source(uint64_t source_key) override;
    bool        supports_reload(uint64_t source_key) const override;
    void        reload_source(uint64_t source_key) override;
    bool        supports_follow(uint64_t source_key) const override;
    bool        is_followed(uint64_t source_key) const override;
    void        follow_source(uint64_t source_key, bool on) override;
    // Take a file that is not read yet off the list.
    bool forget(const std::string& path);
    // Bring back a file close_source() closed, with its id and x column
    // (undo of Close).  False when it was not closed, or when the same path
    // has been opened again since.
    bool supports_reopen() const override { return true; }
    bool reopen_source(uint64_t source_key) override;

    std::string open_label() const override { return open_dialog_ ? "Open Table..." : ""; }
    void        open() override;
    std::string empty_hint() const override;

    // Add (or replace, by path and table) a parsed file.  Files with a parse error
    // are ignored.  Returns the file id, 0 if ignored.
    uint64_t add_file(const std::string& path, CsvData data);
    // Same, sharing the parsed data with the caller (the Column Picker) so a
    // large file is held in memory once.
    uint64_t add_file(const std::string& path, std::shared_ptr<const CsvData> data);
    // Same for a file that takes the place of `like`: the x that was computed for that
    // one is computed for it too, and it is plotted against the column of that name.
    uint64_t add_file_like(uint64_t                       like,
                           const std::string&             path,
                           std::shared_ptr<const CsvData> data);
    // Parse and add a file from disk.
    uint64_t open_file(const std::string& path);

    const std::vector<File>& files() const { return files_; }

    // Default column plotted on x for a newly added file: the first column,
    // unless it is the only one.
    static int x_column(const CsvData& data);

    // Unlike close_source() without a way back: nothing was done with it.
    void remove_file(uint64_t id);
    // The same file read another way (csv_with_date_order()): its entry stays.
    void replace_data(const std::string& path, std::shared_ptr<const CsvData> data);

    // The rows of the file at `path` as it is being written: all in `data`, of which
    // `rows` are new (null: all of them).  `stamp`: the version that they are of.
    void take_rows(const std::string&             path,
                   std::shared_ptr<const CsvData> data,
                   const CsvData*                 rows,
                   const CsvFileStamp&            stamp);

    // What a file is called in the list: "run1.csv", "book.xlsx: Sheet 2".
    std::string title(const File& file) const;
    // The loaded file at `path`, null when it is not loaded.
    const File* file_at(const std::string& path) const;
    // Id of the loaded file at `path`, 0 when it is not loaded.  Each table of a file
    // with several (CsvOptions::table) has its own; without `table` the first is meant.
    uint64_t file_id(const std::string& path, const std::string* table = nullptr) const;
    // The contents of the loaded file at `path`, null when it is not loaded.
    std::shared_ptr<const CsvData> file_data(const std::string& path) const;
    // True when the file at `path` was loaded and has changed since, or was
    // loaded again without curves_reloaded(): its curves are of another one.
    bool curves_outdated(const std::string& path) const;
    void curves_reloaded(const std::string& path);
    // Plot the file's columns against `column` from now on (-1: the row
    // number), e.g. the X chosen in the Column Picker or "Use as X".  False
    // for an unknown file or a column that cannot be plotted.
    bool set_x_column(uint64_t file, int column);
    // Column the file is plotted against (-1: the row number, or unknown file).
    int file_x_column(uint64_t file) const;

   private:
    static bool changed_on_disk(const File& file);
    // The entry of the same table of the file.
    std::vector<File>::iterator find_table(const std::string& path, const CsvData& data);
    const File*                 loaded(uint64_t source_key) const;

    std::vector<File>     files_;
    std::vector<File>     closed_;   // kept for reopen_source()
    uint64_t              next_id_ = 1;
    std::function<void()> open_dialog_;
    UnloadedFiles         unloaded_;
    OpenFileFn            replace_file_;
    OpenFileFn            reload_file_;
    CsvFollowing          following_;
};

// Hooks the host supplies to install_builtin_providers().
struct BuiltinProviderHooks
{
    logs::LogBrowserPanel* log_panel    = nullptr;
    topics::TopicsPanel*   topics_panel = nullptr;
    std::function<void()>  open_log_dialog;
    std::function<void()>  open_csv_dialog;
    OpenFileFn             open_file;
    OpenFileFn             replace_csv_file;   // asks for another file in place of this one
    OpenFileFn             reload_csv_file;    // reads it again, for its curves too
    CsvFollowing           follow_csv_file;
    OpenFileFn             replace_log_file;
    // For the fields of a log next to those of others: LogFileProvider::set_plot_hooks().
    std::function<Figure*()>              shown_figure;
    std::function<UlogBindingProvider*()> ulog_provider;
};

// Register the providers above (CSV always; logs / topics when their panel is
// given) in sidebar order: logs, CSV, topics.  Returns the CSV provider so the
// host can feed it files loaded elsewhere.
CsvProvider* install_builtin_providers(DataSidebarModel& model, const BuiltinProviderHooks& hooks);

// Plot target for a window: its active figure's first axes (the figure and a
// 1x1 subplot are created when missing, as the "New plot" undo step when
// `undo` is set), with that figure's id and the axes index for topic
// subscriptions.  Used as every window's TargetFn.  `preferred` (the plot
// clicked last) is taken instead of the first when it is one of that figure's.
PlotTarget active_figure_target(FigureManager& figures,
                                UndoManager*   undo,
                                const Axes*    preferred = nullptr);

}   // namespace spectra::ui::data_sidebar
