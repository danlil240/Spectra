#include "file_dialog.hpp"

#include <spectra/logger.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <thread>

#include "ui/native_dialog_policy.hpp"

#if !defined(_WIN32) && !defined(__APPLE__)
    #define SPECTRA_FILE_DIALOG_CHILD 1
    #include <cerrno>
    #include <csignal>
    #include <fcntl.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
#else
    #include "../../../third_party/tinyfiledialogs.h"
    #ifdef _WIN32
        #ifndef NOMINMAX
            #define NOMINMAX
        #endif
        #include <windows.h>
        // After windows.h.
        #include <objbase.h>
    #endif
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/theme.hpp"
    #include "ui/theme/theme_imgui.hpp"
#endif

namespace spectra
{

namespace fs = std::filesystem;

namespace
{

std::string home_dir()
{
    const char* home = std::getenv("HOME");
#ifdef _WIN32
    if (!home || !*home)
        home = std::getenv("USERPROFILE");
#endif
    return (home && *home) ? std::string(home) : std::string("/");
}

std::string with_trailing_slash(std::string dir)
{
    if (dir.empty() || (dir.back() != '/' && dir.back() != '\\'))
        dir += '/';
    return dir;
}

std::string joined_patterns(const FileDialogRequest& req)
{
    std::string out;
    for (const auto& p : req.patterns)
    {
        if (!out.empty())
            out += ' ';
        out += p;
    }
    return out;
}

// "*.png" -> ".png"; anything else (no single extension) -> "".
std::string extension_of_pattern(const std::string& pattern)
{
    if (pattern.size() > 2 && pattern[0] == '*' && pattern[1] == '.'
        && pattern.find_first_of("*?[", 1) == std::string::npos)
        return pattern.substr(1);
    return {};
}

// `path` with the extension of the request's file type.  With several types
// the first one, unless the path has one of the others.
std::string with_wanted_extension(const FileDialogRequest& req, const std::string& path)
{
    for (const std::string& pattern : req.patterns)
    {
        if (with_extension(path, extension_of_pattern(pattern)) == path)
            return path;
    }
    return req.patterns.empty() ? path
                                : with_extension(path, extension_of_pattern(req.patterns.front()));
}

}   // namespace

// ─── Pure helpers ────────────────────────────────────────────────────────────

std::string with_extension(const std::string& path, std::string_view ext)
{
    const auto same = [](char a, char b)
    {
        return std::tolower(static_cast<unsigned char>(a))
               == std::tolower(static_cast<unsigned char>(b));
    };
    if (path.size() >= ext.size()
        && std::equal(ext.begin(), ext.end(), path.end() - static_cast<long>(ext.size()), same))
        return path;
    return path + std::string(ext);
}

std::string expand_user_path(const std::string& path)
{
    if (path == "~")
        return home_dir();
    if (path.size() >= 2 && path[0] == '~' && (path[1] == '/' || path[1] == '\\'))
        return with_trailing_slash(home_dir()) + path.substr(2);
    return path;
}

std::string file_dialog_default_path(const FileDialogRequest& req)
{
    std::string     dir = req.start_dir.empty() ? home_dir() : expand_user_path(req.start_dir);
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        dir = home_dir();
    dir = with_trailing_slash(dir);
    return req.kind == FileDialogRequest::Kind::Save ? dir + req.default_name : dir;
}

std::vector<std::string> file_dialog_zenity_args(const FileDialogRequest& req)
{
    // No --attach: it needs an EWMH window manager and makes zenity fail
    // without one.
    std::vector<std::string> args = {"zenity", "--file-selection"};
    if (req.kind == FileDialogRequest::Kind::Save)
    {
        args.emplace_back("--save");
        args.emplace_back("--confirm-overwrite");
    }
    if (req.kind == FileDialogRequest::Kind::Folder)
        args.emplace_back("--directory");
    args.emplace_back("--title=" + req.title);
    args.emplace_back("--filename=" + file_dialog_default_path(req));
    if (!req.patterns.empty())
    {
        std::string filter = "--file-filter=";
        if (!req.description.empty())
            filter += req.description + " | ";
        filter += joined_patterns(req);
        args.push_back(std::move(filter));
        args.emplace_back("--file-filter=All files | *");
    }
    return args;
}

std::vector<std::string> file_dialog_kdialog_args(const FileDialogRequest& req)
{
    std::vector<std::string> args = {"kdialog", "--title", req.title};
    args.emplace_back(req.kind == FileDialogRequest::Kind::Save     ? "--getsavefilename"
                      : req.kind == FileDialogRequest::Kind::Folder ? "--getexistingdirectory"
                                                                    : "--getopenfilename");
    args.push_back(file_dialog_default_path(req));
    if (!req.patterns.empty())
    {
        const std::string label = req.description.empty() ? std::string("Files") : req.description;
        args.push_back(label + " (" + joined_patterns(req) + ")");
    }
    return args;
}

std::string complete_path(const std::string& typed, std::vector<std::string>* candidates)
{
    if (candidates)
        candidates->clear();
    const std::string expanded = expand_user_path(typed);
    const size_t      slash    = expanded.find_last_of("/\\");
    const std::string dir =
        slash == std::string::npos ? std::string(".") : expanded.substr(0, slash + 1);
    const std::string prefix = slash == std::string::npos ? expanded : expanded.substr(slash + 1);
    const std::string head   = slash == std::string::npos ? std::string() : dir;

    std::vector<std::string> matches;
    std::error_code          ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end;
         it.increment(ec))
    {
        std::string name = it->path().filename().string();
        if (name.empty() || name.compare(0, prefix.size(), prefix) != 0)
            continue;
        if (name[0] == '.' && prefix.empty())
            continue;   // hidden entries only when asked for
        std::error_code dec;
        if (it->is_directory(dec))
            name += '/';
        matches.push_back(std::move(name));
    }
    std::sort(matches.begin(), matches.end());
    if (matches.empty())
        return expanded;

