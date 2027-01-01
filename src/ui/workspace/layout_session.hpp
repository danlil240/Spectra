#pragma once

// layout_session.hpp — per-window state of opened layout files.
//
// Holds the binding providers used to resolve layout bindings, the
// most-recently-used layout list, and the slots of every opened layout so the
// "Data Bindings" window can show which bindings are bound, waiting for a
// topic, or unresolved, and let the user pick a replacement (another URI, or
// the CSV file to use for a missing file name).

#include <functional>
#include <string>
#include <vector>

#include "binding_resolver.hpp"
#include "csv_match.hpp"
#include "layout.hpp"

struct ImVec2;

namespace spectra
{

class FigureRegistry;

class LayoutSession
{
   public:
    // Opens a layout file; returns false (and logs why) on failure.
    using OpenFn = std::function<bool(const std::string& path)>;
    // Runs its argument.
    using FillGuard = std::function<void(const std::function<void()>& fill)>;

    LayoutSession();
    LayoutSession(const LayoutSession&)            = delete;
    LayoutSession& operator=(const LayoutSession&) = delete;

    // ─── Wiring ──────────────────────────────────────────────────────────
    void                  set_figure_registry(FigureRegistry* registry) { registry_ = registry; }
    void                  set_topic_provider(TopicBindingProvider* provider) { topics_ = provider; }
    TopicBindingProvider* topic_provider() const { return topics_; }
    FileCsvBindingProvider& csv_provider() { return csv_; }
    // Resolves ulog:// bindings (the PX4 viewer registers its open log).  Not
    // owned; clear it before the provider goes away.
    void                 set_ulog_provider(UlogBindingProvider* provider) { ulog_ = provider; }
    UlogBindingProvider* ulog_provider() const { return ulog_; }
    // Resolves log:// bindings, and ulog:// ones without a ULog provider.
    void set_log_provider(LogBindingFn fn) { log_fn_ = std::move(fn); }
    // Asks for a log, starting in @p folder ("": anywhere), and opens it once
    // @p on_path has got its path.
    using PickLogFn = std::function<void(const std::string&                      folder,
                                         std::function<void(const std::string&)> on_path)>;
    void set_log_picker(PickLogFn fn) { pick_log_ = std::move(fn); }
    // The open logs are others now: the next poll() tries the bindings to logs
    // again that are unresolved.  @p opened: the log that was opened, "" when
    // one was closed.
    void logs_changed(const std::string& opened);
    // Resolves the bindings of an add-on's own URI scheme ("ros"); an empty
    // @p fn takes it back.
    void            set_binding_provider(const std::string& scheme, BindingFn fn);
    BindingResolver resolver()
    {
        return BindingResolver(topics_, &csv_, ulog_, &addon_bindings_, log_fn_);
    }

    void set_open_handler(OpenFn fn) { open_fn_ = std::move(fn); }
    bool open(const std::string& path) { return open_fn_ ? open_fn_(path) : false; }
    // Called with what fills series in poll(): it is not an edit of the user.
    void set_fill_guard(FillGuard fn) { fill_guard_ = std::move(fn); }
    // Open @p path at the next poll() (startup --layout, menu clicks).  The open
    // handler finds @p files, CSV files and logs, with match_given_files() and
    // match_given_logs(); those that it leaves go to the spare file handler.
    void request_open(std::string path, std::vector<std::string> files = {})
    {
        pending_opens_.push_back({std::move(path), std::move(files)});
    }
    // The CSV files given with the layout that take the place of files that
    // @p bindings name.
    std::vector<CsvMatch> match_given_files(const std::vector<std::string>& bindings);
    // The same for the logs.  @p take: the caller opens them; else they stay for the spare
    // file handler, which does.
    std::vector<CsvMatch> match_given_logs(const std::vector<std::string>& bindings, bool take);
    using FileFn = std::function<void(const std::string& path)>;
    void set_spare_file_handler(FileFn fn) { spare_file_fn_ = std::move(fn); }
    bool has_pending_open() const { return !pending_opens_.empty(); }
    // Runs requested opens once an open handler is wired, and fills the series
    // whose file has been read or log has been opened by now.  Called every frame.
    void poll();
    // A large file of an open layout that is being read in the background.
    std::optional<FileCsvBindingProvider::Loading> loading() const { return csv_.loading(); }

