#include "document_session.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#include "core/config_paths.hpp"
#include "spectra/logger.hpp"
#include "ui/dialogs/file_dialog.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "workspace_document.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <process.h>
    #include <windows.h>
#else
    #include <cerrno>
    #include <csignal>
    #include <fcntl.h>
    #include <sys/file.h>
    #include <unistd.h>
#endif

namespace spectra
{

namespace fs = std::filesystem;

namespace
{

int64_t current_pid()
{
#ifdef _WIN32
    return static_cast<int64_t>(_getpid());
#else
    return static_cast<int64_t>(::getpid());
#endif
}

std::string random_token()
{
    std::random_device              rd;
    std::uniform_int_distribution<> dist(0, 15);
    std::string                     token;
    for (int i = 0; i < 8; ++i)
        token += "0123456789abcdef"[dist(rd)];
    return token;
}

constexpr const char* SPECTRA_EXT = ".spectra";
constexpr const char* LOCK_EXT    = ".lock";

// "<pid>-<token>" of the session that has the file @p name:
// "autosave-<id>.spectra", "recovering-<id>x<n>.spectra" or "<id>.lock".
std::string session_id_of(std::string name)
{
    if (!name.ends_with(LOCK_EXT))
        name.erase(0, name.find('-') + 1);
    name.resize(std::min(name.size(), name.find_first_of(".x")));
    return name;
}

// Whether a session holds the lock file @p path.  Empty: this file system
// cannot tell.
std::optional<bool> is_locked(const fs::path& path)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(),
                                    GENERIC_READ,
                                    0,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_SHARING_VIOLATION ? std::optional(true) : std::nullopt;
    CloseHandle(file);
    return false;
#elif defined(__EMSCRIPTEN__)
    (void)path;
    return std::nullopt;
#else
    const int file = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (file < 0)
        return std::nullopt;
    const bool taken = ::flock(file, LOCK_EX | LOCK_NB) == 0;
    const int  why   = errno;
    ::close(file);
    if (taken)
        return false;
    return why == EWOULDBLOCK ? std::optional(true) : std::nullopt;
#endif
}

// Whether the session that has @p file, an autosave of process @p pid, still
// runs.  The number alone does not tell: it is given out again after a
// restart, and in a container every start gets the same one.
bool session_alive(const fs::path& file, int64_t pid, const std::function<bool(int64_t)>& is_alive)
{
    const fs::path lock = file.parent_path() / (session_id_of(file.filename().string()) + LOCK_EXT);
    std::error_code ec;
    // An older version made none, and this process is not that one.
    if (!fs::exists(lock, ec))
        return pid != current_pid() && is_alive(pid);
    const std::optional<bool> locked = is_locked(lock);
    return locked ? *locked : is_alive(pid);
}

// Lock files that no session holds and no autosave needs any more.
void remove_unused_locks(const fs::path& dir)
{
    std::error_code       ec;
    std::set<std::string> needed;
    std::vector<fs::path> locks;
    for (const auto& entry : fs::directory_iterator(dir, ec))
    {
        const std::string name = entry.path().filename().string();
        if (name.ends_with(LOCK_EXT))
            locks.push_back(entry.path());
        else if (DocumentSession::autosave_pid(name) >= 0)
            needed.insert(session_id_of(name));
    }
    for (const auto& lock : locks)
        if (!needed.contains(session_id_of(lock.filename().string())) && is_locked(lock) == false)
            fs::remove(lock, ec);
}

}   // namespace

// Held for as long as a session may have files in the autosave folder.
struct DocumentSession::AutosaveLock
{
    fs::path path;
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
#else
    int file = -1;
#endif

    explicit AutosaveLock(fs::path p) : path(std::move(p))
    {
#ifdef _WIN32
        file = CreateFileW(path.c_str(),
                           GENERIC_READ | GENERIC_WRITE,
                           0,
                           nullptr,
                           CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
#elif !defined(__EMSCRIPTEN__)
        file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file >= 0)
            ::flock(file, LOCK_EX);   // a check by another process is over at once
#endif
    }
    ~AutosaveLock()
    {
#ifdef _WIN32
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
#else
        if (file >= 0)
            ::close(file);
#endif
    }
    AutosaveLock(const AutosaveLock&)            = delete;
    AutosaveLock& operator=(const AutosaveLock&) = delete;
};

std::string DocumentSession::file_stamp(const std::string& document)
{
    std::error_code ec;
    const auto      size = fs::file_size(document, ec);
    if (ec)
        return {};
    const auto mtime = fs::last_write_time(document, ec);
    if (ec)
        return {};
    return std::to_string(size) + " "
           + std::to_string(static_cast<long long>(mtime.time_since_epoch().count()));
}

// ─── UnsavedChangesPrompt ────────────────────────────────────────────────────

bool UnsavedChangesPrompt::request(Reason                reason,
                                   bool                  modified,
                                   std::function<void()> proceed,
                                   std::string           subject)
{
    if (open_)
        return false;
    if (!modified)
    {
        if (proceed)
            proceed();
        return true;
    }
    open_    = true;
    reason_  = reason;
    proceed_ = std::move(proceed);
    subject_ = std::move(subject);
    return false;
}

bool UnsavedChangesPrompt::resolve(Choice choice, const std::function<bool()>& save)
{
    if (!open_)
        return false;
    auto proceed = std::move(proceed_);
    proceed_     = nullptr;
    open_        = false;
    switch (choice)
    {
        case Choice::Cancel:
            return false;
        case Choice::Save:
            if (!save || !save())
                return false;
            break;
        case Choice::DontSave:
            break;
    }
    if (proceed)
        proceed();
    return true;
}

