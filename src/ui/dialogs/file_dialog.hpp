#pragma once

// file_dialog.hpp — the one helper every "pick a file" action goes through
// (Open, Save As, Export, Open Layout, ...).
//
// A request never blocks the UI thread: on Linux the native dialog (zenity,
// then kdialog) runs as a child process whose pipe is polled once per frame
// while a "Waiting for file dialog…" veil is shown.  When no native dialog can
// be started, when one fails, or when native dialogs are turned off
// (automation: SPECTRA_AUTOMATION / --no-native-dialogs), the request falls
// back to an in-app path prompt (a text field with Tab completion), so saving
// and opening always work and never fail silently.  Failures are reported
// through the error sink (a toast in the app).
//
// Windows / macOS use tinyfiledialogs (the OS dialog), which is modal by
// nature; the callback then runs before request() returns.
//
// tinyfiledialogs is never used on Linux by this helper: its console fallback
// reads stdin when no dialog tool is installed.

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

struct FileDialogRequest
{
    enum class Kind
    {
        Open,
        Save,
        Folder,   ///< an existing folder
    };
    Kind                     kind = Kind::Save;
    std::string              title;
    std::string              start_dir;      ///< empty: the home folder
    std::string              default_name;   ///< Save: suggested file name
    std::vector<std::string> patterns;       ///< e.g. {"*.png"}; empty: all files
    std::string              description;    ///< filter label, e.g. "PNG Image"
};

/// Folder + suggested name the dialog starts with ("<dir>/" for Open).
std::string file_dialog_default_path(const FileDialogRequest& req);

/// Command lines of the native helpers (argv[0] is the program name).
std::vector<std::string> file_dialog_zenity_args(const FileDialogRequest& req);
std::vector<std::string> file_dialog_kdialog_args(const FileDialogRequest& req);

/// `path` ending with `ext` (".png"), which is added unless it is there
/// already in any case.  "run_v1.2" has no extension: ".2" is part of the name.
std::string with_extension(const std::string& path, std::string_view ext);

/// "~" and "~/x" to the home folder; everything else unchanged.
std::string expand_user_path(const std::string& path);

/// Tab completion for the in-app prompt: completes the last path component of
/// `typed` as far as it is unambiguous (a single match that is a folder gets a
/// trailing '/').  `candidates` (optional) receives the matching entry names,
/// sorted, folders with a trailing '/'.
std::string complete_path(const std::string& typed, std::vector<std::string>* candidates = nullptr);

/// Result of validating what was typed into the in-app prompt.
struct PromptValidation
{
    bool        ok = false;
    std::string path;      ///< absolute, extension added (Save)
    std::string message;   ///< why not, or the overwrite question
    bool        needs_overwrite_confirm = false;
};
PromptValidation validate_prompt_path(const FileDialogRequest& req,
                                      const std::string&       typed,
                                      bool                     overwrite_confirmed);

class FileDialogService
{
   public:
    using Callback  = std::function<void(const std::string& path)>;
    using ErrorSink = std::function<void(const std::string& title, const std::string& detail)>;

    /// The process-wide service (dialogs are one at a time).
    static FileDialogService& instance();

    FileDialogService();
    ~FileDialogService();
    FileDialogService(const FileDialogService&)            = delete;
    FileDialogService& operator=(const FileDialogService&) = delete;

    /// Ask for a path; `on_accept` runs on the UI thread with the chosen
    /// path, from poll() / draw().
    /// Nothing runs when the user cancels.  A request made while another is
    /// active is refused (reported through the error sink).
    void request(FileDialogRequest req, Callback on_accept);

    /// Blocking variant (no in-app fallback): the chosen path, or nullopt
    /// when cancelled, unavailable or native dialogs are off.
    std::optional<std::string> run_blocking(const FileDialogRequest& req);

    /// Where failures are reported.  Without a sink they are kept for
    /// take_reports() (the window drawing the dialog shows them as toasts).
    void set_error_sink(ErrorSink sink) { error_sink_ = std::move(sink); }
    std::vector<std::pair<std::string, std::string>> take_reports()
    {
        return std::exchange(pending_reports_, {});
    }

    bool                     active() const { return state_ != State::Idle; }
    bool                     waiting_for_native() const { return state_ == State::Native; }
    bool                     prompt_open() const { return state_ == State::Prompt; }
    const FileDialogRequest& current_request() const { return request_; }

