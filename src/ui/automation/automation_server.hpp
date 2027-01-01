#pragma once

// automation_server.hpp — Lightweight JSON-over-Unix-socket automation endpoint.
// Runs a listener thread that accepts connections, parses JSON commands,
// queues them for main-thread execution, and sends JSON responses.
// Designed to be driven by an MCP server so external agents can control Spectra.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/json_read.hpp"

namespace spectra
{

class App;
class CommandRegistry;
struct AutomationHandlerEntry;
struct WindowUIContext;

// A pending automation request awaiting main-thread execution.
struct AutomationRequest
{
    uint64_t    id = 0;
    std::string method;           // e.g. "execute_command", "mouse_move"
    JsonValue   params;           // the object with its parameters
    int         client_fd = -1;   // fd to send response to
    bool        responded = false;
    std::string response_json;   // filled by main thread after execution
    // Set by a handler that is not done when it returns: the answer comes when
    // this many frames were drawn, or when this image file is written.
    int                                   wait_frames  = 0;
    int                                   drawn_frames = 0;   // of those so far
    std::chrono::steady_clock::time_point last_drawn;
    std::string                           wait_image;
    // Set by a handler that has no answer yet: it is called again next frame.
    bool call_again = false;
    int  calls      = 0;   // how often it was called before
};

class AutomationServer
{
   public:
    AutomationServer();
    ~AutomationServer();

    AutomationServer(const AutomationServer&)            = delete;
    AutomationServer& operator=(const AutomationServer&) = delete;

    // Start listening on the given socket path.
    // Returns true on success.
    bool start(const std::string& socket_path);

    // Stop the listener thread, answer the open requests (those of invoke() too) and
    // close all connections.
    void stop();

    // Must be called from the main thread each frame.
    // Drains pending requests, executes them, sends responses.
    void poll(App& app, WindowUIContext* ui_ctx);

    // Main thread: the image @p path was written, or not for the reason @p error.
    void image_saved(const std::string& path, const std::string& error);

    std::string invoke(const std::string&        method,
                       JsonValue                 params  = {},
                       std::chrono::milliseconds timeout = std::chrono::seconds(30));

    // Returns the socket path being listened on.
    const std::string& socket_path() const { return socket_path_; }

    bool is_running() const { return running_.load(std::memory_order_relaxed); }

    // Returns the default automation socket path:
    //   $XDG_RUNTIME_DIR/spectra-auto-<pid>.sock  (fallback: $TMPDIR or /tmp)
    static std::string default_socket_path();

   private:
    void listener_thread_fn();
    void handle_client(int client_fd);

    // Parse a single JSON request string into an AutomationRequest.
    // Returns false if parsing fails.
    bool parse_request(const std::string& json_str, AutomationRequest& req);

    // Client threads: hands @p req to the main thread and returns its answer, or an
    // error after @p timeout or when the server stops.
    std::string wait_for_answer(AutomationRequest req, std::chrono::milliseconds timeout);

    // Execute a request on the main thread. Fills req.response_json.
    void execute(AutomationRequest& req, App& app, WindowUIContext* ui_ctx);

    // Send a JSON response string back to the client fd.
    void send_response(int fd, const std::string& json);

    std::string       socket_path_;
    int               listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread       listener_thread_;

    // Pending requests from listener thread → main thread
    std::mutex                     pending_mutex_;
    std::vector<AutomationRequest> pending_;

    // Open client fds.  Each client thread closes its own and touches this
    // object until active_clients_ says it is done, which stop() waits for.
    std::mutex              clients_mutex_;
    std::condition_variable clients_cv_;
    std::vector<int>        client_fds_;
    size_t                  active_clients_ = 0;

    std::atomic<uint64_t> next_request_id_{1};

    // SessionRuntime::drawn_frames() at the last poll().
    uint64_t drawn_seen_ = 0;

    // Handler registry: method name -> handler function.
    using HandlerFn = std::function<void(AutomationRequest&, App*, WindowUIContext*)>;
    std::unordered_map<std::string, HandlerFn> handlers_;

    // Metadata catalog for list_methods and tooling.
    std::vector<AutomationHandlerEntry> handler_catalog_;

    // Populate handlers_ from the handler group factories.
    void register_handlers();
};

}   // namespace spectra