std::function<void()> UnsavedChangesPrompt::take_pending()
{
    auto proceed = std::move(proceed_);
    proceed_     = nullptr;
    open_        = false;
    return proceed;
}

// ─── DocumentSession ─────────────────────────────────────────────────────────

struct DocumentSession::SaveJob
{
    std::string               path;
    WorkspaceDocument::Writer write;
    bool                      autosave = false;
    RecoveryInfo              info;                // of an autosave
    bool                      discarded = false;   // autosave: not wanted any more
    DocumentTracker::Snapshot state;               // what it writes, and its view
    uint64_t                  view_hash = 0;
    std::vector<Done>         done;

    // Set by write_file(), read once finished.
    bool              ok = false;
    std::string       error;
    std::string       stamp;
    std::atomic<bool> finished = false;
    std::thread       thread;

    ~SaveJob()
    {
        if (thread.joinable())
            thread.join();
    }

    void write_file()
    {
        try
        {
            std::error_code ec;
            if (autosave)
            {
                fs::create_directories(fs::path(path).parent_path(), ec);
                if (ec)
                    error = "cannot create the folder " + fs::path(path).parent_path().string();
                else
                    write_recovery_info(path, info);
            }
            ok = !ec && WorkspaceDocument::write_file(path, write, &error, true);
            if (ok && !autosave)
                stamp = file_stamp(path);
        }
        catch (const std::exception& e)
        {
            ok    = false;
            error = e.what();
        }
        finished = true;
    }
};

DocumentSession::DocumentSession()
{
    // Off until enable_autosave(): tests and headless windows write nothing.
    autosave_.set_autosave_path({});
    autosave_.set_interval(std::chrono::seconds(60));
    autosave_.set_debounce(std::chrono::seconds(5));
}

DocumentSession::~DocumentSession()
{
    if (job_)
    {
        job_->thread.join();
        // Without telling anyone: the window is going away.
        if (job_->ok && saved_tracker_)
            tracker_ = std::move(*saved_tracker_);
        // "Don't Save" while it was written.
        if (job_->discarded)
            remove_autosave_file();
        job_.reset();
    }
    // A window closed with nothing unsaved needs no recovery file.  One that
    // goes away modified without the prompt (signal, backend exit) keeps it.
    if (!tracker_.is_modified() || viewer_document())
        discard_autosave();
    if (lock_)
    {
        const fs::path lock = lock_->path;
        lock_.reset();
        remove_unused_locks(lock.parent_path());
    }
}

void DocumentSession::set_encode_fn(EncodeFn fn)
{
    if (!fn)
    {
        capture_fn_ = nullptr;
        return;
    }
    capture_fn_ = [fn = std::move(fn)]() -> std::optional<WorkspaceDocument::Writer>
    {
        auto bytes = fn();
        if (!bytes)
            return std::nullopt;
        return [bytes = std::move(*bytes)](std::ostream& out, std::string&)
        {
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return out.good();
        };
    };
}

std::string DocumentSession::display_name() const
{
    if (path_.empty())
        return "Untitled";
    return fs::path(path_).filename().string();
}

std::string DocumentSession::suggested_file_name() const
{
    if (!path_.empty())
        return fs::path(path_).filename().string();
    const std::string name = suggest_name_fn_ ? suggest_name_fn_() : std::string();
    return (name.empty() ? "untitled" : name) + SPECTRA_EXT;
}

DocumentTracker::Snapshot DocumentSession::snapshot() const
{
    return snapshot_fn_ ? snapshot_fn_() : DocumentTracker::Snapshot{};
}

uint64_t DocumentSession::toast_error(const std::string& title, const std::string& detail)
{
    SPECTRA_LOG_WARN("document", "{}: {}", title, detail);
    return toasts_ ? toasts_->error(title, detail) : 0;
}

bool DocumentSession::refuse_empty_save()
{
    // Without a snapshot callback the session cannot tell.
    if (!snapshot_fn_ || !snapshot().figures.empty())
        return false;
    if (toasts_)
        toasts_->info("Nothing to save", "This window has no figure");
    return true;
}

void DocumentSession::drop_path_of_closed_file(const DocumentTracker::Snapshot& now)
{
    if (!path_.empty() && !shows_figure_of(tracker_, now))
        path_.clear();
}

bool DocumentSession::shows_figure_of(const DocumentTracker&           saved,
                                      const DocumentTracker::Snapshot& now)
{
    return std::ranges::any_of(now.figures,
                               [&saved](const auto& f) { return saved.was_saved(f.first); });
}

bool DocumentSession::save(std::function<void(bool)> done)
{
    // The tabs may have closed since the last frame.
    if (snapshot_fn_)
        drop_path_of_closed_file(snapshot());
    if (saving())
    {
        // The file it is being written to; its new stamp is not known yet.
        const std::string target = target_path();
        if (target == path_ || (saved_tracker_ && shows_figure_of(*saved_tracker_, snapshot())))
            return save_to(target, std::move(done));
        // Other figures by now: they do not belong in that file.
        finish_saves();
        drop_path_of_closed_file(snapshot());
    }
    if (path_.empty())
        return save_as(std::move(done));
    // Another window, program or PC wrote the file: its changes would be lost.
    const std::string on_disk = file_stamp(path_);
    if (!disk_stamp_.empty() && !on_disk.empty() && on_disk != disk_stamp_)
    {
        overwrite_pending_ = true;
        overwrite_done_    = std::move(done);
        return false;
    }
    return save_to(path_, std::move(done));
}

