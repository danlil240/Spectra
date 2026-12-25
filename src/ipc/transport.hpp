#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "message.hpp"

namespace spectra::ipc
{

// ─── Connection ──────────────────────────────────────────────────────────────
// Wraps a connected socket fd. Provides send/recv of framed Messages.
// to_queue() makes one without a socket: what is sent goes into a vector.
// Not thread-safe — caller must synchronize.

class Connection
{
   public:
    explicit Connection(int fd);
    ~Connection();

    Connection(const Connection&)            = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&& other) noexcept;
    Connection& operator=(Connection&& other) noexcept;

    // A connection inside the process: send() appends to @p queue, which must
    // outlive it, until close().  There is nothing to recv().
    static std::unique_ptr<Connection> to_queue(std::vector<Message>& queue);

    // Whether send() can work: a valid fd, or a queue.
    bool is_open() const { return fd_ >= 0 || queue_ != nullptr; }

    // Send a complete message. Returns true on success.  Waits until the peer
    // took it, unless set_buffered_send().
    bool send(const Message& msg);

    // For a loop that serves several peers: send() does not wait for a peer
    // that does not read.  What its socket does not take stays here, in order,
    // and goes with the next flush().  A peer that took nothing for
    // @p limit.stuck while more than @p limit.bytes wait is closed (time
    // alone closes nobody: a busy peer reads later).
    struct UnsentLimit
    {
        size_t                    bytes = size_t{256} << 20;
        std::chrono::milliseconds stuck{30000};
    };
    void set_buffered_send(UnsentLimit limit)
    {
        buffered_ = true;
        limit_    = limit;
    }

    // Sends as much of what waits as the socket takes without waiting.
    // Returns false when the connection failed (it is closed then).
    bool flush();
    // Bytes that wait for flush().
    size_t unsent() const { return unsent_; }

    // Receive a complete message (blocking).
    // Returns std::nullopt on error, timeout or connection closed.  Any failure
    // closes the connection: a partially consumed frame leaves the stream
    // unusable.
    std::optional<Message> recv();

    // For a loop that serves several peers: takes what has arrived, without
    // waiting, and returns a message once all of it is here.  std::nullopt
    // otherwise; the connection is closed then if it ended or failed.  A peer
    // that stops in the middle of a message holds nobody up.  Not to be mixed
    // with recv().
    std::optional<Message> recv_arrived();

    // Maximum time (ms) recv() waits for the first byte of a message.
    // Negative (default) waits forever.
    void set_recv_timeout_ms(int ms) { recv_timeout_ms_ = ms; }
    // Maximum time (ms) recv() waits for more bytes once a message has started
    // arriving (a peer that stalls mid-frame).  Negative (default) waits forever.
    void set_stall_timeout_ms(int ms) { stall_timeout_ms_ = ms; }

    // Close the connection.
    void close();

    int fd() const { return fd_; }

   private:
    int                   fd_               = -1;
    std::vector<Message>* queue_            = nullptr;
    int                   recv_timeout_ms_  = -1;
    int                   stall_timeout_ms_ = -1;

    bool                                  buffered_ = false;
    UnsentLimit                           limit_;
    std::chrono::steady_clock::time_point taken_;        // when the peer last took something
    std::deque<std::vector<uint8_t>>      out_;          // whole messages, oldest first
    size_t                                out_at_ = 0;   // bytes of out_.front() already sent
    size_t                                unsent_ = 0;

    // recv_arrived(): the message that is arriving.
    std::array<uint8_t, HEADER_SIZE> in_header_{};
    std::optional<Message>           in_;          // once its header is complete
    size_t                           in_at_ = 0;   // bytes of the header, then of the payload

