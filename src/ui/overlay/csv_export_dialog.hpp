#pragma once

// csv_export_dialog.hpp — options for File > Export > CSV Data (file.export_csv):
// visible x-range only, one shared x column, selected series only; then Copy
// (clipboard, tab-separated) or Export... (a .csv file).

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <string>
    #include <vector>

    #include "ui/data/clipboard_export.hpp"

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
        /// Series selected in the window right now (may be empty).
        std::function<std::vector<const Series*>()> selected_series;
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

    /// Above this size some apps cannot paste the copy: on X11 the text is
    /// handed over in one piece (no INCR transfer), and readers such as Tk
    /// stop at a few hundred KB.  The copy is still made, with a note.
    static constexpr size_t LARGE_PASTE_BYTES = 256u * 1024u;

    /// True where a copy over LARGE_PASTE_BYTES may not paste elsewhere (Linux).
    static constexpr bool large_paste_may_fail()
    {
    #if defined(__linux__)
        return true;
    #else
        return false;
    #endif
    }

    /// Copy `figure`'s table (tab-separated) with `options`; toasts the result.
    /// `set_clipboard` receives the text.  Returns false when nothing was copied.
    static bool copy_table(const Figure&                           figure,
                           const CsvExportOptions&                 options,
                           ui::ToastQueue*                         toasts,
                           const std::function<void(const char*)>& set_clipboard);

    /// ROI tool: copy / export the rows of `axes` with x in [x_min, x_max].
    /// The export asks for a file and is written on a later draw().
    void copy_region(const Figure& figure, const Axes* axes, double x_min, double x_max);
    void export_region(const Axes* axes, double x_min, double x_max);

   private:
    void export_to(const Figure& figure, const std::string& path);

    Host            host_;
    ui::ToastQueue* toasts_        = nullptr;
    bool            open_          = false;
    bool            first_frame_   = false;
    bool            visible_only_  = false;
    bool            shared_x_      = true;
    bool            selected_only_ = false;
    std::string     pending_path_;
    // ROI export waiting for / holding its file name.
    CsvExportOptions region_options_;
    std::string      region_path_;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