void DocumentSession::resolve_overwrite(Overwrite choice)
{
    if (!overwrite_pending_)
        return;
    overwrite_pending_ = false;
    auto done          = std::exchange(overwrite_done_, nullptr);
    switch (choice)
    {
        case Overwrite::Replace:
            disk_stamp_.clear();
            save(std::move(done));
            break;
        case Overwrite::SaveAs:
            save_as(std::move(done));
            break;
        case Overwrite::Cancel:
            break;
    }
}

bool DocumentSession::save_as(std::function<void(bool)> done)
{
    if (refuse_empty_save())
    {
        if (done)
            done(false);
        return false;
    }
    if (ask_save_path_async_fn_)
    {
        ask_save_path_async_fn_(suggested_file_name(),
                                [this, done = std::move(done)](const std::string& chosen)
                                {
                                    if (chosen.empty())
                                        return;
                                    save_to(with_extension(chosen, SPECTRA_EXT), done);
                                });
        return false;
    }
    if (!ask_save_path_fn_)
        return false;
    auto chosen = ask_save_path_fn_(suggested_file_name());
    if (!chosen || chosen->empty())
        return false;
    return save_to(with_extension(*chosen, SPECTRA_EXT), std::move(done));
}

bool DocumentSession::save_to(const std::string& path, Done done)
{
    if (job_)
    {
        // One at a time.  It takes the state when its turn comes, so a second
        // one for the same file is the same save.
        if (waiting_.empty() || waiting_.back().path != path)
            waiting_.push_back({path, {}});
        waiting_.back().done.push_back(std::move(done));
        return false;
    }
    std::vector<Done> dones;
    dones.push_back(std::move(done));
    return start_save(path, std::move(dones));
}

// ─── Writing the file ────────────────────────────────────────────────────────

bool DocumentSession::start_save(const std::string& path, std::vector<Done> done)
{
    const std::string name = fs::path(path).filename().string();
    const auto        fail = [&done]
    {
        for (const Done& d : done)
            if (d)
                d(false);
        return false;
    };
    if (!capture_fn_)
    {
        toast_error("Could not save " + name, "nothing to save in this window");
        return fail();
    }
    if (refuse_empty_save())
        return fail();
    auto write = capture_fn_();
    if (!write)
    {
        toast_error("Could not save " + name, "a figure could not be saved (see the log)");
        return fail();
    }
    auto job   = std::make_unique<SaveJob>();
    job->path  = path;
    job->write = std::move(*write);
    job->state = snapshot();
    job->done  = std::move(done);
    if (view_hash_fn_)
        job->view_hash = view_hash_fn_();
    saved_tracker_ = tracker_;
    saved_tracker_->mark_saved(job->state);
    return run(std::move(job));
}

void DocumentSession::start_autosave()
{
    if (!capture_fn_)
        return;
    lock_autosaves();
    autosave_.begin();
    auto write = capture_fn_();
    if (!write)
    {
        autosave_.finish(false, "a figure could not be encoded");
        return;
    }
    // Recovery names what the file belongs to and restores the path.
    auto job                = std::make_unique<SaveJob>();
    job->path               = autosave_.autosave_path();
    job->write              = std::move(*write);
    job->autosave           = true;
    job->info.original_path = path_;
    job->info.disk_stamp    = disk_stamp_;
    job->info.figures       = snapshot().figures.size();
    run(std::move(job));
}

bool DocumentSession::run(std::unique_ptr<SaveJob> job)
{
    if (!wake_)
    {
        job->write_file();
        return finish(*job);
    }
    job_ = std::move(job);
    try
    {
        job_->thread = std::thread(
            [job = job_.get(), wake = wake_]()
            {
                job->write_file();
                wake();
            });
    }
    catch (const std::system_error&)
    {
        // No thread to be had: here, then.
        job = std::move(job_);
        job->write_file();
        return finish(*job);
    }
    return false;
}

bool DocumentSession::finish(SaveJob& job)
{
    if (job.autosave)
    {
        // Changes made since then count: only the file goes.
        if (job.discarded)
            remove_autosave_file();
        else
            autosave_.finish(job.ok, job.error);
        return job.ok;
    }
    const std::string name    = fs::path(job.path).filename().string();
    auto              tracker = std::exchange(saved_tracker_, std::nullopt);
    if (!job.ok)
    {
        const uint64_t toast = toast_error("Could not save " + name, job.error);
        if (toasts_ && (ask_save_path_async_fn_ || ask_save_path_fn_))
            toasts_->set_action(toast, "Save As...", [this] { save_as(); });
    }
    else
    {
        path_       = job.path;
        disk_stamp_ = job.stamp;
        tracker_    = std::move(*tracker);
        discard_autosave();
        // Edited while the file was written.
        if (tracker_.is_modified())
            autosave_.mark_dirty();
        // The file holds the current view: an older stored one is obsolete.
        if (!view_dir_.empty())
        {
            std::error_code ec;
            fs::remove(view_state_path(view_dir_, path_), ec);
        }
        view_state_saved(job.view_hash);
        SPECTRA_LOG_INFO("document", "Saved {}", path_);
        if (toasts_)
            toasts_->success("Saved " + name, ui::ToastQueue::folder_detail(path_));
        if (on_saved_)
            on_saved_(path_);
    }
    for (const Done& done : job.done)
        if (done)
            done(job.ok);
    return job.ok;
}

