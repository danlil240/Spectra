#include "transport.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <spectra/logger.hpp>

#include "codec.hpp"
#include "core/fine_clock.hpp"
#include "core/utf8_path.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
// clang-format off
    #include <winsock2.h>   // before windows.h
    #include <aclapi.h>
    #include <afunix.h>
    #include <windows.h>
// clang-format on
    #include <process.h>
    #define getpid _getpid
#else
    #include <csignal>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <sys/stat.h>
    #include <sys/un.h>
    #include <unistd.h>
#endif

// What differs between POSIX and Windows sockets.  Everything below this
// namespace is the same code on both.
namespace
{

// What is at a path, without following links.
struct FileId
{
    bool     exists    = false;
    bool     is_socket = false;
    bool     foreign   = false;   // Windows: made by another account
    uint64_t dev       = 0;
    uint64_t ino       = 0;
};

#ifdef _WIN32

// Only the lower 32 bits of a Windows handle are used, so a SOCKET fits in an int.
SOCKET native(int fd)
{
    return static_cast<SOCKET>(fd);
}

// Sockets are inherited by child processes unless told otherwise; one in a
// window process would keep a connection open that the backend closed.
int own_socket(SOCKET s)
{
    if (s == INVALID_SOCKET)
        return -1;
    if (s > static_cast<SOCKET>(INT_MAX))
    {
        ::closesocket(s);
        return -1;
    }
    ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    return static_cast<int>(s);
}

int new_socket()
{
    // Never WSACleanup(): in a DLL it would run while the loader lock is held.
    static const bool started = []
    {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started ? own_socket(::socket(AF_UNIX, SOCK_STREAM, 0)) : -1;
}

int accept_socket(int listen_fd)
{
    return own_socket(::accept(native(listen_fd), nullptr, nullptr));
}

int fd_read(int fd, void* buf, size_t len)
{
    return ::recv(native(fd),
                  static_cast<char*>(buf),
                  static_cast<int>(std::min<size_t>(len, INT_MAX)),
                  0);
}

int fd_write(int fd, const void* buf, size_t len)
{
    return ::send(native(fd),
                  static_cast<const char*>(buf),
                  static_cast<int>(std::min<size_t>(len, INT_MAX)),
                  0);
}

void fd_close(int fd)
{
    ::closesocket(native(fd));
}

int fd_poll(struct pollfd* fds, size_t count, int timeout_ms)
{
    return ::WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
}

// Whether the last call failed only because a signal arrived.
bool interrupted()
{
    return false;
}

void set_nonblocking(int fd, bool on)
{
    u_long mode = on ? 1 : 0;
    ::ioctlsocket(native(fd), FIONBIO, &mode);
}

// As fd_write(), but never waits: 0 when the socket takes nothing now.
int fd_write_now(int fd, const void* buf, size_t len)
{
    set_nonblocking(fd, true);
    const int  n    = fd_write(fd, buf, len);
    const bool full = n < 0 && ::WSAGetLastError() == WSAEWOULDBLOCK;
    set_nonblocking(fd, false);
    return full ? 0 : n;
}

// As fd_read(), but never waits: @p empty is set when nothing has arrived.
int fd_read_now(int fd, void* buf, size_t len, bool& empty)
{
    set_nonblocking(fd, true);
    const int n = fd_read(fd, buf, len);
    empty       = n < 0 && ::WSAGetLastError() == WSAEWOULDBLOCK;
    set_nonblocking(fd, false);
    return n;
}

// Opens the file itself, also when it is a socket or a link.
HANDLE open_file(const std::string& path, DWORD access)
{
    return ::CreateFileW(spectra::path_from_utf8(path).c_str(),
                         access,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr,
                         OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                         nullptr);
}

// The security identifier of the account this process runs as; empty when unknown.
std::vector<BYTE> own_account()
{
    std::vector<BYTE> sid;
    HANDLE            token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
        return sid;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD                    size = 0;
    if (::GetTokenInformation(token, TokenUser, user, sizeof(user), &size))
    {
        const auto* own = static_cast<const BYTE*>(reinterpret_cast<TOKEN_USER*>(user)->User.Sid);
        sid.assign(own, own + ::GetLengthSid(const_cast<BYTE*>(own)));
    }
    ::CloseHandle(token);
    return sid;
}

// Whether another account made the open file @p h.  An elevated process makes
// files that belong to the administrators, who can read everything anyway.
bool is_foreign(HANDLE h)
{
    PSID                 owner      = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (::GetSecurityInfo(h,
                          SE_FILE_OBJECT,
                          OWNER_SECURITY_INFORMATION,
                          &owner,
                          nullptr,
                          nullptr,
                          nullptr,
                          &descriptor)
        != ERROR_SUCCESS)
        return true;
    std::vector<BYTE> own     = own_account();
    const bool        trusted = owner
                         && ((!own.empty() && ::EqualSid(owner, own.data()))
                             || ::IsWellKnownSid(owner, WinBuiltinAdministratorsSid)
                             || ::IsWellKnownSid(owner, WinLocalSystemSid));
    ::LocalFree(descriptor);
    return !trusted;
}

// Gives this account, and nobody else, access to the file: what its directory
// would pass on to it is dropped.
bool make_private(const std::string& path)
{
    std::vector<BYTE> own = own_account();
    alignas(ACL) BYTE list[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
    auto*             acl = reinterpret_cast<ACL*>(list);
    if (own.empty() || !::InitializeAcl(acl, sizeof(list), ACL_REVISION)
        || !::AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, own.data()))
        return false;
    HANDLE h = open_file(path, READ_CONTROL | WRITE_DAC);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    const DWORD error =
        ::SetSecurityInfo(h,
                          SE_FILE_OBJECT,
                          DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                          nullptr,
                          nullptr,
                          acl,
                          nullptr);
    ::CloseHandle(h);
    return error == ERROR_SUCCESS;
}

// std::nullopt: could not tell.
std::optional<FileId> file_at(const std::string& path)
{
    HANDLE h = open_file(path, FILE_READ_ATTRIBUTES | READ_CONTROL);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD error = ::GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return FileId{};
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_ATTRIBUTE_TAG_INFO    tag{};
    const bool                 known =
        ::GetFileInformationByHandle(h, &info)
        && ::GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag));
    const bool foreign = known && is_foreign(h);
    ::CloseHandle(h);
    if (!known)
        return std::nullopt;