    std::string common = matches.front();
    for (const auto& m : matches)
    {
        size_t n = 0;
        while (n < common.size() && n < m.size() && common[n] == m[n])
            ++n;
        common.resize(n);
    }
    if (candidates && matches.size() > 1)
        *candidates = matches;
    return common.size() >= prefix.size() ? head + common : expanded;
}

PromptValidation validate_prompt_path(const FileDialogRequest& req,
                                      const std::string&       typed,
                                      bool                     overwrite_confirmed)
{
    PromptValidation v;
    std::string      text = typed;
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    while (!text.empty() && text.front() == ' ')
        text.erase(text.begin());
    if (text.empty())
    {
        v.message = "Type a file path";
        return v;
    }
    fs::path p(expand_user_path(text));
    if (p.is_relative())
    {
        const std::string base = file_dialog_default_path(
            FileDialogRequest{FileDialogRequest::Kind::Open, {}, req.start_dir, {}, {}, {}});
        p = fs::path(base) / p;
    }
    std::error_code ec;
    p = p.lexically_normal();

    if (req.kind == FileDialogRequest::Kind::Folder)
    {
        v.ok = fs::is_directory(p, ec);
        if (v.ok)
            v.path = p.has_filename() ? p.string() : p.parent_path().string();
        else
            v.message = "Folder not found: " + p.string();
        return v;
    }
    if (req.kind == FileDialogRequest::Kind::Open)
    {
        if (fs::is_directory(p, ec))
        {
            v.message = "That is a folder: add a file name (Tab completes)";
            return v;
        }
        if (!fs::is_regular_file(p, ec))
        {
            v.message = "File not found: " + p.string();
            return v;
        }
        v.ok   = true;
        v.path = p.string();
        return v;
    }

    if (fs::is_directory(p, ec) || text.back() == '/' || text.back() == '\\')
    {
        v.message = "That is a folder: add a file name";
        return v;
    }
    p                     = with_wanted_extension(req, p.string());
    const fs::path parent = p.parent_path();
    if (!parent.empty() && !fs::is_directory(parent, ec))
    {
        v.message = "Folder does not exist: " + parent.string();
        return v;
    }
    v.path = p.string();
    if (fs::exists(p, ec) && !overwrite_confirmed)
    {
        v.needs_overwrite_confirm = true;
        v.message = p.filename().string() + " already exists. Press Enter again to replace it.";
        return v;
    }
    v.ok = true;
    return v;
}

// ─── Native child process (Linux / other Unix) ──────────────────────────────