void DocumentSession::finish_job(bool wait)
{
    if (job_)
    {
        if (!wait && !job_->finished)
            return;
        job_->thread.join();
        const auto job = std::move(job_);
        finish(*job);
    }
    while (!job_ && !waiting_.empty())
    {
        WaitingSave next = std::move(waiting_.front());
        waiting_.erase(waiting_.begin());
        // The figures of that file may be closed by now: what the window shows
        // instead must not go over it.
        const bool to_own_file = !path_.empty() && next.path == path_;
        if (snapshot_fn_)
            drop_path_of_closed_file(snapshot());
        if (to_own_file && path_.empty())
        {
            for (const Done& done : next.done)
                if (done)
                    done(false);
            continue;
        }
        start_save(next.path, std::move(next.done));
    }
}

bool DocumentSession::saving() const
{
    return !waiting_.empty() || (job_ && !job_->autosave);
}

void DocumentSession::finish_saves()
{
    while (saving())
        finish_job(true);
}

const std::string& DocumentSession::target_path() const
{
    if (!waiting_.empty())
        return waiting_.back().path;
    return job_ && !job_->autosave ? job_->path : path_;
}

void DocumentSession::adopt_opened(const std::string& path)
{
    finish_saves();
    path_       = path;
    disk_stamp_ = file_stamp(path_);
    tracker_.mark_saved(snapshot());
    discard_autosave();
    view_state_saved();
}

void DocumentSession::detect_changes()
{
    if (!snapshot_fn_)
        return;
    const auto now = snapshot();
    drop_path_of_closed_file(now);
    if (now.figures.empty())
    {
        // Every figure is gone (closed with "Don't Save", or never made):
        // nothing is left to lose, so quitting must not ask.
        if (tracker_.is_modified())
        {
            tracker_.mark_saved(now);
            discard_autosave();
        }
        if (saved_tracker_)
            saved_tracker_->mark_saved(now);
        return;
    }
    if (saved_tracker_)
        saved_tracker_->detect(now);
    if (tracker_.detect(now))
        autosave_.mark_dirty();
    // The same when only figures are left that were always empty.  One that was
    // emptied is a change, and so is mark_modified(): both count as modified.
    if (now.blank() && path_.empty() && !saving() && tracker_.is_modified()
        && std::ranges::none_of(now.figures,
                                [this](const auto& f) { return is_figure_modified(f.first); }))
    {
        tracker_.mark_saved(now);
        discard_autosave();
    }
}

void DocumentSession::figures_opened()
{
    // A Save As that is still being written gives the window a file.
    if (path_.empty() && !saving())
        absorb_external_changes();
}

void DocumentSession::data_file_plotted(FigureId id)
{
    if (path_.empty() && !saving() && snapshot_fn_)
        tracker_.set_plotted(id, snapshot());
}

void DocumentSession::absorb_external_changes()
{
    if (!snapshot_fn_)
        return;
    const auto now = snapshot();
    tracker_.absorb(now);
    if (saved_tracker_)
        saved_tracker_->absorb(now);
}

void DocumentSession::mark_modified()
{
    if (saved_tracker_)
        saved_tracker_->mark_modified();
    tracker_.mark_modified();
    autosave_.mark_dirty();
}

// ─── Moving a figure to another window ───────────────────────────────────────

DocumentSession::HandedFigure DocumentSession::hand_over_figure(FigureId id)
{
    finish_saves();
    // Edits made since the last check go along too.
    const auto now = snapshot();
    if (tracker_.detect(now))
        autosave_.mark_dirty();

    HandedFigure out;
    out.forced = tracker_.is_forced();
    out.state  = tracker_.take_figure(id);
    const bool file_left_here =
        std::any_of(now.figures.begin(),
                    now.figures.end(),
                    [&](const auto& f) { return f.first != id && tracker_.was_saved(f.first); });
    if (!path_.empty() && tracker_.was_saved(id) && !file_left_here)
    {
        flush_view_state();
        out.path           = std::exchange(path_, {});
        out.disk_stamp     = std::exchange(disk_stamp_, {});
        out.others_in_file = tracker_.saved_figure_count() > 1;
    }
    else
    {
        out.left_file = !path_.empty();
    }
    // Work restored after a crash keeps its copy until an autosave has it.
    if (now.figures.size() <= 1)
    {
        out.restored_files = std::exchange(restored_files_, {});
        out.restored_at    = restored_at_;
    }
    return out;
}

void DocumentSession::hand_over_done()
{
    const auto now = snapshot();
    if (now.figures.empty())
    {
        // Everything went to another window: nothing is lost when this closes.
        path_.clear();
        tracker_.mark_saved(now);
        discard_autosave();
        return;
    }
    // Without a file, a tab that went elsewhere is not a change to save.
    if (path_.empty() && !tracker_.is_modified())
        tracker_.absorb(now);
    else
        tracker_.detect(now);
    if (tracker_.is_modified())
        autosave_.mark_dirty();
    else
        discard_autosave();
}