    constexpr DWORD UNIX_SOCKET_TAG = 0x80000023;   // IO_REPARSE_TAG_AF_UNIX
    FileId          id;
    id.exists    = true;
    id.is_socket = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
                   && tag.ReparseTag == UNIX_SOCKET_TAG;
    id.foreign = foreign;
    id.dev     = info.dwVolumeSerialNumber;
    id.ino     = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    return id;
}

bool remove_file(const std::string& path)
{
    return ::DeleteFileW(spectra::path_from_utf8(path).c_str()) != 0;
}

// A number that grows with the time of the last change, for sorting.
std::optional<int64_t> modified_at(const std::filesystem::path& path)
{
    // Not std::filesystem::last_write_time(): it fails for a socket.
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return std::nullopt;
    return (static_cast<int64_t>(data.ftLastWriteTime.dwHighDateTime) << 32)
           | data.ftLastWriteTime.dwLowDateTime;
}

bool process_exists(int pid)
{
    HANDLE h = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr)
        return ::GetLastError() != ERROR_INVALID_PARAMETER;
    // An ended process stays until the last handle to it is closed.
    const bool running = ::WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    ::CloseHandle(h);
    return running;
}

// Creates the socket file owner-only.  Nobody can connect before listen(), so
// it may get its access list after bind().
bool bind_private(int fd, const sockaddr_un& addr)
{
    if (::bind(native(fd), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
        return false;
    if (make_private(addr.sun_path))
        return true;
    remove_file(addr.sun_path);
    return false;
}

#else

int native(int fd)
{
    return fd;
}

int own_socket(int fd)
{
    // Not for the programs this one starts: a socket that they hold too does not
    // end with this process.
    if (fd >= 0)
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    #if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
    // No MSG_NOSIGNAL here: suppress SIGPIPE on the socket.
    if (fd >= 0)
    {
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
    #endif
    return fd;
}

int new_socket()
{
    return own_socket(::socket(AF_UNIX, SOCK_STREAM, 0));
}

int accept_socket(int listen_fd)
{
    return own_socket(::accept(listen_fd, nullptr, nullptr));
}

ssize_t fd_read(int fd, void* buf, size_t len)
{
    return ::read(fd, buf, len);
}

ssize_t fd_write(int fd, const void* buf, size_t len)
{
    #ifdef MSG_NOSIGNAL
    return ::send(fd, buf, len, MSG_NOSIGNAL);
    #else
    return ::send(fd, buf, len, 0);
    #endif
}

void fd_close(int fd)
{
    ::close(fd);
}

int fd_poll(struct pollfd* fds, size_t count, int timeout_ms)
{
    return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
}

// Whether the last call failed only because a signal arrived.
bool interrupted()
{
    return errno == EINTR;
}

void set_nonblocking(int fd, bool on)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
}

// As fd_write(), but never waits: 0 when the socket takes nothing now.
ssize_t fd_write_now(int fd, const void* buf, size_t len)
{
    #ifdef __APPLE__
    // send() waits there in spite of MSG_DONTWAIT.
    set_nonblocking(fd, true);
    const ssize_t n     = fd_write(fd, buf, len);
    const int     error = errno;
    set_nonblocking(fd, false);
    errno = error;
    #else
    const ssize_t n = ::send(fd, buf, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    #endif
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : n;
}

// Whether others can put files into @p dir, such as /tmp: one there may pose as
// a backend.  (On Windows Client::connect() asks whose a socket is.)
bool is_shared(const std::string& dir)
{
    struct stat st = {};
    return ::stat(dir.c_str(), &st) != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0;
}

bool is_own(const std::string& path)
{
    struct stat st = {};
    return ::lstat(path.c_str(), &st) == 0 && st.st_uid == ::geteuid();
}

// As fd_read(), but never waits: @p empty is set when nothing has arrived.
ssize_t fd_read_now(int fd, void* buf, size_t len, bool& empty)
{
    const ssize_t n = ::recv(fd, buf, len, MSG_DONTWAIT);
    empty           = n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    return n;
}

// std::nullopt: could not tell.
std::optional<FileId> file_at(const std::string& path)
{
    struct stat st = {};
    if (::lstat(path.c_str(), &st) != 0)
    {
        if (errno == ENOENT)
            return FileId{};
        return std::nullopt;
    }
    FileId id;
    id.exists    = true;
    id.is_socket = S_ISSOCK(st.st_mode);
    id.dev       = static_cast<uint64_t>(st.st_dev);
    id.ino       = static_cast<uint64_t>(st.st_ino);
    return id;
}

bool remove_file(const std::string& path)
{
    return ::unlink(path.c_str()) == 0;
}

// A number that grows with the time of the last change, for sorting.
std::optional<int64_t> modified_at(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto      time = std::filesystem::last_write_time(path, ec);
    if (ec)
        return std::nullopt;
    return static_cast<int64_t>(time.time_since_epoch().count());
}

bool process_exists(int pid)
{
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
}

// Creates the socket file owner-only from the start (no window between bind()
// and a later chmod() where other users could connect).
bool bind_private(int fd, const sockaddr_un& addr)
{
    const mode_t old_umask = ::umask(077);
    const int    rc = ::bind(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
    ::umask(old_umask);
    return rc == 0;
}

#endif

struct pollfd poll_entry(int fd, int events)
{
    struct pollfd p = {};
    p.fd            = native(fd);
    p.events        = static_cast<short>(events);
    return p;
}

// The address of @p path; std::nullopt (and a log line) when it is too long.
std::optional<sockaddr_un> address_of(const std::string& path)
{
    sockaddr_un addr = {};
    addr.sun_family  = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path))
    {
        SPECTRA_LOG_ERROR("ipc",
                          "Socket path is too long ({} bytes, max {}): {} — set "
                          "XDG_RUNTIME_DIR/TMPDIR or pass a shorter --socket path",
                          path.size(),
                          sizeof(addr.sun_path) - 1,
                          path);
        return std::nullopt;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size());
    return addr;
}

}   // namespace

namespace spectra::ipc
{

// ─── Connection ──────────────────────────────────────────────────────────────

Connection::Connection(int fd) : fd_(fd) {}

Connection::~Connection()
{
    close();
}

std::unique_ptr<Connection> Connection::to_queue(std::vector<Message>& queue)
{
    auto conn    = std::make_unique<Connection>(-1);
    conn->queue_ = &queue;
    return conn;
}

Connection::Connection(Connection&& other) noexcept
{
    *this = std::move(other);
}

Connection& Connection::operator=(Connection&& other) noexcept
{
    if (this != &other)
    {
        close();
        fd_               = std::exchange(other.fd_, -1);
        queue_            = std::exchange(other.queue_, nullptr);
        recv_timeout_ms_  = other.recv_timeout_ms_;
        stall_timeout_ms_ = other.stall_timeout_ms_;
        buffered_         = other.buffered_;
        limit_            = other.limit_;
        taken_            = other.taken_;
        out_              = std::exchange(other.out_, {});
        out_at_           = std::exchange(other.out_at_, 0);
        unsent_           = std::exchange(other.unsent_, 0);
        in_header_        = other.in_header_;
        in_               = std::exchange(other.in_, std::nullopt);
        in_at_            = std::exchange(other.in_at_, 0);
    }
    return *this;
}

bool Connection::read_exact(uint8_t* buf, size_t len, int first_timeout_ms) const
{
    size_t total = 0;
    while (total < len)
    {
        // Bound the wait for data: before the first byte by first_timeout_ms,
        // afterwards by the mid-frame stall timeout.
        const int timeout_ms = (total == 0) ? first_timeout_ms : stall_timeout_ms_;
        if (timeout_ms >= 0)
        {
            struct pollfd pfd = poll_entry(fd_, POLLIN);
            const int     rc  = fd_poll(&pfd, 1, timeout_ms);
            if (rc < 0)
            {
                if (interrupted())
                    continue;
                return false;
            }
            if (rc == 0)
                return false;   // timed out
        }
        auto n = fd_read(fd_, buf + total, len - total);
        if (n < 0)
        {
            if (interrupted())
                continue;   // by a signal handler without SA_RESTART
            return false;
        }
        if (n == 0)
            return false;   // EOF
        total += static_cast<size_t>(n);
    }
    return true;
}

bool Connection::write_exact(const uint8_t* buf, size_t len) const
{
    size_t total = 0;
    while (total < len)
    {
        auto n = fd_write(fd_, buf + total, len - total);
        if (n < 0)
        {
            if (interrupted())
                continue;   // by a signal handler without SA_RESTART
            return false;
        }
        if (n == 0)
            return false;
        total += static_cast<size_t>(n);
    }
    return true;
}

bool Connection::send(const Message& msg)
{
    if (queue_)
    {
        queue_->push_back(msg);
        queue_->back().header.payload_len = static_cast<uint32_t>(msg.payload.size());
        return true;
    }
    if (fd_ < 0)
        return false;
    auto wire = encode_message(msg);
    if (buffered_)
    {
        const auto now = std::chrono::steady_clock::now();
        if (out_.empty())
            taken_ = now;
        if (unsent_ > limit_.bytes && now - taken_ > limit_.stuck)
        {
            SPECTRA_LOG_WARN("ipc", "Closing a connection that left {} bytes unread", unsent_);
            close();
            return false;
        }
        unsent_ += wire.size();
        out_.push_back(std::move(wire));
        return flush();
    }
    if (!write_exact(wire.data(), wire.size()))
    {
        close();
        return false;
    }
    return true;
}

bool Connection::flush()
{
    constexpr size_t CHUNK = size_t{1} << 20;
    while (!out_.empty())
    {
        const auto& wire = out_.front();
        const auto  n =
            fd_write_now(fd_, wire.data() + out_at_, std::min(CHUNK, wire.size() - out_at_));
        if (n < 0)
        {
            if (interrupted())
                continue;   // by a signal handler without SA_RESTART
            close();
            return false;
        }
        if (n == 0)
            break;   // full: the rest waits
        taken_ = std::chrono::steady_clock::now();
        out_at_ += static_cast<size_t>(n);
        unsent_ -= static_cast<size_t>(n);
        if (out_at_ == wire.size())
        {
            out_.pop_front();
            out_at_ = 0;
        }
    }
    return is_open();
}

// Payload buffers grow as bytes actually arrive instead of committing up to
// MAX_PAYLOAD_SIZE on the strength of an untrusted header.
static constexpr size_t RECV_CHUNK = 1u << 20;   // 1 MiB

std::optional<Message> Connection::recv_arrived()
{
    while (fd_ >= 0)
    {
        if (in_ && in_at_ == in_->header.payload_len)
        {
            in_at_ = 0;
            return std::exchange(in_, std::nullopt);
        }
        uint8_t* to   = in_header_.data() + in_at_;
        size_t   want = HEADER_SIZE - in_at_;
        if (in_)
        {
            want = std::min<size_t>(RECV_CHUNK, in_->header.payload_len - in_at_);
            if (in_->payload.size() < in_at_ + want)
                in_->payload.resize(in_at_ + want);
            to = in_->payload.data() + in_at_;
        }
        bool       empty = false;
        const auto n     = fd_read_now(fd_, to, want, empty);
        if (empty)
            return std::nullopt;   // the rest is still to come
        if (n < 0 && interrupted())
            continue;
        if (n <= 0)
        {
            close();
            break;
        }
        in_at_ += static_cast<size_t>(n);
        if (in_ || in_at_ < HEADER_SIZE)
            continue;
        const auto header = decode_header(in_header_);
        if (!header || header->payload_len > MAX_PAYLOAD_SIZE)
        {
            close();
            break;
        }
        in_.emplace();
        in_->header = *header;
        in_at_      = 0;
    }
    return std::nullopt;
}

std::optional<Message> Connection::recv()
{
    if (fd_ < 0)
        return std::nullopt;

    // Any failure below leaves the stream at an unknown frame boundary, so the
    // connection is closed (mirrors send()).
    auto fail = [this]() -> std::optional<Message>
    {
        close();
        return std::nullopt;
    };

    // Read fixed header.  Only the first byte may wait up to recv_timeout_ms_;
    // once the frame has started, read_exact() bounds every further wait by
    // stall_timeout_ms_.
    uint8_t hdr_buf[HEADER_SIZE];
    if (!read_exact(hdr_buf, HEADER_SIZE, recv_timeout_ms_))
        return fail();

    auto hdr_opt = decode_header(std::span<const uint8_t>(hdr_buf, HEADER_SIZE));
    if (!hdr_opt)
        return fail();

    auto& hdr = *hdr_opt;
    if (hdr.payload_len > MAX_PAYLOAD_SIZE)
        return fail();

    Message msg;
    msg.header = hdr;

    const size_t total_len = hdr.payload_len;
    size_t       received  = 0;
    while (received < total_len)
    {
        const size_t chunk = std::min(RECV_CHUNK, total_len - received);
        msg.payload.resize(received + chunk);
        if (!read_exact(msg.payload.data() + received, chunk, stall_timeout_ms_))
            return fail();
        received += chunk;
    }

    return msg;
}

void Connection::close()
{
    if (fd_ >= 0)
    {
        fd_close(fd_);
        fd_ = -1;
    }
    queue_ = nullptr;
    out_.clear();
    out_at_ = 0;
    unsent_ = 0;
    in_.reset();
    in_at_ = 0;
}

// ─── Server ──────────────────────────────────────────────────────────────────

Server::Server() = default;

Server::~Server()
{
    close();
}

bool Server::listen(const std::string& path)
{
    // Remove only a stale socket.  Refuse to overwrite regular files, directories,
    // symlinks, or other filesystem objects that happen to use the requested path,
    // and refuse to steal a socket another server is still accepting on.
    const auto existing = file_at(path);
    if (!existing)
        return false;
    if (existing->exists)
    {
        if (!existing->is_socket)
            return false;
        if (Client::connect(path))
        {
            errno = EADDRINUSE;
            return false;   // live server — not stale
        }
        if (!remove_file(path))
            return false;
    }

    const auto addr = address_of(path);
    if (!addr)
        return false;
#ifdef _WIN32
    // Not the temp directory itself, so it may not exist yet.
    if (const auto dir = path_from_utf8(runtime_dir()); path_from_utf8(path).parent_path() == dir)
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    }
#endif
    const int fd = new_socket();
    if (fd < 0)
        return false;
    if (!bind_private(fd, *addr))
    {
        fd_close(fd);
        return false;
    }

    const bool listening = ::listen(native(fd), 8) == 0;
    const auto bound     = file_at(path);
    if (!listening || !bound || !bound->exists)
    {
        fd_close(fd);
        remove_file(path);
        return false;
    }

    listen_fd_ = fd;
    path_      = path;
    bound_dev_ = bound->dev;
    bound_ino_ = bound->ino;
    return true;
}

std::unique_ptr<Connection> Server::accept() const
{
    if (listen_fd_ < 0)
        return nullptr;

    const int client_fd = accept_socket(listen_fd_);
    if (client_fd < 0)
        return nullptr;

    auto conn = std::make_unique<Connection>(client_fd);
    conn->set_stall_timeout_ms(SERVER_STALL_TIMEOUT_MS);
    return conn;
}

std::unique_ptr<Connection> Server::try_accept() const
{
    if (listen_fd_ < 0)
        return nullptr;

    // Non-blocking for this attempt only.
    set_nonblocking(listen_fd_, true);
    const int client_fd = accept_socket(listen_fd_);
    set_nonblocking(listen_fd_, false);
    if (client_fd < 0)
        return nullptr;   // no pending connection, or an error

    // Windows and BSD give the accepted socket the mode of the listening one;
    // recv() must stay blocking.
    set_nonblocking(client_fd, false);

    // A peer that stalls mid-frame must not pin the caller's poll loop.
    auto conn = std::make_unique<Connection>(client_fd);
    conn->set_stall_timeout_ms(SERVER_STALL_TIMEOUT_MS);
    return conn;
}

void Server::close()
{
    if (listen_fd_ >= 0)
    {
        fd_close(listen_fd_);
        listen_fd_ = -1;
    }
    if (!path_.empty())
    {
        // Only remove the path if it still refers to the socket we bound; another
        // server may have replaced it (after our socket went stale) since.
        const auto file = file_at(path_);
        if (file && file->is_socket && file->dev == bound_dev_ && file->ino == bound_ino_)
            remove_file(path_);
        path_.clear();
        bound_dev_ = 0;
        bound_ino_ = 0;
    }
}

// ─── Client ──────────────────────────────────────────────────────────────────

std::unique_ptr<Connection> Client::connect(const std::string& path)
{
    const auto addr = address_of(path);
    if (!addr)
        return nullptr;
    // On Windows others may be able to put a socket where clients look for one,
    // and to hide that it is theirs.
    const auto file = file_at(path);
    if (!file || file->foreign)
    {
        SPECTRA_LOG_WARN("ipc",
                         "Not connecting to {}: {}",
                         path,
                         file ? "it belongs to another account" : "cannot tell whose it is");
        return nullptr;
    }
    const int fd = new_socket();
    if (fd < 0)
        return nullptr;

    if (::connect(native(fd), reinterpret_cast<const struct sockaddr*>(&*addr), sizeof(*addr)) != 0)
    {
        fd_close(fd);
        return nullptr;
    }

    return std::make_unique<Connection>(fd);
}

// ─── Waiting ─────────────────────────────────────────────────────────────────

int poll_sockets(std::span<PollSocket> sockets, int timeout_ms)
{
    std::vector<struct pollfd> entries;
    entries.reserve(sockets.size());
    bool any = false;
    for (auto& s : sockets)
    {
        s.readable = s.writable = s.closed = false;
        entries.push_back(poll_entry(s.fd, s.want_write ? POLLIN | POLLOUT : POLLIN));
        any = any || s.fd >= 0;
    }
    if (!any)   // poll() waits then, WSAPoll() fails
    {
        if (timeout_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
        return timeout_ms < 0 ? -1 : 0;
    }

    {
        [[maybe_unused]] const spectra::FineClock clock(timeout_ms);
        if (fd_poll(entries.data(), entries.size(), timeout_ms) < 0)
            return interrupted() ? 0 : -1;
    }

    int ready = 0;
    for (size_t i = 0; i < sockets.size(); ++i)
    {
        PollSocket& s       = sockets[i];
        const int   revents = entries[i].revents;
        if (s.fd < 0 || revents == 0)   // WSAPoll() marks a skipped one POLLNVAL
            continue;
        s.closed = (revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;
        // Windows reports a closed peer as POLLHUP alone.
        s.readable = s.closed || (revents & POLLIN) != 0;
        s.writable = (revents & POLLOUT) != 0;
        ++ready;
    }
    return ready;
}

// ─── Utility ─────────────────────────────────────────────────────────────────

std::string runtime_dir()
{
    // Keep in sync with _runtime_socket_dir() in python/spectra/_launcher.py
    // and runtime_socket_dir() in rust/src/launcher.rs.
#ifndef _WIN32
    const char* xdg = std::getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0')
    {
        // Use XDG only when a worst-case `spectra-<pid>.sock` still fits in
        // sun_path; otherwise binding would fail, so fall back to the temp dir.
        const size_t max_len = max_socket_path_length();
        const size_t needed  = std::strlen(xdg) + std::strlen("/spectra-4194304.sock");
        if (max_len == 0 || needed <= max_len)
            return xdg;
        SPECTRA_LOG_DEBUG("ipc", "XDG_RUNTIME_DIR too long for a Unix socket; using temp dir");
    }
#endif

    std::error_code ec;
    auto            tmp = std::filesystem::temp_directory_path(ec);
    std::string     dir = ec ? std::string() : path_to_utf8(tmp);
    // Strip a trailing separator (macOS $TMPDIR ends with '/').
    while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\'))
        dir.pop_back();
    if (dir.empty())
    {
#ifdef _WIN32
        dir = ".";
#else
        dir = "/tmp";   // invalid $TMPDIR: same fallback as the Python launcher
#endif
    }
#ifdef _WIN32
    dir += "/spectra";   // %TEMP% holds thousands of files, and clients list this one
#endif
    return dir;
}

std::string default_socket_path()
{
    return runtime_dir() + "/spectra-" + std::to_string(::getpid()) + ".sock";
}

std::vector<std::string> broker_sockets()
{
    namespace fs = std::filesystem;
    std::vector<std::pair<int64_t, std::string>> found;
    std::error_code                              ec;
    const std::string                            dir = runtime_dir();
#ifndef _WIN32
    const bool shared = is_shared(dir);
#endif
    for (auto it = fs::directory_iterator(path_from_utf8(dir), ec);
         !ec && it != fs::directory_iterator{};
         it.increment(ec))
    {
        const std::string name = path_to_utf8(it->path().filename());
        if (!name.starts_with("spectra-") || !name.ends_with(".sock")
            || name.starts_with("spectra-auto-"))
            continue;
#ifndef _WIN32
        if (shared && !is_own(it->path().string()))
        {
            SPECTRA_LOG_DEBUG("ipc",
                              "Ignoring {}: it belongs to another account",
                              it->path().string());
            continue;
        }
#endif
        if (const auto time = modified_at(it->path()))
            found.emplace_back(*time, path_to_utf8(it->path()));
    }
    std::stable_sort(found.begin(),
                     found.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::string> paths;
    paths.reserve(found.size());
    for (auto& entry : found)
        paths.push_back(std::move(entry.second));
    return paths;
}

size_t remove_stale_sockets(const std::string& dir)
{
    namespace fs            = std::filesystem;
    size_t          removed = 0;
    std::error_code ec;
    for (auto it = fs::directory_iterator(path_from_utf8(dir), ec);
         !ec && it != fs::directory_iterator{};
         it.increment(ec))
    {
        const std::string name = path_to_utf8(it->path().filename());
        // Exactly "spectra-<pid>.sock".
        constexpr std::string_view prefix = "spectra-";
        constexpr std::string_view suffix = ".sock";
        if (name.size() <= prefix.size() + suffix.size() || !name.starts_with(prefix)
            || !name.ends_with(suffix))
            continue;
        const std::string digits =
            name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
        if (digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string::npos)
            continue;
        const int pid = std::stoi(digits);
        if (pid <= 0 || pid == static_cast<int>(::getpid()) || process_exists(pid))
            continue;
        // Only a socket whose owner is gone and that nobody answers on.
        const std::string path = path_to_utf8(it->path());
        const auto        file = file_at(path);
        if (!file || !file->is_socket || Client::connect(path))
            continue;
        if (remove_file(path))
            ++removed;
    }
    return removed;
}

size_t max_socket_path_length()
{
    return sizeof(sockaddr_un::sun_path) - 1;
}

}   // namespace spectra::ipc
