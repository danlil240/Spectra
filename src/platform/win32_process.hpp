#pragma once

// Finding and starting Spectra's other programs on Windows.  POSIX has
// posix_spawn() and exec() for that.

#ifdef _WIN32

    #include <filesystem>
    #include <memory>
    #include <span>
    #include <string>

namespace spectra::platform
{

struct ChildProcess
{
    int pid = 0;
    // Closed with the last copy.  Windows does not give the pid to another
    // process while it is open.
    std::shared_ptr<void> handle;

    explicit operator bool() const { return handle != nullptr; }
};

// Directory of the running .exe.
std::filesystem::path program_directory();

// @p name in the directories of PATH; empty when it is in none of them.
std::filesystem::path find_on_path(const std::wstring& name);

// Starts @p program with @p args (UTF-8).  It writes to the same stdout and
// stderr as this process, inherits no other handle and opens no console.
// Logs an error and returns an empty ChildProcess when it cannot be started.
ChildProcess start_program(const std::filesystem::path& program, std::span<const std::string> args);

bool has_ended(const ChildProcess& child);

// Waits for the end of @p child and returns its exit code.
int wait_for_exit(const ChildProcess& child);

// Ends @p child without asking it.
void end_program(const ChildProcess& child);

// The taskbar groups the windows of this process under @p id (UTF-8) and not
// under the program.  Call it before the first window.
void set_taskbar_identity(const std::string& id);

// @p arg as one argument of a command line, by the rules of the C runtime.
std::wstring quoted_argument(const std::wstring& arg);

}   // namespace spectra::platform

#endif   // _WIN32
