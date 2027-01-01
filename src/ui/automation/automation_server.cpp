// automation_server.cpp — JSON-over-Unix-socket automation endpoint for Spectra.
// See automation_server.hpp for architecture overview.

#include "automation_server.hpp"

#include "automation_dispatch.hpp"
#include "automation_handler.hpp"
#include "automation_json.hpp"
#include "automation_security.hpp"

#include <chrono>
#include <spectra/app.hpp>
#include <spectra/logger.hpp>

#include "ui/app/perf_metrics.hpp"
#include "ui/app/session_runtime.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
#elif defined(SPECTRA_USE_SDL3)
    #include <SDL3/SDL.h>
#endif

#ifndef _WIN32
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <sys/stat.h>
    #include <sys/un.h>
    #include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <exception>
#include <sstream>
#include <utility>

namespace spectra
{

namespace
{

// A window that has drawn nothing for so long, although asked to, is minimised.
constexpr std::chrono::seconds NOT_DRAWN_AFTER{1};

// Calls after which every window shows what it showed before.
bool only_reads(const std::string& method)
{
    return method == "ping" || method.rfind("get_", 0) == 0 || method.rfind("list_", 0) == 0
           || method.rfind("capture_", 0) == 0;
}

// The longest request, as in the MCP server.
constexpr size_t kMaxRequestBytes = 64u * 1024u * 1024u;

// Wakes the UI thread from WindowManager::wait_events_timeout().  Both calls
// are documented as safe from any thread, but before glfwInit() GLFW notes an
// error, in one place for all threads: one client at a time.
void wake_main_loop()
{
#ifdef SPECTRA_USE_GLFW
    static std::mutex mutex;
    std::lock_guard   lock(mutex);
    glfwPostEmptyEvent();
#elif defined(SPECTRA_USE_SDL3)
    SDL_Event ev{};
    ev.type = SDL_EVENT_USER;
    SDL_PushEvent(&ev);
#endif
}

}   // namespace

// ─── AutomationServer lifecycle ──────────────────────────────────────────────

AutomationServer::AutomationServer()
{
    register_handlers();
}

AutomationServer::~AutomationServer()
{
    stop();
}

void AutomationServer::register_handlers()
{
    auto install = [&](std::vector<AutomationHandlerEntry> entries)
    {
        for (auto& e : entries)
        {
            const std::string method = e.method;
            handler_catalog_.push_back(e);
            handlers_.emplace(method, wrap_automation_handler(std::move(e)));
        }
    };
    install(make_command_handlers());
    install(make_input_handlers());
    install(make_figure_handlers());
    install(make_capture_handlers());
    install(make_window_handlers());
    install(make_utility_handlers());
    install(make_fuzz_handlers());

    AutomationHandlerEntry list_methods{
        "list_methods",
        "List all automation methods with metadata (context requirements and parameters).",
        AutomationContextFlag::None,
        {},
        [this](AutomationRequest& req, App* /*app*/, WindowUIContext* /*ui_ctx*/)
        {
            req.response_json =
                json_ok(req.id,
                        "{\"methods\":" + serialize_handler_catalog(handler_catalog_) + "}");
        },
    };
    const std::string list_method = list_methods.method;
    handler_catalog_.push_back(list_methods);
    handlers_.emplace(list_method, wrap_automation_handler(std::move(list_methods)));
}

std::string AutomationServer::default_socket_path()
{
#ifndef _WIN32
    // $XDG_RUNTIME_DIR is per-user (0700); falls back to $TMPDIR or /tmp.
    return automation_security::runtime_dir() + "/spectra-auto-" + std::to_string(::getpid())
           + ".sock";
#else
    return "";
#endif
}

bool AutomationServer::start(const std::string& socket_path)
{
#ifdef _WIN32
    (void)socket_path;
    SPECTRA_LOG_WARN("automation", "Automation is not supported on Windows");
    return false;
#else
    if (running_.load())
        return false;
    socket_path_ = socket_path;
    // Only remove a stale *socket*; never unlink an arbitrary file named by the env var.
    {
        struct stat st
        {
        };
        if (::lstat(socket_path_.c_str(), &st) == 0 && S_ISSOCK(st.st_mode))
            ::unlink(socket_path_.c_str());
    }

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0)
    {
        SPECTRA_LOG_ERROR("automation", "socket(): " + std::string(strerror(errno)));
        return false;
    }