    // Internal: read exactly `len` bytes into `buf`. Returns false on error/EOF
    // or when no data arrives within `first_timeout_ms` (for the first byte) /
    // stall_timeout_ms_ (for later bytes).  Negative timeouts wait forever.
    bool read_exact(uint8_t* buf, size_t len, int first_timeout_ms) const;
    // Internal: write exactly `len` bytes from `buf`. Returns false on error.
    bool write_exact(const uint8_t* buf, size_t len) const;
};

// ─── Server ──────────────────────────────────────────────────────────────────
// Listens on a Unix domain socket. Accepts connections.

class Server
{
   public:
    Server();
    ~Server();

    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    // Bind and listen on the given socket path.
    // Returns true on success. Removes a stale socket file if present; fails
    // if another server is still accepting connections on that path.
    bool listen(const std::string& path);

    // Accept a new connection (blocking).
    // Returns nullptr if the server is closed or an error occurs.
    std::unique_ptr<Connection> accept() const;

    // Accept a new connection (non-blocking).
    // Returns nullptr immediately if no pending connection.
    std::unique_ptr<Connection> try_accept() const;

    // Close the listening socket and remove the socket file (only if the path
    // still refers to the socket this server bound).
    void close();

    bool               is_listening() const { return listen_fd_ >= 0; }
    int                listen_fd() const { return listen_fd_; }
    const std::string& path() const { return path_; }

   private:
    int         listen_fd_ = -1;
    std::string path_;
    uint64_t    bound_dev_ = 0;
    uint64_t    bound_ino_ = 0;
};

// Mid-frame stall timeout applied to connections accepted by Server, so a
// peer that sends a partial message and stops cannot block a poll() loop.
inline constexpr int SERVER_STALL_TIMEOUT_MS = 5000;

// ─── Client ──────────────────────────────────────────────────────────────────
// Connects to a Unix domain socket server.

class Client
{
   public:
    Client()  = default;
    ~Client() = default;

    // Connect to the server at the given socket path.
    // Returns a Connection on success, nullptr on failure.
    static std::unique_ptr<Connection> connect(const std::string& path);
};

// ─── Waiting ─────────────────────────────────────────────────────────────────

// One socket for poll_sockets(): what to wait for, and what happened.
struct PollSocket
{
    int  fd         = -1;   // negative: skipped
    bool want_write = false;

    bool readable = false;   // recv() or accept() does not wait: data, or the end of the stream
    bool writable = false;   // only with want_write
    bool closed   = false;   // the peer closed the connection, or it failed
};

// Waits until something happened on one of @p sockets, at most @p timeout_ms
// (0: does not wait, negative: no limit).  Returns how many have a result; 0
// after the timeout or a signal, -1 on error.
int poll_sockets(std::span<PollSocket> sockets, int timeout_ms);

// ─── Utility ─────────────────────────────────────────────────────────────────

// Directory used for Spectra's Unix sockets: $XDG_RUNTIME_DIR when set and
// short enough for a `spectra-<pid>.sock` path to fit in sun_path, otherwise
// std::filesystem::temp_directory_path() ($TMPDIR or /tmp).  On Windows always
// %TEMP%\spectra, which Server::listen() makes when needed.
// All components (app, daemon, publishers) must agree on it for discovery.
std::string runtime_dir();

// Returns the default socket path for this process:
//   <runtime_dir()>/spectra-<pid>.sock
std::string default_socket_path();

// The "spectra-*.sock" files in runtime_dir(), newest first, whether or not
// anybody still answers on them.  Without the ones of the automation server
// ("spectra-auto-<pid>.sock"), which speaks another protocol.
std::vector<std::string> broker_sockets();

// Deletes "spectra-<pid>.sock" files in @p dir whose process is gone and that
// nobody answers on (left by a crash or SIGKILL).  Returns how many it removed.
size_t remove_stale_sockets(const std::string& dir);

// Maximum length (in bytes, excluding the terminator) of a Unix socket path
// on this platform (sizeof(sockaddr_un::sun_path) - 1).
size_t max_socket_path_length();

}   // namespace spectra::ipc