struct FileDialogService::Child
{
#ifdef SPECTRA_FILE_DIALOG_CHILD
    pid_t                                 pid    = -1;
    int                                   out_fd = -1;
    int                                   err_fd = -1;
    std::string                           out;
    std::string                           err;
    std::string                           backend;
    std::chrono::steady_clock::time_point started;

    ~Child()
    {
        if (out_fd >= 0)
            ::close(out_fd);
        if (err_fd >= 0)
            ::close(err_fd);
        if (pid > 0)
        {
            // Still running (cancelled or shutting down): stop and reap it.
            ::kill(pid, SIGTERM);
            int status = 0;
            ::waitpid(pid, &status, 0);
        }
    }
#endif
};

#ifdef SPECTRA_FILE_DIALOG_CHILD
namespace
{

bool program_in_path(const std::string& name)
{
    const char* path_env = std::getenv("PATH");
    std::string path     = (path_env && *path_env) ? path_env : "/usr/bin:/usr/local/bin:/bin";
    size_t      pos      = 0;
    while (pos <= path.size())
    {
        size_t end = path.find(':', pos);
        if (end == std::string::npos)
            end = path.size();
        const std::string dir = path.substr(pos, end - pos);
        if (!dir.empty() && ::access((dir + "/" + name).c_str(), X_OK) == 0)
            return true;
        pos = end + 1;
    }
    return false;
}

// Minimal environment for the dialog helper.  Everything else is dropped so a
// workspace LD_LIBRARY_PATH, snap overrides or ROS variables never reach a
// (possibly snap-packaged) zenity and crash it at load time.
std::vector<std::string> child_environment()
{
    static constexpr const char* kept[] = {
        "DISPLAY",
        "WAYLAND_DISPLAY",
        "XAUTHORITY",
        "HOME",
        "USER",
        "LOGNAME",
        "PATH",
        "LANG",
        "LC_ALL",
        "XDG_RUNTIME_DIR",
        "XDG_CURRENT_DESKTOP",
        "XDG_SESSION_TYPE",
        "DBUS_SESSION_BUS_ADDRESS",
        "KDE_FULL_SESSION",
        "KDE_SESSION_VERSION",
        "GTK_THEME",
    };
    std::vector<std::string> env;
    bool                     has_path    = false;
    bool                     has_display = false;
    for (const char* name : kept)
    {
        const char* v = std::getenv(name);
        if (!v || !*v)
            continue;
        env.push_back(std::string(name) + "=" + v);
        has_path    = has_path || std::strcmp(name, "PATH") == 0;
        has_display = has_display || std::strcmp(name, "DISPLAY") == 0;
    }
    if (!has_path)
        env.emplace_back("PATH=/usr/bin:/usr/local/bin:/bin");
    // With an X display available use it (XWayland included): GTK on Wayland
    // cannot place the dialog over our X11 window.
    if (has_display)
        env.emplace_back("GDK_BACKEND=x11");
    return env;
}

void set_nonblocking(int fd)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

void drain(int fd, std::string& into)
{
    if (fd < 0)
        return;
    char buf[4096];
    for (;;)
    {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0)
        {
            if (into.size() < (1u << 20))
                into.append(buf, static_cast<size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
}

enum class ChildOutcome
{
    Running,
    Accepted,
    Cancelled,
    Failed,
};

bool looks_fatal(const std::string& err)
{
    static constexpr const char* patterns[] = {
        "annot open display",
        "symbol lookup error",
        "error while loading shared libraries",
        "could not connect to display",
        "Could not connect to display",
        "no Qt platform plugin",
    };
    for (const char* p : patterns)
        if (err.find(p) != std::string::npos)
            return true;
    return false;
}

}   // namespace

static std::unique_ptr<FileDialogService::Child> spawn_child(const std::string& backend,
                                                             const std::vector<std::string>& args);
static ChildOutcome poll_child(FileDialogService::Child& c, std::string& path, std::string& why);
#endif

#ifdef SPECTRA_FILE_DIALOG_CHILD
static std::unique_ptr<FileDialogService::Child> spawn_child(const std::string& backend,
                                                             const std::vector<std::string>& args)
{
    int out_pipe[2];
    int err_pipe[2];
    if (::pipe(out_pipe) != 0)
        return nullptr;
    if (::pipe(err_pipe) != 0)
    {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        return nullptr;
    }

    // Everything the child needs is built before fork(): after it only
    // async-signal-safe calls are made.
    std::vector<char*> argv;
    for (const auto& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    const std::vector<std::string> env = child_environment();
    std::vector<char*>             envp;
    for (const auto& e : env)
        envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0)
    {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        return nullptr;
    }
    if (pid == 0)
    {
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        // The helper must never read our stdin (a terminal or a pipe).
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0)
        {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull != STDIN_FILENO)
                ::close(devnull);
        }
    #if defined(__linux__)
        ::execvpe(argv[0], argv.data(), envp.data());
    #else
        ::execvp(argv[0], argv.data());
    #endif
        ::_exit(127);
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    auto child     = std::make_unique<FileDialogService::Child>();
    child->pid     = pid;
    child->out_fd  = out_pipe[0];
    child->err_fd  = err_pipe[0];
    child->backend = backend;
    child->started = std::chrono::steady_clock::now();
    set_nonblocking(child->out_fd);
    set_nonblocking(child->err_fd);
    return child;
}

static ChildOutcome poll_child(FileDialogService::Child& c, std::string& path, std::string& why)
{
    drain(c.out_fd, c.out);
    drain(c.err_fd, c.err);
    int         status = 0;
    const pid_t r      = ::waitpid(c.pid, &status, WNOHANG);
    if (r == 0)
        return ChildOutcome::Running;
    c.pid = -1;
    drain(c.out_fd, c.out);
    drain(c.err_fd, c.err);
    if (r < 0)
    {
        why = "could not wait for " + c.backend;
        return ChildOutcome::Failed;
    }

    std::string result = c.out;
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r'))
        result.pop_back();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - c.started).count();
    const bool exited = WIFEXITED(status);
    const int  code   = exited ? WEXITSTATUS(status) : -1;
    if (exited && code == 0 && !result.empty())
    {
        path = result;
        return ChildOutcome::Accepted;
    }
    // Exit code 1 is "cancelled" for both helpers, but also what GTK / Qt
    // return when they cannot open the display: nobody cancels a dialog in a
    // fraction of a second, and a start-up failure says so on stderr.
    if (exited && code == 1 && !looks_fatal(c.err) && elapsed >= 0.3)
        return ChildOutcome::Cancelled;
    if (exited && code == 0)
        return ChildOutcome::Cancelled;   // accepted with an empty selection
    std::string detail = c.err;
    if (detail.size() > 200)
        detail.resize(200);
    while (!detail.empty() && (detail.back() == '\n' || detail.back() == '\r'))
        detail.pop_back();
    why = c.backend
          + (exited ? " exited with code " + std::to_string(code) : std::string(" crashed"))
          + (detail.empty() ? std::string() : ": " + detail);
    return ChildOutcome::Failed;
}
#endif

