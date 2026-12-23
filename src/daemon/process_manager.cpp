#include "process_manager.hpp"

#include <spectra/logger.hpp>

#include <string>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>

    #include "../core/utf8_path.hpp"
#else
    #include <csignal>
    #include <spawn.h>
    #include <sys/wait.h>
    #include <unistd.h>

    #ifdef __APPLE__
        #include <crt_externs.h>
    #else
extern char** environ;
    #endif
#endif

namespace spectra::daemon
{

#ifdef _WIN32
namespace
{

// The child writes to the same stdout and stderr as this process.
HANDLE inheritable_std_handle(DWORD which)
{
    HANDLE h = ::GetStdHandle(which);
    if (h == nullptr || h == INVALID_HANDLE_VALUE)
        return nullptr;
    ::SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    return h;
}

// Paths and numbers: no quotes and no backslash at the end to escape.
std::wstring quoted(const std::filesystem::path& arg)
{
    return L'"' + arg.wstring() + L'"';
}

}   // namespace
#endif

pid_t ProcessManager::spawn_agent()
{
    std::lock_guard lock(mu_);

    if (agent_path_.empty() || socket_path_.empty())
        return -1;

    pid_t        pid = 0;
    ProcessEntry entry;
    // Cascade slot: each agent window opens offset from the previous ones
    // instead of stacked at the same spot (agents cannot see each other).
    const std::string cascade = std::to_string(processes_.size());

#ifdef _WIN32
    const auto   program = path_from_utf8(agent_path_);
    std::wstring command = quoted(program) + L" --socket " + quoted(path_from_utf8(socket_path_))
                           + L" --cascade-index " + std::wstring(cascade.begin(), cascade.end());

    STARTUPINFOW si{};
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES;
    si.hStdInput  = nullptr;
    si.hStdOutput = inheritable_std_handle(STD_OUTPUT_HANDLE);
    si.hStdError  = inheritable_std_handle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    // CREATE_NO_WINDOW: a console program started from one without a console
    // would open a console window.
    if (!::CreateProcessW(program.c_str(),
                          command.data(),
                          nullptr,
                          nullptr,
                          TRUE,
                          CREATE_NO_WINDOW,
                          nullptr,
                          nullptr,
                          &si,
                          &pi))
    {
        SPECTRA_LOG_ERROR("daemon", "CreateProcess({}) failed: {}", agent_path_, ::GetLastError());
        return -1;
    }
    ::CloseHandle(pi.hThread);
    pid           = static_cast<pid_t>(pi.dwProcessId);
    entry.process = std::shared_ptr<void>(pi.hProcess, [](void* h) { ::CloseHandle(h); });
#else
    const char* argv[] = {agent_path_.c_str(),
                          "--socket",
                          socket_path_.c_str(),
                          "--cascade-index",
                          cascade.c_str(),
                          nullptr};

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);

    #ifdef __APPLE__
    char** env = *_NSGetEnviron();
    #else
    char** env = environ;
    #endif

    int ret = posix_spawnp(&pid,
                           agent_path_.c_str(),
                           &actions,
                           nullptr,
                           const_cast<char* const*>(argv),
                           env);
    posix_spawn_file_actions_destroy(&actions);

    if (ret != 0)
    {
        SPECTRA_LOG_ERROR("daemon", "posix_spawnp({}) failed: {}", agent_path_, ret);
        return -1;
    }
#endif

    entry.pid         = pid;
    entry.socket_path = socket_path_;
    entry.alive       = true;
    processes_[pid]   = std::move(entry);

    SPECTRA_LOG_INFO("daemon", "Spawned agent pid={}", pid);
    return pid;
}

pid_t ProcessManager::spawn_agent_for_window(ipc::WindowId wid)
{
    pid_t pid = spawn_agent();
    if (pid > 0)
    {
        std::lock_guard lock(mu_);
        auto            it = processes_.find(pid);
        if (it != processes_.end())
            it->second.window_id = wid;
    }
    return pid;
}

bool ProcessManager::is_alive(pid_t pid) const
{
#ifndef _WIN32
    int   status = 0;
    pid_t result = ::waitpid(pid, &status, WNOHANG);
    return result == 0;   // 0 means still running
#else
    std::lock_guard lock(mu_);
    const auto      it = processes_.find(pid);
    return it != processes_.end()
           && ::WaitForSingleObject(it->second.process.get(), 0) == WAIT_TIMEOUT;
#endif
}

std::vector<pid_t> ProcessManager::reap_finished()
{
    std::lock_guard    lock(mu_);
    std::vector<pid_t> reaped;

    for (auto it = processes_.begin(); it != processes_.end();)
    {
        std::string reap_msg = "Reaped pid=" + std::to_string(it->first);
#ifdef _WIN32
        HANDLE     process  = it->second.process.get();
        const bool finished = ::WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
        DWORD      code     = 0;
        if (finished && ::GetExitCodeProcess(process, &code))
            reap_msg += " exit_code=" + std::to_string(code);
#else
        int        status   = 0;
        const bool finished = ::waitpid(it->first, &status, WNOHANG) > 0;
        if (finished && WIFEXITED(status))
            reap_msg += " exit_code=" + std::to_string(WEXITSTATUS(status));
        else if (finished && WIFSIGNALED(status))
            reap_msg += " signal=" + std::to_string(WTERMSIG(status));
#endif
        if (!finished)
        {
            ++it;
            continue;
        }
        SPECTRA_LOG_DEBUG("daemon", "{}", reap_msg);
        reaped.push_back(it->first);
        it = processes_.erase(it);
    }
    return reaped;
}

void ProcessManager::terminate_all() const
{
#ifndef _WIN32
    std::lock_guard lock(mu_);
    for (const auto& [pid, _] : processes_)
        ::kill(pid, SIGTERM);
#endif
}

size_t ProcessManager::process_count() const
{
    std::lock_guard lock(mu_);
    return processes_.size();
}

std::vector<ProcessEntry> ProcessManager::all_processes() const
{
    std::lock_guard           lock(mu_);
    std::vector<ProcessEntry> result;
    result.reserve(processes_.size());
    for (auto& [_, entry] : processes_)
        result.push_back(entry);
    return result;
}

void ProcessManager::remove_process(pid_t pid)
{
    std::lock_guard lock(mu_);
    processes_.erase(pid);
}

void ProcessManager::set_window_id(pid_t pid, ipc::WindowId wid)
{
    std::lock_guard lock(mu_);
    auto            it = processes_.find(pid);
    if (it != processes_.end())
        it->second.window_id = wid;
}

pid_t ProcessManager::pid_for_window(ipc::WindowId wid) const
{
    std::lock_guard lock(mu_);
    for (auto& [pid, entry] : processes_)
    {
        if (entry.window_id == wid)
            return pid;
    }
    return 0;
}

}   // namespace spectra::daemon