void DocumentSession::adopt_figure(FigureId id, HandedFigure figure)
{
    finish_saves();
    const auto now   = snapshot();
    const bool alone = now.figures.size() <= 1;
    const bool took  = path_.empty() && !figure.path.empty();
    if (took)
    {
        path_       = figure.path;
        disk_stamp_ = figure.disk_stamp;
        tracker_.set_saved_figure(id);
        view_state_saved();
    }
    DocumentTracker::Entry state = figure.state;
    // Unsaved here unless the file of this window has the figure.
    if (!path_.empty() && tracker_.was_saved(id))
        state.unfiled = figure.forced || (took && (figure.others_in_file || !alone));
    else
        state.unfiled =
            state.added || state.unfiled || figure.forced || figure.left_file || !path_.empty();
    state.added = false;
    tracker_.put_figure(id, state, now);
    if (path_.empty() && !tracker_.is_modified())
        tracker_.absorb(now);
    else
        tracker_.detect(now);
    if (!figure.restored_files.empty())
    {
        for (const std::string& file : figure.restored_files)
            restored_files_.push_back(claim_autosave(file));
        restored_at_ = std::max(restored_at_, figure.restored_at);
    }
    if (tracker_.is_modified())
        autosave_.mark_dirty();
}

void DocumentSession::adopt_file(const std::string& path, std::string stamp)
{
    finish_saves();
    path_       = path;
    disk_stamp_ = std::move(stamp);
    tracker_.set_filed(snapshot());
    view_state_saved();
    if (!tracker_.is_modified())
        discard_autosave();
}

void DocumentSession::adopt_restored(const std::string& path,
                                     std::string        stamp,
                                     const std::string& autosave)
{
    adopt_file(path, std::move(stamp));
    mark_modified();
    if (!autosave.empty())
        restored_files_.push_back(claim_autosave(autosave));
    restored_at_ = WorkspaceAutosave::Clock::now();
}

void DocumentSession::set_ask_untitled(bool ask)
{
    ask_untitled_ = ask;
    if (viewer_document())
        discard_autosave();
}

bool DocumentSession::confirm_close_window(std::function<void()> close_again, uint64_t attempt)
{
    // What it was asked to save has to be on the disk, or known to have failed.
    finish_saves();
    const bool answered = close_confirmed_ && close_confirmed_attempt_ == attempt;
    if (answered || !tracker_.is_modified() || viewer_document())
    {
        flush_view_state();
        return true;
    }
    prompt_.request(UnsavedChangesPrompt::Reason::Quit,
                    true,
                    [this, attempt, close_again = std::move(close_again)]()
                    {
                        close_confirmed_         = true;
                        close_confirmed_attempt_ = attempt;
                        if (close_again)
                            close_again();
                    });
    return false;
}

bool DocumentSession::resolve_prompt(UnsavedChangesPrompt::Choice choice)
{
    if (choice == UnsavedChangesPrompt::Choice::Save && prompt_.is_open())
    {
        // The pending action (close, quit, open) runs once the file is
        // written, which may be after another question (Save As, a file that
        // changed on disk).  A cancelled one or a failed write keeps
        // everything as it was.
        auto       ran    = std::make_shared<bool>(false);
        const auto reason = prompt_.reason();
        save(
            [this, ran, reason, subject = prompt_.subject(), proceed = prompt_.take_pending()](
                bool saved)
            {
                if (!saved)
                    return;
                // Edited while the file was written: that is not in it.
                if (is_modified())
                {
                    prompt_.request(reason, true, proceed, subject);
                    return;
                }
                *ran = true;
                if (proceed)
                    proceed();
            });
        return *ran;
    }
    // A window that closes keeps its autosave until it does (closing()): a
    // question in another window may still be cancelled.
    const bool closes = prompt_.reason() == UnsavedChangesPrompt::Reason::Quit;
    const bool ran    = prompt_.resolve(choice);
    if (ran && !closes && choice == UnsavedChangesPrompt::Choice::DontSave)
        discard_autosave();
    return ran;
}

void DocumentSession::closing()
{
    discard_autosave();
    closing_ = true;
}

// ─── Autosave ────────────────────────────────────────────────────────────────

std::string DocumentSession::default_autosave_dir()
{
    return autosave_dir_for(current_program_name());
}

std::string DocumentSession::autosave_dir_for(std::string_view program)
{
    fs::path dir = user_config_dir();
    if (dir.empty())
        dir = fs::path(".") / ".config" / "spectra";
    std::string clean;
    for (char c : program)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                        || c == '.' || c == '_' || c == '-';
        clean += ok ? c : '_';
    }
    if (clean.empty() || clean.find_first_not_of('.') == std::string::npos)
        clean = "spectra";
    return (dir / "autosave" / clean).string();
}