// ─── Blocking dialog on a thread (Windows, macOS) ───────────────────────────

struct FileDialogService::Worker
{
    std::mutex  mutex;
    bool        done = false;
    std::string path;

    bool finished()
    {
        std::lock_guard lock(mutex);
        return done;
    }
};

#ifndef SPECTRA_FILE_DIALOG_CHILD
namespace
{

std::string tinyfd_dialog(const FileDialogRequest& req)
{
    #ifdef _WIN32
    // The shell dialogs want a single-threaded apartment.
    const HRESULT com =
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    #endif
    std::vector<const char*> filters;
    for (const auto& p : req.patterns)
        filters.push_back(p.c_str());
    const std::string        start  = file_dialog_default_path(req);
    const char*              desc   = req.description.empty() ? nullptr : req.description.c_str();
    const int                n      = static_cast<int>(filters.size());
    const char* const* const wanted = filters.empty() ? nullptr : filters.data();
    const char*              result = nullptr;
    switch (req.kind)
    {
        case FileDialogRequest::Kind::Save:
            result = tinyfd_saveFileDialog(req.title.c_str(), start.c_str(), n, wanted, desc);
            break;
        case FileDialogRequest::Kind::Folder:
            result = tinyfd_selectFolderDialog(req.title.c_str(), start.c_str());
            break;
        case FileDialogRequest::Kind::Open:
            result = tinyfd_openFileDialog(req.title.c_str(), start.c_str(), n, wanted, desc, 0);
            break;
    }
    std::string path = result ? result : "";
    #ifdef _WIN32
    if (SUCCEEDED(com))
        ::CoUninitialize();
    #endif
    return path;
}

}   // namespace
#endif