    struct sockaddr_un addr
    {
    };
    addr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(addr.sun_path))
    {
        SPECTRA_LOG_ERROR("automation", "Socket path too long: " + socket_path_);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    std::strncpy(addr.sun_path, socket_path_.c_str(), sizeof(addr.sun_path) - 1);

    // Create the socket node with 0600-equivalent permissions atomically (umask 077
    // during bind) instead of chmod-after-bind, which leaves a race window.
    const mode_t old_umask = ::umask(077);
    const int bind_rc = ::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    const int bind_errno = errno;
    ::umask(old_umask);
    if (bind_rc < 0)
    {
        SPECTRA_LOG_ERROR("automation",
                          "bind(" + socket_path_ + "): " + std::string(strerror(bind_errno)));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::listen(listen_fd_, 4) < 0)
    {
        ::close(listen_fd_);
        listen_fd_ = -1;
        ::unlink(socket_path_.c_str());
        return false;
    }

    running_.store(true, std::memory_order_release);
    listener_thread_ = std::thread(&AutomationServer::listener_thread_fn, this);
    SPECTRA_LOG_INFO("automation", "Listening on " + socket_path_);
    return true;
#endif
}

void AutomationServer::stop()
{
#ifndef _WIN32
    if (!running_.load(std::memory_order_relaxed))
        return;
    running_.store(false, std::memory_order_release);

    // The listener thread reads listen_fd_, so join it before closing the fd.
    // shutdown() wakes its poll() without modifying listen_fd_.
    if (listen_fd_ >= 0)
        ::shutdown(listen_fd_, SHUT_RDWR);
    if (listener_thread_.joinable())
        listener_thread_.join();
    if (listen_fd_ >= 0)
    {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }

    {
        // Wake the client threads and wait for them; they close their own fds.
        std::unique_lock lock(clients_mutex_);
        for (int fd : client_fds_)
            ::shutdown(fd, SHUT_RDWR);
        clients_cv_.wait(lock, [this] { return active_clients_ == 0; });
    }

    if (!socket_path_.empty())
    {
        ::unlink(socket_path_.c_str());
        socket_path_.clear();
    }
    SPECTRA_LOG_INFO("automation", "Stopped");
#endif
}

std::string AutomationServer::invoke(const std::string&        method,
                                     JsonValue                 params,
                                     std::chrono::milliseconds timeout)
{
#ifdef _WIN32
    (void)method;
    (void)params;
    (void)timeout;
    return json_error(0, "Automation is not supported on this platform");
#else
    if (!running_.load(std::memory_order_relaxed))
        return json_error(0, "Automation server is not running");

    AutomationRequest req;
    req.id                = next_request_id_.fetch_add(1, std::memory_order_relaxed);
    req.method            = method;
    req.params            = std::move(params);
    const uint64_t req_id = req.id;

    {
        std::lock_guard lock(pending_mutex_);
        pending_.push_back(std::move(req));
    }

    // Wake the main thread if it's sleeping in WindowManager::wait_events_timeout().
    wake_main_loop();

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (running_.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::lock_guard lock(pending_mutex_);
        for (auto it = pending_.begin(); it != pending_.end(); ++it)
        {
            if (it->id == req_id && it->responded)
            {
                std::string response = std::move(it->response_json);
                pending_.erase(it);
                return response;
            }
        }
    }

    {
        std::lock_guard lock(pending_mutex_);
        pending_.erase(std::remove_if(pending_.begin(),
                                      pending_.end(),
                                      [req_id](const AutomationRequest& pending_req)
                                      { return pending_req.id == req_id; }),
                       pending_.end());
    }

    return json_error(req_id, "Timeout");
#endif
}

// ─── Listener thread ─────────────────────────────────────────────────────────

#ifndef _WIN32
namespace
{
// Defence in depth on top of the 0600 socket: only the owning uid may connect.
bool peer_is_same_user(int fd)
{
    #if defined(__linux__)
    struct ucred cred
    {
    };
    socklen_t len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
        return false;
    return cred.uid == ::geteuid();
    #elif defined(__APPLE__) || defined(__FreeBSD__)
    uid_t euid = 0;
    gid_t egid = 0;
    if (::getpeereid(fd, &euid, &egid) != 0)
        return false;
    return euid == ::geteuid();
    #else
    (void)fd;
    return true;
    #endif
}
}   // namespace
#endif