std::string DocumentSession::current_program_name()
{
    fs::path exe;
#ifdef _WIN32
    wchar_t     buf[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        exe = fs::path(std::wstring(buf, n));
#elif defined(__linux__)
    std::error_code ec;
    exe = fs::read_symlink("/proc/self/exe", ec);
#endif
    std::string name = exe.stem().string();
#if defined(__APPLE__)
    if (name.empty())
    {
        if (const char* prog = getprogname())
            name = prog;
    }
#endif
    return name.empty() ? std::string("spectra") : name;
}

void DocumentSession::enable_autosave(const std::string& dir)
{
    autosave_dir_          = dir;
    session_id_            = std::to_string(current_pid()) + "-" + random_token();
    const std::string file = "autosave-" + session_id_ + SPECTRA_EXT;
    autosave_.set_autosave_path((fs::path(dir) / file).string());
    autosave_enabled_ = true;
}

void DocumentSession::lock_autosaves()
{
    if (lock_ || !autosave_enabled_)
        return;
    std::error_code ec;
    fs::create_directories(autosave_dir_, ec);
    lock_ = std::make_unique<AutosaveLock>(fs::path(autosave_dir_) / (session_id_ + LOCK_EXT));
}

std::string DocumentSession::claim_autosave(const std::string& file)
{
    if (!autosave_enabled_)
        return file;
    lock_autosaves();
    const fs::path claimed =
        fs::path(autosave_dir_)
        / ("recovering-" + session_id_ + "x" + std::to_string(claimed_++) + SPECTRA_EXT);
    std::error_code ec;
    fs::rename(file, claimed, ec);
    if (ec)
        return file;
    fs::rename(recovery_info_path(file), recovery_info_path(claimed.string()), ec);
    return claimed.string();
}

void DocumentSession::tick_autosave()
{
    finish_job(false);
    tick_view_state();
    if (!autosave_enabled_ || closing_ || !tracker_.is_modified() || viewer_document())
        return;
    if (!job_ && autosave_.due())
        start_autosave();
    // Said once per reason: the next tries come every minute.
    if (autosave_.last_error() != autosave_error_told_)
    {
        autosave_error_told_ = autosave_.last_error();
        if (toasts_ && !autosave_error_told_.empty())
            toasts_->warning("Autosave does not work",
                             autosave_error_told_ + ". Save the workspace to keep your changes.");
    }
    // The restored work is in this window's autosave now.
    if (!restored_files_.empty() && autosave_.saved_since(restored_at_))
        remove_restored_files();
}

void DocumentSession::flush_autosave()
{
    if (!autosave_enabled_ || closing_)
        return;
    detect_changes();
    finish_saves();
    finish_job(true);
    if (!tracker_.is_modified() || viewer_document())
        return;
    if (autosave_.has_unsaved_changes())
    {
        start_autosave();
        finish_job(true);
    }
    if (!restored_files_.empty() && autosave_.saved_since(restored_at_))
        remove_restored_files();
}

void DocumentSession::remove_restored_files()
{
    for (const auto& file : restored_files_)
    {
        std::error_code ec;
        fs::remove(file, ec);
        fs::remove(recovery_info_path(file), ec);
    }
    restored_files_.clear();
}

void DocumentSession::discard_autosave()
{
    autosave_.clear_dirty();
    // One being written goes when it is done (finish()).
    if (job_ && job_->autosave)
        job_->discarded = true;
    // Saved or discarded: the restored work needs no other copy.
    remove_restored_files();
    remove_autosave_file();
}

void DocumentSession::remove_autosave_file()
{
    if (!autosave_enabled_ || autosave_.autosave_path().empty())
        return;
    std::error_code ec;
    fs::remove(autosave_.autosave_path(), ec);
    fs::remove(recovery_info_path(autosave_.autosave_path()), ec);
}

// ─── View state ──────────────────────────────────────────────────────────────

std::string DocumentSession::default_view_state_dir()
{
    fs::path dir = user_config_dir();
    if (dir.empty())
        dir = fs::path(".") / ".config" / "spectra";
    return (dir / "view_state").string();
}

std::string DocumentSession::view_state_path(const std::string& dir, const std::string& document)
{
    std::error_code ec;
    fs::path        abs = fs::weakly_canonical(fs::absolute(document, ec), ec);
    if (ec || abs.empty())
        abs = document;
    const std::string key = abs.generic_string();
    uint64_t          h   = 1469598103934665603ULL;
    for (unsigned char ch : key)
        h = (h ^ ch) * 1099511628211ULL;
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.view", static_cast<unsigned long long>(h));
    return (fs::path(dir) / name).string();
}

std::string DocumentSession::load_view_state(const std::string& document) const
{
    if (view_dir_.empty() || document.empty())
        return {};
    std::ifstream in(view_state_path(view_dir_, document), std::ios::binary);
    if (!in)
        return {};
    std::string stamp;
    if (!std::getline(in, stamp) || stamp.empty() || stamp != file_stamp(document))
        return {};
    std::ostringstream rest;
    rest << in.rdbuf();
    return rest.str();
}

void DocumentSession::view_state_saved()
{
    view_state_saved(view_hash_fn_ ? view_hash_fn_() : 0);
}

void DocumentSession::view_state_saved(uint64_t hash)
{
    view_tracked_ = static_cast<bool>(view_hash_fn_);
    if (view_tracked_)
        view_saved_hash_ = view_last_hash_ = hash;
}

void DocumentSession::tick_view_state()
{
    if (!view_tracked_ || view_dir_.empty() || path_.empty())
        return;
    const uint64_t now_hash = view_hash_fn_();
    const auto     now      = std::chrono::steady_clock::now();
    if (now_hash != view_last_hash_)
    {
        // Still moving (drag, animated zoom, live data): wait until it rests.
        view_last_hash_  = now_hash;
        view_changed_at_ = now;
        return;
    }
    if (now_hash != view_saved_hash_ && now - view_changed_at_ >= view_debounce_)
        flush_view_state();
}

void DocumentSession::flush_view_state()
{
    if (!view_tracked_ || view_dir_.empty() || path_.empty() || !view_capture_fn_)
        return;
    const uint64_t now_hash = view_hash_fn_();
    if (now_hash == view_saved_hash_)
        return;
    const std::string stamp = file_stamp(path_);
    const std::string view  = view_capture_fn_();
    if (stamp.empty() || view.empty())
        return;
    std::error_code ec;
    fs::create_directories(view_dir_, ec);
    const std::string file = view_state_path(view_dir_, path_);
    const std::string tmp  = file + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << stamp << '\n' << view;
        if (!out)
        {
            fs::remove(tmp, ec);
            return;
        }
    }
    fs::rename(tmp, file, ec);
    if (ec)
    {
        fs::remove(tmp, ec);
        return;
    }
    view_saved_hash_ = view_last_hash_ = now_hash;
}