// ─── Service ─────────────────────────────────────────────────────────────────

FileDialogService& FileDialogService::instance()
{
    static FileDialogService service;
    return service;
}

FileDialogService::FileDialogService()
{
    const char*       env    = std::getenv("SPECTRA_FILE_DIALOG");
    const std::string choice = env ? env : "";
    if (choice == "inapp" || choice == "none")
        backends_ = {};
    else if (choice == "zenity" || choice == "kdialog")
        backends_ = {choice};
    else
        backends_ = {"zenity", "kdialog"};
#ifndef SPECTRA_FILE_DIALOG_CHILD
    if (choice != "inapp" && choice != "none")
        blocking_dialog_ = tinyfd_dialog;
#endif
}

FileDialogService::~FileDialogService() = default;

void FileDialogService::report(const std::string& title, const std::string& detail)
{
    SPECTRA_LOG_WARN("dialog", "{}: {}", title, detail);
    if (error_sink_)
        error_sink_(title, detail);
    else if (pending_reports_.size() < 8)
        pending_reports_.emplace_back(title, detail);
}

void FileDialogService::finish(const std::string& path)
{
    Callback cb = std::move(on_accept_);
    on_accept_  = nullptr;
    child_.reset();
    state_ = State::Idle;
    candidates_.clear();
    prompt_message_.clear();
    overwrite_armed_ = false;
    if (!path.empty() && cb)
    {
        SPECTRA_LOG_INFO("dialog", "File dialog returned: '{}'", path);
        cb(path);   // may start the next request
    }
}

void FileDialogService::open_prompt(const std::string& reason)
{
    child_.reset();
    state_                = State::Prompt;
    prompt_text_          = file_dialog_default_path(request_);
    prompt_text_dirty_    = true;
    prompt_focus_         = true;
    prompt_message_       = reason;
    prompt_message_error_ = false;
    overwrite_armed_      = false;
    candidates_.clear();
}

bool FileDialogService::start_native(size_t first_backend)
{
#ifdef SPECTRA_FILE_DIALOG_CHILD
    for (size_t i = first_backend; i < backends_.size(); ++i)
    {
        const std::string& name = backends_[i];
        if (!program_in_path(name))
            continue;
        const auto args = name == "kdialog" ? file_dialog_kdialog_args(request_)
                                            : file_dialog_zenity_args(request_);
        child_          = spawn_child(name, args);
        if (!child_)
            continue;
        backend_index_ = i;
        state_         = State::Native;
        SPECTRA_LOG_INFO("dialog", "Opened {} for '{}'", name, request_.title);
        return true;
    }
#else
    (void)first_backend;
#endif
    return false;
}

void FileDialogService::request(FileDialogRequest req, Callback on_accept)
{
    // A cancelled dialog of the system may still be on the screen.
    if (active() || (worker_ && !worker_->finished()))
    {
        report("A file dialog is already open", "Finish or cancel it first");
        return;
    }
    request_   = std::move(req);
    on_accept_ = std::move(on_accept);
#ifdef SPECTRA_USE_IMGUI
    owner_context_ = ImGui::GetCurrentContext();
#endif

    if (!native_dialogs_enabled())
    {
        // Automation: no OS dialog may block or steal input, but saving and
        // opening still work through the in-app prompt.
        open_prompt({});
        return;
    }

    if (blocking_dialog_)
    {
        worker_ = std::make_shared<Worker>();
        state_  = State::Native;
        std::thread(
            [worker = worker_, ask = blocking_dialog_, asked = request_]()
            {
                std::string     path = ask(asked);
                std::lock_guard lock(worker->mutex);
                worker->path = std::move(path);
                worker->done = true;
            })
            .detach();
        return;
    }
    if (start_native(0))
        return;
    if (!no_backend_toasted_)
    {
        no_backend_toasted_ = true;
        report("No native file dialog found",
               "Type the path instead (install zenity or kdialog for a file browser)");
    }
    open_prompt({});
}