void AutomationServer::listener_thread_fn()
{
#ifndef _WIN32
    while (running_.load(std::memory_order_relaxed))
    {
        struct pollfd pfd
        {
        };
        pfd.fd     = listen_fd_;
        pfd.events = POLLIN;
        int ret    = ::poll(&pfd, 1, 200);
        if (ret <= 0 || !(pfd.revents & POLLIN))
            continue;

        struct sockaddr_un ca
        {
        };
        socklen_t cl  = sizeof(ca);
        int       cfd = ::accept(listen_fd_, reinterpret_cast<struct sockaddr*>(&ca), &cl);
        if (cfd < 0)
            continue;

        if (!peer_is_same_user(cfd))
        {
            SPECTRA_LOG_WARN("automation", "Rejected connection from a different user");
            ::close(cfd);
            continue;
        }

        {
            std::lock_guard lock(clients_mutex_);
            client_fds_.push_back(cfd);
            ++active_clients_;
        }
        SPECTRA_LOG_DEBUG("automation", "Client connected fd=" + std::to_string(cfd));
        std::thread(&AutomationServer::handle_client, this, cfd).detach();
    }
#endif
}

void AutomationServer::handle_client(int client_fd)
{
#ifndef _WIN32
    std::string buffer;
    char        chunk[4096];
    size_t      searched = 0;   // up to here the buffer holds no line end

    while (running_.load(std::memory_order_relaxed))
    {
        ssize_t n = ::read(client_fd, chunk, sizeof(chunk));
        if (n <= 0)
            break;
        buffer.append(chunk, static_cast<size_t>(n));

        size_t nl = 0;
        while ((nl = buffer.find('\n', std::exchange(searched, 0))) != std::string::npos)
        {
            std::string line = buffer.substr(0, nl);
            buffer.erase(0, nl + 1);
            if (line.empty() || line[0] != '{')
                continue;

            AutomationRequest req;
            if (!parse_request(line, req))
            {
                send_response(client_fd, json_error(0, "Invalid JSON"));
                continue;
            }
            uint64_t req_id = req.id;
            req.client_fd   = client_fd;

            {
                std::lock_guard lock(pending_mutex_);
                pending_.push_back(std::move(req));
            }

            // Wake the main thread if it's sleeping in WindowManager::wait_events_timeout().
            wake_main_loop();

            // Wait for main thread to execute (max 30s)
            auto        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            std::string response;
            bool        got = false;

            while (!got && running_.load(std::memory_order_relaxed)
                   && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                std::lock_guard lock(pending_mutex_);
                for (auto it = pending_.begin(); it != pending_.end(); ++it)
                {
                    if (it->id == req_id && it->responded)
                    {
                        response = std::move(it->response_json);
                        got      = true;
                        pending_.erase(it);
                        break;
                    }
                }
            }
            if (!got)
            {
                std::lock_guard lock(pending_mutex_);
                std::erase_if(pending_,
                              [req_id](const AutomationRequest& r) { return r.id == req_id; });
            }

            send_response(client_fd, got ? response : json_error(req_id, "Timeout"));
        }
        searched = buffer.size();
        if (buffer.size() > kMaxRequestBytes)
        {
            send_response(client_fd, json_error(0, "Request too large"));
            break;
        }
    }

    {
        std::lock_guard lock(clients_mutex_);
        client_fds_.erase(std::remove(client_fds_.begin(), client_fds_.end(), client_fd),
                          client_fds_.end());
        ::close(client_fd);
        --active_clients_;
        clients_cv_.notify_all();   // under the lock: stop() may destroy us next
    }
#else
    (void)client_fd;
#endif
}

bool AutomationServer::parse_request(const std::string& json_str, AutomationRequest& req)
{
    req.id                  = next_request_id_.fetch_add(1, std::memory_order_relaxed);
    const JsonValue request = read_request(json_str);
    req.method              = json_get_string(request, "method");
    req.params              = request.find("params");
    return !req.method.empty();
}

