#pragma once

// document_session.hpp — one window's "file": the .spectra path it was last
// saved to or opened from, whether it changed since (DocumentTracker), the
// Save / Don't Save / Cancel prompt shown before closing a modified window
// or figure, and the crash-recovery autosave.
//
// The session holds no ImGui or figure code: the window wires callbacks
// that snapshot, encode and write its figures (commands_file.cpp), and
// ImGuiIntegration draws the prompt and toasts.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "document_tracker.hpp"
#include "workspace_autosave.hpp"
#include "workspace_document.hpp"

namespace spectra
{

namespace ui
{
class ToastQueue;
}

// Save / Don't Save / Cancel before an action that would lose changes.
class UnsavedChangesPrompt
{
   public:
    enum class Reason
    {
        Quit,          // window close button, File > Exit, closing the last tab
        CloseFigure,   // Ctrl+W / Q on a modified figure
        Open,          // replacing the window contents
    };
    enum class Choice
    {
        Save,
        DontSave,
        Cancel,
    };

    // Runs @p proceed right away when @p modified is false (returns true);
    // otherwise opens the prompt and returns false.  A request while the
    // prompt is already open is ignored (returns false).
    // @p subject names what closes in the headline, e.g. "\"Run 7\"" or
    // "3 figures" (empty: the active figure).
    bool request(Reason                reason,
                 bool                  modified,
                 std::function<void()> proceed,
                 std::string           subject = {});

    bool               is_open() const { return open_; }
    Reason             reason() const { return reason_; }
    const std::string& subject() const { return subject_; }

    // Save: runs @p save; proceeds only if it returns true (a cancelled
    // Save As dialog or a failed write keeps everything as it was).
    // Don't Save: proceeds.  Cancel: forgets the request.
    // Returns true if the pending action ran.
    bool resolve(Choice choice, const std::function<bool()>& save = {});
    // Closes the prompt and hands back the pending action without running it
    // (Save with a non-blocking dialog: it runs once the file is written).
    std::function<void()> take_pending();

   private:
    bool                  open_   = false;
    Reason                reason_ = Reason::Quit;
    std::function<void()> proceed_;
    std::string           subject_;
};

class DocumentSession
{
   public:
    using SnapshotFn = std::function<DocumentTracker::Snapshot()>;
    // Takes the window as it is now and returns what writes it as a workspace
    // document, on another thread with set_background_saves().  Nothing when it
    // cannot be saved (the reason is logged): the save then fails and the file,
    // the saved state and the autosave are kept.  The writer is destroyed on
    // the UI thread.
    using CaptureFn = std::function<std::optional<WorkspaceDocument::Writer>()>;
    // The same as the bytes of the file.
    using EncodeFn = std::function<std::optional<std::string>()>;
    // Native save dialog: returns the chosen path or nullopt (cancelled).
    using AskSavePathFn = std::function<std::optional<std::string>(const std::string& suggested)>;
    // Non-blocking save dialog: calls @p done with the chosen path once the
    // user picks one (never when cancelled).  When set it is used instead of
    // AskSavePathFn, so the UI thread never waits on a dialog.
    using AskSavePathAsyncFn = std::function<void(const std::string&                      suggested,
                                                  std::function<void(const std::string&)> done)>;
    // Opens a document file into the window (used by recovery).  @p damaged is
    // the number of its figures that could not be read and were left out.
    using OpenFn = std::function<bool(const std::string& path, size_t& damaged)>;

    DocumentSession();
    ~DocumentSession();

    DocumentSession(const DocumentSession&)            = delete;
    DocumentSession& operator=(const DocumentSession&) = delete;

    // ─── Wiring ──────────────────────────────────────────────────────────
    void set_snapshot_fn(SnapshotFn fn) { snapshot_fn_ = std::move(fn); }
    void set_capture_fn(CaptureFn fn) { capture_fn_ = std::move(fn); }
    void set_encode_fn(EncodeFn fn);
    // Writes saves and autosaves on another thread, so the window does not stop
    // for large data.  @p wake, called from that thread, makes the event loop
    // run tick_autosave(), which finishes the save.  One save runs at a time;
    // the next one waits for it and then takes the newest state.  Until the
    // file is written the document counts as modified.
    void set_background_saves(std::function<void()> wake) { wake_ = std::move(wake); }
    // A File > Save is being written, or waits for its turn.
    bool saving() const;
    // Waits until none is: before the window closes, or gets or gives away
    // figures or its file.
    void finish_saves();
    void set_ask_save_path_fn(AskSavePathFn fn) { ask_save_path_fn_ = std::move(fn); }
    void set_ask_save_path_async_fn(AskSavePathAsyncFn fn)
    {
        ask_save_path_async_fn_ = std::move(fn);
    }
    void            set_open_fn(OpenFn fn) { open_fn_ = std::move(fn); }
    void            set_toasts(ui::ToastQueue* toasts) { toasts_ = toasts; }
    ui::ToastQueue* toasts() const { return toasts_; }
    // Called after every successful save (e.g. to update the recent list).
    void set_on_saved(std::function<void(const std::string&)> fn) { on_saved_ = std::move(fn); }