void FileDialogService::poll()
{
    if (state_ == State::Native && worker_ && worker_->finished())
    {
        const std::string path = worker_->path;
        worker_.reset();
        accept_native(path);
        return;
    }
#ifdef SPECTRA_FILE_DIALOG_CHILD
    if (state_ != State::Native || !child_)
        return;
    std::string path;
    std::string why;
    switch (poll_child(*child_, path, why))
    {
        case ChildOutcome::Running:
            return;
        case ChildOutcome::Accepted:
            accept_native(path);
            return;
        case ChildOutcome::Cancelled:
            SPECTRA_LOG_INFO("dialog", "File dialog cancelled");
            finish({});
            return;
        case ChildOutcome::Failed:
            child_.reset();
            if (start_native(backend_index_ + 1))
            {
                SPECTRA_LOG_WARN("dialog", "{}; trying {}", why, backends_[backend_index_]);
                return;
            }
            report("The native file dialog failed", why + ". Type the path instead.");
            open_prompt({});
            return;
    }
#endif
}

void FileDialogService::cancel()
{
    if (!active())
        return;
    SPECTRA_LOG_INFO("dialog", "File dialog cancelled");
    finish({});
}

void FileDialogService::accept_native(const std::string& path)
{
    if (request_.kind != FileDialogRequest::Kind::Save || path.empty()
        || with_wanted_extension(request_, path) == path)
    {
        finish(path);
        return;
    }
    const PromptValidation v = validate_prompt_path(request_, path, false);
    if (v.needs_overwrite_confirm)
    {
        open_prompt({});
        prompt_text_ = v.path;
        std::string unused;
        evaluate_prompt(unused);   // shows the question; Enter now replaces
        return;
    }
    finish(v.ok ? v.path : path);
}

#ifdef SPECTRA_USE_IMGUI
void FileDialogService::cancel_for_context(const void* imgui_context)
{
    if (imgui_context && owner_context_ == imgui_context)
        cancel();
}
#endif

std::optional<std::string> FileDialogService::run_blocking(const FileDialogRequest& req)
{
    if (!native_dialogs_enabled())
    {
        SPECTRA_LOG_INFO("dialog", "Native file dialog suppressed (automation mode)");
        return std::nullopt;
    }
#ifdef SPECTRA_FILE_DIALOG_CHILD
    std::string last_error;
    bool        any = false;
    for (const std::string& name : backends_)
    {
        if (!program_in_path(name))
            continue;
        const auto args =
            name == "kdialog" ? file_dialog_kdialog_args(req) : file_dialog_zenity_args(req);
        auto child = spawn_child(name, args);
        if (!child)
            continue;
        any = true;
        for (;;)
        {
            std::string        path;
            const ChildOutcome o = poll_child(*child, path, last_error);
            if (o == ChildOutcome::Accepted)
                return path;
            if (o == ChildOutcome::Cancelled)
                return std::nullopt;
            if (o == ChildOutcome::Failed)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }
    report(any ? "The native file dialog failed" : "No native file dialog found",
           any ? last_error : "Install zenity or kdialog to choose a file here");
    return std::nullopt;
#else
    std::string path = tinyfd_dialog(req);
    if (path.empty())
        return std::nullopt;
    return path;
#endif
}

// ─── In-app prompt ───────────────────────────────────────────────────────────

void FileDialogService::set_prompt_text(std::string text)
{
    prompt_text_       = std::move(text);
    prompt_text_dirty_ = true;
    overwrite_armed_   = false;
}

void FileDialogService::complete_prompt()
{
    if (state_ != State::Prompt)
        return;
    std::string completed = complete_path(prompt_text_, &candidates_);
    if (completed != prompt_text_)
    {
        prompt_text_       = std::move(completed);
        prompt_text_dirty_ = true;
    }
    overwrite_armed_ = false;
}

bool FileDialogService::evaluate_prompt(std::string& path)
{
    const auto v = validate_prompt_path(request_, prompt_text_, false);
    if (v.ok || (v.needs_overwrite_confirm && overwrite_armed_ && v.path == overwrite_path_))
    {
        path = v.path;
        return true;
    }
    prompt_message_       = v.message;
    prompt_message_error_ = !v.needs_overwrite_confirm;
    overwrite_armed_      = v.needs_overwrite_confirm;
    overwrite_path_       = v.path;
    return false;
}

bool FileDialogService::submit_prompt()
{
    if (state_ != State::Prompt)
        return false;
    std::string path;
    if (!evaluate_prompt(path))
        return false;
    finish(path);
    return true;
}

#ifdef SPECTRA_USE_IMGUI

namespace
{

struct PromptBuffer
{
    char text[4096] = {};
};

int prompt_input_callback(ImGuiInputTextCallbackData* data)
{
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
    {
        auto* service = static_cast<FileDialogService*>(data->UserData);
        service->set_prompt_text(std::string(data->Buf, static_cast<size_t>(data->BufTextLen)));
        service->complete_prompt();
        const std::string& now = service->prompt_text();
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, now.c_str());
    }
    return 0;
}

}   // namespace