void AutomationServer::send_response(int fd, const std::string& json)
{
#ifndef _WIN32
    std::string msg   = json + "\n";
    size_t      total = 0;
    while (total < msg.size())
    {
    // A client that is gone must not end the app with SIGPIPE.
    #ifdef MSG_NOSIGNAL
        ssize_t w = ::send(fd, msg.data() + total, msg.size() - total, MSG_NOSIGNAL);
    #else
        ssize_t w = ::write(fd, msg.data() + total, msg.size() - total);
    #endif
        if (w <= 0)
            break;
        total += static_cast<size_t>(w);
    }
#else
    (void)fd;
    (void)json;
#endif
}

// ─── Main-thread poll ────────────────────────────────────────────────────────

void AutomationServer::poll(App& app, WindowUIContext* ui_ctx)
{
    SessionRuntime* session = app.session();
    const auto      now     = std::chrono::steady_clock::now();
    const uint64_t  drawn   = session ? session->drawn_frames() : drawn_seen_ + 1;
    const int       fresh   = static_cast<int>(std::min<uint64_t>(drawn - drawn_seen_, 1000));
    drawn_seen_             = drawn;

    std::vector<AutomationRequest> to_exec;
    bool                           draw = false;
    {
        std::lock_guard lock(pending_mutex_);
        for (auto& r : pending_)
        {
            if (r.responded || !r.wait_image.empty())
                continue;
            if (r.wait_frames <= 0)
            {
                to_exec.push_back(r);
                continue;
            }
            if (fresh > 0)
                r.last_drawn = now;
            r.drawn_frames = std::min(r.drawn_frames + fresh, r.wait_frames);
            // A minimised window is not drawn: say so instead of waiting for ever.
            const bool done = r.drawn_frames == r.wait_frames;
            if (!done && now - r.last_drawn < NOT_DRAWN_AFTER)
            {
                draw = true;
                continue;
            }
            const std::string count = std::to_string(r.drawn_frames);
            r.response_json         = json_ok(r.id,
                                      r.method == "pump_frames" ? "{\"pumped\":" + count + "}"
                                              : done ? std::string("{\"waited\":true}")
                                                     : "{\"waited\":false,\"drawn\":" + count + "}");
            r.responded             = true;
        }
    }
    for (auto& req : to_exec)
    {
        execute(req, app, ui_ctx);
        draw = draw || !only_reads(req.method);
        std::lock_guard lock(pending_mutex_);
        for (auto& pr : pending_)
        {
            if (pr.id == req.id)
            {
                pr.calls = req.calls + 1;
                if (req.call_again)
                    break;
                pr.wait_frames   = req.wait_frames;
                pr.last_drawn    = now;
                pr.wait_image    = req.wait_image;
                pr.response_json = req.response_json;
                pr.responded     = pr.wait_frames <= 0 && pr.wait_image.empty();
                break;
            }
        }
    }
    // An idle window draws nothing by itself.
    if (draw && session)
        session->redraw_tracker().mark_dirty("automation");
}

void AutomationServer::image_saved(const std::string& path, const std::string& error)
{
    std::lock_guard lock(pending_mutex_);
    for (auto& r : pending_)
    {
        if (r.responded || r.wait_image != path)
            continue;
        r.response_json = image_answer(r.id, path, error);
        r.responded     = true;
    }
}

// ─── Command dispatch ────────────────────────────────────────────────────────

void AutomationServer::execute(AutomationRequest& req, App& app, WindowUIContext* ui_ctx)
{
    auto t0 = std::chrono::steady_clock::now();
    auto it = handlers_.find(req.method);
    if (it != handlers_.end())
    {
        // A call that fails must not end the app and the user's work with it.
        try
        {
            it->second(req, &app, ui_ctx);
        }
        catch (const std::exception& e)
        {
            SPECTRA_LOG_ERROR("automation", req.method + " failed: " + e.what());
            req.wait_frames = 0;
            req.wait_image.clear();
            req.response_json = json_error(req.id, req.method + " failed: " + e.what());
        }
        catch (...)
        {
            SPECTRA_LOG_ERROR("automation", req.method + " failed");
            req.wait_frames = 0;
            req.wait_image.clear();
            req.response_json = json_error(req.id, req.method + " failed");
        }
    }
    else
    {
        req.response_json = json_error(req.id, "Unknown method: " + req.method);
    }
    auto elapsed_us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    PerfMetrics::instance().record_automation_latency(req.method, elapsed_us);
}

}   // namespace spectra