    // ─── File ────────────────────────────────────────────────────────────
    const std::string& path() const { return path_; }
    // File name of path(), or "Untitled".
    std::string display_name() const;
    // Suggested file name for Save As.
    std::string suggested_file_name() const;
    // A name for a document without a file ("" for none), without extension.
    void set_suggest_name_fn(std::function<std::string()> fn) { suggest_name_fn_ = std::move(fn); }

    // File > Save: writes to path() or asks for one (Save As).  Returns true
    // when the file was written before returning; with a non-blocking save
    // dialog or background saves it returns false and @p done (optional)
    // reports the outcome later (only when a path was chosen).  When something
    // else wrote the file since it was opened or saved here, it asks first
    // (overwrite_pending()).
    bool save(std::function<void(bool saved)> done = {});
    // File > Save As...: always asks.
    bool save_as(std::function<void(bool saved)> done = {});
    // Writes the document to @p path; on success it becomes path() and the
    // document is clean.  Shows a toast either way.  A window without figures
    // is never written: the result could not be opened again.  Returns and
    // calls @p done as save() does.
    bool save_to(const std::string& path, std::function<void(bool saved)> done = {});

    // Save found the file changed on disk: replace it, save under another
    // name, or leave both as they are.
    enum class Overwrite
    {
        Replace,
        SaveAs,
        Cancel,
    };
    bool overwrite_pending() const { return overwrite_pending_; }
    void resolve_overwrite(Overwrite choice);

    // The window was just filled from @p path (File > Open into an empty
    // window): it becomes path() and the document is clean.
    void adopt_opened(const std::string& path);

    // ─── Change tracking (called by the frame loop) ──────────────────────
    void detect_changes();
    void absorb_external_changes();
    // Figures were just opened from a file of their own, after detect_changes():
    // they are on disk, so this window has nothing new to save.  In a window
    // with a file they are a change of it, because Save writes them too.
    void figures_opened();
    // A data file was plotted in figure @p id, which was empty: the same.
    void data_file_plotted(FigureId id);
    void mark_modified();
    bool is_modified() const { return tracker_.is_modified(); }
    bool is_figure_modified(FigureId id) const { return tracker_.is_figure_modified(id); }
    DocumentTracker& tracker() { return tracker_; }

    // ─── A figure moves to another window (tab torn off or dropped there) ─
    // Its unsaved state goes with it, and so does the file when no other
    // figure of the file stays behind.  Order: hand_over_figure() on the old
    // window while it still has the figure, hand_over_done() once it is gone,
    // adopt_figure() on the new window once it shows the figure.
    struct HandedFigure
    {
        DocumentTracker::Entry   state;
        std::string              path;                     // the file, when it goes along
        std::string              disk_stamp;               // that file as last read or written
        bool                     others_in_file = false;   // it held more than this figure
        bool                     left_file      = false;   // the file stays behind
        bool                     forced         = false;   // whole document was modified
        std::vector<std::string> restored_files;
        WorkspaceAutosave::Clock::time_point restored_at{};
    };
    HandedFigure hand_over_figure(FigureId id);
    void         hand_over_done();
    void         adopt_figure(FigureId id, HandedFigure figure);
    // The figures that came to this new window are all of file @p path (opened
    // into a window with another file first).  @p stamp: file_stamp() of it at
    // that time.
    void adopt_file(const std::string& path, std::string stamp);
    // The same for figures that were restored from @p autosave as unsaved
    // changes to @p path ("" = never saved).  The file is kept until this
    // window's own autosave has them; "" when there is nothing to keep.
    void adopt_restored(const std::string& path, std::string stamp, const std::string& autosave);
    // "size mtime" of @p document: tells whether it was written again.  Empty
    // when it cannot be read.
    static std::string file_stamp(const std::string& document);

    // ─── Closing ─────────────────────────────────────────────────────────
    UnsavedChangesPrompt& prompt() { return prompt_; }
    // Window close request: true = close now.  Modified: opens the prompt
    // and returns false; once the user picks Save (and it succeeds) or Don't
    // Save, @p close_again runs and the next call for the same @p attempt
    // returns true.  The answer counts for that close / quit attempt only:
    // after a cancelled multi-window quit, a later close asks again.
    bool confirm_close_window(std::function<void()> close_again, uint64_t attempt = 0);
    // False: a window that never had a file closes without asking (a viewer of
    // logs or live data) and keeps no crash-recovery copy.  With a file, unsaved
    // changes are asked about.
    void set_ask_untitled(bool ask);
    // Resolves the open prompt (Save runs save()).
    bool resolve_prompt(UnsavedChangesPrompt::Choice choice);
    // The window closes for certain now: what the user chose not to save
    // needs no recovery copy.
    void closing();