void FileDialogService::draw()
{
    static constexpr const char* k_wait_id   = "Waiting for file dialog##spectra_file_dialog";
    static constexpr const char* k_prompt_id = "File path##spectra_file_prompt";
    poll();
    if (state_ == State::Idle)
    {
        // Finished from poll() (native dialog closed): drop the veil.
        for (const char* id : {k_wait_id, k_prompt_id})
        {
            if (ImGui::IsPopupOpen(id) && ImGui::BeginPopupModal(id, nullptr, 0))
            {
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        return;
    }
    // One window shows the dialog UI: the one that asked.
    if (owner_context_ == nullptr)
        owner_context_ = ImGui::GetCurrentContext();
    if (owner_context_ != ImGui::GetCurrentContext())
        return;

    const auto& c  = ui::theme();
    ImGuiIO&    io = ImGui::GetIO();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ui::tokens::SPACE_6, ui::tokens::SPACE_5));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui::tokens::RADIUS_LG);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::tokens::RADIUS_MD);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ui::tokens::SPACE_4, ui::tokens::SPACE_2));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ui::to_imvec4(c.bg_elevated, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ui::to_imvec4(c.border_subtle, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_primary, 1.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse
                                   | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar
                                   | ImGuiWindowFlags_NoMove;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));

    bool        do_cancel = false;
    bool        do_submit = false;
    std::string accepted;
    const State state    = state_;
    const char* popup_id = state == State::Native ? k_wait_id : k_prompt_id;
    // The other popup may still be open from the previous state (the native
    // dialog failed and the prompt took over): close it, a stale modal would
    // keep blocking input.
    const char* stale_id = state == State::Native ? k_prompt_id : k_wait_id;
    if (ImGui::IsPopupOpen(stale_id) && ImGui::BeginPopupModal(stale_id, nullptr, flags))
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (!ImGui::IsPopupOpen(popup_id))
        ImGui::OpenPopup(popup_id);

    if (ImGui::BeginPopupModal(popup_id, nullptr, flags))
    {
        if (state == State::Native)
        {
            ImGui::TextUnformatted("Waiting for file dialog\xe2\x80\xa6");
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary, 1.0f));
            ImGui::Text("\"%s\" is open in another window.", request_.title.c_str());
            ImGui::PopStyleColor();
            ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_2));
            if (ImGui::Button("Cancel", ImVec2(96.0f, 0.0f)))
                do_cancel = true;
        }
        else
        {
            static PromptBuffer buffer;
            if (prompt_text_dirty_)
            {
                std::snprintf(buffer.text, sizeof(buffer.text), "%s", prompt_text_.c_str());
                prompt_text_dirty_ = false;
            }
            const char* accept_label = request_.kind == FileDialogRequest::Kind::Save     ? "Save"
                                       : request_.kind == FileDialogRequest::Kind::Folder ? "Choose"
                                                                                          : "Open";
            const float width        = std::clamp(io.DisplaySize.x - 120.0f, 260.0f, 560.0f);

            ImGui::TextUnformatted(request_.title.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary, 1.0f));
            if (!request_.patterns.empty())
                ImGui::Text("%s (%s)",
                            request_.description.empty() ? "Files" : request_.description.c_str(),
                            joined_patterns(request_).c_str());
            ImGui::PopStyleColor();

            ImGui::SetNextItemWidth(width);
            if (prompt_focus_)
            {
                ImGui::SetKeyboardFocusHere();
                prompt_focus_ = false;
            }
            const std::string before = buffer.text;
            if (ImGui::InputText(
                    "##spectra_file_prompt_path",
                    buffer.text,
                    sizeof(buffer.text),
                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion,
                    prompt_input_callback,
                    this))
                do_submit = true;
            if (before != buffer.text)
            {
                // Typing changes the target: an armed overwrite no longer applies.
                overwrite_armed_ = false;
                if (!prompt_message_error_)
                    prompt_message_.clear();
            }
            prompt_text_ = buffer.text;

            if (!candidates_.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_secondary, 1.0f));
                std::string  line;
                const size_t shown = std::min<size_t>(candidates_.size(), 12);
                for (size_t i = 0; i < shown; ++i)
                    line += (i ? "   " : "") + candidates_[i];
                if (candidates_.size() > shown)
                    line += "   +" + std::to_string(candidates_.size() - shown) + " more";
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
                ImGui::TextUnformatted(line.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            if (!prompt_message_.empty())
            {
                ImGui::PushStyleColor(
                    ImGuiCol_Text,
                    ui::to_imvec4(prompt_message_error_ ? c.error : c.warning, 1.0f));
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
                ImGui::TextUnformatted(prompt_message_.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            ImGui::Dummy(ImVec2(0.0f, ui::tokens::SPACE_2));
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_tertiary, 1.0f));
            ImGui::TextUnformatted("Tab: complete    Enter: confirm    Esc: cancel");
            ImGui::PopStyleColor();
            ImGui::SameLine();
            const float bw    = 96.0f;
            const float right = width - 2.0f * bw - ImGui::GetStyle().ItemSpacing.x;
            ImGui::SetCursorPosX(ImGui::GetStyle().WindowPadding.x + std::max(0.0f, right));
            if (ImGui::Button("Cancel", ImVec2(bw, 0.0f)))
                do_cancel = true;
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ui::to_imvec4(c.accent, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::to_imvec4(c.accent_hover, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ui::to_imvec4(c.text_inverse, 1.0f));
            if (ImGui::Button(accept_label, ImVec2(bw, 0.0f)))
                do_submit = true;
            ImGui::PopStyleColor(3);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            do_cancel = true;
        if (do_submit && !do_cancel)
        {
            // Stays open with a message when the path is not usable yet.
            do_submit = evaluate_prompt(accepted);
            if (!do_submit)
                prompt_focus_ = true;
        }
        if (do_cancel || do_submit)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(4);

    // After EndPopup: the callback may open another dialog or close the window.
    if (do_cancel)
        cancel();
    else if (do_submit)
        finish(accepted);
}

#endif   // SPECTRA_USE_IMGUI

// ─── Convenience wrappers ────────────────────────────────────────────────────

void ask_save_path_async(const std::string&                      title,
                         const std::string&                      default_name,
                         std::vector<std::string>                patterns,
                         const std::string&                      description,
                         const std::string&                      start_dir,
                         std::function<void(const std::string&)> on_path)
{
    FileDialogRequest req;
    req.kind         = FileDialogRequest::Kind::Save;
    req.title        = title;
    req.default_name = default_name;
    req.patterns     = std::move(patterns);
    req.description  = description;
    req.start_dir    = start_dir;
    FileDialogService::instance().request(std::move(req), std::move(on_path));
}

void ask_open_path_async(const std::string&                      title,
                         std::vector<std::string>                patterns,
                         const std::string&                      description,
                         const std::string&                      start_dir,
                         std::function<void(const std::string&)> on_path)
{
    FileDialogRequest req;
    req.kind        = FileDialogRequest::Kind::Open;
    req.title       = title;
    req.patterns    = std::move(patterns);
    req.description = description;
    req.start_dir   = start_dir;
    FileDialogService::instance().request(std::move(req), std::move(on_path));
}

void ask_open_folder_async(const std::string&                      title,
                           const std::string&                      start_dir,
                           std::function<void(const std::string&)> on_path)
{
    FileDialogRequest req;
    req.kind      = FileDialogRequest::Kind::Folder;
    req.title     = title;
    req.start_dir = start_dir;
    FileDialogService::instance().request(std::move(req), std::move(on_path));
}

std::optional<std::string> ask_open_path(const std::string&              title,
                                         const std::string&              start_dir,
                                         const std::vector<std::string>& patterns,
                                         const std::string&              description)
{
    FileDialogRequest req;
    req.kind        = FileDialogRequest::Kind::Open;
    req.title       = title;
    req.patterns    = patterns;
    req.description = description;
    req.start_dir   = start_dir;
    return FileDialogService::instance().run_blocking(req);
}

}   // namespace spectra