// ─── Recovery info sidecar ───────────────────────────────────────────────────

std::string DocumentSession::recovery_info_path(const std::string& autosave_file)
{
    return autosave_file + ".info";
}

bool DocumentSession::write_recovery_info(const std::string&  autosave_file,
                                          const RecoveryInfo& info)
{
    std::ofstream out(recovery_info_path(autosave_file), std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    // One "key=value" per line; the path is last and may hold anything but a newline.
    out << "figures=" << info.figures << "\n";
    out << "stamp=" << info.disk_stamp << "\n";
    out << "path=" << info.original_path << "\n";
    return out.good();
}

DocumentSession::RecoveryInfo DocumentSession::read_recovery_info(const std::string& autosave_file)
{
    RecoveryInfo  info;
    std::ifstream in(recovery_info_path(autosave_file), std::ios::binary);
    std::string   line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("figures=", 0) == 0)
        {
            size_t n = 0;
            for (size_t i = 8; i < line.size() && line[i] >= '0' && line[i] <= '9' && i < 16; ++i)
                n = n * 10 + static_cast<size_t>(line[i] - '0');
            info.figures = n;
        }
        else if (line.rfind("stamp=", 0) == 0)
        {
            info.disk_stamp = line.substr(6);
        }
        else if (line.rfind("path=", 0) == 0)
        {
            info.original_path = line.substr(5);
        }
    }
    std::error_code ec;
    const auto      mtime = fs::last_write_time(autosave_file, ec);
    if (!ec)
    {
        // file_time -> system_clock without C++20 clock_cast (not everywhere yet).
        const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            mtime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        info.saved_unix = static_cast<int64_t>(std::chrono::system_clock::to_time_t(sys));
    }
    return info;
}

std::string DocumentSession::recovery_question() const
{
    return recovery_question(recovery_infos_);
}

std::string DocumentSession::recovery_question(const std::vector<RecoveryInfo>& infos)
{
    auto clock_time = [](int64_t unix_s) -> std::string
    {
        if (unix_s <= 0)
            return {};
        const std::time_t t = static_cast<std::time_t>(unix_s);
        std::tm           tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        return buf;
    };
    if (infos.empty())
        return "Restore unsaved changes?";
    int64_t latest = 0;
    for (const auto& i : infos)
        latest = std::max(latest, i.saved_unix);
    const std::string when = clock_time(latest);

    if (infos.size() > 1)
    {
        std::string q =
            "Restore unsaved changes to " + std::to_string(infos.size()) + " workspaces";
        if (!when.empty())
            q += " (last autosaved " + when + ")";
        return q + "?";
    }
    const RecoveryInfo& i = infos.front();
    std::string         q = "Restore unsaved changes to ";
    q += i.original_path.empty() ? std::string("an untitled workspace")
                                 : fs::path(i.original_path).filename().string();
    std::string detail;
    if (i.figures > 0)
        detail = std::to_string(i.figures) + (i.figures == 1 ? " figure" : " figures");
    if (!when.empty())
        detail += (detail.empty() ? "" : ", ") + ("autosaved " + when);
    if (!detail.empty())
        q += " (" + detail + ")";
    return q + "?";
}

int64_t DocumentSession::autosave_pid(const std::string& file_name)
{
    std::string_view name(file_name);
    for (std::string_view prefix : {std::string_view("autosave-"), std::string_view("recovering-")})
    {
        if (name.substr(0, prefix.size()) != prefix)
            continue;
        name.remove_prefix(prefix.size());
        if (name.size() < std::char_traits<char>::length(SPECTRA_EXT)
            || name.substr(name.size() - std::char_traits<char>::length(SPECTRA_EXT))
                   != SPECTRA_EXT)
            return -1;
        int64_t pid    = 0;
        size_t  digits = 0;
        while (digits < name.size() && name[digits] >= '0' && name[digits] <= '9' && digits < 18)
        {
            pid = pid * 10 + (name[digits] - '0');
            ++digits;
        }
        if (digits == 0 || digits >= name.size() || name[digits] != '-')
            return -1;
        return pid;
    }
    return -1;
}

bool DocumentSession::process_alive(int64_t pid)
{
    if (pid <= 0)
        return false;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return false;
    DWORD code = 0;
    BOOL  ok   = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;
    return errno == EPERM;
#endif
}