    /// Check the native child (no UI).  draw() calls it.
    void poll();
    /// Cancel the active request (kills a native child).
    void cancel();
    /// The native dialog returned `path`.  Save: a name typed without an
    /// extension gets it here, and when that file exists the in-app prompt
    /// asks before replacing it (the dialog only checked the name as typed).
    void accept_native(const std::string& path);
#ifdef SPECTRA_USE_IMGUI
    /// The window drawing with this ImGui context closes: a request it made is
    /// cancelled, because its callback belongs to the window.
    void cancel_for_context(const void* imgui_context);
#endif

    // ── In-app prompt (also driven by tests) ────────────────────────────
    const std::string& prompt_text() const { return prompt_text_; }
    void               set_prompt_text(std::string text);
    const std::string& prompt_message() const { return prompt_message_; }
    /// Enter: validate and accept.  Returns true when the request finished.
    bool submit_prompt();
    /// Tab: complete the typed path.
    void                            complete_prompt();
    const std::vector<std::string>& prompt_candidates() const { return candidates_; }

    /// A dialog that returns when it closes ("" when cancelled): it runs on a
    /// thread of its own, so the windows keep drawing meanwhile.  This is how
    /// Windows and macOS ask; elsewhere there is none and the helper programs
    /// are used.
    using BlockingDialog = std::function<std::string(const FileDialogRequest&)>;
    void set_blocking_dialog(BlockingDialog fn) { blocking_dialog_ = std::move(fn); }

    /// Backends tried in order ("zenity", "kdialog"); empty = in-app prompt
    /// only.  Defaults to the SPECTRA_FILE_DIALOG environment variable
    /// ("zenity", "kdialog", "inapp") or zenity, kdialog.
    void set_backends(std::vector<std::string> names) { backends_ = std::move(names); }

#ifdef SPECTRA_USE_IMGUI
    /// Draw the veil / prompt for this ImGui context (once per frame).
    void draw();
#endif

    struct Child;    // native helper process (implementation detail)
    struct Worker;   // a blocking dialog on its thread (implementation detail)

   private:
    enum class State
    {
        Idle,
        Native,
        Prompt,
    };
    // Validates the typed path, updating the message / overwrite state.
    bool evaluate_prompt(std::string& path);

    bool start_native(size_t first_backend);
    void open_prompt(const std::string& reason);
    void finish(const std::string& path);
    void report(const std::string& title, const std::string& detail);

    State                                            state_ = State::Idle;
    FileDialogRequest                                request_;
    Callback                                         on_accept_;
    ErrorSink                                        error_sink_;
    std::vector<std::pair<std::string, std::string>> pending_reports_;
    std::vector<std::string>                         backends_;
    size_t                                           backend_index_ = 0;
    std::unique_ptr<Child>                           child_;
    BlockingDialog                                   blocking_dialog_;
    // Shared with the thread, which may outlive a cancelled request: nobody
    // can close the system's dialog from here.
    std::shared_ptr<Worker> worker_;

    std::string              prompt_text_;
    std::string              prompt_message_;
    bool                     prompt_message_error_ = false;
    bool                     overwrite_armed_      = false;
    std::string              overwrite_path_;
    std::vector<std::string> candidates_;
    bool                     prompt_focus_       = false;
    bool                     prompt_text_dirty_  = false;
    bool                     no_backend_toasted_ = false;
    void*                    owner_context_      = nullptr;
};

// ── Convenience wrappers ────────────────────────────────────────────────────

/// Non-blocking Save dialog starting in `start_dir` with `default_name`.
void ask_save_path_async(const std::string&                      title,
                         const std::string&                      default_name,
                         std::vector<std::string>                patterns,
                         const std::string&                      description,
                         const std::string&                      start_dir,
                         std::function<void(const std::string&)> on_path);

/// Non-blocking Open dialog starting in `start_dir`.
void ask_open_path_async(const std::string&                      title,
                         std::vector<std::string>                patterns,
                         const std::string&                      description,
                         const std::string&                      start_dir,
                         std::function<void(const std::string&)> on_path);

/// Non-blocking dialog for an existing folder.
void ask_open_folder_async(const std::string&                      title,
                           const std::string&                      start_dir,
                           std::function<void(const std::string&)> on_path);

/// Blocking Open dialog (legacy call sites): nullopt when cancelled or when
/// native dialogs are off.
std::optional<std::string> ask_open_path(const std::string&              title,
                                         const std::string&              start_dir,
                                         const std::vector<std::string>& patterns,
                                         const std::string&              description);

}   // namespace spectra