    // ─── Autosave and recovery ───────────────────────────────────────────
    // Starts writing <dir>/autosave-<pid>-<token>.spectra while modified, with
    // <pid>-<token>.lock next to it, held for as long as this session exists.
    void                     enable_autosave(const std::string& dir);
    bool                     autosave_enabled() const { return autosave_enabled_; }
    WorkspaceAutosave&       autosave() { return autosave_; }
    const WorkspaceAutosave& autosave() const { return autosave_; }
    // Call every frame: writes the autosave when due.
    void tick_autosave();
    // Writes what it does not have yet and waits: the app ends without asking
    // (log-out, kill).
    void flush_autosave();
    // Removes this window's autosave file (clean close, saved, discarded).
    void discard_autosave();

    // ─── View state (pan / zoom / camera of a saved document) ────────────
    // Changing the view is not an edit: it never marks the document modified
    // and never asks to be saved.  For a document with a path the last view
    // is kept in "<dir>/<hash of path>.view" instead (written a moment after
    // the view settles and when the window closes), and load_view_state()
    // gives it back when that same file is opened again.
    using ViewHashFn    = std::function<uint64_t()>;
    using ViewCaptureFn = std::function<std::string()>;
    void set_view_state_fns(ViewHashFn hash, ViewCaptureFn capture)
    {
        view_hash_fn_    = std::move(hash);
        view_capture_fn_ = std::move(capture);
    }
    void               enable_view_state(const std::string& dir) { view_dir_ = dir; }
    static std::string default_view_state_dir();
    static std::string view_state_path(const std::string& dir, const std::string& document);
    // The stored view of @p document, or "" when there is none or the file
    // was written again since (by a save here or by anything else).
    std::string load_view_state(const std::string& document) const;
    // Writes the view now if it differs from the saved one.
    void flush_view_state();
    void set_view_state_debounce(std::chrono::steady_clock::duration d) { view_debounce_ = d; }

    // Autosave files in @p dir left behind by sessions that are no longer
    // running (crash / kill): nobody holds their lock file.  @p is_alive
    // (default: a process check) decides where that cannot be told.
    static std::vector<std::string> find_orphan_autosaves(
        const std::string&                  dir,
        const std::function<bool(int64_t)>& is_alive = {});
    // Parses the pid out of "autosave-<pid>-<token>.spectra" (-1 if not one).
    static int64_t autosave_pid(const std::string& file_name);
    static bool    process_alive(int64_t pid);
    // <config dir>/autosave/<program>: each program (spectra, an example,
    // ...) recovers only its own work, never another program's.
    static std::string default_autosave_dir();
    static std::string autosave_dir_for(std::string_view program);
    // Executable base name without extension, reduced to [A-Za-z0-9._-]
    // ("spectra" when unknown).
    static std::string current_program_name();

    // Looks for orphaned autosaves once (claims them so another window does
    // not offer the same ones).  Returns true if recovery should be offered.
    bool                            check_recovery();
    const std::vector<std::string>& recovery_files() const { return recovery_files_; }
    bool                            recovery_pending() const { return !recovery_files_.empty(); }
    // Opens every recovery file (as unsaved changes), the newest in this
    // window and each other one in its own.  A recovered
    // workspace keeps the file it was saved as: path() is restored and the
    // document is modified, so Ctrl+S writes back to that file.  The files
    // stay on disk until this window's own autosave holds the restored work
    // (or it is saved or discarded), so a second crash right after Restore
    // offers them again.  A file that does not open, or only in part, is moved
    // to "<dir>/damaged" and named: what was read of it is a new document, so
    // Save never replaces the original with less than it had.
    size_t restore_recovery();
    void   discard_recovery();

    // What an autosave belongs to, kept next to it in "<autosave>.info".
    struct RecoveryInfo
    {
        std::string original_path;    // "" = never saved (untitled)
        size_t      figures    = 0;   // 0 = unknown
        int64_t     saved_unix = 0;   // autosave time, seconds since the epoch (0 = unknown)
        std::string disk_stamp;       // original_path as last read or written ("" = unknown)
    };
    const std::vector<RecoveryInfo>& recovery_infos() const { return recovery_infos_; }
    // Opens an autosave in a window of its own, which gets it by
    // adopt_restored(): for the second and later ones of restore_recovery().
    // Without it all of them are opened in this window.
    using OpenRestoredFn =
        std::function<bool(const std::string& autosave, const RecoveryInfo& info, size_t& damaged)>;
    void set_open_restored_fn(OpenRestoredFn fn) { open_restored_fn_ = std::move(fn); }
    // The question the recovery prompt asks, e.g. "Restore unsaved changes to
    // session1.spectra (2 figures, autosaved 14:03)?".
    std::string        recovery_question() const;
    static std::string recovery_question(const std::vector<RecoveryInfo>& infos);
    static std::string recovery_info_path(const std::string& autosave_file);
    static bool write_recovery_info(const std::string& autosave_file, const RecoveryInfo& info);
    static RecoveryInfo read_recovery_info(const std::string& autosave_file);

