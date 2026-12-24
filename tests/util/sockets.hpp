#pragma once

// Raw Unix domain sockets for tests, on POSIX and Windows.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <future>
#include <optional>
#include <string>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
// clang-format off
    #include <winsock2.h>   // before windows.h
    #include <afunix.h>
    #include <windows.h>
// clang-format on
    #include <process.h>
#else
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <sys/un.h>
    #include <unistd.h>
#endif

#include "env_guard.hpp"
#include "ipc/transport.hpp"

namespace spectra::test
{

inline int own_pid()
{
#ifdef _WIN32
    return ::_getpid();
#else
    return static_cast<int>(::getpid());
#endif
}

// A new short directory: a socket path has to fit in about 100 characters.
inline std::string short_temp_dir()
{
    static std::atomic<int> counter{0};
#ifdef _WIN32
    const std::filesystem::path base = std::filesystem::temp_directory_path();
#else
    const std::filesystem::path base = "/tmp";
#endif
    const auto dir = base / ("spx-" + std::to_string(own_pid()) + "-" + std::to_string(counter++));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

// ipc::runtime_dir() is an empty directory of its own while this lives.
class ScopedRuntimeDir
{
   public:
    ScopedRuntimeDir()
    {
        guard_.set(base_);
        std::filesystem::create_directories(ipc::runtime_dir());
    }
    ~ScopedRuntimeDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(base_, ec);
    }

   private:
    std::string base_ = short_temp_dir();
#ifdef _WIN32
    EnvGuard guard_{"TMP"};
#else
    EnvGuard guard_{"XDG_RUNTIME_DIR"};
#endif
};

// Whether there is a file at @p path.  std::filesystem::exists() follows a
// socket on Windows, which fails.
inline bool file_exists(const std::string& path)
{
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::symlink_status(path, ec));
}

inline void close_socket(int fd)
{
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(fd));
#else
    ::close(fd);
#endif
}

// A new Unix domain socket, -1 when there is none.
inline int unix_socket()
{
#ifdef _WIN32
    static const bool started = []
    {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    const SOCKET s = started ? ::socket(AF_UNIX, SOCK_STREAM, 0) : INVALID_SOCKET;
    return s == INVALID_SOCKET ? -1 : static_cast<int>(s);
#else
    return ::socket(AF_UNIX, SOCK_STREAM, 0);
#endif
}

inline sockaddr_un unix_address(const std::string& path)
{
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), std::min(path.size(), sizeof(addr.sun_path) - 1));
    return addr;
}

inline bool bind_to(int fd, const std::string& path)
{
    const sockaddr_un addr = unix_address(path);
    return ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0;
}

// A socket file at @p path that nobody listens on, as a killed process leaves it.
inline bool make_stale_socket(const std::string& path)
{
    const int fd = unix_socket();
    if (fd < 0)
        return false;
    const bool ok = bind_to(fd, path);
    close_socket(fd);
    return ok;
}

// Sends @p len bytes as they are, not as a message; whether all of them went.
inline bool send_raw(int fd, const void* bytes, size_t len)
{
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    const auto n = ::send(fd, static_cast<const char*>(bytes), static_cast<int>(len), flags);
    return n >= 0 && static_cast<size_t>(n) == len;
}

// Makes a file, also a socket, look as if it last changed @p seconds ago.
inline bool set_age(const std::string& path, int seconds)
{
#ifdef _WIN32
    HANDLE h = ::CreateFileA(path.c_str(),
                             FILE_WRITE_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT,
                             nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILETIME time;
    ::GetSystemTimeAsFileTime(&time);
    ULARGE_INTEGER ticks;   // of 100 ns
    ticks.LowPart  = time.dwLowDateTime;
    ticks.HighPart = time.dwHighDateTime;
    ticks.QuadPart -= static_cast<ULONGLONG>(seconds) * 10'000'000;
    time.dwLowDateTime  = ticks.LowPart;
    time.dwHighDateTime = ticks.HighPart;
    const bool ok       = ::SetFileTime(h, nullptr, nullptr, &time) != 0;
    ::CloseHandle(h);
    return ok;
#else
    std::error_code ec;
    std::filesystem::last_write_time(
        path,
        std::filesystem::file_time_type::clock::now() - std::chrono::seconds(seconds),
        ec);
    return !ec;
#endif
}

// A socket pair for a backend end (fds[0]) and a peer this one thread reads
// later: buffers large enough for the documents a test sends before it reads
// (macOS starts at 8 KB), and a send timeout, so a send that would block
// fails the test instead of hanging it.
inline bool roomy_socketpair(int fds[2])
{
#ifdef _WIN32
    // There is no socketpair().
    const std::string dir      = short_temp_dir();
    const std::string path     = dir + "/pair.sock";
    const sockaddr_un addr     = unix_address(path);
    const int         listener = unix_socket();
    fds[0]                     = -1;
    fds[1]                     = unix_socket();
    if (listener >= 0 && fds[1] >= 0 && bind_to(listener, path) && ::listen(listener, 1) == 0
        && ::connect(fds[1], reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0)
    {
        const SOCKET accepted = ::accept(listener, nullptr, nullptr);
        fds[0]                = accepted == INVALID_SOCKET ? -1 : static_cast<int>(accepted);
    }
    close_socket(listener);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (fds[0] < 0)
        return false;
    const DWORD limit = 10'000;   // ms
#else
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return false;
    const timeval limit{10, 0};
#endif
    const int big = 1 << 20;
    for (int i = 0; i < 2; ++i)
    {
        const auto* value = reinterpret_cast<const char*>(&big);
        ::setsockopt(fds[i], SOL_SOCKET, SO_SNDBUF, value, sizeof(big));
        ::setsockopt(fds[i], SOL_SOCKET, SO_RCVBUF, value, sizeof(big));
    }
    const auto* value = reinterpret_cast<const char*>(&limit);
    return ::setsockopt(fds[0], SOL_SOCKET, SO_SNDTIMEO, value, sizeof(limit)) == 0;
}

// The next message for @p reader.  It may be longer than the socket holds (200 KB on
// many systems): @p sender, a buffered one, sends the rest meanwhile, as the loop of
// the backend does.
inline std::optional<ipc::Message> receive(ipc::Connection& reader, ipc::Connection& sender)
{
    if (sender.unsent() == 0)
        return reader.recv();
    auto message = std::async(std::launch::async, [&] { return reader.recv(); });
    while (message.wait_for(std::chrono::seconds(0)) != std::future_status::ready
           && sender.unsent() > 0)
    {
        ipc::PollSocket socket{.fd = sender.fd(), .want_write = true};
        ipc::poll_sockets({&socket, 1}, 1);
        if (!sender.flush())
            break;
    }
    return message.get();
}

}   // namespace spectra::test
