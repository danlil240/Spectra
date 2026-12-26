#pragma once

// csv_export_dialog.hpp — options for File > Export > CSV Data (file.export_csv):
// visible x-range or that between the cursors only, one shared x column, selected series only; then
// Copy (clipboard, tab-separated) or Export... (a .csv file).

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <functional>
    #include <optional>
    #include <string>
    #include <vector>

    #include "ui/data/clipboard_export.hpp"
    #include "ui/data/series_statistics.hpp"

namespace spectra
{

class Axes;
class Figure;
class Series;

namespace ui
{
class ToastQueue;
}

class CsvExportDialog
{
   public:
    struct Host
    {
        /// File name (no extension) suggested in the save dialog.
        std::function<std::string()> default_stem;
        /// Folder the save dialog starts in.
        std::function<std::string()> start_dir;
        /// Called with the written path (remember the folder).
        std::function<void(const std::string&)> on_exported;
        /// True for a CSV file that is plotted: it is not written over.
        std::function<bool(const std::string&)> is_plotted_file;
        /// Series selected in the window right now (may be empty).
        std::function<std::vector<const Series*>()> selected_series;
        /// The range between the cursors A and B of the figure in the window, if any.
        std::function<std::optional<CursorRange>()> cursor_range;
    };
    void set_host(Host host) { host_ = std::move(host); }
    void set_toasts(ui::ToastQueue* toasts) { toasts_ = toasts; }

    /// Open for `figure`; "visible range" starts ticked when it is zoomed in.
    void open(const Figure& figure);
    void close() { open_ = false; }
    bool is_open() const { return open_; }

    /// Draw (once per ImGui frame) for the window's active figure.
    void draw(Figure* figure);

    /// Options as currently ticked, resolved against the live selection.
    CsvExportOptions options() const;

    /// Largest text put on the clipboard (bytes); larger tables are refused
    /// with a message instead of being dropped silently.
    static constexpr size_t MAX_CLIPBOARD_BYTES = 32u * 1024u * 1024u;

    /// Copy `figure`'s table (tab-separated) with `options`; toasts the result.
    /// `set_clipboard` receives the text.  Returns false when nothing was copied.
    static bool copy_table(const Figure&                           figure,
                           const CsvExportOptions&                 options,
                           ui::ToastQueue*                         toasts,
                           const std::function<void(const char*)>& set_clipboard);

    /// ROI tool and events: copy / export the rows of these axes with x in [x_min, x_max].
    /// The export asks for a file and is written on a later draw().  @p name: of the range,
    /// for the file name.
    void copy_region(const Figure&            figure,
                     std::vector<const Axes*> axes,
                     double                   x_min,
                     double                   x_max);
    void export_region(const Figure&            figure,
                       std::vector<const Axes*> axes,
                       double                   x_min,
                       double                   x_max,
                       const std::string&       name = "roi");
    /// Asks for a file for the finished CSV text @p csv.
    void export_list(const std::string& name, std::string csv);

   private:
    // Asks where to save, with "<figure>_<name>.csv" proposed.
    void        ask_path(const std::string&                      title,
                         const std::string&                      suggested,
                         std::function<void(const std::string&)> chosen);
    std::string stem_with(const std::string& name) const;
    // Writes the table to @p path and says so; @p what follows the counts.
    bool export_to(const Figure&           figure,
                   const std::string&      path,
                   const CsvExportOptions& options,
                   const char*             what);
    // What the file will hold, counted anew at most twice a second.
    const SeriesTableStats& table_stats(const Figure& figure);

    Host            host_;
    ui::ToastQueue* toasts_        = nullptr;
    bool            open_          = false;
    bool            first_frame_   = false;
    bool            visible_only_  = false;
    bool            cursors_only_  = false;
    bool            shared_x_      = true;
    bool            selected_only_ = false;
    std::string     pending_path_;
    // table_stats() and what it was counted for.
    SeriesTableStats      stats_;
    std::vector<uint64_t> stats_key_;
    double                stats_time_ = -1.0;
    // ROI export waiting for / holding its file name.
    CsvExportOptions region_options_;
    std::string      region_path_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