std::vector<std::string> DocumentSession::find_orphan_autosaves(
    const std::string&                  dir,
    const std::function<bool(int64_t)>& is_alive)
{
    std::vector<std::pair<fs::file_time_type, std::string>> found;
    std::error_code                                         ec;
    if (dir.empty() || !fs::is_directory(dir, ec))
        return {};
    const std::function<bool(int64_t)> alive = is_alive ? is_alive : process_alive;
    for (const auto& entry : fs::directory_iterator(dir, ec))
    {
        if (!entry.is_regular_file(ec))
            continue;
        const std::string name = entry.path().filename().string();
        const int64_t     pid  = autosave_pid(name);
        if (pid < 0 || session_alive(entry.path(), pid, alive))
            continue;
        found.emplace_back(entry.last_write_time(ec), entry.path().string());
    }
    std::sort(found.begin(),
              found.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::string> out;
    for (auto& f : found)
        out.push_back(std::move(f.second));
    return out;
}

namespace
{

// What a process that ended while it wrote an autosave left behind.
void remove_unfinished_autosaves(const std::string& dir)
{
    constexpr std::string_view TMP = ".tmp";
    std::error_code            ec;
    std::vector<fs::path>      stale;
    for (const auto& entry : fs::directory_iterator(dir, ec))
    {
        const std::string name = entry.path().filename().string();
        if (!name.ends_with(TMP))
            continue;
        const int64_t pid = DocumentSession::autosave_pid(name.substr(0, name.size() - TMP.size()));
        if (pid >= 0 && !session_alive(entry.path(), pid, DocumentSession::process_alive))
            stale.push_back(entry.path());
    }
    for (const auto& file : stale)
        fs::remove(file, ec);
}

}   // namespace

bool DocumentSession::check_recovery()
{
    if (recovery_checked_ || !autosave_enabled_)
        return recovery_pending();
    recovery_checked_ = true;

    remove_unfinished_autosaves(autosave_dir_);
    for (const auto& file : find_orphan_autosaves(autosave_dir_))
    {
        // Fails if another window took it first.
        const std::string claimed = claim_autosave(file);
        if (claimed == file)
            continue;
        recovery_files_.push_back(claimed);
        recovery_infos_.push_back(read_recovery_info(claimed));
    }
    remove_unused_locks(autosave_dir_);
    return recovery_pending();
}

size_t DocumentSession::restore_recovery()
{
    finish_saves();
    size_t       restored       = 0;
    size_t       in_own_windows = 0;
    RecoveryInfo here;   // the file that the work restored into this window belongs to
    // Not offered again, but kept: it may hold work that another version or a
    // person can still read.
    const auto put_aside = [this](const std::string& file) -> std::string
    {
        const fs::path  dir = fs::path(autosave_dir_) / "damaged";
        const fs::path  to  = dir / fs::path(file).filename();
        std::error_code ec;
        fs::create_directories(dir, ec);
        fs::rename(file, to, ec);
        if (ec)
            return file;   // stays where it is
        fs::rename(recovery_info_path(file), recovery_info_path(to.string()), ec);
        return to.string();
    };
    const auto name_of = [this](size_t i) -> std::string
    {
        const std::string path = i < recovery_infos_.size() ? recovery_infos_[i].original_path : "";
        return path.empty() ? "an untitled workspace" : fs::path(path).filename().string();
    };
    bool in_part = false;
    // Only an empty, unsaved window becomes that file again; restored into a
    // window that already shows something it stays "unsaved work" (saving
    // must not overwrite the original with a mix).
    const bool into_empty = path_.empty() && (!snapshot_fn_ || snapshot_fn_().figures.empty());
    for (size_t i = 0; i < recovery_files_.size(); ++i)
    {
        const std::string& file = recovery_files_[i];
        const RecoveryInfo info = i < recovery_infos_.size() ? recovery_infos_[i] : RecoveryInfo{};
        size_t             damaged = 0;
        // The first one goes into this window, each other one into its own.
        const bool own_window = restored > 0 && open_restored_fn_;
        if (own_window ? open_restored_fn_(file, info, damaged)
                       : open_fn_ && open_fn_(file, damaged))
        {
            ++restored;
            in_own_windows += own_window ? 1 : 0;
            if (damaged > 0)
            {
                in_part                = true;
                const std::string kept = put_aside(file);
                if (toasts_)
                    toasts_->warning("Restored " + name_of(i) + " in part",
                                     std::to_string(damaged)
                                         + " damaged figure(s) were left out. The autosave is "
                                           "kept as "
                                         + kept);
                continue;
            }
            if (own_window)
                continue;   // that window keeps it
            here = restored == 1 ? info : RecoveryInfo{};
            // Kept until the autosave holds it: a crash before then must not
            // lose the work the user just restored.
            restored_files_.push_back(file);
            continue;
        }
        toast_error("Could not restore the autosave of " + name_of(i),
                    "It is damaged or from a newer Spectra. Kept as " + put_aside(file));
    }
    restored_at_ = WorkspaceAutosave::Clock::now();
    recovery_files_.clear();
    recovery_infos_.clear();
    if (restored > 0)
    {
        // The recovered work is unsaved changes to the file it came from:
        // the title names that file and Save writes back to it.
        if (into_empty)
        {
            path_       = here.original_path;
            disk_stamp_ = here.disk_stamp;
            tracker_.mark_saved(snapshot());   // these are the figures of that file
        }
        mark_modified();
        std::string detail = "Recovered from the last session. Save to keep it.";
        if (in_own_windows > 0)
            detail += in_own_windows == 1 ? " Another workspace is in a window of its own."
                                          : " " + std::to_string(in_own_windows)
                                                + " more workspaces are in windows of their own.";
        if (toasts_ && !in_part)
            toasts_->success(
                path_.empty() || !into_empty
                    ? std::string("Restored unsaved work")
                    : "Restored unsaved changes to " + fs::path(path_).filename().string(),
                detail);
    }
    return restored;
}

void DocumentSession::discard_recovery()
{
    for (const auto& file : recovery_files_)
    {
        std::error_code ec;
        fs::remove(file, ec);
        fs::remove(recovery_info_path(file), ec);
    }
    recovery_files_.clear();
    recovery_infos_.clear();
}

}   // namespace spectra