    RecentLayouts& recent() { return recent_; }

    // ─── Opened layouts ──────────────────────────────────────────────────
    // Keep the slots of a layout just opened; shows the Data Bindings window
    // when some binding is unresolved.
    void adopt(LayoutOpenResult result);

    const std::vector<LayoutBindingSlot>& slots() const { return slots_; }
    size_t                                unresolved_count() const;

    // Re-resolve slot @p index with @p uri.  False if the series is gone.
    bool rebind(size_t index, const std::string& uri);
    // Reads every slot bound to the CSV file @p file_name from @p path instead.
    // Their bindings name the new file from then on.  Returns how many became
    // bound.
    size_t use_csv_file(const std::string& file_name, const std::string& path);
    // Reads the slots bound to a log from the one at @p path once that is open: all of them,
    // or in a layout of several logs those that name the log @p instead_of.
    void use_log(const std::string& path, const std::string& instead_of = {})
    {
        replacing_log_ = path;
        replaced_log_  = instead_of;
    }
    // The log @p to took the place of @p from on the plots: the slots that wait for @p from
    // wait for it.
    void log_replaced(const std::string& from, const std::string& to);
    // Asks for the CSV file that takes the place of the one at @p path in every
    // plot (Replace file... of a file that was found), and the same for a log.
    void set_replace_handler(FileFn fn) { replace_fn_ = std::move(fn); }
    void set_replace_log_handler(FileFn fn) { replace_log_fn_ = std::move(fn); }
    // Forget slots whose series no longer exists.
    void prune();
    // Brings the slots up to date with the figures: a series whose binding was
    // changed elsewhere (another file in the Data panel, undo), and those that were
    // plotted from a CSV file without a layout.
    void follow_figures();
    // Whether the Data Bindings window has something to list.
    bool has_bindings() const;

    // Runs @p fn with the saved labels on unresolved series (not the
    // "[unresolved: ...]" legend text), e.g. while capturing a layout to save.
    void with_saved_labels(const std::function<void()>& fn);

    // ─── UI ──────────────────────────────────────────────────────────────
    bool is_visible() const { return visible_; }
    void set_visible(bool v)
    {
        visible_       = v;
        shown_unasked_ = false;
    }
    static constexpr const char* TITLE = "Data Bindings";
    static ImVec2                first_size();
    // Draws the Data Bindings window.  No-op unless visible.
    void draw();

    std::string last_dir;   // directory of the last layout dialog
    // Live topic names offered as replacements (e.g. from the Topics panel).
    std::function<std::vector<std::string>()> topic_names_fn;

   private:
    void show_unresolved();
    void pick_csv_for_selected();
    void draw_log_row();
    void fill_from_logs(std::vector<const LayoutBindingSlot*>& filled);
    // What bindings call the file at @p path that takes the place of @p replaced.
    std::string csv_source_name(const std::string& replaced, const std::string& path);
    // The series have their data now: drop the parsed copies of the files.
    void release_files();

    FigureRegistry*          registry_ = nullptr;
    TopicBindingProvider*    topics_   = nullptr;
    UlogBindingProvider*     ulog_     = nullptr;
    FileCsvBindingProvider   csv_;
    BindingFns               addon_bindings_;
    LogBindingFn             log_fn_;
    PickLogFn                pick_log_;
    std::vector<std::string> logs_;   // those the open layouts were made from
    std::string              replacing_log_;
    std::string              replaced_log_;   // of those that the slots name
    std::string              picked_log_;     // is open now: replacing_log_
    bool                     retry_logs_   = false;
    bool                     replace_logs_ = false;
    RecentLayouts            recent_;
    OpenFn                   open_fn_;
    FillGuard                fill_guard_;
    FileFn                   spare_file_fn_;
    FileFn                   replace_fn_;
    FileFn                   replace_log_fn_;
    struct PendingOpen
    {
        std::string              path;
        std::vector<std::string> files;
    };
    std::vector<PendingOpen>       pending_opens_;
    std::vector<std::string>       given_files_;   // with the layout that is being opened
    std::vector<LayoutBindingSlot> slots_;
    bool                           visible_       = false;
    bool                           shown_unasked_ = false;   // for unresolved bindings
    int                            selected_      = -1;
    char                           edit_buf_[512]{};
    std::string                    status_;
};

}   // namespace spectra