   private:
    using Done = std::function<void(bool saved)>;
    // One save or autosave, from taking the state to the written file.
    struct SaveJob;
    struct AutosaveLock;
    struct WaitingSave
    {
        std::string       path;
        std::vector<Done> done;
    };
    // Starts it (or does it at once without background saves): true when the
    // file is written.
    bool start_save(const std::string& path, std::vector<Done> done);
    void start_autosave();
    bool run(std::unique_ptr<SaveJob> job);
    bool finish(SaveJob& job);
    // Takes in the running job if it is done, or waits for it, and starts the
    // next one.
    void finish_job(bool wait);
    // The file the last save that is not finished goes to, or path().
    const std::string& target_path() const;

    DocumentTracker::Snapshot snapshot() const;
    uint64_t                  toast_error(const std::string& title, const std::string& detail);
    // True (and says so) when the window has no figure to save.
    bool refuse_empty_save();
    // Forgets path() once every figure of that file is closed: what is left
    // in the window is another document and must not be saved over it.
    void drop_path_of_closed_file(const DocumentTracker::Snapshot& now);
    // One of the figures is in the file that @p saved describes.
    static bool shows_figure_of(const DocumentTracker& saved, const DocumentTracker::Snapshot& now);
    void        remove_autosave_file();
    void        lock_autosaves();
    // Makes @p file (an autosave) one of this session: its new name, or the
    // old one when it could not be renamed.
    std::string claim_autosave(const std::string& file);
    // A viewer's window without a file: nothing of the user's to lose.
    bool viewer_document() const { return !ask_untitled_ && path_.empty(); }

    DocumentTracker tracker_;
    // While a save runs: the state once the file is written.
    std::optional<DocumentTracker> saved_tracker_;
    std::unique_ptr<SaveJob>       job_;   // on its thread
    std::vector<WaitingSave>       waiting_;
    std::function<void()>          wake_;
    UnsavedChangesPrompt           prompt_;
    WorkspaceAutosave              autosave_;
    std::string                    path_;
    std::string                    disk_stamp_;   // path_ as last read or written ("" = unknown)
    bool                           overwrite_pending_ = false;
    std::function<void(bool)>      overwrite_done_;   // of the save that waits for the answer
    std::string                    autosave_dir_;
    std::string                    session_id_;    // "<pid>-<token>", in the names of its files
    size_t                         claimed_ = 0;   // files named by claim_autosave()
    std::unique_ptr<AutosaveLock>  lock_;
    std::string                    autosave_error_told_;
    bool                           autosave_enabled_        = false;
    bool                           close_confirmed_         = false;
    bool                           closing_                 = false;
    uint64_t                       close_confirmed_attempt_ = 0;   // the attempt it was given for
    bool                           ask_untitled_            = true;
    bool                           recovery_checked_        = false;
    std::vector<std::string>       recovery_files_;
    std::vector<RecoveryInfo>      recovery_infos_;
    // Restored recovery files, removed once the autosave has caught up.
    std::vector<std::string>             restored_files_;
    WorkspaceAutosave::Clock::time_point restored_at_{};
    void                                 remove_restored_files();

    SnapshotFn                              snapshot_fn_;
    CaptureFn                               capture_fn_;
    AskSavePathFn                           ask_save_path_fn_;
    std::function<std::string()>            suggest_name_fn_;
    AskSavePathAsyncFn                      ask_save_path_async_fn_;
    OpenFn                                  open_fn_;
    OpenRestoredFn                          open_restored_fn_;
    ui::ToastQueue*                         toasts_ = nullptr;
    std::function<void(const std::string&)> on_saved_;

    void                                  tick_view_state();
    void                                  view_state_saved();
    void                                  view_state_saved(uint64_t hash);
    ViewHashFn                            view_hash_fn_;
    ViewCaptureFn                         view_capture_fn_;
    std::string                           view_dir_;
    uint64_t                              view_saved_hash_ = 0;   // view in the file / the .view
    uint64_t                              view_last_hash_  = 0;   // view at the last tick
    bool                                  view_tracked_    = false;
    std::chrono::steady_clock::time_point view_changed_at_{};
    std::chrono::steady_clock::duration   view_debounce_ = std::chrono::seconds(2);
};

}   // namespace spectra
